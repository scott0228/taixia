# 日立冷氣 ESPHome(TaiSEIA)改裝筆記

> 整理日期:2026-08-20
> 目標:用 ESPHome + [taixia 元件](https://github.com/tsunglung/taixia) 把日立分離式冷氣接進 Home Assistant(本地控制,不走雲端)。

---

## 1. 原理概述

台灣日立的變頻冷氣(有支援雲端功能的機型)在室內機電控盒上有一個
**TaiSEIA 智慧家電通訊埠**(4-pin,JST PAP-04V 插座),原廠拿來插
SPX-WFG02 / RC-W05XE 雲端模組。通訊協定是 TaiSEIA(UART 9600bps、5V 邏輯)。

taixia 是 ESPHome 的外部元件,實作了 TaiSEIA 協定──把任何 ESP 開發板
接上這個埠,就能取代原廠雲端模組,變成本地的 Home Assistant 裝置。

**事前確認**:冷氣必須有這個 4-pin 埠(通常在室內機面板內)。倉庫
`examples/Hitachi/airconditioner/` 已驗證的機型:RAS-22NK1、RA-28HV1、
RAS-28HQK、RAS-36NJP、RAD-36NT、RAD-63NK、RAD-71NJP、RAD-71NP 等。

---

## 2. 日立 TaiSEIA 埠腳位

接頭:**JST PA 系列,2.0mm 間距,4-pin,帶卡扣**(插座 PAP-04V,對接膠殼 PAP-04V-S)。

```
        日立室內機 TaiSEIA 埠(JST PAP-04V)
        ┌──────┬──────┬──────┬──────┐
        │  1   │  2   │  3   │  4   │
        │  5V  │ GND  │  Rx  │  Tx  │
        └──────┴──────┴──────┴──────┘
           │      │      │      │
           │      │      │      └─ 冷氣送出資料(5V 邏輯)→ 接 ESP 的 RX(要降壓!)
           │      │      └──────── 冷氣接收資料 ← 接 ESP 的 TX(3.3V 可直推)
           │      └─────────────── 共地
           └────────────────────── 5V 電源輸出(可直接供電給開發板)
```

⚠️ **Rx/Tx 是以「冷氣的視角」定義的**(pin3 是冷氣的收、pin4 是冷氣的發)。
如果插上後完全沒有回應,先對調 TX/RX 再試,不會損壞。
第一次接線前建議用三用電表確認 pin1=5V、pin2=GND,避免接頭方向搞反。

---

## 3. 為什麼要降壓(電平轉換)

- 冷氣端是 **5V TTL 邏輯**;ESP32 全家族(含 C3、S3)和 RP2040 的 GPIO
  **不耐 5V**(datasheet 絕對最大 ≈ 3.6V),必須降壓。
- **例外:ESP8266 很可能真的耐 5V**——Espressif CEO 曾公開聲明
  「供電 3.3V 時 I/O 耐 5V」,且有實測佐證(5.5V 灌入 GPIO 輸入電流僅
  ~3.5µA,I/O pad 沒有接 VDD 的箝位二極體):
  <https://ba0sh1.com/2016/08/03/is-esp8266-io-really-5v-tolerant/>
  但這從未寫進 datasheet,走 ESP8266 方案要不要省電阻自行取捨;
  本筆記的接線圖仍保守地加上降壓。
- 只有「冷氣 Tx → ESP RX」這一條需要降壓;
  「ESP TX → 冷氣 Rx」3.3V 高電平已超過 5V TTL 門檻(~2V),直接接即可。

---

## 4. 接線圖解(以 ESP32-C3 SuperMini 為例)

### 方案 A:電平轉換模組(免焊,推薦)

用 4 通道雙向電平轉換模組(BSS138 / TXS0108E 皆可),全部杜邦線對插:

```
  日立冷氣                     電平轉換模組                ESP32-C3 SuperMini
 PAP-04 埠                 (BSS138 四通道)
┌─────────────┐          ┌──────────────────┐          ┌──────────────────┐
│ Pin1  5V ───┼────┬─────┤ HV            LV ├──────────┤ 3V3              │
│ Pin2  GND ──┼──┬─┼─────┤ GND(HV)  GND(LV) ├──────────┤ GND              │
│ Pin4  Tx ───┼──┼─┼─────┤ HV1          LV1 ├──────────┤ GPIO20 (RX)      │
│ Pin3  Rx ───┼──┼─┼─────┤ HV2          LV2 ├──────────┤ GPIO21 (TX)      │
└─────────────┘  │ │     └──────────────────┘          │                  │
                 │ └───────────────────────────────────┤ 5V   (供電輸入)  │
                 └─────────────────────────────────────┤ GND              │
                                                       └──────────────────┘
```

重點:
- 模組 **HV 側**接冷氣的 5V/GND,**LV 側**接 C3 的 3V3/GND(兩側都要接電源和地)。
- 冷氣 pin1 的 5V 同時拉一條到 C3 的 `5V` 腳供電(板上穩壓會轉 3.3V),不需要 USB。

### 方案 B:分壓電阻(最省料,要焊兩個點)

只處理「冷氣 Tx → ESP RX」這一條,其餘直連:

```
  日立冷氣                                      ESP32-C3 SuperMini
┌─────────────┐                               ┌──────────────────┐
│ Pin1  5V ───┼───────────────────────────────┤ 5V               │
│ Pin2  GND ──┼─────────────────┬─────────────┤ GND              │
│ Pin3  Rx ───┼─────────────────┼─────────────┤ GPIO21 (TX)      │
│ Pin4  Tx ───┼──[ 1kΩ ]──┬─────┼─────────────┤ GPIO20 (RX)      │
└─────────────┘           │     │             └──────────────────┘
                       [ 2kΩ ]  │
                          │     │
                          └─────┘ (接地)

  分壓結果:5V × 2k/(1k+2k) ≈ 3.3V ✓
  (手邊沒有 2kΩ 可用 2.2kΩ:5V × 2.2/3.2 ≈ 3.4V,一樣安全)
```

### 其他板子的腳位對照

| 板子 | TX(→冷氣 pin3) | RX(←冷氣 pin4,經降壓) | 供電 | 備註 |
|------|------------------|--------------------------|------|------|
| ESP32-C3 SuperMini | GPIO21 | GPIO20 | 5V 腳 | 記得 `output_power: 5dB` + `power_save_mode: none`(天線缺陷,見常見雷點) |
| M5Stack Atom Lite | GPIO26(Grove) | GPIO32(Grove) | Grove 5V | 範例最多、最省事 |
| NodeMCU V2(ESP8266) | D8 / GPIO15 | D7 / GPIO13 | VIN | 用 UART0 swap 腳位,避開 CP2102 干擾 |
| Wemos D1 Mini(ESP8266) | TX / GPIO1 | RX / GPIO3 | 5V 腳 | `logger: baud_rate: 0` 必須 |

---

## 5. ESPHome 設定(ESP32-C3 SuperMini)

```yaml
substitutions:
  devicename: hitachi-ac
  upper_devicename: "Hitachi AC"

esphome:
  name: $devicename
  friendly_name: ${upper_devicename}

external_components:
  - source:
      type: local
      path: components   # 用 repo 內的元件(含 UART 逾時等修正,見 §9),不要直接拉 github master
    components: [ taixia ]

esp32:
  board: esp32-c3-devkitm-1
  variant: esp32c3

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password
  output_power: 5dB     # SuperMini 天線 TX 失真,降功率解決(8.5dB 實測仍丟包 10-50%,5dB 後 0%)
  power_save_mode: none # ESP32 預設 LIGHT 省電會壓抑 mDNS 廣播 → HA 探索不到、ping 數百 ms
  ap:
    password: "admin1234"

logger:
  hardware_uart: USB_SERIAL_JTAG   # C3 日誌走 USB,不佔 GPIO21/20,可保留;ESP8266 才需要 baud_rate: 0

api:
ota:
  - platform: esphome

uart:
  id: uart_taixia
  tx_pin: GPIO21
  rx_pin: GPIO20
  baud_rate: 9600
#  debug:              # 首次除錯時打開,確認有收到冷氣封包後關掉
#    direction: BOTH

taixia:
  sa_id: 1

# taixia 元件必須搭配 binary_sensor / number / switch,缺一編譯會失敗
binary_sensor:
  - platform: status
    name: "Status"

number:
  - platform: taixia
    type: airconditioner
    off_timer:
      name: "Off Timer"
    on_timer:
      name: "On Timer"

switch:
  - platform: taixia
    type: airconditioner
    power:
      name: "Power Switch"

climate:
  - platform: taixia
    name: ${upper_devicename}
    supported_modes: [COOL, HEAT, DRY, FAN_ONLY]
    supported_fan_modes: [LOW, MEDIUM, HIGH, AUTO]

sensor:
  - platform: taixia
    type: airconditioner
    temperature_indoor:
      name: ${upper_devicename} Indoor Temperature

text_sensor:
  - platform: taixia
    brand:
      name: ${upper_devicename} Brand
    model:
      name: ${upper_devicename} Model
```

`climate:` 區塊的完整選項(擺風、省電模式等)請對照
`examples/Hitachi/airconditioner/` 內你機型的 yaml。

---

## 6. 安裝步驟

1. **桌上先燒錄**:SuperMini 用 USB-C 接電腦(C3 原生 USB,直接燒),
   `esphome run hitachi-ac.yaml`,確認能連上 Wi-Fi、出現在 HA。
2. **測試 Wi-Fi 品質**:拿到冷氣安裝位置附近用 USB 供電測試連線穩定度
   (室內機是金屬殼,收訊會打折)。
3. **斷電**:關掉冷氣的電源斷路器(拆面板會碰到市電,務必斷電)。
4. **接線**:拆前面板 → 找到 4-pin TaiSEIA 埠 → 插上做好的線。
5. **固定**:模組用熱縮套/小盒子包好塞面板內,避免碰到電路板。
6. **上電驗證**:HA 裡應看到 climate 實體;開 `uart.debug` 可確認封包往來。
7. 之後改設定都走 OTA,不用再拆。

---

## 7. 購物清單

### 蝦皮(台灣現貨)— C3 免焊方案,約 $270

| 零件 | 商品 | 價格 | 連結 |
|------|------|------|------|
| 開發板 | 【造物人】ESP32-C3 SuperMini(選**已焊排針**版) | $39 起 | <https://shopee.tw/product/899779/43305501428> |
| 電平轉換 | 【樂意創客官方店】Logic Level Converter 4路 3.3V/5V | $38 | <https://shopee.tw/product/139069730/2515105734> |
| 日立接頭線 | Pico 模組賣場的「(材料)僅日立接頭排線」(PAP-04V-S 已壓好、另端鍍錫) | $150 | <https://shopee.tw/product/125932670/42611140394> |
| 熱縮套管 | 【飛兒】熱縮套 各尺寸 | $10 | <https://shopee.tw/product/2938579/577591652> |
| 電阻(走方案 B 才要) | [創客市集] 色環電阻 1/4W,選 1K+2.2K | $1/2支,最低買5件 | <https://shopee.tw/product/8191378/533396075> |

Atom Lite 方案替代零件:
- M5Stack Atom Lite:jmaker 或 iCShop(蝦皮 C008)約 $220
- Grove 轉杜邦線:【臺灣物聯】Seeed 5條 $180 <https://shopee.tw/product/10207300/75447449>
- JST PA 散膠殼+端子(要自壓):$52 <https://shopee.tw/product/1144223261/57609984714>

### 淘寶(集運,約 ¥90)

| 零件 | 價格 | 連結 |
|------|------|------|
| M5Stack ATOM Lite(官方企業店) | ¥49.9 | <https://item.taobao.com/item.htm?id=611064238273> |
| Grove2Dupont 轉接線(官方) | ¥25.9 | <https://item.taobao.com/item.htm?id=677752509434> |
| **PAP-04V-S 轉杜邦成品線**(信樂電子,選 4P) | ¥9.27 | <https://item.taobao.com/item.htm?id=1071096043627> |
| 金屬膜電阻 1/4W(1K、2K 各一包) | ¥2-4/包 | <https://detail.tmall.com/item.htm?id=736325016369> |
| 熱縮管套裝 | ¥2.8 起 | <https://detail.tmall.com/item.htm?id=679602379907> |

---

## 8. 懶人方案比較(不想 DIY 的話)

| 方案 | 價格 | DIY 程度 | 控制方式 | 備註 |
|------|------|----------|----------|------|
| **Pico W 成品模組**(蝦皮訂製) | $699 | 零(插上即用) | HA 本地(ESPHome) | <https://shopee.tw/product/125932670/42611140394>;下單前問:韌體 yaml/API key 會不會給、5V 電平怎麼處理 |
| **日立原廠 RC-W05XE** | $1,050 | 零 | 原廠 App(雲端);HA 走 JciHitachi 整合 | <https://shopee.tw/product/13782766/2002494698>;需確認機型相容 |
| **ULTRON 奧創控制器** | $529 | 零(用原廠 App)/ 高(刷 ESPHome) | 自家 App+Google;刷機後 HA 本地 | <https://shopee.tw/product/1452820225/44958446749>;倉庫有 `climate-ultron.yaml` |
| **自組 C3 SuperMini** | ~$270 | 低(免焊) | HA 本地 | 本文件主角 |
| **自組 Atom Lite** | ~$400 | 中(要焊線) | HA 本地 | 倉庫範例最多的板子 |
| **原廠模組自刷 ESPHome** | 0(用現有 RC-W04XE/W05XE) | 高(拆模組、UART 刷機) | HA 本地 | 晶片 Realtek RTL8720CM(LibreTiny);見下方說明 |
| **Pharaoh 代刷(ESPHome/Matter 版)** | NT$499/顆+運費 | 低(寄模組) | HA 本地 或 Apple Home(Matter) | <https://pharaoh-iot.com>;不提供技術支援 |

### 原廠 Wi-Fi 模組直接刷 ESPHome(免加板子)

日立原廠模組 **RC-W04XE / RC-W05XE** 的晶片是 **Realtek RTL8720CM**(AmebaZ2),ESPHome 透過 LibreTiny 可直接跑(`rtl87xx`,board `generic-rtl8720cm-4mb-1712k`)。基本版原始碼:<https://github.com/pharaoh-iot/hitachi-esphome>(LGPL-2.1)。

- 已測:RA-40HR(RC-W04XE)、RAS-50NJP1(RC-W05XE)、除濕機 RD-240HH / RD-360HH1 / RD-18FC。
- 需要:USB-TTL ×2(一片 3.3V 訊號、一片 5V 供電)、330Ω 電阻(J15 進下載模式)、[ltchiptool](https://github.com/libretiny-eu/ltchiptool);接線見該 repo 的 `wiring-rc-w04xe.svg`。
- ⚠️ **0x1000~0x3FFF 是每顆模組自己的系統資料,寫入時一定要保留。** 原廠韌體請自行備份。
- 優點:原廠天線,沒有 SuperMini 的 TX 失真問題;不用另外接線。
- 代價:失去原廠保固、原廠 App 不能再用。

### 想用 Apple Home / Matter?

| 做法 | 要改韌體 | 備註 |
|------|----------|------|
| **HA HomeKit Bridge**(推薦,DIY 版) | 否 | HA 內建整合,`climate` 會對應成 Apple Home 冷暖氣機;建議用 accessory mode。HA 要常開 |
| **HA → Matter 橋接** | 否 | [Home-Assistant-Matter-Hub](https://github.com/t0bst4r/home-assistant-matter-hub) 或 Matterbridge,可給 Google/Alexa/SmartThings |
| **Pharaoh Matter 版代刷** | 是(原廠模組) | Matter over Wi-Fi(2.4GHz)、未經 CSA 認證(Apple Home 顯示「未認證配件」)、已測 Apple Home/Alexa;Matter 版原始碼未公開 |
| ESPHome 原生 Matter | — | 截至 2026-12 官方未支援;第三方 esphome-matter 仍是實驗版,且沒有 climate 對應 |
| ESPHome 原生 HomeKit([HAP-ESPHome](https://github.com/rednblkx/HAP-ESPHome)) | 是 | 只支援 light/lock/switch/sensor/fan,**不支援 climate**,冷氣不適用 |

遠端控制與自動化都需要家庭中樞(HomePod / Apple TV)。

---

## 9. 常見雷點

- **沒回應** → pin3/pin4(TX/RX)對調再試;確認 `baud_rate: 9600`、`logger: baud_rate: 0`。
- **開機就重開/不穩** → 檢查 5V 供電接對腳(要接 5V/VIN,不是 3V3);SuperMini 加 `output_power: 5dB`。
- **HA 探索不到/ping 延遲數百 ms** → ESP32 預設 Wi-Fi 省電(LIGHT)會壓抑 mDNS 廣播,加 `power_save_mode: none`。
- **RSSI 好(-50~-60dB)但丟包嚴重** → SuperMini 天線缺陷是「發射失真」:板子收得到、AP 收不好,把 `output_power` 一路往下調(實測 8.5dB 不夠,5dB 丟包歸零)。
- **ESP8266 (NodeMCU) 通訊時好時壞** → 沒插 USB 時 CP2102 拖累 RX 線,改用 D7/D8(UART0 swap)。
- **接頭插不進去** → 買錯系列了:日立是 JST **PA**(2.0mm 帶卡扣),不是 PH(2.0mm 無扣)也不是 XH(2.5mm)。
- **拔接頭** → 先按住卡扣再拔,不要硬拉。
- **log 一直出現 `command timeout`、連續下指令冷氣沒反應** → 原版 taixia 等回應是用「迴圈次數」計時,晶片太快時不到 1ms 就判逾時,下一個指令緊接送出被冷氣丟掉。本 repo 的 `components/taixia` 已移植 [pharaoh-iot/hitachi-esphome](https://github.com/pharaoh-iot/hitachi-esphome) 的修正(改用 `millis()` 真的等,最多 300ms),yaml 必須用 local `components/` 才吃得到。舊的繞法是 `taixia: response_time: 50000`(每個指令固定卡 50ms),套用修正後可逐步調低。
- **binary_sensor 狀態在 HA 不更新** → 同上修正:原版先寫 `this->state` 再 publish,新版 ESPHome 判定「沒變」不通知 HA。
- **冷氣關掉節電/快速後,HA 卡片 preset 還停在 ECO/BOOST** → 同上修正:收到完整狀態時先把 preset 重設為 NONE。

---

## 10. 參考資源

- taixia 專案(本 repo):<https://github.com/tsunglung/taixia>
  - 機型範例:`examples/Hitachi/airconditioner/`
  - C3 範例:`examples/Hitachi/dehumidifier/dehumidifier-luatOS-c3.yaml`
- Pharaoh 日立原廠模組刷 ESPHome(RTL8720CM,含 taixia 修正):<https://github.com/pharaoh-iot/hitachi-esphome>
- xangin 的 TaiSEIA ESPHome 範例:<https://github.com/xangin/TaiSEIA_ESPhome_samples>
- 勝勝的部落格(RD-160HH 除濕機改裝實戰):<https://blog.gnehs.net/esphome-hitachi-dehumidifier/>
- FB 社團「台灣ESP32愛玩」:TaiSEIA 相關討論很多
- HA 雲端整合(搭配原廠模組):JciHitachi(HACS)
