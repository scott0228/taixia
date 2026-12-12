# TaiXia Matter 原生韌體（ESP32-C3 + ESP-IDF + esp-matter）

將日立分離式冷氣（TaiSEIA 4-pin UART 埠）直接轉為 **原生 Matter over Wi-Fi** 裝置，不需依賴 Home Assistant，可透過 Matter Multi-Admin 同時配對 **Apple Home、Google Home、Amazon Alexa**（亦可同時加入 Home Assistant Matter Server）。

---

## 實測規格（ESP32-C3 SuperMini 4MB Flash / 400KB SRAM）

- **建置工具鏈**：ESP-IDF `v5.5` + `espressif/esp_matter` `~1.6.1` Managed Component（自動由 ESP Component Registry 拉取，無需手動編譯 `connectedhomeip`）
- **實測韌體體積**：`1,655,552 bytes`（`1.58 MiB`），在 4MB 雙 OTA 分區（`ota_0` / `ota_1` 各 `0x1E0000` = `1.88 MiB`）中尚餘 **303 KB（15.8%）** 空間
- **實測靜態 DRAM**：`173,132 bytes`（53.89%），保留 `148,164 bytes` 餘裕
- **實測執行期 Heap**：開機後可用 `~38 KB`；BLE 配對期間最低 `~17.6 KB`；配對完成並釋放 BLE 後回升至 `~90 KB`
- **RAM 調校**：ESP32-C3 的 IRAM 與 DRAM 共用 SRAM，`sdkconfig.defaults` 已關閉 `ESP_WIFI_IRAM_OPT` / `ESP_WIFI_RX_IRAM_OPT`、將 Wi-Fi 靜態 RX buffer 降為 6，並將 NimBLE 精簡為單一 peripheral 連線（關閉 central / observer）。未調校時開機 heap 僅剩 ~10 KB，配對會在 PASE 階段因 `esp-aes: Failed to allocate memory` 失敗
- **硬體修正**：開機與 Wi-Fi 連線時自動套用 `5.0 dBm` 最大 TX 功率（消除 SuperMini 天線發射失真）與 `WIFI_PS_NONE`（確保 mDNS / IPv6 探索不掉包）
- **無線更新**：內建輕量區網 HTTP OTA（`POST /ota` + `X-OTA-Token`），並啟用 Bootloader 自動回滾保護（新版本連網穩定運行 30 秒後自動確認有效）

---

## Matter Endpoint 對應（預設 EP 1 ~ EP 10 全啟用）

| Endpoint | 裝置類型 | 功能 | TaiSEIA Service ID |
| :--- | :--- | :--- | :--- |
| **EP 1** | Thermostat (`0x0301`) + Fan Control (`0x0202`) | 開關、模式（冷/暖/除濕/送風/自動）、目標溫度（16–32°C）、室內溫度、風速（自動/低/中/高） | `0x00`, `0x01`, `0x02`, `0x03`, `0x04` |
| **EP 2** | Humidity Sensor (`0x0307`) | 室內相對濕度 | `0x14` |
| **EP 3** | Temperature Sensor (`0x0302`) | 室外溫度 | `0x21` |
| **EP 4** | On/Off Plug-in Unit (`0x010A`) | 上下擺風 | `0x0E` / `0x0F` |
| **EP 5** | On/Off Plug-in Unit (`0x010A`) | 左右擺風（關閉時自動回正置中） | `0x10` / `0x11` |
| **EP 6** | On/Off Plug-in Unit (`0x010A`) | 節電模式（ECO） | `0x1B` |
| **EP 7** | On/Off Plug-in Unit (`0x010A`) | 速冷模式（BOOST） | `0x1A` |
| **EP 8** | On/Off Plug-in Unit (`0x010A`) | 機體防霉 | `0x17` |
| **EP 9** | On/Off Plug-in Unit (`0x010A`) | 凍結洗淨 | `0x39` |
| **EP 10** | On/Off Plug-in Unit (`0x010A`) | 蜂鳴器（已內建日立反相邏輯 `0=開, 1=靜音`） | `0x1E` |

> 可透過 `idf.py menuconfig` → **TaiXia Matter Air Conditioner Configuration** 自由開關 EP 2 ~ EP 10、修改 UART 腳位、調整 Wi-Fi 功率與設定自訂 `X-OTA-Token`。EP 2 ~ EP 10 皆附帶 Matter `FixedLabel` 名稱標籤，方便 Home Assistant 等控制器自動辨識。
> ⚠️ **注意**：配對完成後若修改 Kconfig 增減中間 Endpoint 再透過 OTA 升級，後續 Endpoint ID 會順移，可能導致既有房間歸屬與自動化錯位；變更 Endpoint 清單後建議移除配件並重新配對。

---

## 硬體接線（ESP32-C3 SuperMini ↔ 日立 TaiSEIA 4-pin）

冷氣端為 JST PAP-04-V 4-pin 插座（腳位定義見根目錄 `README.md`），以下為本韌體預設腳位（UART1，可於 `menuconfig` 修改）：

![ESP32-C3 SuperMini 腳位圖](../pictures/esp32-c3-supermini-pinout.jpeg)

> ⚠️ 此腳位圖將 TX / RX 標反了：依 Espressif《ESP32-C3 Series Datasheet》v2.5 的 IO MUX 表，**GPIO20 為 U0RXD、GPIO21 為 U0TXD**。本韌體（UART1）同樣以 **GPIO21 為 TX、GPIO20 為 RX**，請以下表為準。

| ESP32-C3 SuperMini | 方向 | 冷氣 4-pin | 備註 |
| :--- | :---: | :--- | :--- |
| 5V | ← | Pin 1（5V） | 由冷氣供電 |
| GND | — | Pin 2（GND） | 共地 |
| GPIO21（UART TX） | → | Pin 3（冷氣 Rx） | 3.3 V 輸出 |
| GPIO20（UART RX） | ← | Pin 4（冷氣 Tx） | ⚠️ **必須經 level shifter 或分壓降至 3.3 V** |

> ⚠️ **電壓注意**：冷氣 Pin 4（Tx）為 **5 V 邏輯**，ESP32-C3 的 GPIO 並非 5 V tolerant，**不可直接連接**。依據 Espressif《ESP32-C3 Series Datasheet》v2.5：
> - **Table 5-4 DC Characteristics**：`VIH` 最大值為 `VDD + 0.3 V`，SuperMini 的 VDD 為 3.3 V，即 GPIO 輸入上限約 **3.6 V**
> - **Table 5-1 Absolute Maximum Ratings**：電源腳允許電壓 `−0.3 ~ 3.6 V`，超過可能造成永久損壞
>
> 可使用 BSS138 等雙向 level shifter 模組，或以電阻分壓（例如串 10 kΩ、對地 20 kΩ，5 V × 20/30 ≈ 3.3 V）。
> 反方向 GPIO21 輸出 3.3 V 給冷氣 Pin 3，一般可被 5 V 邏輯判為 high；若冷氣端無法辨識，再於此線加上 level shifter。
>
> 註：ESPHome 範例 YAML 使用 `GPIO0` / `GPIO1`，與本韌體預設腳位不同，從 ESPHome 切換過來時請確認接線。

### 材料清單（蝦皮台灣現貨，每台冷氣一套）

| 零件 | 商品 | 參考價 | 連結 |
| :--- | :--- | :--- | :--- |
| 開發板 | 【造物人】ESP32-C3 SuperMini（選**已焊排針**版） | $39 起 | <https://shopee.tw/product/899779/43305501428> |
| 電平轉換 | 【芸庭樹】電平轉換模組，規格選「**可用於1個 SPI**」（四路 BSS138，LV1–LV4 / HV1–HV4）、排針選「**已銲接**」 | $27 | <https://shopee.tw/product/54445610/3625177797> |
| 日立接頭線 | 【永隆百貨行】PA2.0 端子線單頭帶鎖扣（2.0mm 間距），規格選「**PA2.0 4P**」 | — | <https://shopee.tw/product/14207498/22631682239> |
| 杜邦一分二線 | 2.54mm 杜邦頭分接線 1Pin 一分二 Y 型線 ×2（5V、GND 各一條，分給 SuperMini 與電平轉換模組 HV 側） | $15–$20 | <https://shopee.tw/product/5060682/27667040651> |
| 熱縮套管 | 【飛兒】熱縮套 各尺寸 | $10 | <https://shopee.tw/product/2938579/577591652> |
| 電阻（改用分壓時才需要） | 【創客市集】色環電阻 1/4W，選 1 kΩ + 2.2 kΩ（5 V × 2.2/3.2 ≈ 3.4 V） | $1/2 支，最低 5 件 | <https://shopee.tw/product/8191378/533396075> |

> 價格與庫存為 2026-11 查詢時的紀錄，下單前請再確認。
> - **電平轉換模組**：芸庭樹是當時唯一有「已銲接」選項的賣家，最低出貨金額 $100。同一頁的「可用於2個 UART」、TXS0108E、TLP281 規格接法不同，不要選。備選的【樂意創客】Logic Level Converter 4路（<https://shopee.tw/product/139069730/2515105734>，$38）依買家評價為未焊接，需自行焊排針。
> - **模組接法**：HV 接冷氣 5V、LV 接 SuperMini 的 3.3V、GND 共地；冷氣 Pin 4 → HV1、LV1 → GPIO20。
> - **杜邦一分二線**：理想規格是「1公-2母」，查詢時缺貨；可改買有貨的「1母-2母」，中間再用一根公對公杜邦線或排針接起來。若冷氣端線材末端是鍍錫裸線，可直接與兩條母頭杜邦線絞接後套熱縮管，不需分接線。

---

## 建置與首次 USB 燒錄

> ⚠️ **首次從 ESPHome 切換至本韌體必須透過 USB 燒錄**（因分區表結構不同，無法透過 ESPHome OTA 直刷）。完成首次燒錄後，後續版本更新全部走區網 HTTP OTA。

```bash
# 1. 載入 ESP-IDF 環境（自動選用 Python 3.12 與 ccache）
source matter-firmware/scripts/env.sh

# 2. 進入專案目錄
cd matter-firmware

# （若曾以舊版 sdkconfig.defaults 建置過，先刪除 sdkconfig 才會套用新的預設值）
# rm sdkconfig

# 3. （建議）自訂 OTA Token 或依機型增減 Endpoint
idf.py menuconfig

# 4. 編譯 ESP32-C3 韌體
idf.py build

# 5. USB 連接 ESP32-C3 SuperMini 並燒錄＋檢視序列埠日誌（取得配對碼 / QR Code）
idf.py -p /dev/cu.usbmodem* flash monitor
```

---

## 配對流程（Multi-Admin）

1. 開啟序列埠監控（`idf.py monitor`），在開機日誌中可看到 Matter **Manual Pairing Code**（預設測試碼通常為 `34970112332`）與 **QR Code URL**。
2. 開啟 **Apple 家庭 App** →「加入配件」→ 掃描 QR Code 或輸入手動配對碼：
   - 若跳出「未認證配件」提示，選擇「仍然加入」即可（DIY 測試憑證的正常行為）。
   - 配對過程會經由 BLE 將您的 2.4GHz Wi-Fi 憑證寫入 ESP32-C3；配對完成後自動連網並釋放 BLE 記憶體。
3. **同時加入 Google Home / Alexa / Home Assistant**：
   - 在 Apple 家庭 App 點開此配件設定 →「開啟配對模式」→ 複製 11 位共享配對碼。
   - 在 Google Home / Alexa App 選擇「加入 Matter 裝置」貼上共享碼即可同步控制。
4. **恢復出廠設定（清除所有配對）**：按住 ESP32-C3 SuperMini 板載 **BOOT 鍵（GPIO9）5 秒**即可清除 Matter Fabric 並重啟進入配對模式。

---

## 區網無線 HTTP OTA 更新

確認裝置取得區網 IP 後（可從路由器或序列埠日誌查詢）：

```bash
# 查詢韌體版本、運作分區（ota_0/ota_1）、剩餘 Heap、Wi-Fi RSSI 與冷氣狀態
curl http://<device-ip>/status

# 編譯新版本後，直接透過 HTTP POST 推送升級
curl -X POST http://<device-ip>/ota \
  -H "X-OTA-Token: taixia-ota-change-me" \
  --data-binary @matter-firmware/build/taixia-matter.bin
```

- 升級完成後裝置會在 1 秒後自動重啟並切換至另一 OTA 分區，**所有 Matter 配對與 Wi-Fi 設定皆保存在 NVS 中不會遺失**。
- 若新版本啟動異常無法連網並穩定運作 30 秒，Bootloader 會在下次重啟時**自動回滾**至上一個正常分區。

---

## 單元測試（本機 macOS 執行）

驗證 TaiSEIA 封包編碼、XOR checksum、蜂鳴器反相、擺風優先邏輯與非阻塞斷幀重同步：

```bash
clang++ -std=c++17 -Wall -Wextra -Werror -I matter-firmware/main \
  matter-firmware/main/taixia_codec.cpp \
  matter-firmware/tests/test_taixia_codec.cpp \
  -o /tmp/test_taixia_codec && /tmp/test_taixia_codec

# 同步策略：FanControl 百分比對應、Matter 寫入後強制完整同步、UART 狀態回應期間禁止寫入
clang++ -std=c++17 -Wall -Wextra -Werror -I matter-firmware/main \
  matter-firmware/main/sync_policy.cpp \
  matter-firmware/tests/test_sync_policy.cpp \
  -o /tmp/test_sync_policy && /tmp/test_sync_policy
```
