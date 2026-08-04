#pragma once

#include "dewalt_wtc_protocol.h"

#include "esphome/components/button/button.h"
#include "esphome/components/cc1101/cc1101.h"
#include "esphome/components/remote_transmitter/remote_transmitter.h"
#include "esphome/components/spi/spi.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text/text.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

#include <driver/rmt_rx.h>

#include <array>
#include <vector>

namespace esphome::dewalt_wtc {

class DewaltWtcComponent;

enum class WtcButtonType : uint8_t {
  START,
  STOP,
  TOGGLE,
  LEARN_ID,
  GENERATE_ID,
};

class WtcButton : public button::Button {
 public:
  WtcButton(DewaltWtcComponent *parent, WtcButtonType type) : parent_(parent), type_(type) {}

 protected:
  void press_action() override;
  DewaltWtcComponent *parent_;
  WtcButtonType type_;
};

class WtcDeviceIdText : public text::Text {
 public:
  explicit WtcDeviceIdText(DewaltWtcComponent *parent) : parent_(parent) {}

 protected:
  void control(const std::string &value) override;
  DewaltWtcComponent *parent_;
};

class WtcMultiplexorSwitch : public switch_::Switch {
 public:
  explicit WtcMultiplexorSwitch(DewaltWtcComponent *parent) : parent_(parent) {}

 protected:
  void write_state(bool state) override;
  DewaltWtcComponent *parent_;
};

class DewaltWtcComponent
    : public Component,
      public spi::SPIDevice<spi::BIT_ORDER_MSB_FIRST, spi::CLOCK_POLARITY_LOW, spi::CLOCK_PHASE_LEADING,
                            spi::DATA_RATE_1MHZ> {
 public:
  void set_radio(cc1101::CC1101Component *radio) { this->radio_ = radio; }
  void set_transmitter(remote_transmitter::RemoteTransmitterComponent *transmitter) { this->transmitter_ = transmitter; }
  void set_rx_pin(InternalGPIOPin *rx_pin) { this->rx_pin_ = rx_pin; }
  void set_initial_device_id(uint32_t device_id) { this->initial_device_id_ = device_id; }
  void set_toggle_id(uint32_t toggle_id) { this->initial_fixed_toggle_payload_ = toggle_id; }
  void set_preference_key(uint32_t preference_key) { this->preference_key_ = preference_key; }
  void set_fixed_toggle_preference_key(uint32_t preference_key) {
    this->fixed_toggle_preference_key_ = preference_key;
  }
  void set_multiplexor_preference_key(uint32_t preference_key) {
    this->multiplexor_preference_key_ = preference_key;
  }
  void set_frequency(float frequency) { this->frequency_ = frequency; }
  void set_rssi_threshold(float threshold) { this->rssi_threshold_dbm_ = threshold; }
  void set_device_id_text(WtcDeviceIdText *device_id_text) { this->device_id_text_ = device_id_text; }
  void set_multiplexor_switch(WtcMultiplexorSwitch *multiplexor_switch) {
    this->multiplexor_switch_ = multiplexor_switch;
  }
  void set_last_frame_sensor(text_sensor::TextSensor *last_frame_sensor) {
    this->last_frame_sensor_ = last_frame_sensor;
  }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA - 2.0f; }

  void send_current(WtcCommand command);
  void send_arbitrary(const std::string &command, const std::string &device_id);
  bool set_device_id(const std::string &device_id);
  void arm_learn();
  void generate_device_id();
  void on_transmit_complete();
  void set_multiplexor_enabled(bool enabled, bool persist = true);
  std::string get_device_id_string() const { return WtcProtocol::format_hex(this->device_id_, 6); }

  Trigger<std::string, std::string, std::string, std::string> *get_frame_trigger() {
    return &this->frame_trigger_;
  }

 protected:
  void configure_radio_();
  void return_to_receive_();
  void transmit_(WtcCommand command, uint32_t device_id);
  void publish_device_id_();
  void emit_frame_(const WtcFrame &frame);
  void handle_frame_(const WtcFrame &frame);
  void process_multiplexor_();
  bool process_rmt_capture_();
  void start_rx_capture_();
  void reset_rx_capture_();
  void write_gdo2_config_(uint8_t config);
  uint8_t read_gdo2_config_();
  uint8_t read_status_register_(uint8_t address);
  static bool IRAM_ATTR rmt_rx_done_(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *event,
                                     void *user_data);
  static WtcCommand parse_command_(std::string command);

  cc1101::CC1101Component *radio_{nullptr};
  remote_transmitter::RemoteTransmitterComponent *transmitter_{nullptr};
  InternalGPIOPin *rx_pin_{nullptr};
  WtcDeviceIdText *device_id_text_{nullptr};
  WtcMultiplexorSwitch *multiplexor_switch_{nullptr};
  text_sensor::TextSensor *last_frame_sensor_{nullptr};
  Trigger<std::string, std::string, std::string, std::string> frame_trigger_;

  ESPPreferenceObject preference_;
  ESPPreferenceObject fixed_toggle_preference_;
  ESPPreferenceObject multiplexor_preference_;
  uint32_t preference_key_{0};
  uint32_t fixed_toggle_preference_key_{0};
  uint32_t multiplexor_preference_key_{0};
  float frequency_{433927000.0f};
  uint32_t initial_device_id_{0};
  uint32_t device_id_{0};
  uint32_t initial_fixed_toggle_payload_{0};
  uint32_t fixed_toggle_payload_{0};
  WtcFrameDeduplicator rx_deduplicator_;
  bool has_fixed_toggle_payload_{false};
  bool multiplexor_enabled_{false};
  bool multiplexor_pending_{false};
  bool tx_active_{false};
  bool learn_pending_{false};
  WtcCommand multiplexor_pending_command_{WtcCommand::UNKNOWN};
  uint32_t multiplexor_pending_source_id_{0};
  static constexpr uint32_t RMT_RESOLUTION_HZ = 400000;
  static constexpr size_t RMT_BUFFER_SYMBOLS = 128;
  // Fifteen usable entries retain about 180 ms of idle discriminator batches,
  // covering observed ESPHome API/web-server stalls without ISR data loss.
  static constexpr size_t RMT_BATCH_QUEUE_SIZE = 16;
  static constexpr size_t RMT_ROLLING_TIMINGS = 512;
  struct RmtRxBatch {
    std::array<rmt_symbol_word_t, RMT_BUFFER_SYMBOLS> symbols{};
    size_t symbol_count{0};
    bool is_last{false};
  };
  rmt_channel_handle_t rmt_rx_channel_{nullptr};
  std::array<rmt_symbol_word_t, RMT_BUFFER_SYMBOLS> rmt_symbols_{};
  std::array<RmtRxBatch, RMT_BATCH_QUEUE_SIZE> rmt_batch_queue_{};
  std::vector<int32_t> rmt_rolling_timings_{};
  volatile uint8_t rmt_batch_write_index_{0};
  volatile uint8_t rmt_batch_read_index_{0};
  volatile uint32_t rmt_dropped_batches_{0};
  volatile bool rx_capture_active_{false};
  bool rmt_rx_channel_enabled_{false};
  uint32_t rx_capture_started_ms_{0};
  uint32_t rx_capture_batch_count_{0};
  uint32_t rx_capture_symbol_count_{0};
  uint32_t rx_decode_max_us_{0};
  uint32_t last_carrier_poll_ms_{0};
  uint32_t learn_deadline_ms_{0};
  uint32_t rx_decode_until_ms_{0};
  uint32_t rx_decode_ignore_until_ms_{0};
  uint32_t rx_tool_context_until_ms_{0};
  uint8_t rx_signature_decode_budget_{0};
  bool rx_payload_signature_active_{false};
  uint8_t gdo2_config_{0};
  float rssi_threshold_dbm_{-90.0f};
  static constexpr uint32_t LEARN_TIMEOUT_MS = 60000U;
  static constexpr uint32_t RX_DUPLICATE_WINDOW_MS = 350U;
};

template<typename... Ts> class CurrentCommandAction : public Action<Ts...>, public Parented<DewaltWtcComponent> {
 public:
  void set_command(WtcCommand command) { this->command_ = command; }
  void play(const Ts &...x) override { this->parent_->send_current(this->command_); }

 protected:
  WtcCommand command_{WtcCommand::UNKNOWN};
};

template<typename... Ts> class SendAction : public Action<Ts...>, public Parented<DewaltWtcComponent> {
 public:
  TEMPLATABLE_VALUE(std::string, command)
  TEMPLATABLE_VALUE(std::string, device_id)
  void play(const Ts &...x) override { this->parent_->send_arbitrary(this->command_.value(x...), this->device_id_.value(x...)); }
};

template<typename... Ts> class SetDeviceIdAction : public Action<Ts...>, public Parented<DewaltWtcComponent> {
 public:
  TEMPLATABLE_VALUE(std::string, device_id)
  void play(const Ts &...x) override { this->parent_->set_device_id(this->device_id_.value(x...)); }
};

template<typename... Ts> class GenerateDeviceIdAction : public Action<Ts...>, public Parented<DewaltWtcComponent> {
 public:
  void play(const Ts &...x) override { this->parent_->generate_device_id(); }
};

}  // namespace esphome::dewalt_wtc
