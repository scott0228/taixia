#pragma once

// Persists TelemetryHistory in NVS so trends survive reboots (OTA, power loss).
// Layout in namespace "tx_hist": "meta" (ring position + time of newest sample)
// and "c0".."c6" (one day-sized chunk each). Only changed chunks are rewritten.
// The meta codec is pure and host-tested; NVS access is ESP-IDF only.

#include <array>
#include <cstddef>
#include <cstdint>

#include "telemetry_history.h"

#ifdef ESP_PLATFORM
#include "esp_err.h"
#endif

namespace taixia {

struct TelemetryMeta {
  uint32_t magic = 0;
  uint16_t interval_s = 0;
  uint16_t chunk_samples = TelemetryHistory::kChunkSamples;
  uint16_t head = 0;
  uint16_t count = 0;
  int64_t last_sample_unix = 0;  // wall-clock time of the newest sample; 0 = unknown
};

constexpr uint32_t kTelemetryMetaMagic = 0x54584831u;  // "TXH1"
constexpr size_t kTelemetryMetaSize = 20;

std::array<uint8_t, kTelemetryMetaSize> pack_telemetry_meta(const TelemetryMeta &meta);
// Rejects wrong length/magic, a different sampling interval or chunk size.
bool unpack_telemetry_meta(const uint8_t *data, size_t len, uint32_t expected_interval_s,
                           TelemetryMeta &out);

#ifdef ESP_PLATFORM
// Loads chunks + position into an empty `history` (count() == 0). Returns false when
// nothing valid is stored; history then stays empty. A missing chunk reads as empty.
bool load_telemetry_history(TelemetryHistory &history, TelemetryMeta &meta);

// Writes the chunks whose bit is set in `mask` (chunk_data[k] must then be non-null),
// then the meta, then commits.
esp_err_t save_telemetry_history(const TelemetryMeta &meta, uint8_t mask,
                                 const TelemetryHistory::Sample *const chunk_data[]);
#endif

}  // namespace taixia
