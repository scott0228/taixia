#pragma once

// Lightweight ring buffer of indoor/outdoor temperature and humidity samples
// for the built-in web UI sparklines. Pure C++ (no ESP-IDF headers) so it can
// be unit-tested on the host.

#include <cstddef>
#include <cstdint>

#include "taixia_codec.h"

namespace taixia {

class TelemetryHistory {
 public:
  static constexpr size_t kCapacity = 7 * 24 * 12;  // 2016 * 5 min = 7 days (~8 KB RAM)
  static constexpr uint32_t kDefaultIntervalMs = 5u * 60u * 1000u;

  static constexpr uint8_t kFlagIndoorTemp = 1u << 0;
  static constexpr uint8_t kFlagIndoorHumidity = 1u << 1;
  static constexpr uint8_t kFlagOutdoorTemp = 1u << 2;

  struct Sample {
    int8_t indoor_temp = 0;
    uint8_t indoor_humidity = 0;
    int8_t outdoor_temp = 0;
    uint8_t flags = 0;
  };

  explicit TelemetryHistory(uint32_t interval_ms = kDefaultIntervalMs) : interval_ms_(interval_ms) {}

  // Records a sample immediately on the first valid state, then at most once
  // every interval_ms_. If whole intervals were missed (AC silent or invalid),
  // empty samples (flags == 0) fill them so the time axis stays linear.
  // Returns true if a sample was appended.
  bool record(const AirConditionerState &st, uint32_t now_ms);

  // Copies up to max_out samples in chronological order (oldest -> newest).
  size_t snapshot(Sample *out, size_t max_out) const;

  size_t count() const { return count_; }
  uint32_t interval_sec() const { return interval_ms_ / 1000u; }

 private:
  uint32_t interval_ms_;
  Sample buf_[kCapacity]{};
  size_t head_ = 0;   // next write index
  size_t count_ = 0;  // number of valid samples (<= kCapacity)
  bool has_last_ = false;
  uint32_t last_record_ms_ = 0;

  void push(const Sample &s);
};

}  // namespace taixia
