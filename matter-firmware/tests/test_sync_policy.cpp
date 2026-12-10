#include <cassert>
#include <cstdio>

#include "sync_policy.h"

using namespace taixia;

namespace {

void test_percent_setting_action() {
  assert(percent_setting_action(0) == PercentAction::kPowerOff);
  assert(percent_setting_action(1) == PercentAction::kLow);
  assert(percent_setting_action(33) == PercentAction::kLow);
  assert(percent_setting_action(34) == PercentAction::kMedium);
  assert(percent_setting_action(66) == PercentAction::kMedium);
  assert(percent_setting_action(67) == PercentAction::kHigh);
  assert(percent_setting_action(100) == PercentAction::kHigh);
  // Nullable uint8 null is encoded as 0xFF; anything above 100 must be ignored.
  assert(percent_setting_action(0xFF) == PercentAction::kIgnore);
  assert(percent_setting_action(101) == PercentAction::kIgnore);
}

void test_matter_sync_policy_defers_then_forces_full_sync() {
  MatterSyncPolicy policy(1500);

  // No write yet: apply immediately, no forced full sync.
  assert(policy.defer_ms(10) == 0);
  assert(!policy.take_force_full());

  policy.on_matter_write(1000);
  assert(policy.defer_ms(1200) == 1300);
  assert(policy.defer_ms(2499) == 1);
  assert(policy.defer_ms(2500) == 0);

  assert(policy.take_force_full());
  assert(!policy.take_force_full());
}

void test_matter_sync_policy_survives_timer_wraparound() {
  MatterSyncPolicy policy(1500);
  policy.on_matter_write(0xFFFFFF00u);
  assert(policy.defer_ms(0x00000100u) == 1500 - 0x200);
  // Once expired, armed state clears so a full 49.7-day wrap back near last_write_ms_
  // does not spuriously defer again.
  assert(policy.defer_ms(0x00000600u) == 0);
  assert(policy.defer_ms(0xFFFFFF10u) == 0);
}

void test_setpoint_deduplicator() {
  SetpointDeduplicator dedup(100);
  assert(dedup.should_send(24, 1000));
  assert(!dedup.should_send(24, 1000));  // same ms cascade from EnsureDeadband
  assert(!dedup.should_send(24, 1050));  // still within 100ms window
  assert(dedup.should_send(25, 1050));   // different temperature passes immediately
  assert(!dedup.should_send(25, 1149));
  assert(dedup.should_send(25, 1150));   // window elapsed
  // Wraparound check
  assert(dedup.should_send(26, 0xFFFFFFE0u));
  assert(!dedup.should_send(26, 0x00000010u));
  assert(dedup.should_send(26, 0x00000050u));
}

void test_status_poll_gate() {
  StatusPollGate gate(400);
  assert(gate.write_allowed(0));

  gate.on_status_requested(1000);
  assert(!gate.write_allowed(1000));
  assert(!gate.write_allowed(1399));
  assert(gate.write_allowed(1400));  // response window elapsed and cleared
  // After expiry clears pending_, wrapping back near 1000 must stay allowed.
  assert(gate.write_allowed(1050));

  gate.on_status_requested(2000);
  assert(!gate.write_allowed(2100));
  gate.on_status_frame_received();
  assert(gate.write_allowed(2100));
}

}  // namespace

void test_mode_switch_next_mode() {
  // ON while off, or in another mode: power on into the switch's target mode.
  assert(mode_switch_next_mode(true, false, AcMode::kCool, AcMode::kDry) == AcMode::kDry);
  assert(mode_switch_next_mode(true, true, AcMode::kCool, AcMode::kFanOnly) == AcMode::kFanOnly);
  // ON while already running in that mode: nothing to send.
  assert(!mode_switch_next_mode(true, true, AcMode::kAuto, AcMode::kAuto).has_value());
  // OFF while running in that mode: never powers off.
  // FanOnly / Auto -> Cool; Dry -> FanOnly.
  assert(mode_switch_next_mode(false, true, AcMode::kFanOnly, AcMode::kFanOnly) == AcMode::kCool);
  assert(mode_switch_next_mode(false, true, AcMode::kAuto, AcMode::kAuto) == AcMode::kCool);
  assert(mode_switch_next_mode(false, true, AcMode::kDry, AcMode::kDry) == AcMode::kFanOnly);
  // OFF while in another mode or already off: ignore; UI restores real state.
  assert(!mode_switch_next_mode(false, true, AcMode::kCool, AcMode::kDry).has_value());
  assert(!mode_switch_next_mode(false, false, AcMode::kDry, AcMode::kDry).has_value());
}

void test_mode_switch_is_on() {
  assert(mode_switch_is_on(true, AcMode::kDry, AcMode::kDry));
  assert(!mode_switch_is_on(true, AcMode::kCool, AcMode::kDry));
  assert(!mode_switch_is_on(false, AcMode::kDry, AcMode::kDry));
}

int main() {
  test_percent_setting_action();
  test_matter_sync_policy_defers_then_forces_full_sync();
  test_matter_sync_policy_survives_timer_wraparound();
  test_setpoint_deduplicator();
  test_status_poll_gate();
  test_mode_switch_next_mode();
  test_mode_switch_is_on();
  std::printf("All sync_policy unit tests PASSED.\n");
  return 0;
}
