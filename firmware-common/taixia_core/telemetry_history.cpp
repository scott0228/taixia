#include "telemetry_history.h"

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
  if (has_last_ && (now_ms - last_record_ms_) < interval_ms_) {
    return false;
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

  buf_[head_] = s;
  head_ = (head_ + 1) % kCapacity;
  if (count_ < kCapacity) {
    ++count_;
  }
  has_last_ = true;
  last_record_ms_ = now_ms;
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
