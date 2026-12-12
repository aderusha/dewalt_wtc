#include "dewalt_wtc_protocol.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace esphome::dewalt_wtc {

static constexpr uint32_t MINIMUM_HALF_SYMBOL_US = 25U;
static constexpr uint32_t MAXIMUM_HALF_SYMBOL_US_EXCLUSIVE = 100U;
static constexpr uint32_t MINIMUM_PREAMBLE_RUN_US = 35U;
static constexpr uint32_t MAXIMUM_PREAMBLE_RUN_US = 90U;

static bool is_preamble_run_duration(uint32_t duration) {
  // The narrower structural gate is deliberate. Idle discriminator chatter
  // can alternate indefinitely around 30-70 us; requiring the validated
  // 35-90 us preamble range keeps it out of the expensive decoder. Direct
  // normalization below remains more tolerant once this signature is met.
  return duration >= MINIMUM_PREAMBLE_RUN_US && duration <= MAXIMUM_PREAMBLE_RUN_US;
}

std::vector<uint8_t> WtcProtocol::logical_bits(WtcFamily family, uint32_t payload) {
  const size_t payload_start = family == WtcFamily::TOOL ? 57 : 56;
  std::vector<uint8_t> bits(payload_start + 32, 0);
  bits[55] = 1;
  if (family == WtcFamily::TOOL)
    bits[56] = 1;
  for (size_t bit = 0; bit < 32; bit++)
    bits[payload_start + bit] = (payload >> (31U - bit)) & 1U;
  return bits;
}

uint32_t WtcProtocol::fixed_prefix_payload(uint32_t device_id, uint8_t action_byte,
                                           bool variant_bit) {
  const uint32_t tool_payload = ((device_id & 0xFFFFFFU) << 8U) | action_byte;
  return (variant_bit ? 0x80000000U : 0U) | (tool_payload >> 1U);
}

uint32_t WtcProtocol::expand_fixed_payload(uint32_t fixed_payload) {
  // An 88-bit fixed frame contains the tool-family variant bit followed by the
  // first 31 payload bits. Every observed action byte ends in one, so append
  // that omitted terminal bit to recover the corresponding 32-bit tool view.
  return ((fixed_payload & 0x7FFFFFFFU) << 1U) | 1U;
}

bool WtcProtocol::is_fixed_toggle_payload(uint32_t fixed_payload) {
  // The last seven fixed-frame bits align with FB >> 1. The preceding bit is
  // the low bit of the aligned identity, so valid observed suffixes are 7D or
  // FD. Native DCV040 captures seen so far all use FD.
  return (fixed_payload & 0x7FU) == (TOGGLE_BYTE >> 1U);
}

uint32_t WtcProtocol::fixed_device_id(uint32_t fixed_payload) {
  // The operator-facing identity used by a native fixed remote is the first
  // 24 payload bits. Its final byte is retained separately for exact replay.
  return fixed_payload >> 8U;
}

void WtcProtocol::append_level_(std::vector<int32_t> &timings, bool level, uint32_t duration_us) {
  if (duration_us == 0)
    return;
  const int32_t signed_duration = level ? static_cast<int32_t>(duration_us) : -static_cast<int32_t>(duration_us);
  if (!timings.empty() && (timings.back() > 0) == level) {
    timings.back() += signed_duration;
  } else {
    timings.push_back(signed_duration);
  }
}

void WtcProtocol::append_manchester_(std::vector<int32_t> &timings, const std::vector<uint8_t> &bits) {
  size_t physical_index = 0;
  for (const uint8_t bit : bits) {
    const bool first = bit != 0;
    const bool second = !first;
    append_level_(timings, first, (physical_index++ & 1U) ? 63U : 62U);
    append_level_(timings, second, (physical_index++ & 1U) ? 63U : 62U);
  }
}

void WtcProtocol::append_tool_manchester_(std::vector<int32_t> &timings, const std::vector<uint8_t> &bits) {
  for (size_t index = 0; index < bits.size(); index++) {
    const uint8_t bit = bits[index];
    const bool first = bit != 0;
    append_level_(timings, first, HALF_SYMBOL_US);
    // Both captured DCW220 copies end after the first (upper) half of the
    // final one bit and flow directly into the upper-tone gap/tail.
    if (index + 1U != bits.size())
      append_level_(timings, !first, HALF_SYMBOL_US);
  }
}

std::vector<int32_t> WtcProtocol::encode(WtcCommand command, uint32_t device_id) {
  std::vector<int32_t> timings;
  if (command == WtcCommand::TOGGLE || command == WtcCommand::RAW_TOGGLE) {
    const uint32_t fixed_payload = command == WtcCommand::TOGGLE
                                       ? fixed_prefix_payload(device_id, TOGGLE_BYTE)
                                       : device_id;
    const auto bits = logical_bits(WtcFamily::FIXED, fixed_payload);
    // The proven ESP32/CC1101 toggle waveform includes one low half-symbol
    // before the first Manchester pair.
    append_level_(timings, false, 62);
    append_manchester_(timings, bits);
    return timings;
  }

  if (command != WtcCommand::START && command != WtcCommand::STOP)
    return timings;

  const uint8_t command_byte = command == WtcCommand::START ? START_BYTE : STOP_BYTE;
  const uint32_t copy_start_us =
      command == WtcCommand::START ? TOOL_START_COPY_START_US : TOOL_STOP_COPY_START_US;
  const uint32_t tail_us = command == WtcCommand::START ? TOOL_START_TAIL_US : TOOL_STOP_TAIL_US;
  const uint32_t payload = ((device_id & 0xFFFFFFU) << 8U) | command_byte;
  const auto bits = logical_bits(WtcFamily::TOOL, payload);

  // A tool action is continuous FSK: the CC1101 TX-entry interval supplies the
  // training tone, followed by the message, a long upper-tone interval, the
  // duplicate message, and the observed transmitter tail.
  append_level_(timings, true, TOOL_TRAINING_US);
  append_tool_manchester_(timings, bits);
  const uint32_t frame_us = (static_cast<uint32_t>(bits.size()) * 2U - 1U) * HALF_SYMBOL_US;
  append_level_(timings, true, copy_start_us - frame_us);
  append_tool_manchester_(timings, bits);
  append_level_(timings, true, tail_us);
  return timings;
}

bool WtcProtocol::parse_hex(const std::string &value, size_t digits, uint32_t &parsed) {
  std::string cleaned = value;
  if (cleaned.size() >= 2 && cleaned[0] == '0' && (cleaned[1] == 'x' || cleaned[1] == 'X'))
    cleaned.erase(0, 2);
  if (cleaned.size() != digits)
    return false;
  uint32_t result = 0;
  for (const char character : cleaned) {
    uint8_t nibble;
    if (character >= '0' && character <= '9')
      nibble = character - '0';
    else if (character >= 'a' && character <= 'f')
      nibble = character - 'a' + 10;
    else if (character >= 'A' && character <= 'F')
      nibble = character - 'A' + 10;
    else
      return false;
    result = (result << 4U) | nibble;
  }
  parsed = result;
  return true;
}

std::string WtcProtocol::format_hex(uint32_t value, size_t digits) {
  char buffer[9];
  std::snprintf(buffer, sizeof(buffer), digits == 6 ? "%06X" : "%08X", static_cast<unsigned>(value));
  return buffer;
}

const char *WtcProtocol::command_name(WtcCommand command) {
  switch (command) {
    case WtcCommand::START:
      return "START";
    case WtcCommand::STOP:
      return "STOP";
    case WtcCommand::TOGGLE:
      return "TOGGLE";
    case WtcCommand::RAW_TOGGLE:
      return "RAW_TOGGLE";
    default:
      return "UNKNOWN";
  }
}

const char *WtcProtocol::family_name(WtcFamily family) {
  return family == WtcFamily::TOOL ? "tool" : "fixed";
}

static uint8_t bit_distance(uint8_t first, uint8_t second) {
  uint8_t value = first ^ second;
  uint8_t count = 0;
  while (value != 0) {
    count += value & 1U;
    value >>= 1U;
  }
  return count;
}

WtcSignalAnalysis WtcProtocol::analyze_signal(const std::vector<int32_t> &timings) {
  WtcSignalAnalysis analysis;
  size_t half_symbol_run = 0;
  size_t half_symbol_run_start = 0;
  size_t family_marker_index = 0;
  bool has_family_marker = false;
  size_t latest_training_preamble_start = 0;
  bool has_training_preamble = false;
  size_t pending_training_preamble_start = 0;
  bool pending_training_preamble = false;
  size_t training_decode_start = 0;
  size_t training_family_marker_index = 0;
  bool has_training_family_marker = false;

  for (size_t timing_index = 0; timing_index < timings.size(); timing_index++) {
    const int32_t timing = timings[timing_index];
    const uint32_t duration = static_cast<uint32_t>(std::abs(timing));
    if (is_preamble_run_duration(duration)) {
      if (half_symbol_run == 0)
        half_symbol_run_start = timing_index;
      if (++half_symbol_run >= 48U) {
        analysis.has_preamble_signature = true;
        if (pending_training_preamble && half_symbol_run_start == pending_training_preamble_start) {
          analysis.has_tool_training_signature = true;
          has_training_preamble = true;
          latest_training_preamble_start = half_symbol_run_start;
        }
      }
    } else {
      // The first family marker is one after the long zero preamble. Its
      // Manchester boundary merges two equal halves into a roughly 125 us
      // run. Retain the newest complete preamble/marker candidate.
      if (half_symbol_run >= 48U && duration >= 100U && duration <= 250U) {
        has_family_marker = true;
        analysis.decode_start_index = half_symbol_run_start;
        family_marker_index = timing_index;
        if (has_training_preamble && half_symbol_run_start == latest_training_preamble_start) {
          has_training_family_marker = true;
          training_decode_start = half_symbol_run_start;
          training_family_marker_index = timing_index;
        }
      }
      half_symbol_run = 0;
      // Associate a 3-12 ms tool training tone with an immediately following
      // alternating preamble in the same linear pass.
      pending_training_preamble = timing >= 3000 && timing <= 12000;
      if (pending_training_preamble)
        pending_training_preamble_start = timing_index + 1U;
    }
  }

  if (has_training_family_marker) {
    // This association is stronger than newer lookalike payload or idle-slicer
    // runs, so prefer it for the first copy of a tool action.
    analysis.decode_start_index = training_decode_start;
    family_marker_index = training_family_marker_index;
  }
  if (has_family_marker) {
    uint32_t payload_span_us = 0;
    for (size_t timing_index = family_marker_index; timing_index < timings.size(); timing_index++) {
      const uint32_t duration = static_cast<uint32_t>(std::abs(timings[timing_index]));
      if (duration > 1000U)
        break;
      payload_span_us += duration;
    }
    analysis.has_payload_signature = payload_span_us >= 3900U;
  }

  return analysis;
}

static bool decode_suffix(const std::vector<uint8_t> &levels, size_t start, bool inverted, WtcFamily family,
                          size_t invalid_pairs, size_t allowed_invalid_pairs, bool repair_tool_command,
                          WtcFrame &frame) {
  const bool is_tool = family == WtcFamily::TOOL;
  const size_t marker_bits = is_tool ? 2 : 1;
  const size_t bit_count = marker_bits + 32;
  if (start + bit_count * 2 > levels.size())
    return false;

  uint32_t payload = 0;
  for (size_t bit = 0; bit < bit_count; bit++) {
    const bool first = (levels[start + bit * 2] != 0) ^ inverted;
    const bool second = (levels[start + bit * 2 + 1] != 0) ^ inverted;
    bool decoded;
    if (first == second) {
      invalid_pairs++;
      decoded = first;
    } else {
      decoded = first && !second;
    }

    if (bit < marker_bits) {
      // Captured tool transmitters use both 11 (DCW220) and 10 (DCH614)
      // after the 55-zero preamble. The first bit is the family marker; the
      // second is a tool-variant bit and must not be forced high.
      const bool required_marker = !is_tool || bit == 0;
      if ((required_marker && !decoded) || invalid_pairs > allowed_invalid_pairs)
        return false;
    } else {
      payload = (payload << 1U) | static_cast<uint32_t>(decoded);
      if (invalid_pairs > allowed_invalid_pairs)
        return false;
    }
  }

  if (is_tool) {
    if (invalid_pairs > allowed_invalid_pairs)
      return false;
    uint8_t command = payload & 0xFFU;
    if (command != WtcProtocol::START_BYTE && command != WtcProtocol::STOP_BYTE) {
      if (!repair_tool_command)
        return false;
      const uint8_t start_distance = bit_distance(command, WtcProtocol::START_BYTE);
      const uint8_t stop_distance = bit_distance(command, WtcProtocol::STOP_BYTE);
      if (std::min(start_distance, stop_distance) > 1 || start_distance == stop_distance)
        return false;
      command = start_distance < stop_distance ? WtcProtocol::START_BYTE : WtcProtocol::STOP_BYTE;
      payload = (payload & 0xFFFFFF00U) | command;
    }
    frame.family = WtcFamily::TOOL;
    frame.command = command == WtcProtocol::START_BYTE ? WtcCommand::START : WtcCommand::STOP;
    frame.device_id = payload >> 8U;
    frame.payload = payload;
    return true;
  }

  if (!is_tool) {
    if (invalid_pairs != 0)
      return false;
    // A tool action with the observed 10 variant header is one bit longer
    // than a fixed frame. If tool clock recovery has not completed yet, the
    // fixed parser can otherwise consume the variant zero plus the first 31
    // payload bits and report payload >> 1 as a bogus toggle. Recover the
    // immediately following Manchester bit and promote the exact DD/9F
    // structure back to its 32-bit tool payload.
    const size_t extra_start = start + bit_count * 2U;
    const uint32_t shifted_tool_base = payload << 1U;
    const bool could_be_shifted_tool =
        (payload & 0x80000000U) == 0 &&
        (((shifted_tool_base | 1U) & 0xFFU) == WtcProtocol::START_BYTE ||
         ((shifted_tool_base | 1U) & 0xFFU) == WtcProtocol::STOP_BYTE);
    // RMT delivers a frame incrementally. At exactly 88 bits, wait for the
    // decisive 89th tool bit rather than emitting the shifted fixed payload.
    const bool extra_pair_available = extra_start + 1U < levels.size();
    if (could_be_shifted_tool && !extra_pair_available) {
      // A complete fixed transmission contributes 177 normalized halves due
      // to its leading low half-symbol. The observed terminal-truncated tool
      // copy has exactly 176. Defer the ambiguous payload only in that exact
      // window; otherwise a legitimate fixed ID such as 225D8CCF would be lost.
      if (levels.size() == 176U)
        return false;
    }
    if (could_be_shifted_tool && extra_pair_available) {
      const bool extra_first = (levels[extra_start] != 0) ^ inverted;
      const bool extra_second = (levels[extra_start + 1U] != 0) ^ inverted;
      if (extra_first && !extra_second) {
        const uint32_t tool_payload = shifted_tool_base | 1U;
        const uint8_t tool_command = tool_payload & 0xFFU;
        if (tool_command == WtcProtocol::START_BYTE || tool_command == WtcProtocol::STOP_BYTE) {
          frame.family = WtcFamily::TOOL;
          frame.command = tool_command == WtcProtocol::START_BYTE ? WtcCommand::START : WtcCommand::STOP;
          frame.device_id = tool_payload >> 8U;
          frame.payload = tool_payload;
          return true;
        }
      }
    }
    // Factory/synthetic identities observed so far have mixed bit patterns.
    // Requiring a few transitions rejects uniform discriminator runs that can
    // otherwise look like an all-ones fixed-family payload after normalization.
    size_t transitions = 0;
    for (size_t bit = 1; bit < 32; bit++)
      transitions += ((payload >> bit) & 1U) != ((payload >> (bit - 1U)) & 1U);
    if (transitions < 4)
      return false;
    frame.family = WtcFamily::FIXED;
    frame.command = WtcCommand::TOGGLE;
    frame.device_id = WtcProtocol::fixed_device_id(payload);
    frame.payload = payload;
    return true;
  }
  return false;
}

bool WtcProtocol::decode_levels_(const std::vector<uint8_t> &levels, WtcFrame &frame, bool allow_fixed) {
  // Tool frames are tested first so their extra family bit cannot be mistaken
  // for the first payload bit of an 88-bit fixed frame.
  for (const WtcFamily family : {WtcFamily::TOOL, WtcFamily::FIXED}) {
    if (family == WtcFamily::FIXED && !allow_fixed)
      continue;
    const bool is_tool = family == WtcFamily::TOOL;
    const size_t marker_bits = family == WtcFamily::TOOL ? 2 : 1;
    const size_t allowed_prefix_errors = is_tool ? 1 : 0;
    const size_t allowed_invalid_pairs = is_tool ? 2 : 0;
    // Carrier-gated receivers can switch from carrier sense to serial data a
    // few preamble bits after the burst begins. Full 55-bit preambles are
    // preferred; accepting at least 32 zeros preserves a strong signature.
    const size_t minimum_prefix_bits = 32;
    const size_t minimum_level_count = (minimum_prefix_bits + marker_bits + 32) * 2;
    if (levels.size() < minimum_level_count)
      continue;

    // Prefer the longest zero preamble globally. Scanning each start from 32
    // bits upward lets a partial, phase-shifted hypothesis win before the
    // genuine 55-bit candidate later in the same window is considered.
    for (size_t prefix_bits = 55; prefix_bits >= minimum_prefix_bits; prefix_bits--) {
      const size_t required_level_count = (prefix_bits + marker_bits + 32) * 2;
      for (size_t start = 0; start + required_level_count <= levels.size(); start++) {
        for (const bool inverted : {false, true}) {
          size_t invalid_pairs = 0;
          size_t prefix_errors = 0;
          for (size_t prefix_bit = 0; prefix_bit < prefix_bits; prefix_bit++) {
            const size_t pair_start = start + prefix_bit * 2U;
            const bool first = (levels[pair_start] != 0) ^ inverted;
            const bool second = (levels[pair_start + 1U] != 0) ^ inverted;
            if (first == second)
              invalid_pairs++;
            prefix_errors += first == second ? first : (first && !second);
            if (prefix_errors > allowed_prefix_errors || invalid_pairs > allowed_invalid_pairs)
              break;
          }
          if (prefix_errors <= allowed_prefix_errors && invalid_pairs <= allowed_invalid_pairs &&
              decode_suffix(levels, start + prefix_bits * 2U, inverted, family, invalid_pairs,
                            allowed_invalid_pairs, false, frame))
            return true;
        }
      }
    }
  }
  return false;
}

bool WtcProtocol::decode_clocked_tool_(const std::vector<int32_t> &timings, WtcFrame &frame) {
  // A CC1101 asynchronous slicer can briefly chatter around an FSK edge. The
  // run-by-run normalizer then inserts half-symbols near the end of a frame,
  // even though its cumulative timing remains accurate. Tool actions provide
  // a useful clock anchor: the roughly 7.4 ms upper training tone immediately
  // precedes 55 zero bits. Re-sample after that tone on the observed
  // 61.7-62.8 us grids and try several phases. Slower tools such as the
  // DCW620 (~62.1 us) and DCS525 (~62.75 us) cannot be recovered on the
  // original 61.7/61.8 us-only grid. Integer tenths of a microsecond avoid
  // floating point in this receive-path fallback.
  constexpr uint32_t HALF_SYMBOL_TENTHS_US[] = {628, 625, 621, 618, 617};
  constexpr size_t MAX_CLOCKED_LEVELS = 192;
  constexpr size_t MINIMUM_PREFIX_BITS = 32;
  constexpr size_t MARKER_BITS = 2;
  constexpr size_t ALLOWED_INVALID_PAIRS = 4;
  constexpr size_t MINIMUM_LEVEL_COUNT = (MINIMUM_PREFIX_BITS + MARKER_BITS + 32) * 2;

  // Decode the caller-selected structural window first, then retain a bounded
  // set of newer plausible anchors. The first
  // copy follows a 3-12 ms upper training tone. A DCW620 second copy begins
  // after a much longer upper gap that RMT terminates, so its retained window
  // starts at the alternating Manchester-zero preamble instead. Both are
  // cumulative-clock anchors. A noisy discriminator can contain many lookalike
  // runs. Keep bounded, independent quotas so four clean-looking preamble
  // fragments cannot crowd out the genuine training anchor of a chattier tool.
  std::vector<size_t> signal_indices;
  signal_indices.reserve(8);
  auto add_signal_index = [&signal_indices](size_t index) {
    if (std::find(signal_indices.begin(), signal_indices.end(), index) == signal_indices.end())
      signal_indices.push_back(index);
  };
  // The alternating preamble is a stronger anchor than an isolated long run.
  // The component trims its candidate window to begin at the preferred
  // preamble, so preserve index zero before considering later lookalike runs.
  // This also places the DCW620 second copy on the trained-copy path.
  size_t preamble_anchor_count = 0;
  size_t initial_half_symbol_run = 0;
  while (initial_half_symbol_run < timings.size()) {
    const uint32_t duration = static_cast<uint32_t>(std::abs(timings[initial_half_symbol_run]));
    if (!is_preamble_run_duration(duration))
      break;
    initial_half_symbol_run++;
  }
  if (initial_half_symbol_run >= 48U) {
    add_signal_index(0);
    preamble_anchor_count = 1;
  }
  for (size_t index = timings.size(); index-- > 0 && preamble_anchor_count < 4;) {
    size_t run_start = index;
    while (run_start > 0) {
      const uint32_t previous_duration = static_cast<uint32_t>(std::abs(timings[run_start - 1U]));
      if (!is_preamble_run_duration(previous_duration) ||
          (timings[run_start - 1U] > 0) == (timings[run_start] > 0))
        break;
      run_start--;
    }
    size_t run_end = index;
    while (run_end + 1U < timings.size()) {
      const uint32_t next_duration = static_cast<uint32_t>(std::abs(timings[run_end + 1U]));
      if (!is_preamble_run_duration(next_duration) ||
          (timings[run_end + 1U] > 0) == (timings[run_end] > 0))
        break;
      run_end++;
    }
    if (run_end - run_start + 1U >= 48U && timings.size() - run_start >= 80U) {
      const size_t previous_count = signal_indices.size();
      add_signal_index(run_start);
      if (signal_indices.size() != previous_count)
        preamble_anchor_count++;
    }
    if (run_start == 0)
      break;
    index = run_start;
  }
  size_t training_anchor_count = 0;
  for (size_t index = timings.size(); index-- > 0 && training_anchor_count < 4;) {
    if (timings[index] >= 3000 && timings[index] <= 12000 &&
        timings.size() - index >= 80) {
      const size_t previous_count = signal_indices.size();
      add_signal_index(index + 1U);
      if (signal_indices.size() != previous_count)
        training_anchor_count++;
    }
  }

  struct CandidateSupport {
    WtcFrame frame;
    size_t observations{0};
  };
  std::array<CandidateSupport, 16> best_candidates{};
  size_t best_candidate_count = 0;
  bool has_best_quality = false;
  size_t best_prefix_bits = 0;
  size_t best_prefix_errors = 0;
  size_t best_invalid_pairs = 0;
  bool best_exact_command = false;
  std::vector<uint8_t> levels;
  levels.reserve(MAX_CLOCKED_LEVELS);
  std::array<size_t, 56> prefix_invalid{};
  std::array<size_t, 56> prefix_errors{};

  auto record_candidate = [&](const WtcFrame &candidate_frame, size_t prefix_bits,
                              size_t zero_errors, size_t invalid_pairs, bool exact_command) {
    const bool better_quality =
        !has_best_quality || prefix_bits > best_prefix_bits ||
        (prefix_bits == best_prefix_bits && exact_command && !best_exact_command) ||
        (prefix_bits == best_prefix_bits && exact_command == best_exact_command &&
         zero_errors < best_prefix_errors) ||
        (prefix_bits == best_prefix_bits && exact_command == best_exact_command &&
         zero_errors == best_prefix_errors && invalid_pairs < best_invalid_pairs);
    const bool same_quality =
        has_best_quality && prefix_bits == best_prefix_bits && exact_command == best_exact_command &&
        zero_errors == best_prefix_errors && invalid_pairs == best_invalid_pairs;
    if (!better_quality && !same_quality)
      return;

    if (better_quality) {
      has_best_quality = true;
      best_prefix_bits = prefix_bits;
      best_prefix_errors = zero_errors;
      best_invalid_pairs = invalid_pairs;
      best_exact_command = exact_command;
      best_candidate_count = 0;
    }
    for (size_t index = 0; index < best_candidate_count; index++) {
      if (best_candidates[index].frame.payload == candidate_frame.payload) {
        best_candidates[index].observations++;
        return;
      }
    }
    if (best_candidate_count < best_candidates.size()) {
      best_candidates[best_candidate_count].frame = candidate_frame;
      best_candidates[best_candidate_count].observations = 1;
      best_candidate_count++;
    }
  };

  for (const size_t signal_index : signal_indices) {
    if (signal_index >= timings.size())
      continue;

    for (const uint32_t half_symbol_tenths_us : HALF_SYMBOL_TENTHS_US) {
      for (uint32_t phase_index = 1; phase_index < 16; phase_index++) {
        levels.clear();
        size_t timing_index = signal_index;
        uint64_t segment_end = static_cast<uint64_t>(std::abs(timings[timing_index])) * 10ULL;
        uint64_t sample_time = (half_symbol_tenths_us * phase_index) / 16U;

        while (timing_index < timings.size() && levels.size() < MAX_CLOCKED_LEVELS) {
          while (timing_index + 1U < timings.size() && sample_time >= segment_end) {
            timing_index++;
            segment_end += static_cast<uint64_t>(std::abs(timings[timing_index])) * 10ULL;
          }
          if (sample_time >= segment_end)
            break;
          levels.push_back(timings[timing_index] > 0 ? 1U : 0U);
          sample_time += half_symbol_tenths_us;
        }

        // RMT's idle terminator does not include the long upper-tone interval
        // that follows the tool frame. Live captures contain 175-177 samples;
        // supply up to three upper samples so the suffix can form its final
        // pairs. Command repair below still requires the resulting byte to be
        // within one bit of DD or 9F.
        for (size_t terminal_sample = 0; terminal_sample < 3 && levels.size() < MAX_CLOCKED_LEVELS;
             terminal_sample++)
          levels.push_back(1U);
        if (levels.size() < MINIMUM_LEVEL_COUNT)
          continue;

        // The training edge normally aligns start=0. Permit one sample of
        // edge ambiguity without scanning an idle-noise-sized window.
        const size_t maximum_start = std::min<size_t>(1, levels.size() - MINIMUM_LEVEL_COUNT);
        for (size_t start = 0; start <= maximum_start; start++) {
          for (const bool inverted : {false, true}) {
            const size_t available_pairs = (levels.size() - start) / 2;
            const size_t maximum_prefix_bits = std::min<size_t>(55, available_pairs - MARKER_BITS - 32);
            prefix_invalid[0] = 0U;
            prefix_errors[0] = 0U;
            for (size_t prefix_bits = 1; prefix_bits <= maximum_prefix_bits; prefix_bits++) {
              const size_t pair_start = start + (prefix_bits - 1U) * 2U;
              const bool first = (levels[pair_start] != 0) ^ inverted;
              const bool second = (levels[pair_start + 1U] != 0) ^ inverted;
              prefix_invalid[prefix_bits] = prefix_invalid[prefix_bits - 1U] + (first == second);
              prefix_errors[prefix_bits] =
                  prefix_errors[prefix_bits - 1U] + (first == second ? first : (first && !second));
            }
            for (size_t prefix_bits = maximum_prefix_bits; prefix_bits >= MINIMUM_PREFIX_BITS; prefix_bits--) {
              const size_t invalid_pairs = prefix_invalid[prefix_bits];
              const size_t zero_errors = prefix_errors[prefix_bits];
              if (zero_errors > 1 || invalid_pairs > ALLOWED_INVALID_PAIRS)
                continue;

              WtcFrame candidate_frame;
              bool exact_command = decode_suffix(levels, start + prefix_bits * 2U, inverted,
                                                 WtcFamily::TOOL, invalid_pairs,
                                                 ALLOWED_INVALID_PAIRS, false, candidate_frame);
              if (!exact_command &&
                  !decode_suffix(levels, start + prefix_bits * 2U, inverted, WtcFamily::TOOL,
                                 invalid_pairs, ALLOWED_INVALID_PAIRS, true, candidate_frame))
                continue;

              // A valid Manchester payload from one sampling phase is not
              // enough to establish bit integrity: slicer chatter can move an
              // edge across that phase while leaving every pair structurally
              // valid. Retain equal-quality payload support across the bounded
              // clock/phase search instead of returning the first match.
              record_candidate(candidate_frame, prefix_bits, zero_errors, invalid_pairs, exact_command);
              break;
            }
          }
        }
      }
    }
  }
  if (best_candidate_count != 0) {
    size_t selected_index = 0;
    bool tied = false;
    for (size_t index = 1; index < best_candidate_count; index++) {
      if (best_candidates[index].observations > best_candidates[selected_index].observations) {
        selected_index = index;
        tied = false;
      } else if (best_candidates[index].observations == best_candidates[selected_index].observations) {
        tied = true;
      }
    }
    if (!tied) {
      frame = best_candidates[selected_index].frame;
      return true;
    }
  }
  return false;
}

bool WtcProtocol::decode(const std::vector<int32_t> &timings, WtcFrame &frame,
                         bool allow_missing_tool_terminal) {
  const bool has_tool_training = std::any_of(timings.begin(), timings.end(), [](int32_t timing) {
    return timing >= 3000 && timing <= 12000;
  });
  std::vector<uint8_t> levels;
  levels.reserve(192);
  for (const int32_t timing : timings) {
    const uint32_t duration = static_cast<uint32_t>(std::abs(timing));
    if (duration > 1000) {
      // A tool frame's terminal upper half merges into its long upper-tone
      // gap/tail. Preserve two upper samples so the deliberately incomplete
      // terminal Manchester pair can still be inferred as a one bit.
      const uint8_t level = timing > 0 ? 1 : 0;
      levels.push_back(level);
      if (level != 0)
        levels.push_back(level);
      continue;
    }
    // The CC1101 asynchronous slicer in the tested module makes the upper
    // half-symbol as short as about 32 us and the lower half as long as about
    // 95 us. Treat sub-100-us runs as one half-symbol; adjacent equal halves
    // in the Manchester stream begin around 110 us.
    if (duration < MINIMUM_HALF_SYMBOL_US)
      continue;
    const uint32_t count = duration < MAXIMUM_HALF_SYMBOL_US_EXCLUSIVE
                               ? 1U
                               : std::max<uint32_t>(2U, static_cast<uint32_t>(std::lround(duration / 62.5f)));
    if (count > 16 || std::abs(static_cast<int32_t>(duration) - static_cast<int32_t>(count * 62.5f)) > 45)
      continue;
    for (uint32_t index = 0; index < count; index++)
      levels.push_back(timing > 0 ? 1 : 0);
  }

  // Bound scanning cost for a continuously chattering discriminator while
  // retaining several complete 178-level WTC frames.
  // A complete tool frame is 178 physical half-symbols. A 384-level window
  // retains a full frame plus generous chunk-boundary context without making
  // the candidate scan monopolize the single-core ESP32-C3 loop task.
  if (levels.size() > 384)
    levels.erase(levels.begin(), levels.end() - 384);

  // A 3-12 ms upper training tone is unique to tool actions. Do not let a
  // tool's 10 variant header be consumed as the one-bit fixed-family marker,
  // which shifts the payload and creates a plausible but bogus toggle ID.
  const bool exact_truncated_tool_window = levels.size() == 175U || levels.size() == 176U;
  const bool allow_fixed =
      !has_tool_training && !allow_missing_tool_terminal && !exact_truncated_tool_window;

  // Clock recovery is authoritative when the tool-only training tone is in
  // the window. Direct run normalization can otherwise produce a valid DD/9F
  // command at a shifted, bogus identity before the cumulative clock has a
  // chance to recover the genuine payload.
  if ((has_tool_training || allow_missing_tool_terminal) &&
      decode_clocked_tool_(timings, frame))
    return true;
  if (decode_levels_(levels, frame, allow_fixed))
    return true;

  // A receiver often starts its buffer at the first edge after the 7.4 ms
  // training tone, omitting the first physical half-symbol. Try both possible
  // leading levels before rejecting the frame.
  for (const uint8_t leading : {uint8_t(0), uint8_t(1)}) {
    auto prefixed = levels;
    prefixed.insert(prefixed.begin(), leading);
    if (decode_levels_(prefixed, frame, allow_fixed))
      return true;
  }
  // A complete tool frame has 178 physical halves; the captured transmitter
  // omits its terminal lower half and RMT's idle timeout can omit the trailing
  // upper-merged halves as well. STOP (0x9F, ending in 11) loses 2 halves
  // (176-level window) while START (0xDD, ending in 01) loses 3 halves because
  // bit 30's upper half merges into bit 31 and the upper-tone gap (175-level
  // window). That structure is sufficient to recover the known final command
  // bits even when a chattery first copy did not establish tool-action context.
  if (!allow_missing_tool_terminal && !exact_truncated_tool_window)
    return false;

  // Some RMT windows end before a tool frame's trailing upper-merged halves.
  // Both known discrete command bytes (DD and 9F) end in one, so complete
  // either the final two (high, low) or three (high, high, low) half-symbols
  // only when tool-action context or an exact truncated tool window is present.
  for (const bool physical_inverted : {false, true}) {
    const uint8_t high = physical_inverted ? 0U : 1U;
    const uint8_t low = physical_inverted ? 1U : 0U;
    for (const bool missing_three : {false, true}) {
      auto completed = levels;
      if (missing_three)
        completed.push_back(high);
      completed.push_back(high);
      completed.push_back(low);
      if (decode_levels_(completed, frame, false))
        return true;
      for (const uint8_t leading : {uint8_t(0), uint8_t(1)}) {
        auto prefixed = completed;
        prefixed.insert(prefixed.begin(), leading);
        if (decode_levels_(prefixed, frame, false))
          return true;
      }
    }
  }
  return false;
}

}  // namespace esphome::dewalt_wtc
