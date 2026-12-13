#include <cassert>
#include <cstdio>

#include "homekit_mapping.h"

using namespace taixia;
using namespace taixia::hk;

namespace {

AirConditionerState running(AcMode mode) {
  AirConditionerState s;
  s.valid = true;
  s.power = true;
  s.mode = mode;
  s.target_temp_c = 26;
  return s;
}

void test_valid_target_states_full() {
  auto v = valid_target_states(AirConditionerCapabilities::all_enabled());
  assert(v.auto_mode && v.heat && v.cool);
}

void test_valid_target_states_cool_only_with_auto() {
  auto caps = AirConditionerCapabilities::all_enabled();
  caps.mode_heat = false;
  caps.mode_auto = true;
  auto v = valid_target_states(caps);
  assert(v.auto_mode && !v.heat && v.cool);
}

void test_valid_target_states_cool_only() {
  auto caps = AirConditionerCapabilities::all_enabled();
  caps.mode_heat = false;
  caps.mode_auto = false;
  auto v = valid_target_states(caps);
  assert(!v.auto_mode && !v.heat && v.cool);
}

void test_target_state_to_mode() {
  auto caps = AirConditionerCapabilities::all_enabled();
  assert(target_state_to_mode(kTargetCool, caps) == AcMode::kCool);
  assert(target_state_to_mode(kTargetHeat, caps) == AcMode::kHeat);
  assert(target_state_to_mode(kTargetAuto, caps) == AcMode::kAuto);
  caps.mode_heat = false;
  assert(!target_state_to_mode(kTargetHeat, caps).has_value());
  assert(!target_state_to_mode(7, caps).has_value());
}

void test_view_power_off() {
  auto caps = AirConditionerCapabilities::all_enabled();
  AirConditionerState s = running(AcMode::kCool);
  s.power = false;
  s.target_temp_c = 24;
  auto v = heater_cooler_view(s, caps, AcMode::kHeat);
  assert(v.active == 0);
  assert(v.current_state == kInactive);
  assert(v.target_state == kTargetHeat);
  assert(v.threshold_c == 24.0f);
}

void test_view_power_off_swing_and_fallback() {
  auto caps = AirConditionerCapabilities::all_enabled();
  caps.mode_heat = false;
  AirConditionerState s = running(AcMode::kCool);
  s.power = false;
  s.swing_vertical = true;
  auto v = heater_cooler_view(s, caps, AcMode::kHeat);
  assert(v.target_state == kTargetCool);
  assert(v.swing == 1);
  assert(heater_cooler_view(s, caps, AcMode::kDry).target_state == kTargetCool);
}

void test_view_cooling() {
  auto caps = AirConditionerCapabilities::all_enabled();
  auto v = heater_cooler_view(running(AcMode::kCool), caps, AcMode::kCool);
  assert(v.active == 1);
  assert(v.current_state == kCooling);
  assert(v.target_state == kTargetCool);
  assert(v.threshold_c == 26.0f);
}

void test_view_heating() {
  auto caps = AirConditionerCapabilities::all_enabled();
  auto v = heater_cooler_view(running(AcMode::kHeat), caps, AcMode::kCool);
  assert(v.current_state == kHeating);
  assert(v.target_state == kTargetHeat);
}

void test_view_auto() {
  auto caps = AirConditionerCapabilities::all_enabled();
  AirConditionerState s = running(AcMode::kAuto);
  s.has_indoor_temp = true;
  s.indoor_temp_c = 28;
  auto v = heater_cooler_view(s, caps, AcMode::kCool);
  assert(v.target_state == kTargetAuto);
  assert(v.current_state == kCooling);
  s.indoor_temp_c = 22;
  assert(heater_cooler_view(s, caps, AcMode::kCool).current_state == kHeating);
  s.indoor_temp_c = 26;
  assert(heater_cooler_view(s, caps, AcMode::kCool).current_state == kIdle);
  s.has_indoor_temp = false;
  assert(heater_cooler_view(s, caps, AcMode::kCool).current_state == kIdle);
}

void test_view_in_dry_is_active_idle() {
  auto caps = AirConditionerCapabilities::all_enabled();
  auto v = heater_cooler_view(running(AcMode::kDry), caps, AcMode::kHeat);
  assert(v.active == 1);
  assert(v.current_state == kIdle);
  assert(v.target_state == kTargetHeat);
}

void test_view_unknown_mode_falls_back_to_cool() {
  auto caps = AirConditionerCapabilities::all_enabled();
  caps.mode_heat = false;
  auto v = heater_cooler_view(running(AcMode::kHeat), caps, AcMode::kCool);
  assert(v.target_state == kTargetCool);
  caps.mode_auto = false;
  assert(heater_cooler_view(running(AcMode::kAuto), caps, AcMode::kCool).target_state == kTargetCool);
}

void test_view_swing_follows_caps() {
  auto caps = AirConditionerCapabilities::all_enabled();
  AirConditionerState s = running(AcMode::kCool);
  s.swing_vertical = true;
  s.swing_horizontal = false;
  assert(heater_cooler_view(s, caps, AcMode::kCool).swing == 1);
  caps.swing_vertical = false;
  assert(heater_cooler_view(s, caps, AcMode::kCool).swing == 0);
  s.swing_horizontal = true;
  assert(heater_cooler_view(s, caps, AcMode::kCool).swing == 1);
}

void test_view_rotation() {
  auto caps = AirConditionerCapabilities::all_enabled();
  AirConditionerState s = running(AcMode::kCool);
  s.fan_speed = FanSpeed::kHigh;
  assert(heater_cooler_view(s, caps, AcMode::kCool).rotation_pct == 100);
}

void test_rotation_manual_speeds() {
  assert(fan_speed_to_rotation(FanSpeed::kLow) == 33);
  assert(fan_speed_to_rotation(FanSpeed::kMedium) == 66);
  assert(fan_speed_to_rotation(FanSpeed::kHigh) == 100);
}

void test_rotation_for_non_manual_speeds_is_50() {
  assert(fan_speed_to_rotation(FanSpeed::kAuto) == 50);
  assert(fan_speed_to_rotation(FanSpeed::kQuiet) == 50);
  assert(fan_speed_to_rotation(FanSpeed::kFocus) == 50);
  assert(fan_speed_to_rotation(FanSpeed::kDiffuse) == 50);
}

void test_swing_uses_vertical() {
  auto caps = AirConditionerCapabilities::all_enabled();
  assert(swing_uses_vertical(caps));
  caps.swing_vertical = false;
  assert(!swing_uses_vertical(caps));
}

void test_threshold_range_follows_caps() {
  auto caps = AirConditionerCapabilities::all_enabled();
  auto r = threshold_range(caps);
  assert(r.min_c == 16.0f && r.max_c == 32.0f && r.step_c == 1.0f);
  assert(r.max_c > 25.0f);
  caps.min_temp_c = 18;
  caps.max_temp_c = 30;
  r = threshold_range(caps);
  assert(r.min_c == 18.0f && r.max_c == 30.0f);
}

void test_clamp_setpoint() {
  auto caps = AirConditionerCapabilities::all_enabled();
  assert(clamp_setpoint(25.6f, caps) == 26);
  assert(clamp_setpoint(10.0f, caps) == 16);
  assert(clamp_setpoint(40.0f, caps) == 32);
}

void test_accessory_supported() {
  auto all = AirConditionerCapabilities::all_enabled();
  auto none = AirConditionerCapabilities::empty();
  assert(accessory_supported(Aid::kAc, none));
  const Aid optional[] = {Aid::kModeFanOnly, Aid::kModeDry, Aid::kHumidity, Aid::kOutdoorTemp, Aid::kFault,
                          Aid::kEco, Aid::kBoost, Aid::kMildew, Aid::kFrostWash, Aid::kBeeper};
  for (Aid a : optional) {
    assert(accessory_supported(a, all));
    assert(!accessory_supported(a, none));
  }
  // Each aid follows exactly its own capability flag.
  auto c = none; c.mode_fan_only = true;
  assert(accessory_supported(Aid::kModeFanOnly, c) && !accessory_supported(Aid::kModeDry, c));
  c = none; c.mode_dry = true;
  assert(accessory_supported(Aid::kModeDry, c) && !accessory_supported(Aid::kModeFanOnly, c));
  c = none; c.indoor_humidity = true;
  assert(accessory_supported(Aid::kHumidity, c) && !accessory_supported(Aid::kOutdoorTemp, c));
  c = none; c.outdoor_temp = true;
  assert(accessory_supported(Aid::kOutdoorTemp, c) && !accessory_supported(Aid::kHumidity, c));
  c = none; c.error_code = true;
  assert(accessory_supported(Aid::kFault, c) && !accessory_supported(Aid::kEco, c));
  c = none; c.eco = true;
  assert(accessory_supported(Aid::kEco, c) && !accessory_supported(Aid::kBoost, c));
  c = none; c.boost = true;
  assert(accessory_supported(Aid::kBoost, c) && !accessory_supported(Aid::kEco, c));
  c = none; c.mildew_proof = true;
  assert(accessory_supported(Aid::kMildew, c) && !accessory_supported(Aid::kFrostWash, c));
  c = none; c.frost_wash = true;
  assert(accessory_supported(Aid::kFrostWash, c) && !accessory_supported(Aid::kMildew, c));
  c = none; c.beeper = true;
  assert(accessory_supported(Aid::kBeeper, c) && !accessory_supported(Aid::kFault, c));
}

void test_contact_state_for() {
  AirConditionerState s;
  s.has_error_code = true;
  s.error_code = 5;
  assert(contact_state_for(s) == 1);
  s.error_code = 0;
  assert(contact_state_for(s) == 0);
  s.error_code = 5;
  s.has_error_code = false;
  assert(contact_state_for(s) == 0);
}

void test_view_auto_cool_only_never_heats() {
  auto caps = AirConditionerCapabilities::all_enabled();
  caps.mode_heat = false;
  AirConditionerState s = running(AcMode::kAuto);
  s.has_indoor_temp = true;
  s.indoor_temp_c = 22;  // below target 26
  auto v = heater_cooler_view(s, caps, AcMode::kCool);
  assert(v.target_state == kTargetAuto);
  assert(v.current_state == kIdle);
  s.indoor_temp_c = 28;
  assert(heater_cooler_view(s, caps, AcMode::kCool).current_state == kCooling);
}

void test_accessory_schema_signature() {
  auto base = AirConditionerCapabilities::all_enabled();
  const uint32_t mask = (1u << static_cast<unsigned>(Aid::kAc)) | (1u << static_cast<unsigned>(Aid::kEco));
  const uint32_t s0 = accessory_schema_signature(mask, base);

  // Changing aid_mask changes signature.
  assert(accessory_schema_signature(mask | (1u << static_cast<unsigned>(Aid::kBoost)), base) != s0);

  // Changing aid 2 schema/metadata fields changes signature even with identical aid_mask.
  auto c = base; c.mode_auto = false;
  assert(accessory_schema_signature(mask, c) != s0);
  c = base; c.mode_heat = false;
  assert(accessory_schema_signature(mask, c) != s0);
  c = base; c.fan_speed = false;
  assert(accessory_schema_signature(mask, c) != s0);
  c = base; c.swing_vertical = false; c.swing_horizontal = false;
  assert(accessory_schema_signature(mask, c) != s0);
  c = base; c.min_temp_c = 18;
  assert(accessory_schema_signature(mask, c) != s0);
  c = base; c.max_temp_c = 30;
  assert(accessory_schema_signature(mask, c) != s0);

  // Switching which swing axis is used keeps a single SwingMode char: same signature.
  c = base; c.swing_vertical = false; c.swing_horizontal = true;
  assert(accessory_schema_signature(mask, c) == s0);
}

void test_should_apply_threshold_write() {
  // Cool mode: only CoolingThreshold writes count, even when equal to reported.
  assert(should_apply_threshold_write(true, kTargetCool, 25, 25));
  assert(!should_apply_threshold_write(false, kTargetCool, 25, 24));
  // Heat mode: only HeatingThreshold writes count.
  assert(should_apply_threshold_write(false, kTargetHeat, 22, 22));
  assert(!should_apply_threshold_write(true, kTargetHeat, 22, 24));
  // Auto: the write that differs from the reported value wins; the echo is ignored.
  assert(should_apply_threshold_write(true, kTargetAuto, 25, 24));
  assert(should_apply_threshold_write(false, kTargetAuto, 22, 24));
  assert(!should_apply_threshold_write(true, kTargetAuto, 24, 24));
  assert(!should_apply_threshold_write(false, kTargetAuto, 24, 24));
}

}  // namespace

int main() {
  test_valid_target_states_full();
  test_valid_target_states_cool_only_with_auto();
  test_valid_target_states_cool_only();
  test_target_state_to_mode();
  test_view_power_off();
  test_view_power_off_swing_and_fallback();
  test_view_cooling();
  test_view_heating();
  test_view_auto();
  test_view_auto_cool_only_never_heats();
  test_view_in_dry_is_active_idle();
  test_view_unknown_mode_falls_back_to_cool();
  test_view_swing_follows_caps();
  test_view_rotation();
  test_rotation_manual_speeds();
  test_rotation_for_non_manual_speeds_is_50();
  test_swing_uses_vertical();
  test_threshold_range_follows_caps();
  test_clamp_setpoint();
  test_accessory_supported();
  test_contact_state_for();
  test_accessory_schema_signature();
  test_should_apply_threshold_write();
  std::printf("All homekit_mapping unit tests PASSED.\n");
  return 0;
}
