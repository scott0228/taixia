#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

namespace taixia {

class TaiXiaUart;

// Starts the lightweight LAN HTTP server exposing:
//   GET  /            - Embedded Traditional Chinese web control & status UI
//   GET  /status      - JSON diagnostics (firmware version, partition, heap, RSSI, AC snapshot, optional extra diag fields)
//   GET  /api/info    - Device name & optional pairing metadata for the web UI
//   GET  /api/history - Recent indoor/outdoor temperature & humidity samples
//   POST /api/cmd     - Local AC control endpoint (query or form-urlencoded parameters).
//                       Requires header "X-TaiXia-UI: 1": a custom header cannot be sent
//                       cross-site without a CORS preflight (which this server never
//                       grants), so other web pages cannot drive the AC (CSRF).
//   POST /ota         - Streaming OTA update requiring header "X-OTA-Token"
//
// Optional product-specific fields for the "diag" object of /status.
// Contract: writes a fragment that begins with a comma (e.g. `,"bridge_cb_count":3,...`),
// has no outer braces, and is NUL-terminated. Returns bytes written (excluding the NUL),
// or -1 on error/truncation. On -1 the core logs a warning and omits the fragment.
// The core provides a 320-byte buffer. A nullptr StatusExtraFn inserts nothing.
using StatusExtraFn = int (*)(char *buf, size_t len, void *ctx);

// Optional metadata displayed in the web UI (strings are copied on start).
struct WebUiInfo {
  const char *device_name = nullptr;
  const char *pairing_label = nullptr;
  const char *setup_code = nullptr;
  const char *setup_payload = nullptr;
  // When set and it returns false (e.g. the accessory is already paired), /api/info
  // withholds setup_code and setup_payload. nullptr means always expose them.
  bool (*pairing_open)() = nullptr;
};

esp_err_t start_http_ota_server(TaiXiaUart *uart, StatusExtraFn extra = nullptr,
                                void *ctx = nullptr, const WebUiInfo *ui = nullptr);

// If the running OTA image is in ESP_OTA_IMG_PENDING_VERIFY state, schedules a one-shot
// timer (CONFIG_TAIXIA_OTA_CONFIRM_DELAY_SEC) to confirm it valid and cancel rollback.
void schedule_ota_rollback_confirm();

// If the running image is ESP_OTA_IMG_PENDING_VERIFY, starts a one-shot timer; when it fires and
// the image is still not confirmed (schedule_ota_rollback_confirm() did not run), logs and calls
// esp_restart() so the bootloader rolls back. Confirming makes the timer a no-op. Call at boot.
void schedule_unconfirmed_ota_reboot(uint32_t timeout_sec);

}  // namespace taixia
