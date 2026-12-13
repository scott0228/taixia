#include <cassert>
#include <cstdio>

#include "telemetry_history.h"

using namespace taixia;

namespace {

AirConditionerState make_state(int16_t indoor_t, uint16_t hum, int16_t outdoor_t) {
  AirConditionerState s{};
  s.valid = true;
  s.has_indoor_temp = true;
  s.indoor_temp_c = indoor_t;
  s.has_indoor_humidity = true;
  s.indoor_humidity = hum;
  s.has_outdoor_temp = true;
  s.outdoor_temp_c = outdoor_t;
  return s;
}

void test_ignores_invalid_and_empty_sensors() {
  TelemetryHistory h(1000);
  AirConditionerState s{};
  assert(!h.record(s, 0));
  s.valid = true;
  assert(!h.record(s, 0));
  assert(h.count() == 0);
}

void test_records_immediately_then_throttles() {
  TelemetryHistory h(5000);
  assert(h.record(make_state(26, 60, 31), 100));
  assert(!h.record(make_state(27, 61, 32), 4999));
  assert(!h.record(make_state(27, 61, 32), 5099));
  assert(h.record(make_state(27, 61, 32), 5100));
  assert(h.count() == 2);

  TelemetryHistory::Sample out[4];
  assert(h.snapshot(out, 4) == 2);
  assert(out[0].indoor_temp == 26 && out[0].indoor_humidity == 60 && out[0].outdoor_temp == 31);
  assert(out[1].indoor_temp == 27 && out[1].indoor_humidity == 61 && out[1].outdoor_temp == 32);
}

void test_ring_buffer_wraparound_and_order() {
  TelemetryHistory h(1000);
  const size_t total = TelemetryHistory::kCapacity + 10;
  for (size_t i = 0; i < total; ++i) {
    assert(h.record(make_state(static_cast<int16_t>(i % 100), static_cast<uint16_t>(i % 100), -5),
                    static_cast<uint32_t>(i * 1000)));
  }
  assert(h.count() == TelemetryHistory::kCapacity);

  static TelemetryHistory::Sample out[TelemetryHistory::kCapacity];
  assert(h.snapshot(out, TelemetryHistory::kCapacity) == TelemetryHistory::kCapacity);
  // Oldest retained sample should be index 10, newest should be index total - 1.
  assert(out[0].indoor_temp == static_cast<int8_t>(10 % 100));
  assert(out[TelemetryHistory::kCapacity - 1].indoor_temp == static_cast<int8_t>((total - 1) % 100));
  assert(out[0].outdoor_temp == -5);

  // Partial snapshot returns the most recent N samples in chronological order.
  TelemetryHistory::Sample tail[3];
  assert(h.snapshot(tail, 3) == 3);
  assert(tail[0].indoor_temp == static_cast<int8_t>((total - 3) % 100));
  assert(tail[2].indoor_temp == static_cast<int8_t>((total - 1) % 100));
}

void test_timestamp_wraparound() {
  TelemetryHistory h(1000);
  assert(h.record(make_state(25, 50, 30), 0xFFFFFC18u));  // 1000 ms before wrap
  assert(!h.record(make_state(26, 51, 31), 0xFFFFFFFFu));
  assert(h.record(make_state(26, 51, 31), 0u));
  assert(h.count() == 2);
}

void test_capacity_holds_seven_days_at_five_minutes() {
  static_assert(TelemetryHistory::kDefaultIntervalMs == 5u * 60u * 1000u, "5 min interval");
  static_assert(TelemetryHistory::kCapacity == 7u * 24u * 12u, "7 days of 5-min samples");
}

void test_gap_is_filled_with_empty_samples() {
  TelemetryHistory h(1000);
  assert(h.record(make_state(25, 50, 30), 0));
  // AC silent for ~3.5 intervals: two missed slots, then the new sample.
  assert(h.record(make_state(26, 51, 31), 3500));
  assert(h.count() == 4);
  TelemetryHistory::Sample out[4];
  assert(h.snapshot(out, 4) == 4);
  assert(out[0].flags != 0 && out[0].indoor_temp == 25);
  assert(out[1].flags == 0 && out[2].flags == 0);
  assert(out[3].flags != 0 && out[3].indoor_temp == 26);
}

void test_huge_gap_is_capped_at_capacity() {
  TelemetryHistory h(1000);
  assert(h.record(make_state(25, 50, 30), 0));
  assert(h.record(make_state(26, 51, 31), 1000u * (TelemetryHistory::kCapacity * 3)));
  assert(h.count() == TelemetryHistory::kCapacity);
  static TelemetryHistory::Sample out[TelemetryHistory::kCapacity];
  assert(h.snapshot(out, TelemetryHistory::kCapacity) == TelemetryHistory::kCapacity);
  assert(out[0].flags == 0);
  assert(out[TelemetryHistory::kCapacity - 1].indoor_temp == 26);
}

}  // namespace

int main() {
  test_ignores_invalid_and_empty_sensors();
  test_records_immediately_then_throttles();
  test_ring_buffer_wraparound_and_order();
  test_timestamp_wraparound();
  test_capacity_holds_seven_days_at_five_minutes();
  test_gap_is_filled_with_empty_samples();
  test_huge_gap_is_capped_at_capacity();
  std::printf("All telemetry_history unit tests PASSED.\n");
  return 0;
}
