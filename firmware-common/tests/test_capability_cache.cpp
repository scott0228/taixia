#include <cassert>
#include <cstdio>
#include <cstring>

#include "capability_cache.h"

using namespace taixia;

namespace {

AirConditionerCapabilities sample() {
  auto c = AirConditionerCapabilities::all_enabled();
  c.mode_heat = false;
  c.frost_wash = false;
  c.min_temp_c = 17;
  c.max_temp_c = 30;
  std::snprintf(c.brand, sizeof(c.brand), "HITACHI");
  std::snprintf(c.model, sizeof(c.model), "RAS-X");
  return c;
}

void test_pack_unpack_roundtrip() {
  auto c = sample();
  auto blob = pack_capabilities_blob(c);
  AirConditionerCapabilities out{};
  assert(unpack_capabilities_blob(blob.data(), blob.size(), out));
  assert(out.equal_features(c));
  assert(std::strcmp(out.brand, "HITACHI") == 0);
  assert(std::strcmp(out.model, "RAS-X") == 0);
}

void test_unpack_rejects_bad_magic() {
  auto blob = pack_capabilities_blob(sample());
  blob[0] ^= 0xFF;
  AirConditionerCapabilities out{};
  assert(!unpack_capabilities_blob(blob.data(), blob.size(), out));
}

void test_unpack_rejects_bad_length() {
  auto blob = pack_capabilities_blob(sample());
  AirConditionerCapabilities out{};
  assert(!unpack_capabilities_blob(blob.data(), 3, out));
}

void test_unpack_v1_blob_still_supported() {
  auto blob = pack_capabilities_blob(sample());
  StoredCapabilitiesV1 v1{};
  std::memcpy(&v1, blob.data(), sizeof(v1));
  v1.magic = 0x54584331u;
  AirConditionerCapabilities out{};
  assert(unpack_capabilities_blob(reinterpret_cast<const uint8_t *>(&v1), sizeof(v1), out));
  assert(out.equal_features(sample()));
  assert(out.brand[0] == '\0');
}

void test_unpack_clamps_bad_temp_range() {
  auto c = sample();
  c.min_temp_c = 5;
  c.max_temp_c = 50;
  auto blob = pack_capabilities_blob(c);
  AirConditionerCapabilities out{};
  assert(unpack_capabilities_blob(blob.data(), blob.size(), out));
  assert(out.min_temp_c == 16);
  assert(out.max_temp_c == 32);
}

void test_resolve_keeps_cached_service_list_over_0x08_probe() {
  auto cached = sample();
  cached.from_service_list = true;
  auto probed = AirConditionerCapabilities::all_enabled();
  probed.from_service_list = false;
  std::snprintf(probed.brand, sizeof(probed.brand), "NEWBRAND");
  std::snprintf(probed.model, sizeof(probed.model), "NEWMODEL");
  auto r = resolve_capabilities(true, probed, true, cached);
  assert(r.source == CapabilitySource::kKeptCached);
  assert(r.caps.equal_features(cached));
  assert(!r.caps.mode_heat);
  assert(std::strcmp(r.caps.brand, "NEWBRAND") == 0);
  assert(std::strcmp(r.caps.model, "NEWMODEL") == 0);
  assert(r.should_save);  // identity changed
}

void test_resolve_probe_fail_uses_cache() {
  auto cached = sample();
  AirConditionerCapabilities probed{};
  auto r = resolve_capabilities(false, probed, true, cached);
  assert(r.source == CapabilitySource::kCached);
  assert(r.caps.equal_features(cached));
  assert(std::strcmp(r.caps.brand, "HITACHI") == 0);
  assert(!r.should_save);
}

void test_resolve_no_probe_no_cache_all_enabled() {
  AirConditionerCapabilities probed{};
  AirConditionerCapabilities cached{};
  auto r = resolve_capabilities(false, probed, false, cached);
  assert(r.source == CapabilitySource::kDefaults);
  assert(r.caps.equal_features(AirConditionerCapabilities::all_enabled()));
  assert(!r.should_save);
}

void test_resolve_new_probe_saves() {
  auto probed = sample();
  AirConditionerCapabilities cached{};
  auto r = resolve_capabilities(true, probed, false, cached);
  assert(r.source == CapabilitySource::kProbed);
  assert(r.caps.equal_features(probed));
  assert(r.should_save);
}

void test_resolve_identical_probe_does_not_save() {
  auto c = sample();
  auto r = resolve_capabilities(true, c, true, c);
  assert(r.source == CapabilitySource::kProbed);
  assert(!r.should_save);
}

void test_resolve_probe_without_brand_inherits_cached_brand() {
  auto cached = sample();
  auto probed = sample();
  probed.brand[0] = '\0';
  probed.model[0] = '\0';
  auto r = resolve_capabilities(true, probed, true, cached);
  assert(std::strcmp(r.caps.brand, "HITACHI") == 0);
  assert(std::strcmp(r.caps.model, "RAS-X") == 0);
  assert(!r.should_save);
}

}  // namespace

void test_fan_speed_mask_roundtrip_and_legacy_default() {
  auto c = sample();
  c.fan_speed_mask = 0x63;  // auto, quiet, focus, diffuse
  auto blob = pack_capabilities_blob(c);
  AirConditionerCapabilities out{};
  assert(unpack_capabilities_blob(blob.data(), blob.size(), out));
  assert(out.fan_speed_mask == 0x63);

  // Blobs written before the mask existed have reserved == 0: standard speeds.
  StoredCapabilitiesV2 legacy{};
  std::memcpy(&legacy, blob.data(), sizeof(legacy));
  legacy.base.reserved = 0;
  assert(unpack_capabilities_blob(reinterpret_cast<const uint8_t *>(&legacy), sizeof(legacy), out));
  assert(out.fan_speed && out.fan_speed_mask == 0x1F);
}

void test_equal_features_compares_fan_speed_mask() {
  auto a = sample();
  auto b = sample();
  b.fan_speed_mask = 0x7F;
  assert(!a.equal_features(b));
}

int main() {
  test_pack_unpack_roundtrip();
  test_fan_speed_mask_roundtrip_and_legacy_default();
  test_equal_features_compares_fan_speed_mask();
  test_unpack_rejects_bad_magic();
  test_unpack_rejects_bad_length();
  test_unpack_v1_blob_still_supported();
  test_unpack_clamps_bad_temp_range();
  test_resolve_keeps_cached_service_list_over_0x08_probe();
  test_resolve_probe_fail_uses_cache();
  test_resolve_no_probe_no_cache_all_enabled();
  test_resolve_new_probe_saves();
  test_resolve_identical_probe_does_not_save();
  test_resolve_probe_without_brand_inherits_cached_brand();
  std::printf("All capability_cache unit tests PASSED.\n");
  return 0;
}
