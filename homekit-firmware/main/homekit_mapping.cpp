#include "homekit_mapping.h"

#include <cmath>

namespace taixia::hk {

namespace {

// Maps an AC mode to a HAP target state; modes caps do not allow (and non
// cool/heat/auto modes) fall back to Cool.
uint8_t target_for_mode(AcMode mode, const AirConditionerCapabilities &caps) {
  if (mode == AcMode::kHeat && caps.mode_heat) return kTargetHeat;
  if (mode == AcMode::kAuto && caps.mode_auto) return kTargetAuto;
  return kTargetCool;
}

uint8_t current_for_running(const AirConditionerState &s, const AirConditionerCapabilities &caps) {
  switch (s.mode) {
    case AcMode::kCool:
      return kCooling;
    case AcMode::kHeat:
      return kHeating;
    case AcMode::kAuto:
      if (!s.has_indoor_temp) return kIdle;
      if (s.indoor_temp_c > s.target_temp_c) return kCooling;
      if (s.indoor_temp_c < s.target_temp_c && caps.mode_heat) return kHeating;
      return kIdle;
    default:
      return kIdle;
  }
}

}  // namespace

ValidTargets valid_target_states(const AirConditionerCapabilities &caps) {
  return ValidTargets{caps.mode_auto, caps.mode_heat, true};
}

HeaterCoolerView heater_cooler_view(const AirConditionerState &s, const AirConditionerCapabilities &caps,
                                    AcMode last_hvac) {
  HeaterCoolerView v{};
  v.active = s.power ? 1 : 0;
  v.current_state = s.power ? current_for_running(s, caps) : static_cast<uint8_t>(kInactive);
  const bool hvac_mode = s.mode == AcMode::kCool || s.mode == AcMode::kHeat || s.mode == AcMode::kAuto;
  v.target_state = target_for_mode(s.power && hvac_mode ? s.mode : last_hvac, caps);
  v.threshold_c = static_cast<float>(s.target_temp_c);
  v.rotation_pct = fan_speed_to_rotation(s.fan_speed);
  v.swing = (swing_uses_vertical(caps) ? s.swing_vertical : s.swing_horizontal) ? 1 : 0;
  return v;
}

std::optional<AcMode> target_state_to_mode(uint8_t target, const AirConditionerCapabilities &caps) {
  switch (target) {
    case kTargetCool:
      return AcMode::kCool;
    case kTargetHeat:
      if (caps.mode_heat) return AcMode::kHeat;
      return std::nullopt;
    case kTargetAuto:
      if (caps.mode_auto) return AcMode::kAuto;
      return std::nullopt;
    default:
      return std::nullopt;
  }
}

uint8_t fan_speed_to_rotation(FanSpeed f) {
  switch (f) {
    case FanSpeed::kLow:
      return 33;
    case FanSpeed::kMedium:
      return 66;
    case FanSpeed::kHigh:
      return 100;
    default:
      return 50;
  }
}

bool swing_uses_vertical(const AirConditionerCapabilities &caps) { return caps.swing_vertical; }

ThresholdRange threshold_range(const AirConditionerCapabilities &caps) {
  return ThresholdRange{static_cast<float>(caps.min_temp_c), static_cast<float>(caps.max_temp_c), 1.0f};
}

int16_t clamp_setpoint(float requested_c, const AirConditionerCapabilities &caps) {
  const float rounded = std::round(requested_c);
  if (rounded < caps.min_temp_c) return caps.min_temp_c;
  if (rounded > caps.max_temp_c) return caps.max_temp_c;
  return static_cast<int16_t>(rounded);
}

bool accessory_supported(Aid aid, const AirConditionerCapabilities &caps) {
  switch (aid) {
    case Aid::kAc:
      return true;
    case Aid::kModeFanOnly:
      return caps.mode_fan_only;
    case Aid::kModeDry:
      return caps.mode_dry;
    case Aid::kHumidity:
      return caps.indoor_humidity;
    case Aid::kOutdoorTemp:
      return caps.outdoor_temp;
    case Aid::kFault:
      return caps.error_code;
    case Aid::kEco:
      return caps.eco;
    case Aid::kBoost:
      return caps.boost;
    case Aid::kMildew:
      return caps.mildew_proof;
    case Aid::kFrostWash:
      return caps.frost_wash;
    case Aid::kBeeper:
      return caps.beeper;
  }
  return false;
}

uint32_t accessory_schema_signature(uint32_t aid_mask, const AirConditionerCapabilities &caps) {
  const auto clamp7 = [](int16_t v) -> uint32_t {
    if (v < 0) return 0u;
    if (v > 127) return 127u;
    return static_cast<uint32_t>(v);
  };
  uint32_t sig = aid_mask & 0x1FFFu;
  if (caps.mode_auto) sig |= (1u << 13);
  if (caps.mode_heat) sig |= (1u << 14);
  if (caps.fan_speed) sig |= (1u << 15);
  if (caps.swing_vertical || caps.swing_horizontal) sig |= (1u << 16);
  sig |= (clamp7(caps.min_temp_c) << 17);
  sig |= (clamp7(caps.max_temp_c) << 24);
  return sig;
}

uint8_t contact_state_for(const AirConditionerState &s) { return (s.has_error_code && s.error_code != 0) ? 1 : 0; }

bool should_apply_threshold_write(bool is_cooling_threshold, uint8_t target_state, int16_t clamped_c,
                                  int16_t reported_c) {
  switch (target_state) {
    case kTargetCool: return is_cooling_threshold;
    case kTargetHeat: return !is_cooling_threshold;
    default: return clamped_c != reported_c;
  }
}

}  // namespace taixia::hk
