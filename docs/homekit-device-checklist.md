# HomeKit 韌體實機驗證清單

前置：`source matter-firmware/scripts/env.sh`；以下 `<ip>` 為裝置區網 IP，`<TOKEN>` 為 `CONFIG_TAIXIA_OTA_TOKEN`（預設 `taixia-ota-change-me`）。
請先建好兩個韌體：`(cd matter-firmware && idf.py build)`、`(cd homekit-firmware && idf.py build)`（HomeKit 版需先 menuconfig 設 `TAIXIA_WIFI_SSID` / `TAIXIA_WIFI_PASSWORD`）。

## Step 1：Matter 版回歸（重構後）

- [ ] USB 燒錄 Matter 版，**不清 NVS**（不要 erase-flash）：
  `cd matter-firmware && idf.py -p /dev/cu.usbmodem* flash monitor`
- [ ] 家庭 App：原 Matter 配件**不需重配**即在線，所有磁磚（冷氣、風扇、送風、除濕、自動、感測器、各開關）可操作
- [ ] `curl http://<ip>/status | jq 'keys'`，與重構前（master 上 Matter 版）的 key 清單一致（無 `hk_*` 欄位）
- [ ] 日誌可見 `HTTP OTA server started on port 80 (/status, /ota)`

## Step 2：HomeKit 版功能（從 Matter 版 OTA 過去）

- [ ] 確認 HomeKit 版大小可放入 OTA 分區：`ls -l homekit-firmware/build/taixia-homekit.bin`（須 < 0x1E0000 = 1966080 bytes）
- [ ] OTA：
  `curl -X POST http://<ip>/ota -H "X-OTA-Token: <TOKEN>" --data-binary @homekit-firmware/build/taixia-homekit.bin`
  預期回應 `{"status":"ok",...,"rebooting":true}`
- [ ] 以 USB 接日誌（`idf.py -p /dev/cu.usbmodem* monitor`）觀察開機：
  - [ ] 第一次輪詢前沒有任何 UART 寫入或特徵值更新
  - [ ] 開機日誌沒有 `max_open_sockets`／httpd 相關錯誤（HAP 在 8080、OTA 在 80 都成功啟動）
  - [ ] 出現 `wifi got ip`、`accessories built: aid_mask=0x....`、`setup payload: X-HM://... (code 238-04-195)`
  - [ ] `curl http://<ip>/status | jq` 含 `hk_aid_mask`、`hk_writes`、`hk_last_aid`、`hk_applies`，`pending_verify` 初期為 `true`
- [ ] 確認韌體確認前（開機 30 秒內）`curl http://<ip>/status` 即可回應
- [ ] 家庭 App 加入配件（輸入設定碼或掃 QR），出現「未認證配件」選「仍然加入」，配對成功
- [ ] 逐項檢查（皆需雙向同步：App 操作 → 冷氣動作；遙控器操作 → App 更新）：
  - [ ] 冷氣開／關
  - [ ] 冷／暖／自動（冷專機需能選到「自動」）
  - [ ] 切到送風／除濕時，冷氣磁磚顯示 Idle，對應「送風」「除濕」Switch 顯示開；在冷氣磁磚改模式會切到該模式
  - [ ] 溫度範圍與步進符合偵測到的機型能力
  - [ ] Auto 模式下拖動範圍任一端點：冷氣設定溫度等於被移動的那個把手
  - [ ] 風速三段（低／中／高）；冷氣為自動風速時 RotationSpeed 顯示 50%
  - [ ] 擺風（單軸）
  - [ ] 對已開機的冷氣再按「開」：日誌無新的 UART 指令（Active=1 while on 是 no-op）
  - [ ] 各 Switch：節電、速冷、機體防霉、凍結洗淨、蜂鳴器
  - [ ] 室內濕度、室外溫度、冷氣異常感測器
- [ ] 約 30 秒後日誌出現 `OTA firmware confirmed valid; rollback cancelled.`，且 `curl http://<ip>/status | jq .pending_verify` 為 `false`
- [ ] 檢查 httpd stack 餘量（`http_ota.cpp` 設 `cfg.stack_size = 6144`，程式未記錄 high-water）：
  暫時在 `/status` 與 `/ota` handler 結尾加 `ESP_LOGI("ota", "httpd stack hw=%u", (unsigned)uxTaskGetStackHighWaterMark(NULL));`，
  重新 build 並 OTA；連續呼叫 `/status` 數次、再做一次完整 OTA，確認 high-water（剩餘 bytes）仍有餘裕（建議 > 1024）。驗完還原該暫時修改
- [ ] 記錄 `curl http://<ip>/status | jq '{free_heap,min_free_heap}'` 作為 HomeKit 版 heap 基準，（長時間運轉後）再記錄一次

## Step 3：回滾與互刷

- [ ] (a) 錯誤 Wi-Fi 密碼回滾：
  1. `cd homekit-firmware && idf.py menuconfig`，把 `TAIXIA_WIFI_PASSWORD` 改成錯的，`idf.py build`
  2. `curl -X POST http://<ip>/ota -H "X-OTA-Token: <TOKEN>" --data-binary @homekit-firmware/build/taixia-homekit.bin`
  3. 重開後日誌應不斷出現 `wifi disconnected, retrying`，**不**出現 `OTA firmware confirmed valid`
  4. 不會被確認；開機後 300 秒內仍未確認，裝置會自動重開機（日誌 `OTA image still unconfirmed; rebooting`），由 bootloader 回滾，預期回到前一版（`curl /status | jq .partition` 變回原分區、`.version` 為前一版）
  5. 還原正確密碼，之後的測試用正確版本
- [ ] (b) HomeKit → Matter 刷回：
  `curl -X POST http://<ip>/ota -H "X-OTA-Token: <TOKEN>" --data-binary @matter-firmware/build/taixia-matter.bin`
  - [ ] 原 Matter 配件不需重配即恢復在線、可操作
  - [ ] 家庭 App 可能同時看到兩個橋接器，未運作者顯示「無回應」（預期；可手動移除 HomeKit 那個）
- [ ] (c) BOOT 重置範圍：
  1. 先再 OTA 回 HomeKit 版並確認配對正常
  2. 長按 BOOT（GPIO9）5 秒，日誌出現 `Factory reset button held for 5s`、`Erasing capability cache & HomeKit pairings`，裝置重啟
  3. HomeKit 配對已清除（家庭 App 該配件需移除並可重新配對，日誌重新印出 `setup payload`）
  4. 再 OTA 刷回 Matter 版：原 Matter 配對仍在，**不需重配**

## 收尾

- [ ] 把實測結果（heap、stack high-water、韌體大小、發現的問題）回報給我，補進 homekit-firmware/README.md
