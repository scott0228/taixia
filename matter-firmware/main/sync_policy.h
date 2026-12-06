#pragma once

#include <cstdint>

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
  uint32_t defer_ms(uint32_t now_ms) const;

  // Returns true once after each Matter write, then false.
  bool take_force_full();

 private:
  uint32_t settle_ms_;
  bool has_write_ = false;
  bool force_full_ = false;
  uint32_t last_write_ms_ = 0;
};

// Blocks UART writes while a full-status response is still arriving, so a
// command's 6-byte ACK is never confused with the tail of a status frame and
// the AC is not sent a command while it is transmitting.
class StatusPollGate {
 public:
  explicit StatusPollGate(uint32_t response_window_ms) : window_ms_(response_window_ms) {}

  void on_status_requested(uint32_t now_ms);
  void on_status_frame_received();
  bool write_allowed(uint32_t now_ms) const;

 private:
  uint32_t window_ms_;
  bool pending_ = false;
  uint32_t requested_ms_ = 0;
};

}  // namespace taixia
