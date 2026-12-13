#pragma once

#include <cstddef>

#include "esp_err.h"

namespace taixia {

class TaiXiaUart;

// Starts the lightweight LAN HTTP server exposing:
//   GET  /status  - JSON diagnostics (firmware version, partition, heap, RSSI, AC snapshot, optional extra diag fields)
//   POST /ota     - Streaming OTA update requiring header "X-OTA-Token"
//
// Optional product-specific fields for the "diag" object of /status.
// Contract: writes a fragment that begins with a comma (e.g. `,"bridge_cb_count":3,...`),
// has no outer braces, and is NUL-terminated. Returns bytes written (excluding the NUL),
// or -1 on error/truncation. On -1 the core logs a warning and omits the fragment.
// The core provides a 320-byte buffer. A nullptr StatusExtraFn inserts nothing.
using StatusExtraFn = int (*)(char *buf, size_t len, void *ctx);
esp_err_t start_http_ota_server(const TaiXiaUart *uart, StatusExtraFn extra = nullptr,
                                void *ctx = nullptr);

// If the running OTA image is in ESP_OTA_IMG_PENDING_VERIFY state, schedules a one-shot
// timer (CONFIG_TAIXIA_OTA_CONFIRM_DELAY_SEC) to confirm it valid and cancel rollback.
void schedule_ota_rollback_confirm();

}  // namespace taixia
