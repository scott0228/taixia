# HomeKit 原生韌體（與 Matter 版並存）設計

日期：2026-12-13　分支起點：`feat/matter-bridge`

## 意圖

在現有 `matter-firmware/`（ESP32-C3 + esp-matter Bridge）之外，另做一個**直接走 Apple HomeKit（HAP over IP）**的韌體版本，讓使用者可依需求擇一燒錄。兩版共用同一套 TaiSEIA 冷氣邏輯，只有「對外協定層」不同。

使用情境：DIY 自用（使用者本人家中），非量產、非 MFi 認證。

## 目標

1. 抽出協定無關的共用核心 `firmware-common/taixia_core/`，Matter 版改為引用它且**行為完全不變**。
2. 新增 `homekit-firmware/`：ESP-IDF v5.5 + `esp-homekit-sdk`，在 ESP32-C3 SuperMini 4MB 上可建置、可用 Apple「家庭」App 以設定碼配對。
3. HomeKit 版具備：能力偵測（沿用 NVS 快取）、雙向狀態同步、HTTP OTA 與 `/status`、BOOT 鍵 5 秒恢復出廠。
4. 共用核心的單元測試在 macOS 本機照常可跑。

## 非目標

- MFi 認證、Apple WAC 配網、HomeKit over BLE / Thread。
- Wi-Fi 配網介面（BLE provisioning、SoftAP 網頁）——v1 只用 Kconfig 寫死，日後另案。
- Google Home / Alexa（HomeKit 版不支援 Multi-Admin，需要時燒 Matter 版）。
- 同一顆晶片同時跑 Matter 與 HAP。

## 反目標（做到了也算失敗）

- Matter 版因重構而出現任何功能退化或需要重新配對。
- TaiSEIA 協定邏輯在兩個專案各有一份、各自修正。

## 限制

- ESP32-C3 4MB Flash / 400KB SRAM；ESP-IDF `v5.5`（沿用 `matter-firmware/scripts/env.sh`）。
- `esp-homekit-sdk` 近年更新少，在 IDF 5.5 / C3 上可能需小修補 → 列為第一階段要先驗證的風險。
- 非 MFi：家庭 App 配對時會出現「未認證配件」提示，屬預期行為。
- repo 根目錄 `components/` 已被 ESPHome `taixia` 元件佔用，共用核心不能放那裡。

## 做法比較（已選定 A）

| 做法 | 取捨 | 結果 |
|---|---|---|
| **A. 並列專案＋抽出共用核心** | 兩版 sdkconfig／分區／相依完全獨立；TaiSEIA 修正一處生效。代價是先做一次搬移重構，Matter 版需重新驗證 | **選定** |
| B. 同專案 Kconfig 切換 | 單一目錄，但 sdkconfig、分區、NimBLE 調校、managed component 差異大，`#if` 滿地、切換常需刪 sdkconfig | 不採用 |
| C. ESPHome + HAP-ESPHome 社群元件 | 寫最少程式，但依賴第三方、拿不到 Matter 版的能力偵測／模式邏輯／HTTP OTA，形成第三條程式線 | 不採用 |

使用者決定：A；Wi-Fi 以 Kconfig 寫死（選項 1）。

## 設計

### 目錄結構

```
firmware-common/
  taixia_core/                 ESP-IDF component（CMakeLists.txt + Kconfig）
    taixia_codec.{h,cpp}
    taixia_uart.{h,cpp}
    sync_policy.{h,cpp}
    http_ota.{h,cpp}
    capability_cache.{h,cpp}   ← 從 matter app_main.cpp 搬出 pack/load/save_capabilities
    Kconfig                    ← 共用選項：UART port/GPIO、poll/cmd 時序、Wi-Fi TX power、
                                 OTA port/token/confirm delay、factory reset GPIO
  tests/                       ← 由 matter-firmware/tests 搬來
matter-firmware/               EXTRA_COMPONENT_DIRS 指向 ../firmware-common；
                               main/ 只剩 app_main、matter_ac_bridge、Matter 專屬 Kconfig
homekit-firmware/
  CMakeLists.txt  sdkconfig.defaults  partitions.csv
  main/ app_main.cpp  homekit_ac_bridge.{h,cpp}  Kconfig.projbuild
  （esp-homekit-sdk 的引入方式見下）
```

- Kconfig symbol 名稱**保持不變**（`CONFIG_TAIXIA_UART_TX_GPIO` 等），只是定義處從 Matter `Kconfig.projbuild` 移到 `taixia_core/Kconfig`，避免既有 sdkconfig 失效。Matter 專屬項（vendor/product/node label、`TAIXIA_EP_*`）留在 Matter 專案。
- `sync_policy` 的類別名稱（`MatterSyncPolicy` 等）v1 **不改名**，讓重構維持純搬移；改名留待日後。
- 測試編譯指令改為 `-I firmware-common/taixia_core`，README 同步更新。

### 解除 `http_ota` 對 Matter 的依賴

`start_http_ota_server(const TaiXiaUart*, const MatterAcBridge*)` 改為接收一個狀態提供者：

```cpp
// 由各韌體版本實作，將協定層專屬診斷附加進 /status JSON。
using StatusExtraFn = int (*)(char *buf, size_t len, void *ctx);
esp_err_t start_http_ota_server(const TaiXiaUart *uart,
                                StatusExtraFn extra = nullptr, void *ctx = nullptr);
```

Matter 版把原本 `MatterAcBridge::Diag` 的輸出搬進自己的 callback，`/status` 輸出內容與現在一致。

### HomeKit 配件對應

HAP Bridge 架構：Bridge 本身（aid 1）＋各功能一個 Bridged Accessory，Name 為中文。依能力偵測結果與 Kconfig 遮罩建立，不支援的不建立。

**每個功能使用固定 aid**（不依建立順序編號），因此機型或 Kconfig 增減不會讓其他配件 aid 位移、不需重新配對。

| aid | 名稱 | HAP 服務 | 對應 |
|---|---|---|---|
| 2 | 冷氣 | HeaterCooler | Active ↔ 電源；TargetHeaterCoolerState Auto/Heat/Cool ↔ 模式（依能力隱藏 Heat/Auto 的有效值）；CurrentTemperature ↔ 室溫；Cooling/HeatingThresholdTemperature ↔ 目標溫度（單一設定點，依當前模式寫入）；RotationSpeed ↔ 風速；SwingMode ↔ 擺風 |
| 3 | 送風 | Switch | 同 Matter 版 `mode_switch_next_mode` 規則 |
| 4 | 除濕 | Switch | 同上 |
| 5 | 室內濕度 | HumiditySensor | `0x14` |
| 6 | 室外溫度 | TemperatureSensor | `0x21` |
| 7 | 冷氣異常 | ContactSensor | 錯誤碼非 0 → 開啟 |
| 8–12 | 節電、速冷、機體防霉、凍結洗淨、蜂鳴器 | Switch | 同 Matter 版 |

TargetHeaterCoolerState 有效值 *【我的決定】*：Cool 恆有；Heat 依 `caps.mode_heat`；**Auto 只看 `caps.mode_auto`，不要求有暖氣**（與 Matter 版 `has_thermo_auto = mode_auto && has_heat` 不同——HomeKit 的 Auto 不受此限，所以冷專機也能在冷氣磁磚選自動，不必另設「自動」開關）。

溫度門檻 *【我的決定】*：冷氣只有單一設定溫度。回報時 Cooling 與 HeatingThresholdTemperature **都回報同一值**；寫入時 Cool 模式取 Cooling、Heat 模式取 Heating、Auto 模式取「本次被改動的那個門檻」，送出單一 `0x04`。同一寫入週期內兩門檻連動的重複寫入，以現有 `SetpointDeduplicator` 去重。

狀態呈現規則：
- 冷氣在**送風／除濕**模式時：HeaterCooler `Active=1`、`CurrentHeaterCoolerState=Idle`，TargetHeaterCoolerState 維持最後一次的冷／暖／自動；對應 Switch 顯示開。此時在冷氣磁磚改模式 → 切到該模式。
- 關機：`Active=0`，所有模式 Switch 顯示關。
- RotationSpeed：沿用 `percent_setting_action()` 門檻（1–33 低、34–66 中、67–100 高、0 關機）。*【我的決定】*冷氣回報「自動風速」時，RotationSpeed 回報 0 以外的中段值（50）；v1 不提供從 HomeKit 選自動風速。
- SwingMode：有上下擺風能力就對應上下擺動，沒有則對應左右擺動（同 Matter 風扇的 fallback）。v1 不同時暴露兩軸。
- 溫度範圍與步進用能力偵測／`clamp_temp_c` 同一套規則。

同步機制沿用 Matter 版邏輯：UART 任務回報狀態 → 交給 HAP 端更新特徵值；HomeKit 寫入後套用 `MatterSyncPolicy` 的 settle 視窗與 expected-state 追蹤，避免連續操作讀到舊狀態而彈回。

### 配對與網路

- Wi-Fi SSID / 密碼：`homekit-firmware` 的 Kconfig（`TAIXIA_WIFI_SSID` / `TAIXIA_WIFI_PASSWORD`），開機直接以 STA 連線，套用同樣的 SuperMini 修正（TX power、`WIFI_PS_NONE`）。
- HomeKit 設定碼與 Setup ID：Kconfig（預設值需符合 HAP 規範，避免 `123-45-678` 等禁用碼），開機日誌印出設定碼與 `X-HM://` QR payload。
- BOOT 鍵（GPIO9）長按 5 秒：清除 HomeKit 配對與能力快取後重啟。
- 關閉 Bluetooth（不需要 BLE），heap 預期遠比 Matter 版寬裕。

### 分區表與版本互換

*【我的決定】*HomeKit 版沿用 Matter 版的 `partitions.csv` 與 `CONFIG_PARTITION_TABLE_OFFSET=0xC000`、相同的 bootloader 回滾設定。這樣兩版之間可以**直接用 HTTP OTA 互刷**，不必再接 USB。

互刷時保留對方的配對 *【我的決定】*：
- HomeKit 版連 Wi-Fi 使用 `WIFI_STORAGE_RAM`，不覆寫 Matter 配對時存進 flash 的 Wi-Fi 設定；不讀寫 CHIP 的 NVS 命名空間。
- HomeKit 版的 BOOT 5 秒重置**只清 HomeKit 配對與能力快取**，不動 Matter fabric（Matter 版的重置行為不變）。
- 因此 Matter → HomeKit → Matter 刷回後，原 Matter 配件應不需重配即恢復；在家庭 App 中同時看到兩個橋接器（目前未運作的那個顯示「無回應」）屬預期狀態，使用者可自行移除。
- 驗收加一輪 Matter → HomeKit → Matter 實機往返。

OTA 有效確認條件 *【我的決定】*：回滾確認計時改由各版本 app_main 在「自己的就緒條件」達成時呼叫（`taixia_core` 只提供 `schedule_ota_rollback_confirm()`）。HomeKit 版的就緒條件為：取得 IP **且** `hap_start()` 成功；Matter 版維持現行（取得 IP）。這樣 HAP 起不來的韌體不會被確認，重開機後自動回滾。

### esp-homekit-sdk 引入

以 git submodule 固定在某個 commit，放在 `homekit-firmware/third_party/esp-homekit-sdk`，透過 `EXTRA_COMPONENT_DIRS` 引用。若需針對 IDF 5.5 修補，用 patch 檔記錄並在建置腳本套用，不直接改 submodule 內容。

## 階段（細節交由實作計畫）

0. **可行性 spike**：最小 HAP 配件（單一 Switch）在 IDF 5.5 / C3 編譯、燒錄、家庭 App 配對成功。失敗則回頭重新評估（例如改用 HomeSpan 等替代 SDK）。
1. 抽出 `firmware-common/taixia_core`＋測試搬移；Matter 版建置成功、韌體行為與 `/status` 輸出不變、實機確認無需重新配對。
2. `homekit_ac_bridge`：配件建立、雙向同步、模式規則（純函式邏輯沿用 `sync_policy` 並補測試）。
3. HomeKit 版 app_main：Wi-Fi、配對資訊、BOOT 重置、HTTP OTA、能力偵測。
4. 實機驗證＋README（新增 `homekit-firmware/README.md`，根 README 說明兩版差異與選擇方式）。

## 成功標準

- `firmware-common` 單元測試全過；`matter-firmware` `idf.py build` 成功且實機行為不變。
- `homekit-firmware` `idf.py build` 成功、韌體可放入 `0x1E0000` OTA 分區。
- 家庭 App 配對成功，各磁磚以中文名稱出現，冷氣開關／模式／溫度／風速／擺風、各開關與感測器雙向同步正確。
- HTTP OTA 可在 HomeKit 版↔Matter 版之間互刷；Matter → HomeKit → Matter 往返後原 Matter 配件不需重配。
- 冷專機在 HomeKit 冷氣磁磚可選「自動」。

## 留給實作者決定

- HAP 特徵值更新的執行緒模型（queue 或 mutex）。
- `homekit_ac_bridge` 內部拆分方式、log 格式。
- spike 失敗時的替代 SDK 評估細節。
