#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "taixia_codec.h"

#ifdef ESP_PLATFORM
#include <esp_err.h>
#endif

namespace taixia {

constexpr uint32_t kCapBlobMagicV1 = 0x54584331u;  // "TXC1"
constexpr uint32_t kCapBlobMagicV2 = 0x54584332u;  // "TXC2"

struct StoredCapabilitiesV1 {
  uint32_t magic;
  uint8_t flags1;
  uint8_t flags2;
  uint8_t flags3;
  uint8_t reserved;  // fan_speed_mask (0 = legacy blob: standard speeds)
  int16_t min_temp_c;
  int16_t max_temp_c;
};

struct StoredCapabilitiesV2 {
  StoredCapabilitiesV1 base;
  char brand[sizeof(AirConditionerCapabilities::brand)];
  char model[sizeof(AirConditionerCapabilities::model)];
};

// Pure (host-testable) blob codec. unpack accepts V1 or V2 length + matching magic.
std::array<uint8_t, sizeof(StoredCapabilitiesV2)> pack_capabilities_blob(
    const AirConditionerCapabilities &caps);
bool unpack_capabilities_blob(const uint8_t *data, size_t len, AirConditionerCapabilities &out);

enum class CapabilitySource {
  kProbed,      // fresh probe used (brand/model may be inherited from cache)
  kKeptCached,  // cached 0x00/0x07 flags kept over a 0x08-only probe
  kCached,      // probe failed, cache used
  kDefaults,    // probe failed, no cache: all enabled
};

struct CapabilityResolution {
  AirConditionerCapabilities caps;
  bool should_save;
  CapabilitySource source;
};

CapabilityResolution resolve_capabilities(bool probed_ok,
                                          const AirConditionerCapabilities &probed,
                                          bool has_cached,
                                          const AirConditionerCapabilities &cached);

#ifdef ESP_PLATFORM
// NVS namespace "taixia_cap", keys "caps_v1" / "caps_v2".
bool load_cached_capabilities(AirConditionerCapabilities &out);
void save_cached_capabilities(const AirConditionerCapabilities &caps);
esp_err_t erase_cached_capabilities();
#endif

}  // namespace taixia
