#include <cassert>
#include <cstdio>
#include <cstring>

#include "device_identity.h"

using namespace taixia::hk;

namespace {

constexpr uint8_t kMac[6] = {0x70, 0xC3, 0x96, 0x52, 0xF8, 0x87};

void test_identity_uses_last_two_mac_bytes() {
  DeviceIdentity id = make_device_identity("TaiXia 冷氣", kMac);
  assert(std::strcmp(id.name, "TaiXia 冷氣 F887") == 0);
  assert(std::strcmp(id.hostname, "taixia-hk-f887") == 0);
  assert(std::strcmp(id.serial, "TXAC-70C39652F887") == 0);
}

void test_identity_zero_pads_hex() {
  constexpr uint8_t mac[6] = {0x00, 0x01, 0x02, 0x03, 0x0A, 0x05};
  DeviceIdentity id = make_device_identity("AC", mac);
  assert(std::strcmp(id.name, "AC 0A05") == 0);
  assert(std::strcmp(id.hostname, "taixia-hk-0a05") == 0);
  assert(std::strcmp(id.serial, "TXAC-000102030A05") == 0);
}

void test_identity_truncates_long_base_name() {
  char long_name[200];
  std::memset(long_name, 'x', sizeof(long_name) - 1);
  long_name[sizeof(long_name) - 1] = '\0';
  DeviceIdentity id = make_device_identity(long_name, kMac);
  const size_t len = std::strlen(id.name);
  assert(len == sizeof(id.name) - 1);
  // The unique suffix must survive truncation.
  assert(std::strcmp(id.name + len - 5, " F887") == 0);
}

}  // namespace

int main() {
  test_identity_uses_last_two_mac_bytes();
  test_identity_zero_pads_hex();
  test_identity_truncates_long_base_name();
  std::printf("All device_identity unit tests PASSED.\n");
  return 0;
}
