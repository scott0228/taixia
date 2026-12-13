#include "telemetry_store.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "nvs.h"
#endif

namespace taixia {

namespace {

void put_u16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
void put_u32(uint8_t *p, uint32_t v) {
  put_u16(p, static_cast<uint16_t>(v));
  put_u16(p + 2, static_cast<uint16_t>(v >> 16));
}
uint16_t get_u16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get_u32(const uint8_t *p) {
  return static_cast<uint32_t>(get_u16(p)) | (static_cast<uint32_t>(get_u16(p + 2)) << 16);
}

}  // namespace

std::array<uint8_t, kTelemetryMetaSize> pack_telemetry_meta(const TelemetryMeta &m) {
  std::array<uint8_t, kTelemetryMetaSize> b{};
  put_u32(&b[0], kTelemetryMetaMagic);
  put_u16(&b[4], m.interval_s);
  put_u16(&b[6], m.chunk_samples);
  put_u16(&b[8], m.head);
  put_u16(&b[10], m.count);
  const uint64_t t = static_cast<uint64_t>(m.last_sample_unix);
  put_u32(&b[12], static_cast<uint32_t>(t));
  put_u32(&b[16], static_cast<uint32_t>(t >> 32));
  return b;
}

bool unpack_telemetry_meta(const uint8_t *data, size_t len, uint32_t expected_interval_s,
                           TelemetryMeta &out) {
  if (!data || len != kTelemetryMetaSize || get_u32(&data[0]) != kTelemetryMetaMagic) {
    return false;
  }
  TelemetryMeta m{};
  m.magic = kTelemetryMetaMagic;
  m.interval_s = get_u16(&data[4]);
  m.chunk_samples = get_u16(&data[6]);
  m.head = get_u16(&data[8]);
  m.count = get_u16(&data[10]);
  m.last_sample_unix = static_cast<int64_t>(static_cast<uint64_t>(get_u32(&data[12])) |
                                            (static_cast<uint64_t>(get_u32(&data[16])) << 32));
  if (m.interval_s != expected_interval_s || m.chunk_samples != TelemetryHistory::kChunkSamples) {
    return false;
  }
  out = m;
  return true;
}

#ifdef ESP_PLATFORM

namespace {

constexpr const char *kTag = "telemetry_store";
constexpr const char *kNamespace = "tx_hist";
constexpr const char *kMetaKey = "meta";
constexpr size_t kChunkBytes = TelemetryHistory::kChunkSamples * sizeof(TelemetryHistory::Sample);

void chunk_key(size_t k, char (&key)[4]) { std::snprintf(key, sizeof(key), "c%u", static_cast<unsigned>(k)); }

}  // namespace

bool load_telemetry_history(TelemetryHistory &history, TelemetryMeta &meta) {
  nvs_handle_t h = 0;
  if (history.count() != 0 || nvs_open(kNamespace, NVS_READONLY, &h) != ESP_OK) {
    return false;
  }
  uint8_t raw[kTelemetryMetaSize];
  size_t raw_len = sizeof(raw);
  TelemetryMeta m{};
  if (nvs_get_blob(h, kMetaKey, raw, &raw_len) != ESP_OK ||
      !unpack_telemetry_meta(raw, raw_len, history.interval_sec(), m)) {
    nvs_close(h);
    return false;
  }

  std::unique_ptr<TelemetryHistory::Sample[]> buf(
      new (std::nothrow) TelemetryHistory::Sample[TelemetryHistory::kChunkSamples]);
  if (!buf) {
    nvs_close(h);
    return false;
  }
  // Load straight into `history` (an 8 KB temporary would not fit a task stack). It
  // must be empty: if the position check fails count stays 0, so the loaded bytes
  // are never read and get overwritten as new samples arrive.
  for (size_t k = 0; k < TelemetryHistory::kChunks; ++k) {
    char key[4];
    chunk_key(k, key);
    size_t len = kChunkBytes;
    if (nvs_get_blob(h, key, buf.get(), &len) != ESP_OK || len != kChunkBytes) {
      std::fill(buf.get(), buf.get() + TelemetryHistory::kChunkSamples,
                TelemetryHistory::Sample{});  // missing chunk: empty samples
    }
    history.load_chunk(k, buf.get());
  }
  nvs_close(h);
  if (!history.restore_position(m.head, m.count)) {
    ESP_LOGW(kTag, "Stored ring position invalid (head=%u count=%u); ignoring",
             static_cast<unsigned>(m.head), static_cast<unsigned>(m.count));
    return false;
  }
  meta = m;
  return true;
}

esp_err_t save_telemetry_history(const TelemetryMeta &meta, uint8_t mask,
                                 const TelemetryHistory::Sample *const chunk_data[]) {
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open(kNamespace, NVS_READWRITE, &h);
  if (err != ESP_OK) {
    return err;
  }
  for (size_t k = 0; k < TelemetryHistory::kChunks && err == ESP_OK; ++k) {
    if ((mask & (1u << k)) == 0 || !chunk_data[k]) continue;
    char key[4];
    chunk_key(k, key);
    err = nvs_set_blob(h, key, chunk_data[k], kChunkBytes);
  }
  if (err == ESP_OK) {
    const auto raw = pack_telemetry_meta(meta);
    err = nvs_set_blob(h, kMetaKey, raw.data(), raw.size());
  }
  if (err == ESP_OK) {
    err = nvs_commit(h);
  }
  nvs_close(h);
  return err;
}

#endif  // ESP_PLATFORM

}  // namespace taixia
