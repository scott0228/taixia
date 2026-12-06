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
}

void test_status_poll_gate() {
  StatusPollGate gate(400);
  assert(gate.write_allowed(0));

  gate.on_status_requested(1000);
  assert(!gate.write_allowed(1000));
  assert(!gate.write_allowed(1399));
  assert(gate.write_allowed(1400));  // response window elapsed

  gate.on_status_requested(2000);
  assert(!gate.write_allowed(2100));
  gate.on_status_frame_received();
  assert(gate.write_allowed(2100));
}

}  // namespace

int main() {
  test_percent_setting_action();
  test_matter_sync_policy_defers_then_forces_full_sync();
  test_matter_sync_policy_survives_timer_wraparound();
  test_status_poll_gate();
  std::printf("All sync_policy unit tests PASSED.\n");
  return 0;
}
