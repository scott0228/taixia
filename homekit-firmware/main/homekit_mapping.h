#pragma once

// Pure HomeKit <-> TaiSEIA mapping. Must not include any HAP / ESP-IDF header
// so it can be unit-tested on the host.

#include <cstdint>
#include <optional>

#include "taixia_codec.h"

namespace taixia::hk {

// HAP TargetHeaterCoolerState values.
enum TargetState : uint8_t { kTargetAuto = 0, kTargetHeat = 1, kTargetCool = 2 };
// HAP CurrentHeaterCoolerState values.
enum CurrentState : uint8_t { kInactive = 0, kIdle = 1, kHeating = 2, kCooling = 3 };

struct HeaterCoolerView {
  uint8_t active;         // 0/1
  uint8_t current_state;  // CurrentState
  uint8_t target_state;   // TargetState
  float threshold_c;      // reported for both Cooling and Heating thresholds
  uint8_t rotation_pct;   // 0..100
  uint8_t swing;          // 0/1
};

struct ValidTargets {
  bool auto_mode;
  bool heat;
  bool cool;
};

ValidTargets valid_target_states(const AirConditionerCapabilities &caps);

// last_hvac is the most recent cool/heat/auto mode; it decides target_state while
// the AC runs fan-only/dry or is powered off.
HeaterCoolerView heater_cooler_view(const AirConditionerState &s, const AirConditionerCapabilities &caps,
                                    AcMode last_hvac);

// nullopt when the target is unknown or not allowed by caps.
std::optional<AcMode> target_state_to_mode(uint8_t target, const AirConditionerCapabilities &caps);

uint8_t fan_speed_to_rotation(FanSpeed f);
bool swing_uses_vertical(const AirConditionerCapabilities &caps);

struct ThresholdRange {
  float min_c;
  float max_c;
  float step_c;
};
ThresholdRange threshold_range(const AirConditionerCapabilities &caps);

// Rounds to the nearest degree, then clamps to the capability range.
int16_t clamp_setpoint(float requested_c, const AirConditionerCapabilities &caps);

// Decides whether a Cooling/HeatingThreshold write should change the AC setpoint.
// target_state is the effective HVAC target (TargetState). Cool acts only on the
// cooling threshold, Heat only on the heating one; Auto acts on the threshold whose
// clamped value differs from the currently reported one (the other is an echo).
bool should_apply_threshold_write(bool is_cooling_threshold, uint8_t target_state, int16_t clamped_c,
                                  int16_t reported_c);

enum class Aid : uint16_t {
  kAc = 2,
  kModeFanOnly = 3,
  kModeDry = 4,
  kHumidity = 5,
  kOutdoorTemp = 6,
  kFault = 7,
  kEco = 8,
  kBoost = 9,
  kMildew = 10,
  kFrostWash = 11,
  kBeeper = 12,
};

// Capabilities only; the Kconfig mask is ANDed by the bridge.
bool accessory_supported(Aid aid, const AirConditionerCapabilities &caps);

// Fingerprint of the HAP accessory database layout (which aids exist plus aid 2's
// modes, optional characteristics and temperature bounds). Any change requires a c# bump.
uint32_t accessory_schema_signature(uint32_t aid_mask, const AirConditionerCapabilities &caps);

// ContactSensorState: error code != 0 -> 1 (not detected / open), otherwise 0.
uint8_t contact_state_for(const AirConditionerState &s);

}  // namespace taixia::hk
