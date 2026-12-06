#include "sync_policy.h"

namespace taixia {

PercentAction percent_setting_action(uint8_t percent) {
  if (percent > 100) {
    return PercentAction::kIgnore;
  }
  if (percent == 0) {
    return PercentAction::kPowerOff;
  }
  if (percent <= 33) {
    return PercentAction::kLow;
  }
  if (percent <= 66) {
    return PercentAction::kMedium;
  }
  return PercentAction::kHigh;
}

void MatterSyncPolicy::on_matter_write(uint32_t now_ms) {
  has_write_ = true;
  force_full_ = true;
  last_write_ms_ = now_ms;
}

uint32_t MatterSyncPolicy::defer_ms(uint32_t now_ms) const {
  if (!has_write_) {
    return 0;
  }
  const uint32_t elapsed = now_ms - last_write_ms_;  // unsigned: wrap-safe
  return (elapsed >= settle_ms_) ? 0 : (settle_ms_ - elapsed);
}

bool MatterSyncPolicy::take_force_full() {
  const bool force = force_full_;
  force_full_ = false;
  return force;
}

void StatusPollGate::on_status_requested(uint32_t now_ms) {
  pending_ = true;
  requested_ms_ = now_ms;
}

void StatusPollGate::on_status_frame_received() {
  pending_ = false;
}

bool StatusPollGate::write_allowed(uint32_t now_ms) const {
  return !pending_ || (now_ms - requested_ms_) >= window_ms_;
}

}  // namespace taixia
