# TaiXia HomeKit 原生韌體（ESP32-C3 + ESP-IDF + esp-homekit-sdk）

將日立分離式冷氣（TaiSEIA 4-pin UART 埠）直接轉為 **原生 Apple HomeKit（HAP over Wi-Fi）** 裝置，不需 Home Assistant、不需 BLE。僅支援 Apple 家庭 App（不支援 Multi-Admin，要同時用 Google Home / Alexa 請改燒 [Matter 版](../matter-firmware/README.md)）。

與 Matter 版共用同一份 TaiSEIA 冷氣核心（`firmware-common/taixia_core/`）、分區表與 OTA 機制，兩版可直接以 HTTP OTA 互刷。DIY 自用，非 MFi 認證，家庭 App 配對時會出現「未認證配件」提示，屬預期行為。

---

## 建置

SDK：`third_party/esp-homekit-sdk`（git submodule）固定在 commit `3b1229f99476cb720f4117a9fd733bb29b0560ab`（describes as `3b1229f`）。在 ESP-IDF 5.5 / esp32c3 上**不需任何 patch**（`patches/` 目錄刻意不存在，因此沒有套用 patch 的步驟）。

```bash
# 1. 取得 submodule（esp-homekit-sdk 及其子模組）
git submodule update --init --recursive

# 2. 載入 ESP-IDF 環境
source matter-firmware/scripts/env.sh

# 3. 設定目標與 Kconfig（Wi-Fi 必填，見下節）
cd homekit-firmware
idf.py set-target esp32c3
idf.py menuconfig

# 4. 編譯（輸出 build/taixia-homekit.bin）
idf.py build

# 5. 首次 USB 燒錄並檢視日誌（取得設定碼）
idf.py -p /dev/cu.usbmodem* flash monitor
```

> 若曾以其他設定建置過，先刪除 `homekit-firmware/sdkconfig` 才會套用 `sdkconfig.defaults` 的新預設值。

主機端單元測試（含 HomeKit 對應邏輯 `homekit_mapping`）：

```bash
bash firmware-common/tests/run_tests.sh
```

---

## Kconfig 設定

`idf.py menuconfig` → **TaiXia HomeKit Air Conditioner Configuration**（HomeKit 專屬）與 **TaiXia Common**（與 Matter 版共用）。

| 選項 | 預設 | 說明 |
| :--- | :--- | :--- |
| `TAIXIA_WIFI_SSID` | 空字串 | **必填**。2.4GHz Wi-Fi 名稱；留空時日誌會報錯、裝置不會連網 |
| `TAIXIA_WIFI_PASSWORD` | 空字串 | **必填**（開放網路除外）。僅存在 Kconfig／RAM，不寫入 flash（`WIFI_STORAGE_RAM`） |
| `TAIXIA_HAP_SETUP_CODE` | `238-04-195` | HomeKit 設定碼，格式 `xxx-xx-xxx`；請避免 `123-45-678` 等 HAP 禁用碼 |
| `TAIXIA_HAP_SETUP_ID` | `TXAC` | 4 位英數 Setup ID |
| `TAIXIA_BRIDGE_NAME` | `TaiXia 冷氣` | 橋接器名稱 |
| `TAIXIA_HK_*` | 全部 `y` | 各選配配件開關（對應表見下），仍須機型支援才會建立 |
| `TAIXIA_OTA_TOKEN` | `taixia-ota-change-me` | OTA 的 `X-OTA-Token`，**建議修改**（Common） |
| `TAIXIA_UART_TX_GPIO` / `TAIXIA_UART_RX_GPIO` | 21 / 20 | TaiSEIA UART 腳位（Common） |
| `TAIXIA_OTA_CONFIRM_DELAY_SEC` | 30 | 新韌體確認有效前的運行秒數（Common） |
| `TAIXIA_FACTORY_RESET_GPIO` | 9 | BOOT 鍵（Common） |

另有 `TAIXIA_POLL_INTERVAL_MS`、`TAIXIA_CMD_*`、`TAIXIA_WIFI_MAX_TX_POWER_QDBM`、`TAIXIA_OTA_HTTP_PORT` 等共用選項，見 `firmware-common/taixia_core/Kconfig`。

---

## 配對

1. 接上冷氣並通電，等約 10 秒讓能力偵測完成（結果快取於 NVS `taixia_cap`，使 aid 穩定）。
2. `idf.py monitor` 的開機日誌會印出 `setup payload: X-HM://... (code xxx-xx-xxx)`。
3. 開啟 **Apple 家庭 App** →「加入配件」→ 掃描 QR Code／輸入設定碼。出現「未認證配件」時選「仍然加入」。
4. 配對後橋接器與各配件以中文名稱出現。

Wi-Fi 帳密只來自 Kconfig；更換 Wi-Fi 需重新建置並燒錄（或 OTA）新韌體。

---

## HomeKit 配件對應

HAP Bridge 架構：橋接器（aid 1）＋各功能一個 Bridged Accessory。**aid 固定**，不依建立順序編號，因此換機型或增減 Kconfig 不會讓其他配件位移、不需重新配對。不支援的功能不會建立。

| aid | 名稱 | HAP 服務 | 行為 | Kconfig |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `TaiXia 冷氣`（可改） | Bridge | 橋接根 | `TAIXIA_BRIDGE_NAME` |
| 2 | 冷氣 | HeaterCooler | 開關、冷／暖／自動、目標溫度、室溫、風速、擺風 | 必有 |
| 3 | 送風 | Switch | 開＝切至送風；關＝切回冷氣（不關機） | `TAIXIA_HK_MODE_FAN_ONLY` |
| 4 | 除濕 | Switch | 開＝切至除濕；關＝切至送風（不關機） | `TAIXIA_HK_MODE_DRY` |
| 5 | 室內濕度 | HumiditySensor | 室內相對濕度 | `TAIXIA_HK_INDOOR_HUMIDITY` |
| 6 | 室外溫度 | TemperatureSensor | 室外溫度 | `TAIXIA_HK_OUTDOOR_TEMP` |
| 7 | 冷氣異常 | ContactSensor | 錯誤碼非 0 → 開啟（異常） | `TAIXIA_HK_FAULT` |
| 8 | 節電 | Switch | 節電模式（ECO） | `TAIXIA_HK_ECO` |
| 9 | 速冷 | Switch | 速冷模式（BOOST） | `TAIXIA_HK_BOOST` |
| 10 | 機體防霉 | Switch | 機體防霉 | `TAIXIA_HK_MILDEW_PROOF` |
| 11 | 凍結洗淨 | Switch | 凍結洗淨 | `TAIXIA_HK_FROST_WASH` |
| 12 | 蜂鳴器 | Switch | 蜂鳴器（已內建日立反相邏輯） | `TAIXIA_HK_BEEPER` |

冷氣磁磚（aid 2）的行為細節：

- **模式**：Cool 恆有；Heat 依機型是否支援暖氣；**Auto 只看機型是否支援自動，不要求有暖氣**，所以冷專機也能在冷氣磁磚選「自動」（不另設自動開關）。
- **送風／除濕模式**：冷氣磁磚 `Active=1`、狀態顯示 **Idle**，目標模式維持最後一次的冷／暖／自動，對應的送風／除濕 Switch 顯示開。此時在冷氣磁磚改模式即切到該模式。關機時 `Active=0`、所有模式 Switch 顯示關。
- **溫度**：冷氣只有單一設定溫度，Cooling／Heating 兩個門檻回報同一值；寫入時 Cool 取 Cooling、Heat 取 Heating、Auto 取本次被改動的那個。範圍與步進依能力偵測（暖氣模式可設 26–32°C）。
- **風速（RotationSpeed）**：1–33% 低、34–66% 中、67–100% 高、0% 關機。冷氣回報「自動風速」時顯示 **50%**；v1 無法從 HomeKit 選擇自動風速。
- **擺風（SwingMode）**：**單軸**。機型有上下擺風則對應上下擺動，否則對應左右擺動，不同時暴露兩軸。
- 對已開機的冷氣再寫入 `Active=1` 是 no-op（不送任何 UART 指令）。
- 配件集合改變（機型或 Kconfig 變動）時，開機會自動遞增 HomeKit 配置編號（c#），家庭 App 會自動更新。

---

## OTA 更新

與 Matter 版相同的 HTTP OTA（程式碼在 `firmware-common/taixia_core/http_ota.cpp`）：

```bash
# 韌體版本、運作分區、heap、RSSI、冷氣狀態；HomeKit 另附 hk_aid_mask / hk_writes / hk_last_aid / hk_applies
curl http://<device-ip>/status

curl -X POST http://<device-ip>/ota \
  -H "X-OTA-Token: taixia-ota-change-me" \
  --data-binary @homekit-firmware/build/taixia-homekit.bin
```

- 啟用 Bootloader 回滾（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`）。HomeKit 版在「**取得 IP 且 `hap_start()` 成功**」後才開始倒數，運行 `TAIXIA_OTA_CONFIRM_DELAY_SEC`（預設 30）秒後日誌出現 `OTA firmware confirmed valid`。HAP 起不來或連不上網的韌體不會被確認，重開機後自動回滾到上一版。
- 預設 Token 開機時會印警告，請在 menuconfig 改掉。

---

## BOOT 鍵重置範圍

長按板載 **BOOT 鍵（GPIO9）5 秒**：

- 會清除：**HomeKit 配對**（`hap_reset_pairings()`，非同步，完成後自動重啟）與**能力快取**（NVS 命名空間 `taixia_cap`）。
- **不會**動：Matter fabric 與其他 CHIP NVS 資料。Matter 版自己的 BOOT 重置行為不變。
- 重置後家庭 App 中需移除舊配件並重新配對。

---

## 與 Matter 版互刷

兩版使用相同的 `partitions.csv`、`CONFIG_PARTITION_TABLE_OFFSET=0xC000` 與回滾設定，因此可**直接以 HTTP OTA 互刷，不必接 USB**：

- 從 Matter 版 OTA 到 HomeKit 版：`--data-binary @homekit-firmware/build/taixia-homekit.bin`。
- 從 HomeKit 版 OTA 回 Matter 版：`--data-binary @matter-firmware/build/taixia-matter.bin`。
- HomeKit 版以 `WIFI_STORAGE_RAM` 連網、不讀寫 CHIP 的 NVS 命名空間，所以刷回 Matter 版後**原 Matter 配件不需重新配對**即恢復。
- 互刷後家庭 App 可能同時出現兩個橋接器，目前未運作的那個顯示「無回應」，屬預期，可自行移除。
- 注意：首次從 ESPHome 切換仍須 USB 燒錄（分區表不同）。

---

## SDK 研究紀錄（Task 1，自原始碼確認）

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
