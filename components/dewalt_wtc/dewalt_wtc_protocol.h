#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace esphome::dewalt_wtc {

enum class WtcCommand : uint8_t {
  START,
  STOP,
  TOGGLE,
  RAW_TOGGLE,
  UNKNOWN,
};

enum class WtcFamily : uint8_t {
  TOOL,
  FIXED,
};

struct WtcFrame {
  WtcFamily family{WtcFamily::FIXED};
  WtcCommand command{WtcCommand::UNKNOWN};
  uint32_t device_id{0};
  uint32_t payload{0};
};

struct WtcSignalAnalysis {
  size_t decode_start_index{0};
  bool has_preamble_signature{false};
  bool has_payload_signature{false};
  bool has_tool_training_signature{false};
};

class WtcFrameDeduplicator {
 public:
  bool should_emit(const WtcFrame &frame, uint32_t now_ms, uint32_t window_ms) {
    if (this->have_last_ && frame.payload == this->last_payload_ &&
        frame.family == this->last_family_ && now_ms - this->last_emitted_ms_ < window_ms)
      return false;

    this->have_last_ = true;
    this->last_payload_ = frame.payload;
    this->last_family_ = frame.family;
    this->last_emitted_ms_ = now_ms;
    return true;
  }

  void reset() { this->have_last_ = false; }

 protected:
  uint32_t last_payload_{0};
  uint32_t last_emitted_ms_{0};
  WtcFamily last_family_{WtcFamily::FIXED};
  bool have_last_{false};
};

class WtcProtocol {
 public:
  static constexpr uint8_t START_BYTE = 0xDD;
  static constexpr uint8_t STOP_BYTE = 0x9F;
  static constexpr uint8_t TOGGLE_BYTE = 0xFB;
  static constexpr uint32_t HALF_SYMBOL_US = 62;
  static constexpr uint32_t TOOL_START_COPY_START_US = 120456;
  static constexpr uint32_t TOOL_STOP_COPY_START_US = 60844;
  // With GDO0 held at the upper-tone idle level, begin_tx() supplies most of
  // the training interval. Eight explicit half-symbols bring the observed
  // preamble from 111 to the DCW220's measured 119 upper-tone half-symbols.
  static constexpr uint32_t TOOL_TRAINING_US = 500;
  static constexpr uint32_t TOOL_START_TAIL_US = 49714;
  static constexpr uint32_t TOOL_STOP_TAIL_US = 49706;

  static std::vector<uint8_t> logical_bits(WtcFamily family, uint32_t payload);
  static uint32_t fixed_prefix_payload(uint32_t device_id, uint8_t action_byte,
                                       bool variant_bit = true);
  static uint32_t expand_fixed_payload(uint32_t fixed_payload);
  static bool is_fixed_toggle_payload(uint32_t fixed_payload);
  static uint32_t fixed_device_id(uint32_t fixed_payload);
  static std::vector<int32_t> encode(WtcCommand command, uint32_t device_id);
  static WtcSignalAnalysis analyze_signal(const std::vector<int32_t> &timings);
  static bool decode(const std::vector<int32_t> &timings, WtcFrame &frame,
                     bool allow_missing_tool_terminal = false);

  static bool parse_hex(const std::string &value, size_t digits, uint32_t &parsed);
  static std::string format_hex(uint32_t value, size_t digits);
  static const char *command_name(WtcCommand command);
  static const char *family_name(WtcFamily family);

 protected:
  static void append_level_(std::vector<int32_t> &timings, bool level, uint32_t duration_us);
  static void append_manchester_(std::vector<int32_t> &timings, const std::vector<uint8_t> &bits);
  static void append_tool_manchester_(std::vector<int32_t> &timings, const std::vector<uint8_t> &bits);
  static bool decode_levels_(const std::vector<uint8_t> &levels, WtcFrame &frame, bool allow_fixed);
  static bool decode_clocked_tool_(const std::vector<int32_t> &timings, WtcFrame &frame);
};

}  // namespace esphome::dewalt_wtc
