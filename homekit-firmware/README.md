# TaiXia HomeKit firmware (spike)

SDK: `third_party/esp-homekit-sdk` pinned at commit `3b1229f99476cb720f4117a9fd733bb29b0560ab` (describes as `3b1229f`).

Builds unmodified on ESP-IDF 5.5 for esp32c3 (no patches needed; `patches/` is intentionally absent).

```bash
git submodule update --init --recursive
source matter-firmware/scripts/env.sh
cd homekit-firmware && idf.py set-target esp32c3 && idf.py menuconfig   # set Wi-Fi SSID/password
idf.py build
```

## SDK findings (from source; on-device pairing deferred)

Paths relative to `third_party/esp-homekit-sdk/components/homekit/`.

(a) NVS partitions
- Runtime keystore (pairings, keys, c#): `CONFIG_HAP_PLATFORM_DEF_NVS_RUNTIME_PARTITION`, default `"nvs"`
  (`esp_hap_platform/Kconfig:97-101`, returned at `esp_hap_platform/src/hap_platform_keystore.c:31-34`,
  initialised at `esp_hap_core/src/esp_hap_keystore.c:38-39`). Matches the existing `nvs` partition.
- Factory keystore (setup info): `CONFIG_HAP_PLATFORM_DEF_NVS_FACTORY_PARTITION`, default `"factory_nvs"`
  (`esp_hap_platform/Kconfig:103-107`, `hap_platform_keystore.c:36-39`). Absent partition is tolerated
  (`esp_hap_keystore.c:44-46` ignores the return value), but `sdkconfig.defaults` points it at the existing
  `fctry` partition so no partition-table change is needed.
- Encryption is only used when `CONFIG_NVS_ENCRYPTION` is set (`hap_platform_keystore.c:41-77`); it is off here.

(b) Config number: `int hap_update_config_number();` (`esp_hap_core/include/hap.h:396`, impl
`esp_hap_core/src/esp_hap_main.c:239-242`; returns HAP_SUCCESS/HAP_FAIL, increments c# by 1, async event).
Auto-called on bridged accessory add/remove after `hap_start()` (`esp_hap_core/src/esp_hap_acc.c:417-419, 429-431`)
unless `hap_cfg_t.disable_config_num_update` is true (`hap.h:348-352`, set via `hap_set_config()` `hap.h:386`).
c# also increments on firmware upgrade.

(c) Reset pairings: `int hap_reset_pairings();` (`esp_hap_core/include/hap.h:1404`, impl
`esp_hap_core/src/esp_hap_main.c:302-305`). Async; also resets accessory id/keys/c# and reboots
(emits `HAP_EVENT_ACC_REBOOTING`). Related: `hap_reset_homekit_data()` (`hap.h:1387`),
`hap_reset_to_factory()` (`hap.h:1356`).

Note: `hap_get_setup_payload()` from the plan does not exist; the API is
`char *esp_hap_get_setup_payload(char *setup_code, char *setup_id, bool wac_support, hap_cid_t cid)` (`hap.h:1592`).
