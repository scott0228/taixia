#include "taixia_uart.h"

#include <cstring>
#include <memory>
#include <new>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "telemetry_store.h"
#include "time_sync.h"

namespace taixia {

namespace {

constexpr const char *kTag = "taixia.uart";
constexpr int kUartRxBufSize = 512;
constexpr int kUartTxBufSize = 256;
constexpr size_t kCmdQueueDepth = 16;
constexpr int kMaxWriteAttempts = 2;
// History is saved hourly (and before OTA reboots): a power cut loses at most an hour.
constexpr uint32_t kHistorySaveIntervalMs = 60u * 60u * 1000u;
// After a restore, wait this long for SNTP before resuming without a known gap.
constexpr uint32_t kResumeWaitForTimeMs = 2u * 60u * 1000u;

inline uint32_t now_ms() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

inline uart_port_t configured_port() {
  return static_cast<uart_port_t>(CONFIG_TAIXIA_UART_PORT);
}

inline bool is_status_frame_header(const std::vector<uint8_t> &frame) {
  return frame.size() > kMinFrameLength &&
         (frame[1] == kSaIdAll || frame[1] == kSaIdClimate) &&
         frame[2] == kServiceReadStatus;
}

}  // namespace

esp_err_t TaiXiaUart::ensure_uart_ready() {
  if (!state_mutex_) {
    state_mutex_ = xSemaphoreCreateMutex();
    save_mutex_ = xSemaphoreCreateMutex();
    if (!state_mutex_ || !save_mutex_) {
      return ESP_ERR_NO_MEM;
    }
    // Restore saved history on first use, before any status frame can be recorded:
    // probe_capabilities() already handles status frames before start() runs.
    started_ms_ = now_ms();
    last_save_ms_ = started_ms_;
    restore_history();
  }
  if (uart_ready_) {
    return ESP_OK;
  }

  uart_config_t cfg = {};
  cfg.baud_rate = 9600;
  cfg.data_bits = UART_DATA_8_BITS;
  cfg.parity = UART_PARITY_DISABLE;
  cfg.stop_bits = UART_STOP_BITS_1;
  cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  cfg.source_clk = UART_SCLK_DEFAULT;

  const uart_port_t port = configured_port();
  esp_err_t err = uart_driver_install(port, kUartRxBufSize, kUartTxBufSize, 0, nullptr, 0);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "uart_driver_install failed: %s", esp_err_to_name(err));
    return err;
  }
  err = uart_param_config(port, &cfg);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "uart_param_config failed: %s", esp_err_to_name(err));
    return err;
  }
  err = uart_set_pin(port, CONFIG_TAIXIA_UART_TX_GPIO, CONFIG_TAIXIA_UART_RX_GPIO,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "uart_set_pin failed: %s", esp_err_to_name(err));
    return err;
  }
  uart_ready_ = true;
  return ESP_OK;
}

void TaiXiaUart::send_raw_frame(const ShortFrame &frame) {
  const uart_port_t port = configured_port();
  uart_write_bytes(port, reinterpret_cast<const char *>(frame.data()), frame.size());
  uart_wait_tx_done(port, pdMS_TO_TICKS(50));
}

bool TaiXiaUart::probe_capabilities(uint32_t timeout_ms, AirConditionerCapabilities &out_caps) {
  if (ensure_uart_ready() != ESP_OK) {
    return false;
  }

  const uart_port_t port = configured_port();
  const uint32_t deadline_start = now_ms();
  out_caps = AirConditionerCapabilities::empty();

  auto wait_frames = [&](uint32_t step_ms, auto on_frame) {
    const uint32_t step_start = now_ms();
    uint8_t buf[64];
    std::vector<uint8_t> frame;
    while (now_ms() - step_start < step_ms && now_ms() - deadline_start < timeout_ms) {
      const uint32_t ts = now_ms();
      while (true) {
        const int n = uart_read_bytes(port, buf, sizeof(buf), 0);
        if (n <= 0) {
          break;
        }
        for (int i = 0; i < n; ++i) {
          accumulator_.push_byte(buf[i], ts);
        }
      }
      while (accumulator_.pop_frame(frame, ts)) {
        if (on_frame(frame, ts)) {
          return true;
        }
      }
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
  };

  // Drain any stale boot noise before probing.
  uart_flush_input(port);
  accumulator_.clear();

  bool got_status = false;
  for (int round = 0; round < 2 && now_ms() - deadline_start < timeout_ms; ++round) {
    // Step 1: 0x00 SA Register (brand + model + service list)
    if (!out_caps.from_service_list || out_caps.brand[0] == '\0') {
      ESP_LOGI(kTag, "Probing AC via TaiSEIA 0x00 Register (round %d)...", round + 1);
      send_raw_frame(build_register_frame());
      wait_frames(1000, [&](const std::vector<uint8_t> &frame, uint32_t ts) {
        if (parse_register_frame(frame.data(), frame.size(), out_caps)) {
          ESP_LOGI(kTag, "0x00 Register parsed: brand='%s' model='%s' services=[%s]",
                   out_caps.brand, out_caps.model, out_caps.services_hex);
          return true;
        }
        if (frame.size() > kMinFrameLength && frame[1] == kSaIdAll &&
            frame[2] == kServiceRegister) {
          ESP_LOGW(kTag, "0x00 Register frame unparsed (len=%u, hex=[%s])",
                   static_cast<unsigned>(frame.size()), out_caps.services_hex);
          return true;
        }
        if (is_status_frame_header(frame)) {
          handle_status_frame(frame, ts);
          merge_capabilities_from_status_frame(frame.data(), frame.size(), out_caps);
          got_status = true;
        }
        return false;
      });
    }

    // Step 2: 0x07 Read Services fallback if 0x00 did not yield service tuples
    if (!out_caps.from_service_list && now_ms() - deadline_start < timeout_ms) {
      ESP_LOGI(kTag, "Probing AC via TaiSEIA 0x07 Read Services (round %d)...", round + 1);
      send_raw_frame(build_read_services_frame());
      wait_frames(1000, [&](const std::vector<uint8_t> &frame, uint32_t ts) {
        if (parse_services_frame(frame.data(), frame.size(), out_caps)) {
          ESP_LOGI(kTag, "0x07 Services parsed: services=[%s]", out_caps.services_hex);
          return true;
        }
        if (frame.size() > kMinFrameLength && frame[1] == kSaIdAll &&
            frame[2] == kServiceReadServices) {
          ESP_LOGW(kTag, "0x07 Services frame unparsed (len=%u, hex=[%s])",
                   static_cast<unsigned>(frame.size()), out_caps.services_hex);
          return true;
        }
        if (is_status_frame_header(frame)) {
          handle_status_frame(frame, ts);
          merge_capabilities_from_status_frame(frame.data(), frame.size(), out_caps);
          got_status = true;
        }
        return false;
      });
    }

    // Step 3: 0x08 Full Status (initial state + augments/fallback capabilities)
    if (!got_status && now_ms() - deadline_start < timeout_ms) {
      send_raw_frame(build_read_status_frame());
      if (wait_frames(1000, [&](const std::vector<uint8_t> &frame, uint32_t ts) {
            if (is_status_frame_header(frame)) {
              handle_status_frame(frame, ts);
              merge_capabilities_from_status_frame(frame.data(), frame.size(), out_caps);
              return true;
            }
            return false;
          })) {
        got_status = true;
      }
    }

    // Only stop early once we have both the 0x00 register identity/services and initial status.
    // Otherwise let round 2 retry 0x00 (OTA soft reboots often miss the first 0x00 until 0x08 wakes the bus).
    if (out_caps.from_service_list && out_caps.brand[0] != '\0' && got_status) {
      break;
    }
  }

  if (out_caps.detected) {
    ESP_LOGI(kTag,
             "AC capabilities detected (src=%s, modes=C%d/D%d/F%d/A%d/H%d, temp=%d..%dC, "
             "fan=%d, swingV=%d, swingH=%d, hum=%d, outT=%d, err=%d, eco=%d, boost=%d, "
             "mildew=%d, frost=%d, beep=%d)",
             out_caps.from_service_list ? "0x00/0x07" : "0x08", out_caps.mode_cool,
             out_caps.mode_dry, out_caps.mode_fan_only, out_caps.mode_auto, out_caps.mode_heat,
             static_cast<int>(out_caps.min_temp_c), static_cast<int>(out_caps.max_temp_c),
             out_caps.fan_speed, out_caps.swing_vertical, out_caps.swing_horizontal,
             out_caps.indoor_humidity, out_caps.outdoor_temp, out_caps.error_code, out_caps.eco,
             out_caps.boost, out_caps.mildew_proof, out_caps.frost_wash, out_caps.beeper);
  } else {
    ESP_LOGW(kTag, "No TaiSEIA response within %lu ms; will use cached/default capabilities",
             static_cast<unsigned long>(timeout_ms));
  }
  return out_caps.detected;
}

void TaiXiaUart::set_capabilities(const AirConditionerCapabilities &caps) {
  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    caps_ = caps;
    xSemaphoreGive(state_mutex_);
  } else {
    caps_ = caps;
  }
}

AirConditionerCapabilities TaiXiaUart::get_capabilities() const {
  AirConditionerCapabilities copy{};
  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    copy = caps_;
    xSemaphoreGive(state_mutex_);
  } else {
    copy = caps_;
  }
  return copy;
}

esp_err_t TaiXiaUart::start(StateCallback on_state) {
  on_state_ = std::move(on_state);
  esp_err_t err = ensure_uart_ready();
  if (err != ESP_OK) {
    return err;
  }
  cmd_queue_ = xQueueCreate(kCmdQueueDepth, sizeof(Command));
  if (!cmd_queue_) {
    return ESP_ERR_NO_MEM;
  }

  BaseType_t ok = xTaskCreate(task_entry, "taixia_uart", 4096, this, 5, &task_);
  if (ok != pdPASS) {
    return ESP_ERR_NO_MEM;
  }

  ESP_LOGI(kTag, "TaiXia UART%d started (TX=GPIO%d, RX=GPIO%d, 9600bps)",
           CONFIG_TAIXIA_UART_PORT, CONFIG_TAIXIA_UART_TX_GPIO, CONFIG_TAIXIA_UART_RX_GPIO);
  return ESP_OK;
}

bool TaiXiaUart::enqueue(const Command &cmd) {
  if (!cmd_queue_) {
    return false;
  }
  if (xQueueSend(cmd_queue_, &cmd, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGW(kTag, "Command queue full, dropping cmd type=%u", static_cast<unsigned>(cmd.type));
    return false;
  }
  return true;
}

bool TaiXiaUart::set_power_and_mode(bool power, AcMode mode) {
  Command cmd{};
  if (!power) {
    cmd.type = CmdType::kPowerOff;
  } else {
    cmd.type = CmdType::kPowerOnAndMode;
    cmd.value = static_cast<uint16_t>(mode);
  }
  return enqueue(cmd);
}

bool TaiXiaUart::set_target_temp(int16_t temp_c) {
  return enqueue(Command{CmdType::kSingleWrite, kSvcTargetTemp, static_cast<uint16_t>(temp_c)});
}

bool TaiXiaUart::set_fan_speed(FanSpeed speed) {
  return enqueue(Command{CmdType::kSingleWrite, kSvcFanSpeed, static_cast<uint16_t>(speed)});
}

bool TaiXiaUart::set_swing_vertical(bool enabled) {
  // Hitachi AC units use 0x0E directly for vertical swing (unlike horizontal,
  // which also requires writing level 0x11 to re-center).
  return enqueue(Command{CmdType::kSingleWrite, kSvcSwingVertical, static_cast<uint16_t>(enabled ? 1 : 0)});
}

bool TaiXiaUart::set_swing_horizontal(bool enabled) {
  return set_swing_horizontal_level(enabled ? 0 : 3);
}

bool TaiXiaUart::set_swing_horizontal_level(uint8_t level) {
  if (level > 5) return false;
  return enqueue(Command{CmdType::kSwingHorizontalLevel, kSvcSwingHorizontalLevel, level});
}

bool TaiXiaUart::set_eco(bool enabled) {
  return enqueue(Command{CmdType::kSingleWrite, kSvcEco, static_cast<uint16_t>(enabled ? 1 : 0)});
}

bool TaiXiaUart::set_boost(bool enabled) {
  return enqueue(Command{CmdType::kSingleWrite, kSvcBoost, static_cast<uint16_t>(enabled ? 1 : 0)});
}

bool TaiXiaUart::set_mildew_proof(bool enabled) {
  return enqueue(Command{CmdType::kSingleWrite, kSvcMildewProof, static_cast<uint16_t>(enabled ? 1 : 0)});
}

bool TaiXiaUart::set_frost_wash(bool enabled) {
  return enqueue(Command{CmdType::kSingleWrite, kSvcFrostWash, static_cast<uint16_t>(enabled ? 1 : 0)});
}

bool TaiXiaUart::set_beeper(bool enabled) {
  return enqueue(Command{CmdType::kBeeper, kSvcBeeper, static_cast<uint16_t>(enabled ? 1 : 0)});
}

bool TaiXiaUart::request_status_poll() {
  return enqueue(Command{CmdType::kPollStatus, 0, 0});
}

AirConditionerState TaiXiaUart::get_state(uint32_t *age_ms) const {
  AirConditionerState copy{};
  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    copy = state_;
    if (age_ms) {
      *age_ms = copy.valid ? (now_ms() - last_rx_state_ms_) : 0;
    }
    xSemaphoreGive(state_mutex_);
  }
  return copy;
}

size_t TaiXiaUart::get_history(TelemetryHistory::Sample *out, size_t max_out,
                               uint32_t *interval_sec) const {
  if (interval_sec) {
    *interval_sec = history_.interval_sec();
  }
  size_t n = 0;
  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    n = history_.snapshot(out, max_out);
    xSemaphoreGive(state_mutex_);
  }
  return n;
}

uint32_t TaiXiaUart::task_stack_free() const {
  return task_ ? static_cast<uint32_t>(uxTaskGetStackHighWaterMark(task_)) : 0;
}

size_t TaiXiaUart::history_count() const {
  size_t n = 0;
  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    n = history_.count();
    xSemaphoreGive(state_mutex_);
  }
  return n;
}

void TaiXiaUart::restore_history() {
  TelemetryMeta meta{};
  if (!load_telemetry_history(history_, meta)) {
    ESP_LOGI(kTag, "No saved telemetry history");
    return;
  }
  last_sample_unix_ = meta.last_sample_unix;
  resume_pending_ = true;
  ESP_LOGI(kTag, "Restored %u history samples (last at %lld)",
           static_cast<unsigned>(history_.count()), static_cast<long long>(last_sample_unix_));
}

void TaiXiaUart::record_history(const AirConditionerState &st, uint32_t ts) {
  if (resume_pending_) {
    const int64_t now_unix = unix_time_now();
    if (now_unix == 0 && (ts - started_ms_) < kResumeWaitForTimeMs) {
      return;  // give SNTP a chance so the powered-off span is filled correctly
    }
    const uint32_t gap = TelemetryHistory::resume_gap_slots(last_sample_unix_, now_unix,
                                                            history_.interval_sec());
    history_.insert_gap(gap);
    resume_pending_ = false;
    ESP_LOGI(kTag, "History resumed after reboot: %u empty slot(s)%s", static_cast<unsigned>(gap),
             now_unix == 0 ? " (time unknown)" : "");
  }
  if (history_.record(st, ts)) {
    last_sample_unix_ = unix_time_now();
  }
}

void TaiXiaUart::save_history_now() { save_history(); }

void TaiXiaUart::save_history() {
  if (!save_mutex_ || !state_mutex_) return;
  if (xSemaphoreTake(save_mutex_, pdMS_TO_TICKS(2000)) != pdTRUE) return;

  constexpr size_t kChunkBytes = TelemetryHistory::kChunkSamples * sizeof(TelemetryHistory::Sample);
  // Copy dirty chunks under the state lock, write NVS outside it.
  std::unique_ptr<TelemetryHistory::Sample[]> copy;
  const TelemetryHistory::Sample *chunks[TelemetryHistory::kChunks] = {};
  uint8_t mask = 0;
  TelemetryMeta meta{};
  bool ok_lock = false;
  if (xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
    ok_lock = true;
    mask = history_.dirty_mask();
    if (mask != 0) {
      const size_t n_dirty = static_cast<size_t>(__builtin_popcount(mask));
      copy.reset(new (std::nothrow) TelemetryHistory::Sample[n_dirty * TelemetryHistory::kChunkSamples]);
      if (copy) {
        size_t slot = 0;
        for (size_t k = 0; k < TelemetryHistory::kChunks; ++k) {
          if (mask & (1u << k)) {
            TelemetryHistory::Sample *dst = &copy[slot++ * TelemetryHistory::kChunkSamples];
            std::memcpy(dst, history_.chunk(k), kChunkBytes);
            chunks[k] = dst;
          }
        }
        meta.interval_s = static_cast<uint16_t>(history_.interval_sec());
        meta.head = static_cast<uint16_t>(history_.head());
        meta.count = static_cast<uint16_t>(history_.count());
        meta.last_sample_unix = last_sample_unix_;
        history_.mark_saved();
      }
    }
    xSemaphoreGive(state_mutex_);
  }

  if (ok_lock && mask != 0) {
    const esp_err_t err = copy ? save_telemetry_history(meta, mask, chunks) : ESP_ERR_NO_MEM;
    if (err != ESP_OK) {
      ESP_LOGW(kTag, "Saving telemetry history failed: %s", esp_err_to_name(err));
      if (xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
        history_.mark_dirty(mask);
        xSemaphoreGive(state_mutex_);
      }
    } else {
      ESP_LOGI(kTag, "Saved telemetry history (%u samples, chunks 0x%02X)",
               static_cast<unsigned>(meta.count), static_cast<unsigned>(mask));
    }
  }
  last_save_ms_ = now_ms();
  xSemaphoreGive(save_mutex_);
}

TaiXiaUart::Diag TaiXiaUart::get_diag() const {
  Diag copy{};
  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    copy = diag_;
    xSemaphoreGive(state_mutex_);
  }
  return copy;
}

bool TaiXiaUart::send_write_and_wait_ack(const ShortFrame &frame) {
  const uart_port_t port = configured_port();
  bool acked = false;

  for (int attempt = 1; attempt <= kMaxWriteAttempts; ++attempt) {
    // Never transmit while a status response is still arriving: the AC may drop
    // the command, and its ACK would be mixed up with the status frame's tail.
    wait_for_status_response();

    // Consume anything already buffered so an earlier 6-byte frame is not taken
    // as this command's ACK.
    pump_rx();

    ESP_LOGD(kTag, "TX cmd (try %d/%d): %02X %02X %02X %02X %02X %02X", attempt, kMaxWriteAttempts,
             frame[0], frame[1], frame[2], frame[3], frame[4], frame[5]);
    uart_write_bytes(port, reinterpret_cast<const char *>(frame.data()), frame.size());
    uart_wait_tx_done(port, pdMS_TO_TICKS(50));

    vTaskDelay(pdMS_TO_TICKS(CONFIG_TAIXIA_CMD_DELAY_MS));

    // ACK bytes go through the accumulator, so a status frame that arrives in the
    // meantime is still parsed instead of being discarded as a bad ACK.
    const uint32_t start = now_ms();
    while (now_ms() - start < static_cast<uint32_t>(CONFIG_TAIXIA_CMD_TIMEOUT_MS)) {
      if (pump_rx(frame[2], true)) {
        acked = true;
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (acked) {
      break;
    }
    ESP_LOGW(kTag, "Command ACK timeout (try %d/%d) for %02X %02X (%u bytes buffered)", attempt,
             kMaxWriteAttempts, frame[2], frame[4],
             static_cast<unsigned>(accumulator_.buffered_bytes()));
  }

  if (state_mutex_ && xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    std::memcpy(diag_.last_tx, frame.data(), sizeof(diag_.last_tx));
    diag_.has_last_tx = true;
    diag_.last_tx_acked = acked;
    if (acked) {
      ++diag_.tx_ok;
    } else {
      ++diag_.tx_timeout;
    }
    xSemaphoreGive(state_mutex_);
  }
  return acked;
}

void TaiXiaUart::send_read_status() {
  // Avoid overlapping two full-status requests on the half-duplex UART bus.
  wait_for_status_response();
  const uart_port_t port = configured_port();
  const ShortFrame req = build_read_status_frame();
  uart_write_bytes(port, reinterpret_cast<const char *>(req.data()), req.size());
  uart_wait_tx_done(port, pdMS_TO_TICKS(50));
  poll_gate_.on_status_requested(now_ms());
}

void TaiXiaUart::wait_for_status_response() {
  while (!poll_gate_.write_allowed(now_ms())) {
    pump_rx();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

bool TaiXiaUart::pump_rx(uint8_t expected_ack_cmd, bool match_ack) {
  const uart_port_t port = configured_port();
  uint8_t buf[64];
  const uint32_t ts = now_ms();

  while (true) {
    const int n = uart_read_bytes(port, buf, sizeof(buf), 0);
    if (n <= 0) {
      break;
    }
    for (int i = 0; i < n; ++i) {
      accumulator_.push_byte(buf[i], ts);
    }
  }

  bool saw_ack = false;
  std::vector<uint8_t> frame;
  while (accumulator_.pop_frame(frame, ts)) {
    if (frame.size() > kMinFrameLength) {
      handle_status_frame(frame, ts);
    } else if (match_ack && is_ack_frame_for(frame.data(), frame.size(), expected_ack_cmd)) {
      saw_ack = true;
    } else {
      ESP_LOGD(kTag, "Ignoring 6-byte frame: %02X %02X %02X %02X %02X %02X",
               frame[0], frame[1], frame[2], frame[3], frame[4], frame[5]);
    }
  }
  return saw_ack;
}

void TaiXiaUart::handle_status_frame(const std::vector<uint8_t> &frame, uint32_t ts) {
  poll_gate_.on_status_frame_received();

  AirConditionerState next_state{};
  bool updated = false;
  if (xSemaphoreTake(state_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
    next_state = state_;
    updated = parse_status_frame(frame.data(), frame.size(), next_state);
    if (updated) {
      state_ = next_state;
      last_rx_state_ms_ = ts;
      record_history(next_state, ts);
    }
    xSemaphoreGive(state_mutex_);
  }
  if (updated && on_state_) {
    on_state_(next_state);
  } else if (!updated && frame.size() >= 3) {
    ESP_LOGW(kTag, "Unparsed long frame: len=%u sa=0x%02X svc=0x%02X",
             static_cast<unsigned>(frame.size()), frame[1], frame[2]);
  }
}

void TaiXiaUart::task_entry(void *arg) {
  static_cast<TaiXiaUart *>(arg)->task_loop();
}

void TaiXiaUart::task_loop() {
  // Initial status poll shortly after boot.
  vTaskDelay(pdMS_TO_TICKS(500));
  send_read_status();
  uint32_t last_poll_ms = now_ms();

  while (true) {
    if (now_ms() - last_save_ms_ >= kHistorySaveIntervalMs) {
      save_history();
    }
    Command cmd{};
    if (xQueueReceive(cmd_queue_, &cmd, pdMS_TO_TICKS(20)) == pdTRUE) {
      switch (cmd.type) {
        case CmdType::kPollStatus:
          send_read_status();
          last_poll_ms = now_ms();
          break;
        case CmdType::kPowerOff:
          send_write_and_wait_ack(build_write_frame(kSvcPower, 0));
          break;
        case CmdType::kPowerOnAndMode:
          if (send_write_and_wait_ack(build_write_frame(kSvcPower, 1))) {
            send_write_and_wait_ack(build_write_frame(kSvcMode, cmd.value));
          } else {
            ESP_LOGW(kTag, "Skipping mode write (%u) because power-on command failed",
                     static_cast<unsigned>(cmd.value));
          }
          break;
        case CmdType::kSingleWrite:
          send_write_and_wait_ack(build_write_frame(cmd.service_id, cmd.value));
          break;
        case CmdType::kSwingHorizontalLevel: {
          const uint16_t lvl = cmd.value;
          send_write_and_wait_ack(build_write_frame(kSvcSwingHorizontal, lvl == 0 ? 1 : 0));
          send_write_and_wait_ack(build_write_frame(kSvcSwingHorizontalLevel, lvl));
          break;
        }
        case CmdType::kBeeper:
          send_write_and_wait_ack(build_beeper_frame(cmd.value != 0));
          break;
      }
      // Post-write status refresh is requested by MatterAcBridge once the AC
      // settle window elapses, avoiding reading back stale pre-apply state.
    }

    pump_rx();

    const uint32_t now = now_ms();
    if (now - last_poll_ms >= static_cast<uint32_t>(CONFIG_TAIXIA_POLL_INTERVAL_MS)) {
      send_read_status();
      last_poll_ms = now;
    }
  }
}

}  // namespace taixia
