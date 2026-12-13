#include <cassert>
#include <cstdio>
#include <cstring>

#include "telemetry_store.h"

using namespace taixia;

namespace {

TelemetryMeta sample_meta() {
  TelemetryMeta m{};
  m.interval_s = 300;
  m.head = 42;
  m.count = 42;
  m.last_sample_unix = 1797160000;
  return m;
}

void test_meta_round_trip() {
  const auto blob = pack_telemetry_meta(sample_meta());
  TelemetryMeta out{};
  assert(unpack_telemetry_meta(blob.data(), blob.size(), 300, out));
  assert(out.interval_s == 300 && out.head == 42 && out.count == 42);
  assert(out.last_sample_unix == 1797160000);
  assert(out.chunk_samples == TelemetryHistory::kChunkSamples);
}

void test_meta_rejects_bad_magic_and_length() {
  auto blob = pack_telemetry_meta(sample_meta());
  TelemetryMeta out{};
  assert(!unpack_telemetry_meta(blob.data(), blob.size() - 1, 300, out));
  blob[0] ^= 0xFF;
  assert(!unpack_telemetry_meta(blob.data(), blob.size(), 300, out));
}

void test_meta_rejects_other_interval_or_chunk_size() {
  const auto blob = pack_telemetry_meta(sample_meta());
  TelemetryMeta out{};
  // Saved at a different sampling interval: the time axis would be wrong.
  assert(!unpack_telemetry_meta(blob.data(), blob.size(), 60, out));

  TelemetryMeta m = sample_meta();
  m.chunk_samples = 100;
  const auto blob2 = pack_telemetry_meta(m);
  assert(!unpack_telemetry_meta(blob2.data(), blob2.size(), 300, out));
}

void test_mark_dirty_restores_bits_after_failed_save() {
  TelemetryHistory h(1000);
  AirConditionerState st{};
  st.valid = true;
  st.has_indoor_temp = true;
  st.indoor_temp_c = 25;
  assert(h.record(st, 0));
  const uint8_t mask = h.dirty_mask();
  h.mark_saved();
  h.mark_dirty(mask);
  assert(h.dirty_mask() == mask);
}

}  // namespace

int main() {
  test_meta_round_trip();
  test_meta_rejects_bad_magic_and_length();
  test_meta_rejects_other_interval_or_chunk_size();
  test_mark_dirty_restores_bits_after_failed_save();
  std::printf("All telemetry_store unit tests PASSED.\n");
  return 0;
}
