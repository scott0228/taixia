#include "capability_cache.h"

#include <cstdio>
#include <cstring>

#ifdef ESP_PLATFORM
#include <nvs.h>
#endif

namespace taixia {

namespace {

AirConditionerCapabilities unpack_v1(const StoredCapabilitiesV1 &s) {
  auto c = AirConditionerCapabilities::empty();
  c.detected = (s.flags1 & (1u << 0)) != 0;
  c.from_service_list = (s.flags1 & (1u << 1)) != 0;
  c.mode_cool = (s.flags1 & (1u << 2)) != 0;
  c.mode_dry = (s.flags1 & (1u << 3)) != 0;
  c.mode_fan_only = (s.flags1 & (1u << 4)) != 0;
  c.mode_auto = (s.flags1 & (1u << 5)) != 0;
  c.mode_heat = (s.flags1 & (1u << 6)) != 0;
  c.fan_speed = (s.flags1 & (1u << 7)) != 0;
  c.swing_vertical = (s.flags2 & (1u << 0)) != 0;
  c.swing_horizontal = (s.flags2 & (1u << 1)) != 0;
  c.indoor_humidity = (s.flags2 & (1u << 2)) != 0;
  c.outdoor_temp = (s.flags2 & (1u << 3)) != 0;
  c.error_code = (s.flags2 & (1u << 4)) != 0;
  c.eco = (s.flags2 & (1u << 5)) != 0;
  c.boost = (s.flags2 & (1u << 6)) != 0;
  c.mildew_proof = (s.flags2 & (1u << 7)) != 0;
  c.frost_wash = (s.flags3 & (1u << 0)) != 0;
  c.beeper = (s.flags3 & (1u << 1)) != 0;
  // reserved holds fan_speed_mask; 0 in blobs written before it existed.
  c.fan_speed_mask = !c.fan_speed ? 0
                     : s.reserved ? s.reserved
                                  : AirConditionerCapabilities::kStandardFanSpeedMask;
  c.min_temp_c = (s.min_temp_c >= 10 && s.min_temp_c <= 30) ? s.min_temp_c : 16;
  c.max_temp_c = (s.max_temp_c > c.min_temp_c && s.max_temp_c <= 35) ? s.max_temp_c : 32;
  return c;
}

}  // namespace

std::array<uint8_t, sizeof(StoredCapabilitiesV2)> pack_capabilities_blob(
    const AirConditionerCapabilities &c) {
  StoredCapabilitiesV2 s{};
  s.base.magic = kCapBlobMagicV2;
  s.base.flags1 = (c.detected ? (1u << 0) : 0) | (c.from_service_list ? (1u << 1) : 0) |
                  (c.mode_cool ? (1u << 2) : 0) | (c.mode_dry ? (1u << 3) : 0) |
                  (c.mode_fan_only ? (1u << 4) : 0) | (c.mode_auto ? (1u << 5) : 0) |
                  (c.mode_heat ? (1u << 6) : 0) | (c.fan_speed ? (1u << 7) : 0);
  s.base.flags2 = (c.swing_vertical ? (1u << 0) : 0) | (c.swing_horizontal ? (1u << 1) : 0) |
                  (c.indoor_humidity ? (1u << 2) : 0) | (c.outdoor_temp ? (1u << 3) : 0) |
                  (c.error_code ? (1u << 4) : 0) | (c.eco ? (1u << 5) : 0) |
                  (c.boost ? (1u << 6) : 0) | (c.mildew_proof ? (1u << 7) : 0);
  s.base.flags3 = (c.frost_wash ? (1u << 0) : 0) | (c.beeper ? (1u << 1) : 0);
  s.base.reserved = c.fan_speed_mask;
  s.base.min_temp_c = c.min_temp_c;
  s.base.max_temp_c = c.max_temp_c;
  std::snprintf(s.brand, sizeof(s.brand), "%s", c.brand);
  std::snprintf(s.model, sizeof(s.model), "%s", c.model);
  std::array<uint8_t, sizeof(StoredCapabilitiesV2)> out{};
  std::memcpy(out.data(), &s, sizeof(s));
  return out;
}

bool unpack_capabilities_blob(const uint8_t *data, size_t len, AirConditionerCapabilities &out) {
  if (len == sizeof(StoredCapabilitiesV2)) {
    StoredCapabilitiesV2 blob2{};
    std::memcpy(&blob2, data, sizeof(blob2));
    if (blob2.base.magic != kCapBlobMagicV2) {
      return false;
    }
    out = unpack_v1(blob2.base);
    blob2.brand[sizeof(blob2.brand) - 1] = '\0';
    blob2.model[sizeof(blob2.model) - 1] = '\0';
    std::memcpy(out.brand, blob2.brand, sizeof(out.brand));
    std::memcpy(out.model, blob2.model, sizeof(out.model));
    return true;
  }
  if (len == sizeof(StoredCapabilitiesV1)) {
    StoredCapabilitiesV1 blob1{};
    std::memcpy(&blob1, data, sizeof(blob1));
    if (blob1.magic != kCapBlobMagicV1) {
      return false;
    }
    out = unpack_v1(blob1);
    return true;
  }
  return false;
}

CapabilityResolution resolve_capabilities(bool probed_ok,
                                          const AirConditionerCapabilities &probed,
                                          bool has_cached,
                                          const AirConditionerCapabilities &cached) {
  CapabilityResolution r{AirConditionerCapabilities::all_enabled(), false,
                         CapabilitySource::kDefaults};
  auto &eff = r.caps;
  if (probed_ok) {
    // If NVS already holds a more authoritative 0x00/0x07 service-list snapshot
    // and this boot only got 0x08 status, keep the cached capability flags.
    if (has_cached && cached.from_service_list && !probed.from_service_list) {
      eff = cached;
      if (probed.brand[0] != '\0') {
        std::memcpy(eff.brand, probed.brand, sizeof(eff.brand));
        std::memcpy(eff.model, probed.model, sizeof(eff.model));
      }
      r.source = CapabilitySource::kKeptCached;
    } else {
      eff = probed;
      if (eff.brand[0] == '\0' && has_cached && cached.brand[0] != '\0') {
        std::memcpy(eff.brand, cached.brand, sizeof(eff.brand));
        std::memcpy(eff.model, cached.model, sizeof(eff.model));
      }
      r.source = CapabilitySource::kProbed;
    }
    const bool identity_changed = !has_cached || std::strcmp(cached.brand, eff.brand) != 0 ||
                                  std::strcmp(cached.model, eff.model) != 0;
    r.should_save = !has_cached || !cached.equal_features(eff) || identity_changed;
  } else if (has_cached) {
    eff = cached;
    if (probed.brand[0] != '\0') {
      std::memcpy(eff.brand, probed.brand, sizeof(eff.brand));
      std::memcpy(eff.model, probed.model, sizeof(eff.model));
    }
    std::memcpy(eff.services_hex, probed.services_hex, sizeof(eff.services_hex));
    r.source = CapabilitySource::kCached;
  }
  return r;
}

#ifdef ESP_PLATFORM
namespace {
constexpr const char *kCapNvsNamespace = "taixia_cap";
constexpr const char *kCapNvsKeyV1 = "caps_v1";
constexpr const char *kCapNvsKeyV2 = "caps_v2";
}  // namespace

bool load_cached_capabilities(AirConditionerCapabilities &out) {
  nvs_handle_t h = 0;
  if (nvs_open(kCapNvsNamespace, NVS_READONLY, &h) != ESP_OK) {
    return false;
  }
  StoredCapabilitiesV2 blob2{};
  size_t len2 = sizeof(blob2);
  if (nvs_get_blob(h, kCapNvsKeyV2, &blob2, &len2) == ESP_OK && len2 == sizeof(blob2) &&
      blob2.base.magic == kCapBlobMagicV2) {
    nvs_close(h);
    if (!unpack_capabilities_blob(reinterpret_cast<const uint8_t *>(&blob2), len2, out)) {
      return false;
    }
    return out.detected;
  }
  StoredCapabilitiesV1 blob1{};
  size_t len1 = sizeof(blob1);
  const esp_err_t err = nvs_get_blob(h, kCapNvsKeyV1, &blob1, &len1);
  nvs_close(h);
  if (err != ESP_OK || len1 != sizeof(blob1) ||
      !unpack_capabilities_blob(reinterpret_cast<const uint8_t *>(&blob1), len1, out)) {
    return false;
  }
  return out.detected;
}

void save_cached_capabilities(const AirConditionerCapabilities &caps) {
  nvs_handle_t h = 0;
  if (nvs_open(kCapNvsNamespace, NVS_READWRITE, &h) != ESP_OK) {
    return;
  }
  const auto blob = pack_capabilities_blob(caps);
  if (nvs_set_blob(h, kCapNvsKeyV2, blob.data(), blob.size()) == ESP_OK) {
    nvs_commit(h);
  }
  nvs_close(h);
}

esp_err_t erase_cached_capabilities() {
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open(kCapNvsNamespace, NVS_READWRITE, &h);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return ESP_OK;
  }
  if (err != ESP_OK) {
    return err;
  }
  err = nvs_erase_all(h);
  if (err == ESP_OK) {
    err = nvs_commit(h);
  }
  nvs_close(h);
  return err;
}
#endif  // ESP_PLATFORM

}  // namespace taixia
