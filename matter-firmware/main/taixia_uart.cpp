#include "taixia_uart.h"

#include <cstring>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "sdkconfig.h"

namespace taixia {

namespace {

constexpr const char *kTag = "taixia.uart";
constexpr int kUartRxBufSize = 512;
constexpr int kUartTxBufSize = 256;
constexpr size_t kCmdQueueDepth = 16;
constexpr int kMaxWriteAttempts = 2;

inline uint32_t now_ms() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

inline uart_port_t configured_port() {
  return static_cast<uart_port_t>(CONFIG_TAIXIA_UART_PORT);
}

}  // namespace

esp_err_t TaiXiaUart::start(StateCallback on_state) {
  on_state_ = std::move(on_state);
  state_mutex_ = xSemaphoreCreateMutex();
  cmd_queue_ = xQueueCreate(kCmdQueueDepth, sizeof(Command));
  if (!state_mutex_ || !cmd_queue_) {
    return ESP_ERR_NO_MEM;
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

  BaseType_t ok = xTaskCreate(task_entry, "taixia_uart", 4096, this, 5, nullptr);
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
  return enqueue(Command{CmdType::kSwingHorizontal, kSvcSwingHorizontal, static_cast<uint16_t>(enabled ? 1 : 0)});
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

bool TaiXiaUart::send_write_and_wait_ack(const ShortFrame &frame) {
  const uart_port_t port = configured_port();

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
        return true;
      }
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(kTag, "Command ACK timeout (try %d/%d) for %02X %02X (%u bytes buffered)", attempt,
             kMaxWriteAttempts, frame[2], frame[4],
             static_cast<unsigned>(accumulator_.buffered_bytes()));
  }
  return false;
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
        case CmdType::kSwingHorizontal:
          send_write_and_wait_ack(build_write_frame(kSvcSwingHorizontal, cmd.value ? 1 : 0));
          send_write_and_wait_ack(
              build_write_frame(kSvcSwingHorizontalLevel, cmd.value ? 0 : 3));
          break;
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
