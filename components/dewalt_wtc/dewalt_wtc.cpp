#include "dewalt_wtc.h"

#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cctype>

namespace esphome::dewalt_wtc {

static const char *const TAG = "dewalt_wtc";

class TxCompleteAction final : public Action<> {
 public:
  explicit TxCompleteAction(DewaltWtcComponent *parent) : parent_(parent) {}

 protected:
  void play() override { this->parent_->on_transmit_complete(); }
  DewaltWtcComponent *parent_;
};

void WtcButton::press_action() {
  switch (this->type_) {
    case WtcButtonType::START:
      this->parent_->send_current(WtcCommand::START);
      break;
    case WtcButtonType::STOP:
      this->parent_->send_current(WtcCommand::STOP);
      break;
    case WtcButtonType::TOGGLE:
      this->parent_->send_current(WtcCommand::TOGGLE);
      break;
    case WtcButtonType::LEARN_ID:
      this->parent_->arm_learn();
      break;
    case WtcButtonType::GENERATE_ID:
      this->parent_->generate_device_id();
      break;
  }
}

void WtcDeviceIdText::control(const std::string &value) {
  if (!this->parent_->set_device_id(value))
    this->publish_state(this->parent_->get_device_id_string());
}

void WtcMultiplexorSwitch::write_state(bool state) {
  this->parent_->set_multiplexor_enabled(state);
}

void DewaltWtcComponent::setup() {
  this->spi_setup();
  this->preference_ = global_preferences->make_preference<uint32_t>(this->preference_key_);
  this->fixed_toggle_preference_ =
      global_preferences->make_preference<uint32_t>(this->fixed_toggle_preference_key_);
  this->multiplexor_preference_ =
      global_preferences->make_preference<bool>(this->multiplexor_preference_key_);
  uint32_t restored = 0;
  if (this->preference_.load(&restored) && restored > 0 && restored <= 0xFFFFFFU) {
    this->device_id_ = restored;
    ESP_LOGI(TAG, "Restored device ID %06X", static_cast<unsigned>(this->device_id_));
  } else if (this->initial_device_id_ > 0 && this->initial_device_id_ <= 0xFFFFFFU) {
    this->device_id_ = this->initial_device_id_;
    this->preference_.save(&this->device_id_);
  } else {
    this->generate_device_id();
  }

  uint32_t restored_fixed_toggle = 0;
  if (this->fixed_toggle_preference_.load(&restored_fixed_toggle) &&
      WtcProtocol::is_fixed_toggle_payload(restored_fixed_toggle) &&
      WtcProtocol::fixed_device_id(restored_fixed_toggle) == this->device_id_) {
    this->fixed_toggle_payload_ = restored_fixed_toggle;
    this->has_fixed_toggle_payload_ = true;
    ESP_LOGI(TAG, "Restored native fixed toggle payload %08X", static_cast<unsigned>(restored_fixed_toggle));
  } else if (WtcProtocol::is_fixed_toggle_payload(this->initial_fixed_toggle_payload_) &&
             WtcProtocol::fixed_device_id(this->initial_fixed_toggle_payload_) == this->device_id_) {
    this->fixed_toggle_payload_ = this->initial_fixed_toggle_payload_;
    this->has_fixed_toggle_payload_ = true;
    this->fixed_toggle_preference_.save(&this->fixed_toggle_payload_);
  }

  bool restored_multiplexor = false;
  if (this->multiplexor_preference_.load(&restored_multiplexor))
    this->multiplexor_enabled_ = restored_multiplexor;
  if (this->multiplexor_switch_ != nullptr)
    this->multiplexor_switch_->publish_state(this->multiplexor_enabled_);

  if (this->rx_pin_ != nullptr) {
    this->rx_pin_->setup();
    this->rx_pin_->pin_mode(gpio::FLAG_INPUT);

    rmt_rx_channel_config_t channel_config{};
    channel_config.clk_src = RMT_CLK_SRC_DEFAULT;
    channel_config.resolution_hz = RMT_RESOLUTION_HZ;
    channel_config.mem_block_symbols = 48;
    channel_config.gpio_num = static_cast<gpio_num_t>(this->rx_pin_->get_pin());
    const esp_err_t create_result = rmt_new_rx_channel(&channel_config, &this->rmt_rx_channel_);
    if (create_result != ESP_OK) {
      ESP_LOGE(TAG, "Could not allocate RMT receiver: %s", esp_err_to_name(create_result));
      this->mark_failed();
      return;
    }
    rmt_rx_event_callbacks_t callbacks{};
    callbacks.on_recv_done = rmt_rx_done_;
    const esp_err_t callback_result =
        rmt_rx_register_event_callbacks(this->rmt_rx_channel_, &callbacks, this);
    if (callback_result != ESP_OK) {
      ESP_LOGE(TAG, "Could not register RMT receiver callback: %s", esp_err_to_name(callback_result));
      this->mark_failed();
      return;
    }
    const esp_err_t enable_result = rmt_enable(this->rmt_rx_channel_);
    if (enable_result != ESP_OK) {
      ESP_LOGE(TAG, "Could not enable RMT receiver: %s", esp_err_to_name(enable_result));
      this->mark_failed();
      return;
    }
    this->rmt_rx_channel_enabled_ = true;
  }
  auto *complete_automation = new Automation<>(this->transmitter_->get_complete_trigger());
  complete_automation->add_action(new TxCompleteAction(this));
  this->configure_radio_();
  this->radio_->begin_rx();
  this->reset_rx_capture_();
  this->publish_device_id_();
}

bool IRAM_ATTR DewaltWtcComponent::rmt_rx_done_(rmt_channel_handle_t channel,
                                                const rmt_rx_done_event_data_t *event, void *user_data) {
  auto *component = static_cast<DewaltWtcComponent *>(user_data);
  const uint8_t write_index = __atomic_load_n(&component->rmt_batch_write_index_, __ATOMIC_RELAXED);
  const uint8_t next_write_index = (write_index + 1U) % RMT_BATCH_QUEUE_SIZE;
  const uint8_t read_index = __atomic_load_n(&component->rmt_batch_read_index_, __ATOMIC_ACQUIRE);
  if (next_write_index == read_index) {
    __atomic_add_fetch(&component->rmt_dropped_batches_, 1U, __ATOMIC_RELAXED);
    return false;
  }

  auto &batch = component->rmt_batch_queue_[write_index];
  const size_t copy_count = event->num_symbols < RMT_BUFFER_SYMBOLS ? event->num_symbols : RMT_BUFFER_SYMBOLS;
  for (size_t index = 0; index < copy_count; index++)
    batch.symbols[index] = event->received_symbols[index];
  batch.symbol_count = copy_count;
  batch.is_last = event->flags.is_last;
  __atomic_store_n(&component->rmt_batch_write_index_, next_write_index, __ATOMIC_RELEASE);
  return false;
}

void DewaltWtcComponent::loop() {
  const uint32_t now = millis();
  if (this->learn_pending_ && static_cast<int32_t>(now - this->learn_deadline_ms_) >= 0) {
    this->learn_pending_ = false;
    ESP_LOGI(TAG, "Device-ID learning timed out without a valid WTC frame");
  }
  // Keep RMT pre-armed so its rolling window contains the complete preamble.
  // A cheap structural scan complements the RSSI gate and also recognizes
  // valid frames whose carrier level falls below the configured threshold.
  if (!this->rx_capture_active_ && !this->tx_active_)
    this->start_rx_capture_();

  if (!this->tx_active_ && now - this->last_carrier_poll_ms_ >= 2U) {
    this->last_carrier_poll_ms_ = now;
    const int8_t raw_rssi = static_cast<int8_t>(this->read_status_register_(0x34));
    const float rssi_dbm = static_cast<float>(raw_rssi) / 2.0f - 74.0f;
    if (rssi_dbm > this->rssi_threshold_dbm_ &&
        static_cast<int32_t>(now - this->rx_decode_ignore_until_ms_) >= 0)
      this->rx_decode_until_ms_ = now + 300U;
  }

  // Drain queued idle-discriminator batches promptly. process_rmt_capture_()
  // performs the expensive decoder only when the newly consumed batch itself
  // is WTC-like (or ends the RMT window), avoiding repeated decoding of the
  // same rolling preamble after an API/web stall.
  for (size_t batch = 0; batch + 1U < RMT_BATCH_QUEUE_SIZE; batch++) {
    // Leave later batches queued after an expensive decode attempt. The next
    // main-loop iteration can then retry with a strictly newer window instead
    // of spending hundreds of milliseconds decoding several incomplete views
    // and overrunning the ISR queue before the payload arrives.
    if (this->process_rmt_capture_())
      break;
  }
  if (this->rx_capture_active_ && millis() - this->rx_capture_started_ms_ >= 5000U) {
    const uint32_t dropped = __atomic_load_n(&this->rmt_dropped_batches_, __ATOMIC_RELAXED);
    if (dropped != 0U) {
      ESP_LOGW(TAG, "RX capture timed out after %u batches / %u symbols (%u dropped)",
               static_cast<unsigned>(this->rx_capture_batch_count_),
               static_cast<unsigned>(this->rx_capture_symbol_count_), static_cast<unsigned>(dropped));
    } else {
      ESP_LOGV(TAG, "RX capture idle reset after %u batches / %u symbols",
               static_cast<unsigned>(this->rx_capture_batch_count_),
               static_cast<unsigned>(this->rx_capture_symbol_count_));
    }
    this->reset_rx_capture_();
  }
  this->process_multiplexor_();
}

void DewaltWtcComponent::write_gdo2_config_(uint8_t config) {
  this->enable();
  this->write_byte(0x00);  // IOCFG2, single-register write
  this->write_byte(config);
  this->disable();
}

uint8_t DewaltWtcComponent::read_gdo2_config_() {
  this->enable();
  this->transfer_byte(0x80);  // IOCFG2, single-register read
  const uint8_t value = this->read_byte();
  this->disable();
  return value;
}

uint8_t DewaltWtcComponent::read_status_register_(uint8_t address) {
  this->enable();
  this->transfer_byte(address | 0xC0U);  // status register, burst-read bit required
  const uint8_t value = this->read_byte();
  this->disable();
  return value;
}

void DewaltWtcComponent::reset_rx_capture_() {
  if (this->rmt_rx_channel_ == nullptr)
    return;
  // Resetting the channel also cancels a capture that timed out without a
  // receive-done event.
  if (this->rmt_rx_channel_enabled_) {
    rmt_disable(this->rmt_rx_channel_);
    this->rmt_rx_channel_enabled_ = false;
  }
  const esp_err_t enable_result = rmt_enable(this->rmt_rx_channel_);
  if (enable_result == ESP_OK) {
    this->rmt_rx_channel_enabled_ = true;
    this->status_clear_error();
  } else {
    ESP_LOGE(TAG, "Could not re-enable RMT receiver: %s", esp_err_to_name(enable_result));
    this->status_set_error();
  }
  this->rx_capture_active_ = false;
  __atomic_store_n(&this->rmt_batch_read_index_, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&this->rmt_batch_write_index_, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&this->rmt_dropped_batches_, 0U, __ATOMIC_RELAXED);
  this->rmt_rolling_timings_.clear();
  this->rx_capture_batch_count_ = 0;
  this->rx_capture_symbol_count_ = 0;
  this->rx_decode_max_us_ = 0;
  this->rx_signature_decode_budget_ = 0;
  this->rx_payload_signature_active_ = false;
  this->write_gdo2_config_(0x0D);  // Asynchronous serial data for the continuously pre-armed RMT receiver
  this->gdo2_config_ = this->read_gdo2_config_();
}

void DewaltWtcComponent::start_rx_capture_() {
  __atomic_store_n(&this->rmt_batch_read_index_, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&this->rmt_batch_write_index_, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&this->rmt_dropped_batches_, 0U, __ATOMIC_RELAXED);
  this->rmt_rolling_timings_.clear();
  this->rx_capture_batch_count_ = 0;
  this->rx_capture_symbol_count_ = 0;
  this->rx_decode_max_us_ = 0;
  this->rx_signature_decode_budget_ = 0;
  this->rx_payload_signature_active_ = false;
  rmt_receive_config_t receive_config{};
  // The C3's input glitch filter is clocked at 80 MHz and tops out at 255
  // ticks, so keep this below 3.2 us. WTC half-symbols are about 62.5 us.
  receive_config.signal_range_min_ns = 2000;
  // Every observed WTC action has less than 8 ms of steady training before
  // Manchester edges and more than 45 ms between tool copies. Ending after a
  // 15 ms steady level delivers the first copy without waiting through the
  // action gap. Partial callbacks still cover a chattering idle slicer.
  receive_config.signal_range_max_ns = 15000000;
  receive_config.flags.en_partial_rx = true;
  const esp_err_t result = rmt_receive(this->rmt_rx_channel_, this->rmt_symbols_.data(),
                                       sizeof(this->rmt_symbols_), &receive_config);
  if (result != ESP_OK) {
    ESP_LOGW(TAG, "Could not start RMT receive: %s", esp_err_to_name(result));
    this->reset_rx_capture_();
    return;
  }
  this->rx_capture_started_ms_ = millis();
  this->rx_capture_active_ = true;
  ESP_LOGV(TAG, "RX capture pre-armed");
}

bool DewaltWtcComponent::process_rmt_capture_() {
  auto append_timing = [this](bool level, uint32_t ticks) {
    if (ticks == 0)
      return;
    const int32_t duration =
        static_cast<int32_t>((static_cast<uint64_t>(ticks) * 1000000ULL) / RMT_RESOLUTION_HZ);
    const int32_t timing = level ? duration : -duration;
    if (!this->rmt_rolling_timings_.empty() && ((this->rmt_rolling_timings_.back() > 0) == level))
      this->rmt_rolling_timings_.back() += timing;
    else
      this->rmt_rolling_timings_.push_back(timing);
  };

  // Consume one callback batch per call. If another component stalls the C3
  // loop task, this preserves each queued window long enough to inspect it
  // instead of draining several later noise batches over the RF frame.
  const uint8_t read_index = __atomic_load_n(&this->rmt_batch_read_index_, __ATOMIC_RELAXED);
  const uint8_t write_index = __atomic_load_n(&this->rmt_batch_write_index_, __ATOMIC_ACQUIRE);
  if (read_index == write_index)
    return false;

  const auto &batch = this->rmt_batch_queue_[read_index];
  const size_t symbol_count = batch.symbol_count;
  const bool saw_last_batch = batch.is_last;
  for (size_t index = 0; index < symbol_count; index++) {
    append_timing(batch.symbols[index].level0, batch.symbols[index].duration0);
    append_timing(batch.symbols[index].level1, batch.symbols[index].duration1);
  }
  this->rx_capture_batch_count_++;
  this->rx_capture_symbol_count_ += symbol_count;
  __atomic_store_n(&this->rmt_batch_read_index_,
                   static_cast<uint8_t>((read_index + 1U) % RMT_BATCH_QUEUE_SIZE), __ATOMIC_RELEASE);

  if (this->rmt_rolling_timings_.size() > RMT_ROLLING_TIMINGS) {
    this->rmt_rolling_timings_.erase(
        this->rmt_rolling_timings_.begin(),
        this->rmt_rolling_timings_.begin() + (this->rmt_rolling_timings_.size() - RMT_ROLLING_TIMINGS));
  }

  const uint32_t now = millis();
  const WtcSignalAnalysis signal = WtcProtocol::analyze_signal(this->rmt_rolling_timings_);
  if (signal.has_tool_training_signature)
    // Cover both copies of the roughly 310 ms DCW620 action plus scheduling
    // jitter so its second copy cannot be emitted as a shifted fixed frame.
    this->rx_tool_context_until_ms_ = now + 600U;
  if (signal.has_payload_signature && !this->rx_payload_signature_active_)
    this->rx_signature_decode_budget_ = 3;
  if (!signal.has_preamble_signature)
    this->rx_signature_decode_budget_ = 0;
  this->rx_payload_signature_active_ = signal.has_payload_signature;
  const bool rssi_decode_enabled =
      this->rx_decode_until_ms_ != 0U && static_cast<int32_t>(this->rx_decode_until_ms_ - now) >= 0;
  const bool signature_decode_enabled =
      signal.has_preamble_signature && static_cast<int32_t>(now - this->rx_decode_ignore_until_ms_) >= 0;
  const bool decode_enabled =
      signal.has_payload_signature && (rssi_decode_enabled || signature_decode_enabled) &&
      (saw_last_batch || this->rx_signature_decode_budget_ > 0);
  WtcFrame frame;
  bool decoded = false;
  bool decode_attempted = false;
  if (decode_enabled) {
    decode_attempted = true;
    const uint32_t decode_started_us = micros();
    const bool tool_context_enabled =
        this->rx_tool_context_until_ms_ != 0U &&
        static_cast<int32_t>(this->rx_tool_context_until_ms_ - now) >= 0;
    const std::vector<int32_t> frame_timings(
        this->rmt_rolling_timings_.begin() + signal.decode_start_index,
        this->rmt_rolling_timings_.end());
    decoded = WtcProtocol::decode(frame_timings, frame, tool_context_enabled);
#if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_VERY_VERBOSE
    if (!decoded) {
      ESP_LOGVV(TAG, "RX rejected frame (%u timings, tool_ctx=%d):",
                static_cast<unsigned>(frame_timings.size()),
                tool_context_enabled ? 1 : 0);
      for (size_t start = 0; start < frame_timings.size(); start += 40) {
        std::string chunk;
        const size_t end = std::min(start + 40, frame_timings.size());
        for (size_t i = start; i < end; i++) {
          if (i > start)
            chunk += ',';
          chunk += std::to_string(frame_timings[i]);
        }
        ESP_LOGVV(TAG, "  [%u..%u]: %s", static_cast<unsigned>(start),
                  static_cast<unsigned>(end - 1), chunk.c_str());
      }
    }
#endif
    if (this->rx_signature_decode_budget_ > 0)
      this->rx_signature_decode_budget_--;
    const uint32_t decode_elapsed_us = micros() - decode_started_us;
    this->rx_decode_max_us_ = std::max(this->rx_decode_max_us_, decode_elapsed_us);
  }
  if (decoded) {
    ESP_LOGV(TAG, "RX capture decoded after %u batches / %u symbols (decode max %u us)",
             static_cast<unsigned>(this->rx_capture_batch_count_),
             static_cast<unsigned>(this->rx_capture_symbol_count_),
             static_cast<unsigned>(this->rx_decode_max_us_));
    this->handle_frame_(frame);
    this->rx_decode_until_ms_ = 0U;
    // A tool action repeats its frame. Keep capture pre-armed, but do not let
    // the remaining copy retrigger decoding for the same action.
    // DCW620 begins its second copy about 254 ms after the first and finishes
    // decoding later still. Cover the complete action so a successful first
    // copy never publishes the redundant second copy as another command.
    this->rx_decode_ignore_until_ms_ = millis() + (frame.family == WtcFamily::TOOL ? 400U : 25U);
    this->rx_tool_context_until_ms_ = 0U;
    this->reset_rx_capture_();
    return true;
  }

  if (saw_last_batch) {
    const uint32_t dropped = __atomic_load_n(&this->rmt_dropped_batches_, __ATOMIC_RELAXED);
    if (dropped != 0U) {
      ESP_LOGW(TAG, "RX capture ended without a frame after %u batches / %u symbols (%u dropped, decode max %u us)",
               static_cast<unsigned>(this->rx_capture_batch_count_),
               static_cast<unsigned>(this->rx_capture_symbol_count_), static_cast<unsigned>(dropped),
               static_cast<unsigned>(this->rx_decode_max_us_));
    } else {
      ESP_LOGV(TAG, "RX capture ended without a frame after %u batches / %u symbols (decode max %u us)",
               static_cast<unsigned>(this->rx_capture_batch_count_),
               static_cast<unsigned>(this->rx_capture_symbol_count_),
               static_cast<unsigned>(this->rx_decode_max_us_));
    }
    this->reset_rx_capture_();
    return true;
  }
  return decode_attempted;
}

void DewaltWtcComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "DeWalt Wireless Tool Control:");
  ESP_LOGCONFIG(TAG, "  Device ID: %06X", static_cast<unsigned>(this->device_id_));
  if (this->has_fixed_toggle_payload_) {
    ESP_LOGCONFIG(TAG, "  Toggle payload: %08X (native fixed)",
                  static_cast<unsigned>(this->fixed_toggle_payload_));
  } else {
    ESP_LOGCONFIG(TAG, "  Toggle payload: derived from device ID");
  }
  ESP_LOGCONFIG(TAG, "  RF register frequency: %.0f Hz", this->frequency_);
  ESP_LOGCONFIG(TAG, "  RX RSSI gate: %.1f dBm", this->rssi_threshold_dbm_);
  ESP_LOGCONFIG(TAG, "  WTC Multiplexor: %s", this->multiplexor_enabled_ ? "enabled" : "disabled");
  ESP_LOGCONFIG(TAG, "  Modulation: 2-FSK, 16 ksym/s, 9.82 kHz tool deviation");
  ESP_LOGCONFIG(TAG, "  GDO2 function: 0x%02X (expected 0x0D asynchronous serial data)", this->gdo2_config_);
}

void DewaltWtcComponent::configure_radio_() {
  this->radio_->set_idle();
  this->radio_->set_frequency(this->frequency_);
  this->radio_->set_modulation_type(cc1101::Modulation::MODULATION_2_FSK);
  this->radio_->set_sync_mode(cc1101::SyncMode::SYNC_MODE_NONE);
  this->radio_->set_carrier_sense_above_threshold(true);
  this->radio_->set_symbol_rate(16000.0f);
  this->radio_->set_fsk_deviation(9818.0f);
  this->radio_->set_filter_bandwidth(58000.0f);
  this->radio_->set_output_power(10.0f);
}

void DewaltWtcComponent::return_to_receive_() {
  this->tx_active_ = false;
  this->configure_radio_();
  this->radio_->begin_rx();
  this->reset_rx_capture_();
  ESP_LOGV(TAG, "TX complete; returned to WTC receive mode");
}

void DewaltWtcComponent::on_transmit_complete() {
  if (this->tx_active_)
    this->return_to_receive_();
}

void DewaltWtcComponent::generate_device_id() {
  uint32_t generated = 0;
  do {
    generated = random_uint32() & 0xFFFFFFU;
  } while (generated == 0);
  this->device_id_ = generated;
  this->fixed_toggle_payload_ = 0;
  this->has_fixed_toggle_payload_ = false;
  if (this->preference_key_ != 0)
    this->preference_.save(&this->device_id_);
  if (this->fixed_toggle_preference_key_ != 0)
    this->fixed_toggle_preference_.save(&this->fixed_toggle_payload_);
  this->publish_device_id_();
  ESP_LOGI(TAG, "Generated persistent device ID %06X; pair the receiver before using it",
           static_cast<unsigned>(this->device_id_));
}

void DewaltWtcComponent::arm_learn() {
  this->learn_pending_ = true;
  this->learn_deadline_ms_ = millis() + LEARN_TIMEOUT_MS;
  this->multiplexor_pending_ = false;
  this->rx_deduplicator_.reset();
  this->rx_decode_ignore_until_ms_ = 0U;
  ESP_LOGI(TAG, "Armed device-ID learning for %u seconds; waiting for a fixed TOGGLE or tool START/STOP",
           static_cast<unsigned>(LEARN_TIMEOUT_MS / 1000U));
}

void DewaltWtcComponent::set_multiplexor_enabled(bool enabled, bool persist) {
  this->multiplexor_enabled_ = enabled;
  if (!enabled)
    this->multiplexor_pending_ = false;
  if (persist && this->multiplexor_preference_key_ != 0)
    this->multiplexor_preference_.save(&this->multiplexor_enabled_);
  if (this->multiplexor_switch_ != nullptr)
    this->multiplexor_switch_->publish_state(enabled);
  ESP_LOGI(TAG, "WTC Multiplexor %s", enabled ? "enabled" : "disabled");
}

bool DewaltWtcComponent::set_device_id(const std::string &device_id) {
  uint32_t parsed = 0;
  if (!WtcProtocol::parse_hex(device_id, 6, parsed) || parsed == 0) {
    ESP_LOGE(TAG, "Device ID must be exactly six hexadecimal digits and not 000000");
    return false;
  }
  this->device_id_ = parsed;
  this->fixed_toggle_payload_ = 0;
  this->has_fixed_toggle_payload_ = false;
  this->preference_.save(&this->device_id_);
  this->fixed_toggle_preference_.save(&this->fixed_toggle_payload_);
  this->publish_device_id_();
  ESP_LOGI(TAG, "Set persistent device ID to %06X", static_cast<unsigned>(parsed));
  return true;
}

void DewaltWtcComponent::publish_device_id_() {
  if (this->device_id_text_ != nullptr && this->device_id_ != 0)
    this->device_id_text_->publish_state(this->get_device_id_string());
}

WtcCommand DewaltWtcComponent::parse_command_(std::string command) {
  std::transform(command.begin(), command.end(), command.begin(),
                 [](unsigned char character) { return std::toupper(character); });
  if (command == "START")
    return WtcCommand::START;
  if (command == "STOP")
    return WtcCommand::STOP;
  if (command == "TOGGLE")
    return WtcCommand::TOGGLE;
  if (command == "RAW_TOGGLE")
    return WtcCommand::RAW_TOGGLE;
  return WtcCommand::UNKNOWN;
}

void DewaltWtcComponent::send_current(WtcCommand command) {
  if (command == WtcCommand::TOGGLE) {
    if (this->has_fixed_toggle_payload_)
      this->transmit_(WtcCommand::RAW_TOGGLE, this->fixed_toggle_payload_);
    else
      this->transmit_(command, this->device_id_);
    return;
  }
  if (command == WtcCommand::RAW_TOGGLE) {
    if (!this->has_fixed_toggle_payload_) {
      ESP_LOGE(TAG, "No learned or configured raw fixed-toggle payload is available");
      return;
    }
    this->transmit_(command, this->fixed_toggle_payload_);
    return;
  }
  this->transmit_(command, this->device_id_);
}

void DewaltWtcComponent::send_arbitrary(const std::string &command_text, const std::string &device_id) {
  const WtcCommand command = parse_command_(command_text);
  if (command == WtcCommand::UNKNOWN) {
    ESP_LOGE(TAG, "Command must be START, STOP, TOGGLE, or RAW_TOGGLE");
    return;
  }
  uint32_t parsed = 0;
  const size_t digits = command == WtcCommand::RAW_TOGGLE ? 8 : 6;
  if (!WtcProtocol::parse_hex(device_id, digits, parsed)) {
    ESP_LOGE(TAG, "%s requires a %u-digit hexadecimal ID", WtcProtocol::command_name(command),
             static_cast<unsigned>(digits));
    return;
  }
  if (command != WtcCommand::RAW_TOGGLE && parsed == 0U) {
    ESP_LOGE(TAG, "Device ID 000000 is reserved");
    return;
  }
  this->transmit_(command, parsed);
}

void DewaltWtcComponent::transmit_(WtcCommand command, uint32_t device_id) {
  if (this->tx_active_) {
    ESP_LOGW(TAG, "RF transmitter is busy; ignored %s request", WtcProtocol::command_name(command));
    return;
  }
  const auto timings = WtcProtocol::encode(command, device_id);
  if (timings.empty()) {
    ESP_LOGE(TAG, "Could not encode WTC command");
    return;
  }

  this->tx_active_ = true;
  if (this->rmt_rx_channel_ != nullptr && this->rmt_rx_channel_enabled_) {
    rmt_disable(this->rmt_rx_channel_);
    this->rmt_rx_channel_enabled_ = false;
    this->rx_capture_active_ = false;
  }
  this->configure_radio_();
  if (command == WtcCommand::TOGGLE || command == WtcCommand::RAW_TOGGLE)
    this->radio_->set_fsk_deviation(8450.0f);
  this->radio_->begin_tx();
  auto call = this->transmitter_->transmit();
  call.get_data()->set_data(timings);
  call.set_send_times(1);
  call.set_send_wait(0);
  if (command == WtcCommand::TOGGLE) {
    ESP_LOGI(TAG, "TX TOGGLE ID=%s payload=%s",
             WtcProtocol::format_hex(device_id, 6).c_str(),
             WtcProtocol::format_hex(
                 WtcProtocol::fixed_prefix_payload(device_id, WtcProtocol::TOGGLE_BYTE), 8).c_str());
  } else if (command == WtcCommand::RAW_TOGGLE) {
    ESP_LOGI(TAG, "TX TOGGLE ID=%s payload=%s (native fixed)",
             WtcProtocol::format_hex(WtcProtocol::fixed_device_id(device_id), 6).c_str(),
             WtcProtocol::format_hex(device_id, 8).c_str());
  } else {
    ESP_LOGI(TAG, "TX %s ID=%s", WtcProtocol::command_name(command),
             WtcProtocol::format_hex(device_id, 6).c_str());
  }
  call.perform();
}

void DewaltWtcComponent::handle_frame_(const WtcFrame &frame) {
  const uint32_t now = millis();
  if (!this->rx_deduplicator_.should_emit(frame, now, RX_DUPLICATE_WINDOW_MS))
    return;

  const bool learn_tool = frame.family == WtcFamily::TOOL &&
                          (frame.command == WtcCommand::START || frame.command == WtcCommand::STOP);
  const bool learn_fixed = frame.family == WtcFamily::FIXED && frame.command == WtcCommand::TOGGLE &&
                           WtcProtocol::is_fixed_toggle_payload(frame.payload);
  if (this->learn_pending_ && (learn_tool || learn_fixed)) {
    this->learn_pending_ = false;
    this->device_id_ = frame.device_id;
    this->fixed_toggle_payload_ = learn_fixed ? frame.payload : 0U;
    this->has_fixed_toggle_payload_ = learn_fixed;
    this->preference_.save(&this->device_id_);
    this->fixed_toggle_preference_.save(&this->fixed_toggle_payload_);
    this->publish_device_id_();
    ESP_LOGI(TAG, "Learned and persisted device ID %06X from %s %s%s",
             static_cast<unsigned>(this->device_id_), WtcProtocol::family_name(frame.family),
             WtcProtocol::command_name(frame.command), learn_fixed ? " (exact toggle payload retained)" : "");
  }
  this->emit_frame_(frame);
  if (this->multiplexor_enabled_ && frame.family == WtcFamily::TOOL && frame.device_id != this->device_id_ &&
      (frame.command == WtcCommand::START || frame.command == WtcCommand::STOP)) {
    this->multiplexor_pending_command_ = frame.command;
    this->multiplexor_pending_source_id_ = frame.device_id;
    this->multiplexor_pending_ = true;
  }
}

void DewaltWtcComponent::process_multiplexor_() {
  if (!this->multiplexor_pending_ || !this->multiplexor_enabled_ || this->tx_active_)
    return;
  const WtcCommand command = this->multiplexor_pending_command_;
  const uint32_t source_id = this->multiplexor_pending_source_id_;
  this->multiplexor_pending_ = false;
  ESP_LOGI(TAG, "WTC Multiplexor forwarding %s from %06X as %06X", WtcProtocol::command_name(command),
           static_cast<unsigned>(source_id), static_cast<unsigned>(this->device_id_));
  this->transmit_(command, this->device_id_);
}

void DewaltWtcComponent::emit_frame_(const WtcFrame &frame) {
  const std::string device_id = WtcProtocol::format_hex(frame.device_id, 6);
  const std::string command = WtcProtocol::command_name(frame.command);
  const std::string family = WtcProtocol::family_name(frame.family);
  const std::string payload = WtcProtocol::format_hex(frame.payload, 8);
  ESP_LOGI(TAG, "RX %s ID=%s payload=%s family=%s", command.c_str(), device_id.c_str(), payload.c_str(),
           family.c_str());
  if (this->last_frame_sensor_ != nullptr)
    this->last_frame_sensor_->publish_state(device_id + " " + command + " (" + family + ")");
  this->frame_trigger_.trigger(device_id, command, family, payload);
}

}  // namespace esphome::dewalt_wtc
