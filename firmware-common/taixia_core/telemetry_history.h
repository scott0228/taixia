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
  // The ring is persisted as kChunks day-sized pieces so an hourly save rewrites
  // only the chunk(s) that changed (~1.1 KB) instead of the whole 8 KB.
  static constexpr size_t kChunkSamples = 24 * 12;
  static constexpr size_t kChunks = kCapacity / kChunkSamples;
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
  size_t head() const { return head_; }

  // Appends `slots` empty samples (capped at capacity), e.g. for time spent powered off.
  void insert_gap(uint32_t slots);

  // Empty slots to insert after a reboot: whole intervals missed between the last
  // saved sample and now. Unknown/invalid times (last <= 0, clock went back) give 1,
  // a single break marker.
  static uint32_t resume_gap_slots(int64_t last_sample_unix, int64_t now_unix, uint32_t interval_s);

  // Persistence. Bit k of dirty_mask() = chunk k changed since mark_saved().
  uint8_t dirty_mask() const { return dirty_; }
  void mark_saved() { dirty_ = 0; }
  void mark_dirty(uint8_t mask) { dirty_ |= mask; }  // re-flag chunks whose save failed
  const Sample *chunk(size_t k) const { return &buf_[k * kChunkSamples]; }
  void load_chunk(size_t k, const Sample *data);
  // Validates and applies a saved ring position after load_chunk(). On success the
  // next record() is taken immediately.
  bool restore_position(size_t head, size_t count);
  uint32_t interval_sec() const { return interval_ms_ / 1000u; }

 private:
  uint32_t interval_ms_;
  Sample buf_[kCapacity]{};
  size_t head_ = 0;   // next write index
  size_t count_ = 0;  // number of valid samples (<= kCapacity)
  bool has_last_ = false;
  uint32_t last_record_ms_ = 0;
  uint8_t dirty_ = 0;
  static_assert(kChunks <= 8, "dirty_ is a uint8_t bitmask");

  void push(const Sample &s);
};

}  // namespace taixia
