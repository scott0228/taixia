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

uint32_t MatterSyncPolicy::defer_ms(uint32_t now_ms) {
  if (!has_write_) {
    return 0;
  }
  const uint32_t elapsed = now_ms - last_write_ms_;  // unsigned: wrap-safe
  if (elapsed >= settle_ms_) {
    has_write_ = false;
    return 0;
  }
  return settle_ms_ - elapsed;
}

bool MatterSyncPolicy::take_force_full() {
  const bool force = force_full_;
  force_full_ = false;
  return force;
}

bool SetpointDeduplicator::should_send(int16_t temp_c, uint32_t now_ms) {
  if (has_last_) {
    const uint32_t elapsed = now_ms - last_ms_;
    if (elapsed < window_ms_ && temp_c == last_temp_c_) {
      return false;
    }
  }
  has_last_ = true;
  last_temp_c_ = temp_c;
  last_ms_ = now_ms;
  return true;
}

void StatusPollGate::on_status_requested(uint32_t now_ms) {
  pending_ = true;
  requested_ms_ = now_ms;
}

void StatusPollGate::on_status_frame_received() {
  pending_ = false;
}

bool StatusPollGate::write_allowed(uint32_t now_ms) {
  if (!pending_) {
    return true;
  }
  if ((now_ms - requested_ms_) >= window_ms_) {
    pending_ = false;
    return true;
  }
  return false;
}

std::optional<AcMode> mode_switch_next_mode(bool on, bool power, AcMode current, AcMode target) {
  const bool running_in_target = mode_switch_is_on(power, current, target);
  if (on) {
    if (running_in_target) {
      return std::nullopt;
    }
    return target;
  }
  if (!running_in_target) {
    return std::nullopt;
  }
  return (target == AcMode::kDry) ? AcMode::kFanOnly : AcMode::kCool;
}

bool mode_switch_is_on(bool power, AcMode current, AcMode target) {
  return power && current == target;
}

}  // namespace taixia
