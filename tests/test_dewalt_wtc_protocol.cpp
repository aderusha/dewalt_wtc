#include "../components/dewalt_wtc/dewalt_wtc_protocol.h"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <vector>

using esphome::dewalt_wtc::WtcCommand;
using esphome::dewalt_wtc::WtcFamily;
using esphome::dewalt_wtc::WtcFrame;
using esphome::dewalt_wtc::WtcFrameDeduplicator;
using esphome::dewalt_wtc::WtcProtocol;

int main() {
  constexpr uint32_t device_id = 0x123456;

  WtcFrame frame;
  const auto start = WtcProtocol::encode(WtcCommand::START, device_id);
  assert(WtcProtocol::decode(start, frame));
  assert(frame.family == WtcFamily::TOOL);
  assert(frame.command == WtcCommand::START);
  assert(frame.device_id == device_id);
  assert(frame.payload == 0x123456DD);

  const auto stop = WtcProtocol::encode(WtcCommand::STOP, device_id);
  assert(WtcProtocol::decode(stop, frame));
  assert(frame.family == WtcFamily::TOOL);
  assert(frame.command == WtcCommand::STOP);
  assert(frame.device_id == device_id);
  assert(frame.payload == 0x1234569F);

  const uint32_t fixed_payload =
      WtcProtocol::fixed_prefix_payload(device_id, WtcProtocol::TOGGLE_BYTE);
  assert(fixed_payload == 0x891A2B7D);
  assert(WtcProtocol::is_fixed_toggle_payload(fixed_payload));

  const auto toggle = WtcProtocol::encode(WtcCommand::TOGGLE, device_id);
  assert(WtcProtocol::decode(toggle, frame));
  assert(frame.family == WtcFamily::FIXED);
  assert(frame.command == WtcCommand::TOGGLE);
  assert(frame.payload == fixed_payload);

  WtcFrameDeduplicator deduplicator;
  assert(deduplicator.should_emit(frame, 1000U, 350U));
  assert(!deduplicator.should_emit(frame, 1200U, 350U));
  assert(deduplicator.should_emit(frame, 1350U, 350U));

  uint32_t parsed = 0;
  assert(WtcProtocol::parse_hex("123456", 6, parsed));
  assert(parsed == device_id);
  assert(!WtcProtocol::parse_hex("0000000", 6, parsed));
  assert(!WtcProtocol::parse_hex("NOTHEX", 6, parsed));
  assert(WtcProtocol::format_hex(device_id, 6) == "123456");

  std::vector<int32_t> noise(256, 125);
  assert(!WtcProtocol::decode(noise, frame));

  // Real DeWalt DCS525 START capture (~62.75 us half-symbol clock, 175 levels
  // after RMT idle timeout truncates the 3 trailing upper-merged half-symbols).
  const std::vector<int32_t> dcs525_start = {
      -77,  47,  -77, 47,  -77, 47,  -85, 40,  -85, 40,  -85, 40,  -85, 47,
      -85,  40,  -85, 40,  -85, 40,  -85, 37,  -87, 37,  -87, 45,  -87, 37,
      -87,  37,  -87, 37,  -87, 37,  -87, 37,  -87, 37,  -85, 47,  -87, 37,
      -85,  40,  -85, 40,  -85, 40,  -85, 47,  -77, 47,  -85, 40,  -85, 40,
      -85,  40,  -85, 47,  -77, 47,  -85, 40,  -85, 40,  -85, 40,  -85, 40,
      -85,  47,  -77, 47,  -85, 40,  -77, 45,  -87, 37,  -87, 37,  -87, 37,
      -87,  45,  -87, 37,  -87, 37,  -87, 37,  -87, 37,  -85, 40,  -85, 47,
      -77,  47,  -85, 40,  -85, 40,  -85, 40,  -85, 47,  -77, 110, -85, 40,
      -147, 40,  -85, 40,  -85, 110, -77, 47,  -147, 40, -85, 102, -85, 47,
      -147, 100, -80, 45,  -150, 37, -87, 37,  -87, 37,  -87, 107, -150, 37,
      -87,  37,  -85, 110, -140, 110, -77, 47, -85, 40,  -85, 40,  -147, 110,
      -77,  47,  -85, 40,  -147,
  };
  assert(WtcProtocol::decode(dcs525_start, frame));
  assert(frame.family == WtcFamily::TOOL);
  assert(frame.command == WtcCommand::START);
  assert(frame.device_id == 0x19B08B);
  assert(frame.payload == 0x19B08BDD);

  std::cout << "DeWalt WTC public protocol checks passed\n";
  return 0;
}
