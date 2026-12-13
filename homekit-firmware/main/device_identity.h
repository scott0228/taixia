#pragma once

// Per-device names derived from the Wi-Fi MAC, so several boards running the
// same image do not collide on mDNS or look identical in the Home app.
// Pure: no ESP-IDF headers, unit-tested on the host.

#include <cstdint>

namespace taixia::hk {

struct DeviceIdentity {
  char name[64];      // "<base> F887": HAP accessory name (Home app default name)
  char hostname[32];  // "taixia-hk-f887": mDNS / DHCP hostname
  char serial[24];    // "TXAC-70C39652F887"
  char mac4[5];       // "F887": uppercase last two MAC bytes (for bridged serials)
};

// base_name is truncated (on a UTF-8 boundary) so the MAC suffix always fits.
DeviceIdentity make_device_identity(const char *base_name, const uint8_t mac[6]);

}  // namespace taixia::hk
