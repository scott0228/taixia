#pragma once

#include <cstdint>

#include "taixia_codec.h"

namespace taixia {

// What a Matter FanControl PercentSetting write should do on the AC.
enum class PercentAction : uint8_t {
  kIgnore,    // null (encoded as 0xFF) or out of range
  kPowerOff,
  kLow,
  kMedium,
  kHigh,
};

// Thresholds match FanControlCluster's own percent -> FanMode mapping
// (1..33 Low, 34..66 Medium, 67..100 High) so both sides agree.
PercentAction percent_setting_action(uint8_t percent);

// What a mode switch (送風／除濕／自動) write should do on the AC.
enum class ModeSwitchAction : uint8_t {
  kIgnore,           // nothing to send; the next sync restores the switch's real state
  kPowerOnWithMode,  // power on (if needed) and switch to the switch's mode
  kPowerOff,
};

// `on` is the requested switch state, `power`/`current` the AC's latest state,
// `target` the mode this switch represents. Turning a switch off only powers
// the AC off when it is actually running in that mode.
ModeSwitchAction mode_switch_action(bool on, bool power, AcMode current, AcMode target);

// A mode switch reads ON only while the AC is running in its mode.
bool mode_switch_is_on(bool power, AcMode current, AcMode target);

// Decides when AC state may be pushed to Matter after a Matter-originated write.
//
// The AC needs a moment to apply a command, so status that arrives within the
// settle window is deferred (not dropped). The first sync after a write must
// overwrite every attribute: if the command failed, the AC state still equals
// the last synced snapshot and a diff-based sync would leave Matter showing
// the value the controller wrote.
class MatterSyncPolicy {
 public:
  explicit MatterSyncPolicy(uint32_t settle_ms) : settle_ms_(settle_ms) {}

  void on_matter_write(uint32_t now_ms);

  // 0 = apply now; otherwise milliseconds until the settle window ends.
  // Clears the armed state once elapsed so 32-bit ms wraparound (~49.7 days)
  // never spuriously re-triggers deferral.
  uint32_t defer_ms(uint32_t now_ms);

  // Returns true once after each Matter write, then false.
  bool take_force_full();

 private:
  uint32_t settle_ms_;
  bool has_write_ = false;
  bool force_full_ = false;
  uint32_t last_write_ms_ = 0;
};

// Suppresses duplicate target-temperature UART writes caused by Thermostat
// EnsureDeadband() cascading OccupiedCoolingSetpoint <-> OccupiedHeatingSetpoint
// to the same temperature within the same write cycle.
class SetpointDeduplicator {
 public:
  explicit SetpointDeduplicator(uint32_t window_ms) : window_ms_(window_ms) {}

  // Returns true if `temp_c` should be sent to the AC, false if it duplicates
  // a write within `window_ms`.
  bool should_send(int16_t temp_c, uint32_t now_ms);

 private:
  uint32_t window_ms_;
  bool has_last_ = false;
  int16_t last_temp_c_ = 0;
  uint32_t last_ms_ = 0;
};

// Blocks UART writes while a full-status response is still arriving, so a
// command's 6-byte ACK is never confused with the tail of a status frame and
// the AC is not sent a command while it is transmitting.
class StatusPollGate {
 public:
  explicit StatusPollGate(uint32_t response_window_ms) : window_ms_(response_window_ms) {}

  void on_status_requested(uint32_t now_ms);
  void on_status_frame_received();
  bool write_allowed(uint32_t now_ms);

 private:
  uint32_t window_ms_;
  bool pending_ = false;
  uint32_t requested_ms_ = 0;
};

}  // namespace taixia
