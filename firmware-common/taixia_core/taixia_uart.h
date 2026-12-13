#pragma once

#include <cstdint>
#include <functional>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sync_policy.h"
#include "taixia_codec.h"
#include "telemetry_history.h"

namespace taixia {

using StateCallback = std::function<void(const AirConditionerState &)>;

// Dedicated FreeRTOS UART task driving Hitachi TaiSEIA 9600bps communication.
// Serialises all outbound writes through a command queue so concurrent Matter
// requests never collide on the bus.
class TaiXiaUart {
 public:
  // Initializes the UART driver if not yet initialized and probes the AC using
  // TaiSEIA 0x00 (Register), 0x07 (Read Services), and 0x08 (Full Status) before
  // starting the background task. Returns true if the AC responded with usable
  // capabilities within `timeout_ms`.
  bool probe_capabilities(uint32_t timeout_ms, AirConditionerCapabilities &out_caps);

  // Stores the effective capabilities (e.g. from probe, NVS cache, or fallback)
  // for diagnostics exposure via get_capabilities().
  void set_capabilities(const AirConditionerCapabilities &caps);
  AirConditionerCapabilities get_capabilities() const;

  // NVS must be initialized before the first probe_capabilities()/start() call:
  // saved telemetry history is restored then.
  esp_err_t start(StateCallback on_state);

  // Thread-safe outbound commands (waits up to 50ms if the command queue is full).
  bool set_power_and_mode(bool power, AcMode mode);
  bool set_target_temp(int16_t temp_c);
  bool set_fan_speed(FanSpeed speed);
  bool set_swing_vertical(bool enabled);
  bool set_swing_horizontal(bool enabled);
  // TaiSEIA 0x11: 0=swing, 1=left 75°, 2=left 30°, 3=center, 4=right 30°, 5=right 75°
  bool set_swing_horizontal_level(uint8_t level);
  bool set_eco(bool enabled);
  bool set_boost(bool enabled);
  bool set_mildew_proof(bool enabled);
  bool set_frost_wash(bool enabled);
  bool set_beeper(bool enabled);
  bool request_status_poll();

  // Thread-safe snapshot of latest known AC state and age in ms.
  AirConditionerState get_state(uint32_t *age_ms = nullptr) const;
  size_t get_history(TelemetryHistory::Sample *out, size_t max_out,
                     uint32_t *interval_sec = nullptr) const;
  size_t history_count() const;
  // Minimum free stack (bytes) the UART task has had, for diagnostics.
  uint32_t task_stack_free() const;

  // Writes changed history chunks to NVS now (also done hourly by the UART task).
  // Call before a planned reboot (e.g. OTA). Thread-safe.
  void save_history_now();

  struct Diag {
    uint32_t tx_ok = 0;
    uint32_t tx_timeout = 0;
    uint8_t last_tx[6] = {};
    bool has_last_tx = false;
    bool last_tx_acked = false;
  };
  Diag get_diag() const;

 private:
  enum class CmdType : uint8_t {
    kPollStatus,
    kPowerOff,
    kPowerOnAndMode,
    kSingleWrite,
    kSwingHorizontalLevel,
    kBeeper,
  };

  struct Command {
    CmdType type = CmdType::kPollStatus;
    uint8_t service_id = 0;
    uint16_t value = 0;
  };

  static void task_entry(void *arg);
  void task_loop();

  esp_err_t ensure_uart_ready();
  bool enqueue(const Command &cmd);
  bool send_write_and_wait_ack(const ShortFrame &frame);
  void send_raw_frame(const ShortFrame &frame);
  void send_read_status();
  void wait_for_status_response();

  // Moves all buffered UART bytes into the accumulator and dispatches complete
  // frames. When `match_ack` is true, returns true if a 6-byte climate ACK
  // matching `expected_ack_cmd` was among them.
  bool pump_rx(uint8_t expected_ack_cmd = 0, bool match_ack = false);
  void handle_status_frame(const std::vector<uint8_t> &frame, uint32_t ts);
  // History persistence (see telemetry_store.h). record_history() runs under state_mutex_.
  void restore_history();
  void record_history(const AirConditionerState &st, uint32_t ts);
  void save_history();

  bool uart_ready_ = false;
  QueueHandle_t cmd_queue_ = nullptr;
  mutable SemaphoreHandle_t state_mutex_ = nullptr;
  StateCallback on_state_;
  AirConditionerState state_{};
  AirConditionerCapabilities caps_{};
  Diag diag_{};
  TelemetryHistory history_{};
  // Wall-clock time of the newest history sample (0 = unknown); persisted for the
  // reboot gap. resume_pending_: restored from NVS, gap not yet inserted.
  int64_t last_sample_unix_ = 0;
  bool resume_pending_ = false;
  uint32_t started_ms_ = 0;
  uint32_t last_save_ms_ = 0;
  SemaphoreHandle_t save_mutex_ = nullptr;
  TaskHandle_t task_ = nullptr;
  uint32_t last_rx_state_ms_ = 0;
  FrameAccumulator accumulator_;
  StatusPollGate poll_gate_{400};  // ~120ms for a 115-byte frame at 9600bps + AC latency
};

}  // namespace taixia
