#include "device_identity.h"

#include <cstdio>
#include <cstring>

namespace taixia::hk {

DeviceIdentity make_device_identity(const char *base_name, const uint8_t mac[6]) {
  DeviceIdentity id{};
  char suffix[8];
  std::snprintf(suffix, sizeof(suffix), " %02X%02X", mac[4], mac[5]);

  size_t base_len = std::strlen(base_name);
  const size_t max_base = sizeof(id.name) - 1 - std::strlen(suffix);
  if (base_len > max_base) {
    base_len = max_base;
    // Do not cut a multi-byte UTF-8 character in half.
    while (base_len > 0 && (static_cast<uint8_t>(base_name[base_len]) & 0xC0) == 0x80) {
      --base_len;
    }
  }
  std::memcpy(id.name, base_name, base_len);
  std::memcpy(id.name + base_len, suffix, std::strlen(suffix) + 1);

  std::snprintf(id.hostname, sizeof(id.hostname), "taixia-hk-%02x%02x", mac[4], mac[5]);
  std::snprintf(id.serial, sizeof(id.serial), "TXAC-%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3],
                mac[4], mac[5]);
  return id;
}

}  // namespace taixia::hk
