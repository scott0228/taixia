#pragma once

#include "esp_err.h"

namespace taixia {

class MatterAcBridge;
class TaiXiaUart;

// Starts the lightweight LAN HTTP server exposing:
//   GET  /status  - JSON diagnostics (firmware version, partition, heap, RSSI, AC snapshot)
//   POST /ota     - Streaming OTA update requiring header "X-OTA-Token"
esp_err_t start_http_ota_server(const TaiXiaUart *uart, const MatterAcBridge *bridge = nullptr);

// If the running OTA image is in ESP_OTA_IMG_PENDING_VERIFY state, schedules a one-shot
// timer (CONFIG_TAIXIA_OTA_CONFIRM_DELAY_SEC) to confirm it valid and cancel rollback.
void schedule_ota_rollback_confirm();

}  // namespace taixia
