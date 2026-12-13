ESPHome TaiXia Custom Component


## Special Thank
  ### Thanks for Andrew Wang provide the related hardwares and datasheet.
  ### Thanks for Seven Hong provide Air Conditioners for test and donate $150.
  ### Thanks for Mr. Wang and Mr Huang donate $230 and $200.

## Hardware

ESP32-C3 SuperMini 接線、5V 電平轉換與材料清單：[docs/wiring.md](docs/wiring.md)

### UART Port

Hitachi JST PAP-04-V
|Pin|Meaning|
|---|-------|
|1|5V|
|2|GND|
|3|Rx to aircon or Fan - 5V logic|
|4|Tx from aircon or Fan- 5V logic|

Panasonic 
|Pin|Meaning|
|---|-------|
|1||
|2||
|3||
|4||


## 原生韌體：Matter 版與 HomeKit 版

除了 ESPHome 元件，本 repo 也提供兩個可直接燒在 ESP32-C3 SuperMini 上的原生韌體（兩者共用 `firmware-common/` 的 TaiSEIA 冷氣核心與分區表，可用區網 HTTP OTA 互刷）。擇一燒錄即可：

| | [Matter 版](matter-firmware/README.md) | [HomeKit 版](homekit-firmware/README.md) |
| :--- | :--- | :--- |
| 支援平台 | Apple 家庭、Google Home、Alexa、Home Assistant（Multi-Admin 可同時配對） | 僅 Apple 家庭 |
| 配對方式 | BLE 配對，Wi-Fi 憑證由控制器傳入 | 設定碼／QR Code；Wi-Fi 帳密寫在 Kconfig（無 BLE） |
| 冷氣呈現 | Thermostat + 風扇 + 各模式獨立開關磁磚 | 單一冷氣（HeaterCooler）磁磚，內含冷／暖／自動、風速、擺風；送風／除濕另有開關 |
| 記憶體 | 吃緊（需調校 BLE／Wi-Fi 緩衝） | 預期較寬裕（關閉 BLE，實機數據待補） |
| 更換 Wi-Fi | 重新配對即可 | 修改 Kconfig 後重新燒錄 |
| 區網連接埠 | OTA／`/status` 在 80 | HAP 在 **8080**；OTA／`/status` 在 80 |

如何選擇：

- 家中有 Google Home / Alexa，或需要多個平台同時控制 → **Matter 版**。
- 只用 Apple 家庭、想要單一冷氣磁磚、不想處理 BLE 配對 → **HomeKit 版**。
- 之後想換版本不必接 USB：直接 `POST /ota` 即可，說明見 [HomeKit 版 README](homekit-firmware/README.md#與-matter-版互刷)。

## Installation
Set wifi_ssid and wifi_password in your esphome's secrets.yaml first

1. Place the folder 'taixia' into the components of your esphome configuration folder
2. Create new device with the yaml in this repository
3. Or you can check the example "climate-taiseia.yaml" or "fan-taiseia.yaml"


## Configuration Example

```yaml
logger:
  baud_rate: 0  # Disable UART logger if using UART0 (pins 1,3)

external_components:
  - source: github://tsunglung/taixia
    components: [ taixia ]

uart:
  id: uart_taixia
  tx_pin: GPIO0
  rx_pin: GPIO1
  baud_rate: 9600
  debug:
    direction: BOTH

taixia:
#  max_length: 28   # Option to limit the max length of RX buffer

climate:
  - platform: taixia
    name: My Daikin Climate
    supported_modes:
      - COOL
      - HEAT
      - DRY
      - FAN_ONLY
    supported_fan_modes:
      - LOW
      - MEDIUM
      - HIGH
      - AUTO
    supported_presets:
      - ECO
      - BOOST
      - AWAY
      - SLEEP

switch:
  - platform: taixia
    type: airconditioner
    power:
      name: "${upper_devicename} Power Switch"

sensor:
  - platform: taixia
    type: airconditioner
    temperature_indoor:
      name: My Daikin Inside Temperature
    humidity_indoor:
      name: My Daikin Outside Temperature

number:
  - platform: taixia
    type: airconditioner
    vertical_fan_speed:
      name: "${upper_devicename} Vertical Fan Speed"
    horizontal_fan_speed:
      name: "${upper_devicename} Horizontal Fan Speed"

select:
  - platform: taixia
    type: airconditioner
    fuzzy_mode:
      name: "${upper_devicename} Fuzzy Mode"

text_sensor:
  - platform: taixia
    sa_id:
      name: "${upper_devicename} SA ID"
    brand:
      name: "${upper_devicename} SA Brand"
    model:
      name: "${upper_devicename} SA Model"
    version:
      name: "${upper_devicename} SA Version"
    services:
      name: "${upper_devicename} SA Services"

# Optional additional component.


```
The climate example exported to Home Assistant
<img src="https://github.com/tsunglung/taixia/raw/master/pictures/climate.png">
