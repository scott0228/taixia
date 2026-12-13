#include "telemetry_history.h"

#include <cstring>

namespace taixia {

namespace {

int8_t clamp_i8(int16_t v) {
  if (v < -128) return -128;
  if (v > 127) return 127;
  return static_cast<int8_t>(v);
}

uint8_t clamp_u8(uint16_t v) {
  if (v > 100) return 100;
  return static_cast<uint8_t>(v);
}

}  // namespace

bool TelemetryHistory::record(const AirConditionerState &st, uint32_t now_ms) {
  if (!st.valid) return false;
  if (!st.has_indoor_temp && !st.has_indoor_humidity && !st.has_outdoor_temp) {
    return false;
  }
  if (has_last_) {
    const uint32_t elapsed = now_ms - last_record_ms_;
    if (elapsed < interval_ms_) {
      return false;
    }
    uint32_t missed = elapsed / interval_ms_ - 1;
    if (missed > kCapacity) missed = kCapacity;
    for (uint32_t i = 0; i < missed; ++i) {
      push(Sample{});
    }
  }

  Sample s{};
  if (st.has_indoor_temp) {
    s.indoor_temp = clamp_i8(st.indoor_temp_c);
    s.flags |= kFlagIndoorTemp;
  }
  if (st.has_indoor_humidity) {
    s.indoor_humidity = clamp_u8(st.indoor_humidity);
    s.flags |= kFlagIndoorHumidity;
  }
  if (st.has_outdoor_temp) {
    s.outdoor_temp = clamp_i8(st.outdoor_temp_c);
    s.flags |= kFlagOutdoorTemp;
  }

  push(s);
  has_last_ = true;
  last_record_ms_ = now_ms;
  return true;
}

void TelemetryHistory::push(const Sample &s) {
  dirty_ |= static_cast<uint8_t>(1u << (head_ / kChunkSamples));
  buf_[head_] = s;
  head_ = (head_ + 1) % kCapacity;
  if (count_ < kCapacity) {
    ++count_;
  }
}

void TelemetryHistory::insert_gap(uint32_t slots) {
  if (slots > kCapacity) slots = kCapacity;
  for (uint32_t i = 0; i < slots; ++i) {
    push(Sample{});
  }
}

uint32_t TelemetryHistory::resume_gap_slots(int64_t last_sample_unix, int64_t now_unix,
                                            uint32_t interval_s) {
  if (last_sample_unix <= 0 || now_unix < last_sample_unix || interval_s == 0) {
    return 1;
  }
  const int64_t intervals = (now_unix - last_sample_unix) / interval_s;
  if (intervals <= 1) return 0;
  const int64_t missed = intervals - 1;
  return missed > static_cast<int64_t>(kCapacity) ? static_cast<uint32_t>(kCapacity)
                                                  : static_cast<uint32_t>(missed);
}

void TelemetryHistory::load_chunk(size_t k, const Sample *data) {
  if (k >= kChunks || !data) return;
  std::memcpy(&buf_[k * kChunkSamples], data, kChunkSamples * sizeof(Sample));
}

bool TelemetryHistory::restore_position(size_t head, size_t count) {
  if (head >= kCapacity || count > kCapacity) return false;
  // Until the ring wraps, head advances in lockstep with count from 0.
  if (count < kCapacity && head != count) return false;
  head_ = head;
  count_ = count;
  has_last_ = false;
  dirty_ = 0;
  return true;
}

size_t TelemetryHistory::snapshot(Sample *out, size_t max_out) const {
  if (!out || max_out == 0 || count_ == 0) return 0;
  const size_t n = (count_ < max_out) ? count_ : max_out;
  // Oldest sample starts at (head_ + kCapacity - count_) % kCapacity; if max_out < count_,
  // return the most recent `n` samples in chronological order.
  const size_t start = (head_ + kCapacity - n) % kCapacity;
  for (size_t i = 0; i < n; ++i) {
    out[i] = buf_[(start + i) % kCapacity];
  }
  return n;
}

}  // namespace taixia
