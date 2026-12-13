# HomeKit 原生韌體 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 新增與 `matter-firmware/` 並存的 `homekit-firmware/`（ESP-IDF + esp-homekit-sdk），兩者共用抽出的 `firmware-common/taixia_core`。

**Architecture:** 協定無關的 TaiSEIA 程式碼（codec、uart、sync_policy、http_ota、能力快取、SuperMini Wi-Fi 修正、BOOT 鍵監看）搬進 ESP-IDF component `taixia_core`，兩個專案用 `EXTRA_COMPONENT_DIRS` 引用。HomeKit 版以 HAP Bridge 呈現，每個功能配件的 aid 固定不變；HomeKit 特徵值與冷氣狀態之間的換算寫成純函式 `homekit_mapping`，可在 macOS 本機做單元測試。

**Tech Stack:** ESP-IDF v5.5、ESP32-C3、esp-matter ~1.6.1（現有）、espressif/esp-homekit-sdk（git submodule）、C++17、clang++ 本機測試（`assert` 風格，沿用現有 tests）。

**Spec:** `docs/superpowers/specs/2026-12-13-homekit-firmware-design.md`

## Global Constraints

- 目標硬體：ESP32-C3 SuperMini 4MB；ESP-IDF `v5.5`，環境用 `source matter-firmware/scripts/env.sh`。
- 共用 Kconfig symbol 名稱**不得改名**（`CONFIG_TAIXIA_UART_TX_GPIO` 等）；`sync_policy` 類別名稱（`MatterSyncPolicy` 等）不改。
- 兩版共用同一份分區表內容與 `CONFIG_PARTITION_TABLE_OFFSET=0xC000`、`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`。
- HomeKit 版：`CONFIG_BT_ENABLED=n`；Wi-Fi 用 `WIFI_STORAGE_RAM`；不得讀寫 CHIP 的 NVS 命名空間。
- HomeKit 版 BOOT 鍵 5 秒：只清 HomeKit 配對與能力快取（NVS 命名空間 `taixia_cap`），不動 Matter fabric。
- OTA 有效確認：HomeKit 版在「取得 IP **且** `hap_start()` 成功」後才呼叫 `schedule_ota_rollback_confirm()`；Matter 版維持取得 IP 時呼叫。
- 固定 aid：橋接器 1、冷氣 2、送風 3、除濕 4、室內濕度 5、室外溫度 6、冷氣異常 7、節電 8、速冷 9、機體防霉 10、凍結洗淨 11、蜂鳴器 12。配件名稱即上列中文。
- Matter 版行為、`/status` JSON 欄位與 NVS 資料格式在重構後必須完全不變。
- 所有 commit 結尾附 repo 規定的 `Co-Authored-By` / `Claude-Session` 兩行。

## Review Focus

1. **冷專機但支援自動**（`mode_heat=false, mode_auto=true`）：冷氣磁磚的有效模式應為 {自動, 冷氣}，選自動要能送出 `AcMode::kAuto`。→ Task 5 `test_valid_target_states_cool_only_with_auto`
2. **冷氣在送風／除濕時，從冷氣磁磚改模式**：應開機並切到所選模式，冷氣磁磚顯示 Idle 而不是關機。→ Task 5 `test_view_in_dry_is_active_idle`、`test_target_state_to_mode`
3. **暖氣設定溫度超過 25°C**：HAP HeatingThreshold 預設上限是 25，若沒有依能力改成 `min_temp_c..max_temp_c`，家庭 App 會擋掉 26–32°C。→ Task 5 `test_threshold_range_follows_caps`，Task 6 建立特徵值時套用
4. **自動／安靜／集中／擴散風速回報**：應顯示 50%，不可回報 0（0 在家庭 App 代表關機）。→ Task 5 `test_rotation_for_non_manual_speeds_is_50`
5. **開機後第一次輪詢前（`state.valid=false`）**：不得把預設值推給 HomeKit，也不得送任何 UART 指令。→ Task 6 Step 3 的 `notify_ac_state` 要求，Task 8 實機檢查開機日誌

---

## File Structure

```
firmware-common/taixia_core/
  CMakeLists.txt         component 註冊（REQUIRES driver esp_wifi esp_http_server esp_timer app_update esp_app_format nvs_flash）
  Kconfig                共用選項（自 matter Kconfig.projbuild 搬來，symbol 不變）
  taixia_codec.{h,cpp}   搬移
  taixia_uart.{h,cpp}    搬移
  sync_policy.{h,cpp}    搬移
  http_ota.{h,cpp}       搬移＋改介面（StatusExtraFn）
  capability_cache.{h,cpp} 新：pack/unpack、load/save、resolve_capabilities（純函式）
  board.{h,cpp}          新：apply_supermini_wifi_fixes()、run_factory_reset_button_loop(cb)
firmware-common/tests/
  test_taixia_codec.cpp  搬移
  test_sync_policy.cpp   搬移
  test_capability_cache.cpp 新
  run_tests.sh           新：編譯並執行所有 core 測試
matter-firmware/         CMakeLists 加 EXTRA_COMPONENT_DIRS；main/ 只剩 app_main、matter_ac_bridge、Kconfig.projbuild（Matter 專屬項）
homekit-firmware/
  CMakeLists.txt  sdkconfig.defaults  partitions.csv（與 matter 相同內容）  .gitignore
  third_party/esp-homekit-sdk   git submodule
  main/CMakeLists.txt  main/Kconfig.projbuild
  main/app_main.cpp             Wi-Fi、能力偵測、HAP 啟動、OTA、BOOT 鍵
  main/homekit_mapping.{h,cpp}  純函式：冷氣狀態 ↔ HAP 值
  main/homekit_ac_bridge.{h,cpp} 建立配件、寫入處理、狀態同步
  tests/test_homekit_mapping.cpp
  README.md
```

---

### Task 1: 可行性 spike — 最小 HomeKit 配件

**Files:**
- Create: `homekit-firmware/CMakeLists.txt`, `homekit-firmware/sdkconfig.defaults`, `homekit-firmware/partitions.csv`, `homekit-firmware/.gitignore`, `homekit-firmware/main/CMakeLists.txt`, `homekit-firmware/main/Kconfig.projbuild`, `homekit-firmware/main/app_main.cpp`
- Create: submodule `homekit-firmware/third_party/esp-homekit-sdk`, `homekit-firmware/README.md`（暫存 SDK commit hash 與 Step 5 的發現）

**Interfaces:**
- Produces: Kconfig `TAIXIA_WIFI_SSID`、`TAIXIA_WIFI_PASSWORD`、`TAIXIA_HAP_SETUP_CODE`（預設 `"238-04-195"`）、`TAIXIA_HAP_SETUP_ID`（預設 `"TXAC"`）、`TAIXIA_BRIDGE_NAME`（預設 `"TaiXia 冷氣"`）；可建置的 homekit 專案骨架。

- [ ] **Step 1: 加入 submodule**

```bash
git submodule add https://github.com/espressif/esp-homekit-sdk homekit-firmware/third_party/esp-homekit-sdk
git -C homekit-firmware/third_party/esp-homekit-sdk submodule update --init --recursive
```
記下 commit hash，寫進 `homekit-firmware/README.md`（Task 8 會擴充此檔，現在先建只含 hash 的一行）。

- [ ] **Step 2: 建專案骨架**

`CMakeLists.txt` 設 `EXTRA_COMPONENT_DIRS` 為 `third_party/esp-homekit-sdk/components` 與 `third_party/esp-homekit-sdk/components/homekit`、`PROJECT_VER "1.0.0"`、project 名 `taixia-homekit`。`partitions.csv` 逐字複製 `matter-firmware/partitions.csv`。`sdkconfig.defaults`：從 matter 版複製 Target／分區／rollback／`COMPILER_OPTIMIZATION_SIZE`／`ESP_CONSOLE_USB_SERIAL_JTAG` 段落，加 `CONFIG_BT_ENABLED=n`，不複製 NimBLE 與 Matter IPv6 hook 段。`.gitignore` 同 `matter-firmware/.gitignore`。

- [ ] **Step 3: 最小 app_main**

連 Kconfig Wi-Fi（`esp_wifi_set_storage(WIFI_STORAGE_RAM)`），`hap_init(HAP_TRANSPORT_WIFI)`，建 Bridge 配件（`HAP_CID_BRIDGE`）＋一個 aid=99 的 Switch 子配件（寫入只印 log），`hap_set_setup_code` / `hap_set_setup_id`，印出 `hap_get_setup_payload(...)` 的 `X-HM://` 字串，`hap_start()`。

- [ ] **Step 4: 建置**

Run: `source matter-firmware/scripts/env.sh && cd homekit-firmware && idf.py set-target esp32c3 && idf.py build`
Expected: 建置成功。若 IDF 5.5 不相容：修補寫成 `homekit-firmware/patches/*.patch`，以 `git -C third_party/esp-homekit-sdk apply` 套用，並在 README 記下指令。**修補嘗試 3 次仍無法建置 → 停下回報使用者**（依設計文件，改評估其他 SDK）。

- [ ] **Step 5: 實機配對（需要使用者）**

USB 燒錄 `idf.py -p /dev/cu.usbmodem* flash monitor`，請使用者在家庭 App 掃描 QR 或輸入設定碼。
Expected: 配對成功、看到測試開關、切換時序列日誌有輸出。同時確認並記錄於 README：(a) SDK 的 keystore 使用哪個 NVS partition（若需要 `factory_nvs` 之類的 partition，改設定指向既有的 `nvs`，不要改分區表）；(b) `hap_update_config_number()` 或等效 API 是否存在（Task 6 要用）。

- [ ] **Step 6: Commit**

```bash
git add .gitmodules homekit-firmware
git commit -m "feat(homekit): scaffold HomeKit firmware with esp-homekit-sdk spike"
```

---

### Task 2: 抽出 `firmware-common/taixia_core`（純搬移）

**Files:**
- Move: `matter-firmware/main/{taixia_codec,taixia_uart,sync_policy}.{h,cpp}` → `firmware-common/taixia_core/`（`http_ota` 留到 Task 4）
- Move: `matter-firmware/tests/*.cpp` → `firmware-common/tests/`
- Create: `firmware-common/taixia_core/CMakeLists.txt`, `firmware-common/taixia_core/Kconfig`, `firmware-common/tests/run_tests.sh`
- Modify: `matter-firmware/CMakeLists.txt`, `matter-firmware/main/CMakeLists.txt`, `matter-firmware/main/Kconfig.projbuild`, `matter-firmware/README.md`（測試指令段）

**Interfaces:**
- Produces: component 名 `taixia_core`；`run_tests.sh` 從 repo 任何位置執行皆可，輸出所有測試的 `PASSED` 行，任一失敗即非 0 結束。

- [ ] **Step 1: `git mv` 檔案，建立 component**

`http_ota.cpp` 暫時仍 include `matter_ac_bridge.h` 會讓 core 依賴 Matter → 本 task 先把 `http_ota.{h,cpp}` 留在 `matter-firmware/main`，Task 4 解耦後再搬。所以本 task 只搬 codec、uart、sync_policy 與兩個測試。
`taixia_core/Kconfig`：`menu "TaiXia Common"`，把 `TAIXIA_UART_PORT`、`TAIXIA_UART_TX_GPIO`、`TAIXIA_UART_RX_GPIO`、`TAIXIA_POLL_INTERVAL_MS`、`TAIXIA_CMD_DELAY_MS`、`TAIXIA_CMD_TIMEOUT_MS`、`TAIXIA_WIFI_MAX_TX_POWER_QDBM`、`TAIXIA_OTA_HTTP_PORT`、`TAIXIA_OTA_TOKEN`、`TAIXIA_OTA_CONFIRM_DELAY_SEC`、`TAIXIA_FACTORY_RESET_GPIO` 的定義（含 default、range、help）原樣搬過來；從 matter `Kconfig.projbuild` 刪除這些。

- [ ] **Step 2: Matter 專案引用**

`matter-firmware/CMakeLists.txt` 在 `include(project.cmake)` 前加 `set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../firmware-common")`；`main/CMakeLists.txt` 移除已搬走的 SRCS，`REQUIRES` 加 `taixia_core`。

- [ ] **Step 3: 測試腳本**

`run_tests.sh`：以 `clang++ -std=c++17 -Wall -Wextra -Werror -I "$DIR/../taixia_core"` 編譯各測試到 scratch 目錄（`${TMPDIR:-/tmp}`）並執行，`set -euo pipefail`。

Run: `bash firmware-common/tests/run_tests.sh`
Expected: 兩行 `All ... unit tests PASSED.`

- [ ] **Step 4: Matter 建置與 sdkconfig 相容性**

Run: `cd matter-firmware && idf.py build && git diff --stat -- sdkconfig`（sdkconfig 未追蹤時改用：建置前後 `rg '^CONFIG_TAIXIA_' sdkconfig | sort` 比對）
Expected: 建置成功；所有 `CONFIG_TAIXIA_*` 值與搬移前相同；`idf.py size` 的 app 大小與搬移前差距 < 1 KB。

- [ ] **Step 5: 更新 README 測試指令並 commit**

README 測試段改為 `bash firmware-common/tests/run_tests.sh`。
```bash
git add -A firmware-common matter-firmware
git commit -m "refactor: move protocol-agnostic TaiSEIA code into firmware-common/taixia_core"
```

---

### Task 3: 能力快取與板級工具抽進 core

**Files:**
- Create: `firmware-common/taixia_core/capability_cache.{h,cpp}`, `firmware-common/taixia_core/board.{h,cpp}`, `firmware-common/tests/test_capability_cache.cpp`
- Modify: `matter-firmware/main/app_main.cpp`（刪除 `StoredCapabilities*`、pack/unpack/load/save、合併邏輯、`apply_supermini_wifi_fixes`、`run_factory_reset_button_loop` 本體）, `firmware-common/tests/run_tests.sh`

**Interfaces:**
- Produces（namespace `taixia`）：
  - `bool load_cached_capabilities(AirConditionerCapabilities &out);`
  - `void save_cached_capabilities(const AirConditionerCapabilities &caps);`
  - `esp_err_t erase_cached_capabilities();` — 清除 NVS 命名空間 `taixia_cap`
  - `struct CapabilityResolution { AirConditionerCapabilities caps; bool should_save; };`
  - `CapabilityResolution resolve_capabilities(bool probed_ok, const AirConditionerCapabilities &probed, bool has_cached, const AirConditionerCapabilities &cached);` — 純函式，內容即現有 `app_main.cpp:347-382` 的分支邏輯
  - `struct StoredCapabilitiesV1` / `StoredCapabilitiesV2` 原樣搬進 header；`std::array<uint8_t, sizeof(StoredCapabilitiesV2)> pack_capabilities_blob(const AirConditionerCapabilities &)` 與 `bool unpack_capabilities_blob(const uint8_t *data, size_t len, AirConditionerCapabilities &out)`（len 為 V1 或 V2 大小皆接受）：位元配置與 magic（`0x54584331` / `0x54584332`）完全沿用，NVS key `caps_v1` / `caps_v2` 不變
  - `void apply_supermini_wifi_fixes();`
  - `[[noreturn]] void run_factory_reset_button_loop(void (*on_long_press)());` — 長按 5 秒呼叫一次 callback

- [ ] **Step 1: 寫失敗的測試** `test_capability_cache.cpp`

把 `pack`/`unpack`/`resolve` 放在不依賴 NVS 的編譯單元（`capability_cache.cpp` 中 NVS 部分用 `#ifdef ESP_PLATFORM` 包住，或拆成 `capability_codec.cpp`；擇一，主機測試只編譯純函式部分）。
```cpp
void test_pack_unpack_roundtrip() {
  auto c = AirConditionerCapabilities::all_enabled();
  c.mode_heat = false; c.frost_wash = false; c.min_temp_c = 17; c.max_temp_c = 30;
  std::snprintf(c.brand, sizeof(c.brand), "HITACHI");
  auto blob = pack_capabilities_blob(c);
  AirConditionerCapabilities out{};
  assert(unpack_capabilities_blob(blob.data(), blob.size(), out));
  assert(out.equal_features(c));
  assert(std::strcmp(out.brand, "HITACHI") == 0);
}
void test_unpack_rejects_bad_magic();          // 改 magic 一個 byte → false
void test_unpack_v1_blob_still_supported();    // 只含 V1 長度與 magic 0x54584331 → true
void test_unpack_clamps_bad_temp_range();      // min=5,max=50 → 16/32
void test_resolve_keeps_cached_service_list_over_0x08_probe();  // cached.from_service_list && !probed.from_service_list → caps 功能取 cached、brand 取 probed、should_save 依變動
void test_resolve_probe_fail_uses_cache();     // probed_ok=false, has_cached → cached, should_save=false
void test_resolve_no_probe_no_cache_all_enabled(); // → all_enabled(), should_save=false
void test_resolve_new_probe_saves();           // !has_cached → should_save=true
```

- [ ] **Step 2: 執行確認失敗**

Run: `bash firmware-common/tests/run_tests.sh`
Expected: 編譯失敗，`pack_capabilities_blob` 未定義。

- [ ] **Step 3: 實作 `capability_cache` 與 `board`，Matter app_main 改用**

Matter 的 `run_factory_reset_button_loop` 改成 `taixia::run_factory_reset_button_loop([] { esp_matter::factory_reset(); });`。`board.cpp` 的 log tag 用 `"taixia.board"`。

- [ ] **Step 4: 測試與建置**

Run: `bash firmware-common/tests/run_tests.sh && (cd matter-firmware && idf.py build)`
Expected: 三行 PASSED；建置成功。

- [ ] **Step 5: Commit**

```bash
git add -A firmware-common matter-firmware
git commit -m "refactor: share capability cache and board helpers via taixia_core"
```

---

### Task 4: `http_ota` 與 Matter 解耦並搬進 core

**Files:**
- Move: `matter-firmware/main/http_ota.{h,cpp}` → `firmware-common/taixia_core/`
- Modify: `firmware-common/taixia_core/http_ota.{h,cpp}`, `matter-firmware/main/app_main.cpp`, `matter-firmware/main/matter_ac_bridge.{h,cpp}`（新增 diag 輸出函式）

**Interfaces:**
- Produces:
  ```cpp
  // 寫入 /status JSON 的額外欄位（不含外層大括號，前面自帶逗號），回傳寫入長度；失敗回 -1。
  using StatusExtraFn = int (*)(char *buf, size_t len, void *ctx);
  esp_err_t start_http_ota_server(const TaiXiaUart *uart, StatusExtraFn extra = nullptr, void *ctx = nullptr);
  void schedule_ota_rollback_confirm();  // 不變
  ```
  Matter 端：`int MatterAcBridge::write_status_json(char *buf, size_t len) const;`

- [ ] **Step 1: 記錄現行 `/status` 欄位**

在 `http_ota.cpp` 找出目前由 `bdiag` 產生的所有 JSON key 與順序，列在 commit 訊息中；這些 key 之後全部改由 `write_status_json` 產生，字串完全相同。

- [ ] **Step 2: 改介面與實作**

`http_ota.cpp` 移除 `#include "matter_ac_bridge.h"` 與 `g_bridge`；原 `bdiag` 輸出位置改呼叫 `extra(buf, len, ctx)`。Matter app_main 改為 `start_http_ota_server(&g_uart, [](char *b, size_t n, void *c) { return static_cast<const MatterAcBridge *>(c)->write_status_json(b, n); }, &g_bridge);`。`git mv` 兩個檔案到 core，更新兩邊 CMake SRCS。

- [ ] **Step 3: 確認 core 不再依賴 Matter**

Run: `rg -n "matter|chip::|esp_matter" firmware-common`
Expected: 無輸出。

- [ ] **Step 4: 建置**

Run: `cd matter-firmware && idf.py build`
Expected: 成功。（`/status` 實機比對在 Task 8。）

- [ ] **Step 5: Commit**

```bash
git add -A firmware-common matter-firmware
git commit -m "refactor: decouple http_ota from Matter via status extra callback"
```

---

### Task 5: `homekit_mapping` 純函式（TDD）

**Files:**
- Create: `homekit-firmware/main/homekit_mapping.{h,cpp}`, `homekit-firmware/tests/test_homekit_mapping.cpp`
- Modify: `firmware-common/tests/run_tests.sh`（加入此測試，`-I` 同時含 core 與 `homekit-firmware/main`）

**Interfaces:**
- Consumes: `AirConditionerState`、`AirConditionerCapabilities`、`AcMode`、`FanSpeed`（taixia_codec.h）、`percent_setting_action`（sync_policy.h）
- Produces（namespace `taixia::hk`，不 include 任何 HAP 標頭）：
  ```cpp
  enum TargetState : uint8_t { kTargetAuto = 0, kTargetHeat = 1, kTargetCool = 2 };      // HAP 值
  enum CurrentState : uint8_t { kInactive = 0, kIdle = 1, kHeating = 2, kCooling = 3 };
  struct HeaterCoolerView {
    uint8_t active;          // 0/1
    uint8_t current_state;   // CurrentState
    uint8_t target_state;    // TargetState
    float threshold_c;       // Cooling 與 Heating 都回報此值
    uint8_t rotation_pct;    // 0..100
    uint8_t swing;           // 0/1
  };
  struct ValidTargets { bool auto_mode; bool heat; bool cool; };
  ValidTargets valid_target_states(const AirConditionerCapabilities &caps);
  // last_hvac 是最近一次的冷/暖/自動模式，在送風/除濕或關機時決定 target_state
  HeaterCoolerView heater_cooler_view(const AirConditionerState &s, const AirConditionerCapabilities &caps, AcMode last_hvac);
  std::optional<AcMode> target_state_to_mode(uint8_t target, const AirConditionerCapabilities &caps);
  uint8_t fan_speed_to_rotation(FanSpeed f);
  bool swing_uses_vertical(const AirConditionerCapabilities &caps);
  struct ThresholdRange { float min_c; float max_c; float step_c; };
  ThresholdRange threshold_range(const AirConditionerCapabilities &caps);   // {min_temp_c, max_temp_c, 1}
  int16_t clamp_setpoint(float requested_c, const AirConditionerCapabilities &caps);  // 四捨五入後夾到範圍
  enum class Aid : uint16_t { kAc = 2, kModeFanOnly = 3, kModeDry = 4, kHumidity = 5, kOutdoorTemp = 6,
                              kFault = 7, kEco = 8, kBoost = 9, kMildew = 10, kFrostWash = 11, kBeeper = 12 };
  bool accessory_supported(Aid aid, const AirConditionerCapabilities &caps);  // 只看能力；Kconfig 遮罩由 bridge 另外 AND
  uint8_t contact_state_for(const AirConditionerState &s);  // 錯誤碼非 0 → 1（開啟），否則 0
  ```

- [ ] **Step 1: 寫失敗的測試**

```cpp
void test_valid_target_states_full()               // all_enabled → {auto,heat,cool} 全 true
void test_valid_target_states_cool_only_with_auto() // mode_heat=false, mode_auto=true → {true,false,true}
void test_valid_target_states_cool_only()           // mode_heat=false, mode_auto=false → {false,false,true}
void test_target_state_to_mode() {
  auto caps = AirConditionerCapabilities::all_enabled();
  assert(target_state_to_mode(kTargetCool, caps) == AcMode::kCool);
  assert(target_state_to_mode(kTargetHeat, caps) == AcMode::kHeat);
  assert(target_state_to_mode(kTargetAuto, caps) == AcMode::kAuto);
  caps.mode_heat = false;
  assert(!target_state_to_mode(kTargetHeat, caps).has_value());
  assert(!target_state_to_mode(7, caps).has_value());
}
void test_view_power_off()            // power=false → active=0, current=kInactive, target 取自 last_hvac
void test_view_cooling()              // power, kCool, target_temp 26 → active=1, current=kCooling, target=kTargetCool, threshold 26
void test_view_heating()              // kHeat → current=kHeating, target=kTargetHeat
void test_view_auto()                 // kAuto → target=kTargetAuto；current：室溫>設定→kCooling，否則 kHeating；無室溫→kIdle
void test_view_in_dry_is_active_idle()// kDry, last_hvac=kHeat → active=1, current=kIdle, target=kTargetHeat
void test_view_unknown_mode_falls_back_to_cool() // caps 無 heat 但狀態回報 kHeat → target=kTargetCool
void test_rotation_manual_speeds()    // Low→33, Medium→66, High→100
void test_rotation_for_non_manual_speeds_is_50() // kAuto/kQuiet/kFocus/kDiffuse → 50
void test_swing_uses_vertical()       // vertical 有→true；只有 horizontal→false
void test_threshold_range_follows_caps() // min 16 max 32 → {16,32,1}；確認 max > 25
void test_clamp_setpoint()            // 25.6→26；10→16；40→32
void test_accessory_supported()       // kModeDry 跟 mode_dry；kHumidity 跟 indoor_humidity；kOutdoorTemp 跟 outdoor_temp；kFault 跟 error_code；kAc 恆 true
void test_contact_state_for()         // has_error_code && code!=0 → 1；code==0 或 !has → 0
```

- [ ] **Step 2: 執行確認失敗**

Run: `bash firmware-common/tests/run_tests.sh`
Expected: 編譯失敗，`homekit_mapping.h` 不存在。

- [ ] **Step 3: 實作 `homekit_mapping.cpp`**

- [ ] **Step 4: 執行確認通過**

Run: `bash firmware-common/tests/run_tests.sh`
Expected: 四行 PASSED。

- [ ] **Step 5: Commit**

```bash
git add homekit-firmware/main/homekit_mapping.* homekit-firmware/tests firmware-common/tests/run_tests.sh
git commit -m "feat(homekit): add pure HomeKit <-> TaiSEIA mapping with host tests"
```

---

### Task 6: `homekit_ac_bridge` — 配件建立、寫入、同步

**Files:**
- Create: `homekit-firmware/main/homekit_ac_bridge.{h,cpp}`
- Modify: `homekit-firmware/main/Kconfig.projbuild`, `homekit-firmware/main/CMakeLists.txt`

**Interfaces:**
- Consumes: Task 5 全部；`TaiXiaUart` 的 `set_power_and_mode/set_target_temp/set_fan_speed/set_swing_vertical/set_swing_horizontal/set_eco/set_boost/set_mildew_proof/set_frost_wash/set_beeper/request_status_poll`；`mode_switch_next_mode`、`mode_switch_is_on`、`MatterSyncPolicy`、`SetpointDeduplicator`。
- Produces:
  ```cpp
  class HomeKitAcBridge {
   public:
    esp_err_t init(TaiXiaUart *uart, const AirConditionerCapabilities &caps);  // 須在 hap_init 之後、hap_start 之前
    void notify_ac_state(const AirConditionerState &state);                  // 任意 task 呼叫
    int write_status_json(char *buf, size_t len) const;                       // 給 /status
  };
  ```
- Kconfig 遮罩（預設皆 y）：`TAIXIA_HK_MODE_FAN_ONLY`、`TAIXIA_HK_MODE_DRY`、`TAIXIA_HK_INDOOR_HUMIDITY`、`TAIXIA_HK_OUTDOOR_TEMP`、`TAIXIA_HK_FAULT`、`TAIXIA_HK_ECO`、`TAIXIA_HK_BOOST`、`TAIXIA_HK_MILDEW_PROOF`、`TAIXIA_HK_FROST_WASH`、`TAIXIA_HK_BEEPER`。

- [ ] **Step 1: 建立配件**

每個配件：`hap_add_bridged_accessory(acc, static_cast<uint16_t>(aid))`，建立條件 `accessory_supported(aid, caps) && Kconfig 遮罩`。冷氣 HeaterCooler 的 TargetHeaterCoolerState 以 `valid_target_states` 設定 valid values；Cooling 與 HeatingThreshold 都以 `threshold_range(caps)` 設 constraints；SwingMode 依 `swing_uses_vertical`；RotationSpeed step 設 1。另把「已建立 aid 集合」算成 bitmask 存 NVS 命名空間 `taixia_hk` key `aid_mask`，與上次不同時呼叫 Task 1 確認的 config number 更新 API。

- [ ] **Step 2: 寫入處理**

HAP write callback 中，對每個寫入呼叫 `sync_policy_.on_matter_write(now_ms)` 並更新 expected power/mode（同 `MatterAcBridge::set_expected_power_mode` 的作法）：
- Active 0 → `set_power_and_mode(false, current_mode)`；Active 1 → `set_power_and_mode(true, last_hvac_)`
- TargetHeaterCoolerState → `target_state_to_mode`，有值才送 `set_power_and_mode(true, mode)`
- Cooling/HeatingThreshold → `clamp_setpoint`，經 `setpoint_dedup_.should_send` 才 `set_target_temp`；Auto 模式時兩個門檻都可能被寫入，依去重只送一次
- RotationSpeed → `percent_setting_action`：kPowerOff 關機、Low/Medium/High 對應 `FanSpeed`，冷氣關機時同時以送風開機（同 Matter `handle_fan_speed`）
- SwingMode → `swing_uses_vertical` 決定呼叫哪個 setter
- 送風／除濕 Switch → `mode_switch_next_mode(on, power, mode, target)`
- 其餘 Switch → 對應 setter
寫入一律回 `HAP_STATUS_SUCCESS`；UART 指令失敗以 log 記錄，下次同步會把實際狀態推回。

- [ ] **Step 3: 狀態同步**

`notify_ac_state`：`!state.valid` 直接 return；在 settle 視窗內（`defer_ms > 0`）以 esp_timer one-shot 延後；否則以 `heater_cooler_view` 等函式算出所有值，與上次推送值比較後只對改變的特徵值呼叫 `hap_char_update_val`（`take_force_full()` 為 true 時全部推送）。冷氣處於 cool/heat/auto 時更新 `last_hvac_`。所有成員狀態以單一 FreeRTOS mutex 保護（HAP callback 與 UART task、timer 都會進入）。

- [ ] **Step 4: 建置**

Run: `cd homekit-firmware && idf.py build`
Expected: 成功（實際行為在 Task 8 驗證）。

- [ ] **Step 5: Commit**

```bash
git add homekit-firmware/main
git commit -m "feat(homekit): add HomeKit AC bridge with fixed aids and two-way sync"
```

---

### Task 7: HomeKit app_main 完整化

**Files:**
- Modify: `homekit-firmware/main/app_main.cpp`, `homekit-firmware/main/CMakeLists.txt`（REQUIRES `taixia_core`）, `homekit-firmware/CMakeLists.txt`（`EXTRA_COMPONENT_DIRS` 加 `../firmware-common`）

**Interfaces:**
- Consumes: Task 3（`load/save/erase_cached_capabilities`、`resolve_capabilities`、`apply_supermini_wifi_fixes`、`run_factory_reset_button_loop`）、Task 4（`start_http_ota_server`、`schedule_ota_rollback_confirm`）、Task 6（`HomeKitAcBridge`）。

- [ ] **Step 1: 啟動順序**

`nvs_flash_init` → Wi-Fi STA（`WIFI_STORAGE_RAM`，SSID/密碼取自 Kconfig，事件中呼叫 `apply_supermini_wifi_fixes`，斷線自動重連）→ `g_uart.probe_capabilities(5000, probed)` + `resolve_capabilities` + 需要時 `save_cached_capabilities` → `g_uart.set_capabilities` → `hap_init` → `g_bridge.init` → setup code / id / 印出 payload → `hap_start()` → `g_uart.start(...)` → 主 task 進入 `run_factory_reset_button_loop`。

- [ ] **Step 2: OTA 與確認條件**

`std::atomic<bool> g_has_ip, g_hap_started`；任一變 true 時檢查兩者皆 true 才呼叫 `schedule_ota_rollback_confirm()` 與（只啟動一次）`start_http_ota_server(&g_uart, extra_fn, &g_bridge)`。

- [ ] **Step 3: BOOT 鍵重置**

callback：`hap_reset_pairings()`（或 Task 1 確認的等效 API）＋ `erase_cached_capabilities()` ＋ `esp_restart()`。不得呼叫 `nvs_flash_erase()`。

- [ ] **Step 4: 建置與大小**

Run: `cd homekit-firmware && idf.py build && idf.py size`
Expected: 成功；app 大小 < `0x1E0000`（1,966,080 bytes），把實際值記在 commit 訊息。

- [ ] **Step 5: Commit**

```bash
git add homekit-firmware
git commit -m "feat(homekit): wire Wi-Fi, capability probe, HAP start, OTA and reset button"
```

---

### Task 8: 實機驗證與文件（需要使用者）

**Files:**
- Modify: `homekit-firmware/README.md`, `README.md`（根目錄）, `matter-firmware/README.md`（若互刷說明需要）

- [ ] **Step 1: Matter 版回歸**

USB 燒錄重構後的 Matter 版（不清 NVS）。Expected：原配件不需重配、所有磁磚可操作；`curl http://<ip>/status` 的 key 與 Task 4 Step 1 記錄的一致。

- [ ] **Step 2: HomeKit 版功能**

`curl -X POST http://<ip>/ota -H "X-OTA-Token: ..." --data-binary @homekit-firmware/build/taixia-homekit.bin`（從 Matter 版 OTA 過去）。Expected：開機日誌在第一次輪詢前沒有任何 UART 寫入或特徵值更新；家庭 App 配對成功；逐項檢查：開關、冷／暖／自動（冷專機需看到自動）、送風／除濕切換時冷氣磁磚顯示 Idle、溫度 26–32°C 在暖氣模式可設、風速三段與自動風速顯示 50%、擺風、各 Switch、濕度、室外溫度、異常感測器；30 秒後日誌出現 `OTA firmware confirmed valid`。

- [ ] **Step 3: 回滾與互刷**

(a) 以錯誤的 Wi-Fi 密碼建一版 HomeKit 韌體 OTA 上去 → 預期重開後自動回滾到前一版。(b) HomeKit → Matter OTA 刷回 → 原 Matter 配件不需重配即恢復。(c) HomeKit 版長按 BOOT 5 秒 → HomeKit 配對清除，再刷回 Matter 時 Matter 配對仍在。

- [ ] **Step 4: 文件**

`homekit-firmware/README.md`：建置（submodule init、patch 套用）、Kconfig 必填項（Wi-Fi、設定碼）、配對、配件對應表（aid、名稱、服務）、OTA、BOOT 重置範圍、與 Matter 版互刷說明。根 README：兩版差異比較與如何選擇。

- [ ] **Step 5: Commit**

```bash
git add README.md homekit-firmware/README.md matter-firmware/README.md
git commit -m "docs(homekit): document HomeKit firmware build, pairing and Matter interop"
```
