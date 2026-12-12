# ESP32-C3 SuperMini 接線與材料（日立 TaiSEIA 4-pin）

適用於 `matter-firmware/` 的 Matter 原生韌體。韌體建置、配對與 OTA 說明見 [`matter-firmware/README.md`](../matter-firmware/README.md)。

## 接線

冷氣端為 JST PAP-04-V 4-pin 插座（腳位定義見 [根目錄 README](../README.md#uart-port)），以下為 Matter 韌體預設腳位（UART1，可於 `menuconfig` 修改）：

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

## 材料清單（蝦皮台灣現貨，每台冷氣一套）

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

