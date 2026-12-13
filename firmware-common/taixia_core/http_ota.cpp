#include "http_ota.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "sdkconfig.h"
#include "taixia_uart.h"
#include "telemetry_history.h"
#include "time_sync.h"
#include "web_ui_assets.h"

namespace taixia {

namespace {

constexpr const char *kTag = "taixia.ota";
constexpr size_t kOtaChunkSize = 4096;
constexpr int kMaxConsecutiveRecvTimeouts = 3;
constexpr const char *kDefaultOtaToken = "taixia-ota-change-me";

std::mutex g_ota_mutex;
httpd_handle_t g_server = nullptr;
TaiXiaUart *g_uart = nullptr;
StatusExtraFn g_status_extra = nullptr;
void *g_status_extra_ctx = nullptr;
esp_timer_handle_t g_confirm_timer = nullptr;
bool g_confirm_scheduled = false;
esp_timer_handle_t g_reboot_timer = nullptr;
esp_timer_handle_t g_unconfirmed_timer = nullptr;
esp_timer_handle_t g_web_poll_timer = nullptr;
bool g_reboot_scheduled = false;

char g_ui_device_name[64] = {};
char g_ui_pairing_label[64] = {};
char g_ui_setup_code[32] = {};
char g_ui_setup_payload[64] = {};
bool (*g_ui_pairing_open)() = nullptr;

const char *mode_to_str(AcMode mode) {
  switch (mode) {
    case AcMode::kCool:
      return "cool";
    case AcMode::kDry:
      return "dry";
    case AcMode::kFanOnly:
      return "fan_only";
    case AcMode::kAuto:
      return "auto";
    case AcMode::kHeat:
      return "heat";
  }
  return "unknown";
}

const char *fan_speed_to_str(FanSpeed speed) {
  switch (speed) {
    case FanSpeed::kAuto:
      return "auto";
    case FanSpeed::kQuiet:
      return "quiet";
    case FanSpeed::kLow:
      return "low";
    case FanSpeed::kMedium:
      return "medium";
    case FanSpeed::kHigh:
      return "high";
    case FanSpeed::kFocus:
      return "focus";
    case FanSpeed::kDiffuse:
      return "diffuse";
  }
  return "unknown";
}

void sanitize_json_str(const char *src, char *dst, size_t dst_size) {
  if (!dst || dst_size == 0) {
    return;
  }
  size_t out = 0;
  for (size_t i = 0; src && src[i] != '\0' && out + 1 < dst_size; ++i) {
    const unsigned char ch = static_cast<unsigned char>(src[i]);
    if (ch >= 0x20 && ch <= 0x7E && ch != '"' && ch != '\\') {
      dst[out++] = static_cast<char>(ch);
    }
  }
  dst[out] = '\0';
}

// Preserves UTF-8 multibyte sequences while stripping control chars and JSON delimiters.
void sanitize_json_utf8(const char *src, char *dst, size_t dst_size) {
  if (!dst || dst_size == 0) {
    return;
  }
  size_t out = 0;
  for (size_t i = 0; src && src[i] != '\0' && out + 1 < dst_size; ++i) {
    const unsigned char ch = static_cast<unsigned char>(src[i]);
    if (ch >= 0x20 && ch != '"' && ch != '\\' && ch != 0x7F) {
      dst[out++] = static_cast<char>(ch);
    }
  }
  dst[out] = '\0';
}

void web_poll_timer_cb(void *) {
  if (g_uart) {
    g_uart->request_status_poll();
  }
}

void schedule_web_status_poll() {
  std::lock_guard<std::mutex> lock(g_ota_mutex);
  if (!g_web_poll_timer) {
    esp_timer_create_args_t args{};
    args.callback = web_poll_timer_cb;
    args.name = "web_cmd_poll";
    if (esp_timer_create(&args, &g_web_poll_timer) != ESP_OK) {
      g_web_poll_timer = nullptr;
      return;
    }
  }
  esp_timer_stop(g_web_poll_timer);
  esp_timer_start_once(g_web_poll_timer, 1500ULL * 1000ULL);
}

bool constant_time_eq(const char *a, size_t a_len, const char *b, size_t b_len) {
  uint8_t diff = (a_len != b_len) ? 1 : 0;
  for (size_t i = 0; i < b_len; ++i) {
    const uint8_t ca = (i < a_len) ? static_cast<uint8_t>(a[i]) : 0;
    diff |= static_cast<uint8_t>(ca ^ static_cast<uint8_t>(b[i]));
  }
  return diff == 0;
}

void reboot_timer_cb(void *) {
  ESP_LOGI(kTag, "Rebooting into new OTA partition...");
  esp_restart();
}

void confirm_timer_cb(void *) {
  esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
  if (err == ESP_OK) {
    ESP_LOGI(kTag, "OTA firmware confirmed valid; rollback cancelled.");
  } else {
    ESP_LOGW(kTag, "esp_ota_mark_app_valid_cancel_rollback returned: %s", esp_err_to_name(err));
  }
}

bool running_image_pending_verify() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  return running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

void unconfirmed_timer_cb(void *) {
  if (running_image_pending_verify()) {
    ESP_LOGE(kTag, "OTA image still unconfirmed; rebooting so the bootloader rolls back");
    esp_restart();
  }
}

esp_err_t status_get_handler(httpd_req_t *req) {
  const esp_app_desc_t *desc = esp_app_get_description();
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
  if (running) {
    esp_ota_get_state_partition(running, &ota_state);
  }

  wifi_ap_record_t ap_info{};
  int rssi = 0;
  if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
    rssi = ap_info.rssi;
  }

  AirConditionerState st{};
  AirConditionerCapabilities caps{};
  TaiXiaUart::Diag udiag{};
  uint32_t age_ms = 0;
  if (g_uart) {
    st = g_uart->get_state(&age_ms);
    caps = g_uart->get_capabilities();
    udiag = g_uart->get_diag();
  }

  // Optional product-specific fields, inserted inside the "diag" object.
  char extra[320] = "";
  if (g_status_extra) {
    const int en = g_status_extra(extra, sizeof(extra), g_status_extra_ctx);
    if (en < 0 || static_cast<size_t>(en) >= sizeof(extra)) {
      ESP_LOGW(kTag, "status extra callback failed (%d); omitting", en);
      extra[0] = '\0';
    }
  }

  char last_tx_hex[24] = "";
  if (udiag.has_last_tx) {
    std::snprintf(last_tx_hex, sizeof(last_tx_hex), "%02X %02X %02X %02X %02X %02X",
                  udiag.last_tx[0], udiag.last_tx[1], udiag.last_tx[2], udiag.last_tx[3],
                  udiag.last_tx[4], udiag.last_tx[5]);
  }

  char brand_safe[24];
  char model_safe[24];
  sanitize_json_str(caps.brand, brand_safe, sizeof(brand_safe));
  sanitize_json_str(caps.model, model_safe, sizeof(model_safe));

  char indoor_temp_str[16];
  char indoor_humidity_str[16];
  char outdoor_temp_str[16];
  char error_code_str[16];
  char swing_h_level_str[16];
  if (st.has_indoor_temp) {
    std::snprintf(indoor_temp_str, sizeof(indoor_temp_str), "%d", static_cast<int>(st.indoor_temp_c));
  } else {
    std::strcpy(indoor_temp_str, "null");
  }
  if (st.has_indoor_humidity) {
    std::snprintf(indoor_humidity_str, sizeof(indoor_humidity_str), "%u",
                  static_cast<unsigned>(st.indoor_humidity));
  } else {
    std::strcpy(indoor_humidity_str, "null");
  }
  if (st.has_outdoor_temp) {
    std::snprintf(outdoor_temp_str, sizeof(outdoor_temp_str), "%d",
                  static_cast<int>(st.outdoor_temp_c));
  } else {
    std::strcpy(outdoor_temp_str, "null");
  }
  if (st.has_error_code) {
    std::snprintf(error_code_str, sizeof(error_code_str), "%u",
                  static_cast<unsigned>(st.error_code));
  } else {
    std::strcpy(error_code_str, "null");
  }
  if (st.has_swing_horizontal_level) {
    std::snprintf(swing_h_level_str, sizeof(swing_h_level_str), "%u",
                  static_cast<unsigned>(st.swing_horizontal_level));
  } else {
    std::strcpy(swing_h_level_str, "null");
  }

  char resp[1792];
  const int n = std::snprintf(
      resp, sizeof(resp),
      "{\"version\":\"%s\",\"date\":\"%s\",\"time\":\"%s\","
      "\"partition\":\"%s\",\"pending_verify\":%s,"
      "\"free_heap\":%lu,\"min_free_heap\":%lu,\"wifi_rssi\":%d,"
      "\"diag\":{\"tx_ok\":%lu,\"tx_timeout\":%lu,\"last_tx\":\"%s\",\"last_tx_acked\":%s,"
      "\"time_synced\":%s,\"history_n\":%u,\"uart_stack_free\":%lu%s},"
      "\"capabilities\":{\"detected\":%s,\"from_service_list\":%s,"
      "\"brand\":\"%s\",\"model\":\"%s\",\"temp_range\":[%d,%d],"
      "\"modes\":{\"cool\":%s,\"dry\":%s,\"fan_only\":%s,\"auto\":%s,\"heat\":%s},"
      "\"swing_v\":%s,\"swing_h\":%s,\"fan_mask\":%u,\"humidity\":%s,\"outdoor\":%s,"
      "\"eco\":%s,\"boost\":%s,\"mildew\":%s,\"frost_wash\":%s,\"beeper\":%s,"
      "\"services_hex\":\"%s\"},"
      "\"ac\":{\"valid\":%s,\"age_ms\":%lu,\"power\":%s,\"mode\":\"%s\",\"fan_speed\":\"%s\","
      "\"target_temp\":%d,\"indoor_temp\":%s,\"indoor_humidity\":%s,\"outdoor_temp\":%s,"
      "\"error_code\":%s,\"swing_v\":%s,\"swing_h\":%s,\"swing_h_level\":%s,\"eco\":%s,\"boost\":%s,"
      "\"mildew\":%s,\"frost_wash\":%s,\"beeper\":%s}}\n",
      desc ? desc->version : "unknown",
      desc ? desc->date : "",
      desc ? desc->time : "",
      running ? running->label : "unknown",
      (ota_state == ESP_OTA_IMG_PENDING_VERIFY) ? "true" : "false",
      static_cast<unsigned long>(esp_get_free_heap_size()),
      static_cast<unsigned long>(esp_get_minimum_free_heap_size()),
      rssi,
      static_cast<unsigned long>(udiag.tx_ok),
      static_cast<unsigned long>(udiag.tx_timeout),
      last_tx_hex,
      udiag.last_tx_acked ? "true" : "false",
      time_is_synced() ? "true" : "false",
      static_cast<unsigned>(g_uart ? g_uart->history_count() : 0),
      static_cast<unsigned long>(g_uart ? g_uart->task_stack_free() : 0),
      extra,
      caps.detected ? "true" : "false",
      caps.from_service_list ? "true" : "false",
      brand_safe,
      model_safe,
      static_cast<int>(caps.min_temp_c),
      static_cast<int>(caps.max_temp_c),
      caps.mode_cool ? "true" : "false",
      caps.mode_dry ? "true" : "false",
      caps.mode_fan_only ? "true" : "false",
      caps.mode_auto ? "true" : "false",
      caps.mode_heat ? "true" : "false",
      caps.swing_vertical ? "true" : "false",
      caps.swing_horizontal ? "true" : "false",
      static_cast<unsigned>(caps.fan_speed ? caps.fan_speed_mask : 0),
      caps.indoor_humidity ? "true" : "false",
      caps.outdoor_temp ? "true" : "false",
      caps.eco ? "true" : "false",
      caps.boost ? "true" : "false",
      caps.mildew_proof ? "true" : "false",
      caps.frost_wash ? "true" : "false",
      caps.beeper ? "true" : "false",
      caps.services_hex,
      st.valid ? "true" : "false",
      static_cast<unsigned long>(age_ms),
      st.power ? "true" : "false",
      mode_to_str(st.mode),
      fan_speed_to_str(st.fan_speed),
      static_cast<int>(st.target_temp_c),
      indoor_temp_str,
      indoor_humidity_str,
      outdoor_temp_str,
      error_code_str,
      st.swing_vertical ? "true" : "false",
      st.swing_horizontal ? "true" : "false",
      swing_h_level_str,
      st.eco ? "true" : "false",
      st.boost ? "true" : "false",
      st.mildew_proof ? "true" : "false",
      st.frost_wash ? "true" : "false",
      st.beeper ? "true" : "false");

  if (n < 0 || static_cast<size_t>(n) >= sizeof(resp)) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to format status");
    return ESP_FAIL;
  }

  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
}

esp_err_t index_get_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  return httpd_resp_send(req, kWebUiHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t info_get_handler(httpd_req_t *req) {
  char name_s[64], label_s[64], code_s[32] = "", payload_s[64] = "";
  bool (*pairing_open)() = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_ota_mutex);
    pairing_open = g_ui_pairing_open;
  }
  // Never leak the setup code once paired: anyone on the LAN can reach this endpoint.
  const bool expose_pairing = !pairing_open || pairing_open();
  {
    std::lock_guard<std::mutex> lock(g_ota_mutex);
    sanitize_json_utf8(g_ui_device_name, name_s, sizeof(name_s));
    sanitize_json_utf8(g_ui_pairing_label, label_s, sizeof(label_s));
    if (expose_pairing) {
      sanitize_json_str(g_ui_setup_code, code_s, sizeof(code_s));
      sanitize_json_str(g_ui_setup_payload, payload_s, sizeof(payload_s));
    }
  }
  char resp[320];
  const int n = std::snprintf(
      resp, sizeof(resp),
      "{\"device_name\":\"%s\",\"pairing_label\":\"%s\",\"setup_code\":\"%s\",\"setup_payload\":\"%s\"}\n",
      name_s, label_s, code_s, payload_s);
  if (n < 0 || static_cast<size_t>(n) >= sizeof(resp)) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to format info");
    return ESP_FAIL;
  }
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
}

// Batches small writes into ~512-byte HTTP chunks (one chunk per value is far too slow
// for a 7-day history of ~6000 values).
class ChunkWriter {
 public:
  explicit ChunkWriter(httpd_req_t *req) : req_(req) {}
  bool put(const char *s) {
    const size_t n = std::strlen(s);
    if (len_ + n >= sizeof(buf_) && !flush()) return false;
    if (n >= sizeof(buf_)) return httpd_resp_send_chunk(req_, s, n) == ESP_OK;
    std::memcpy(buf_ + len_, s, n);
    len_ += n;
    return true;
  }
  bool flush() {
    if (len_ == 0) return true;
    const bool ok = httpd_resp_send_chunk(req_, buf_, len_) == ESP_OK;
    len_ = 0;
    return ok;
  }

 private:
  httpd_req_t *req_;
  char buf_[512];
  size_t len_ = 0;
};

bool write_history_series(ChunkWriter &w, const TelemetryHistory::Sample *samples, size_t n,
                          uint8_t flag, int series) {
  char buf[16];
  for (size_t i = 0; i < n; ++i) {
    const char *sep = (i == 0) ? "" : ",";
    if ((samples[i].flags & flag) == 0) {
      std::snprintf(buf, sizeof(buf), "%snull", sep);
    } else if (series == 0) {
      std::snprintf(buf, sizeof(buf), "%s%d", sep, static_cast<int>(samples[i].indoor_temp));
    } else if (series == 1) {
      std::snprintf(buf, sizeof(buf), "%s%u", sep, static_cast<unsigned>(samples[i].indoor_humidity));
    } else {
      std::snprintf(buf, sizeof(buf), "%s%d", sep, static_cast<int>(samples[i].outdoor_temp));
    }
    if (!w.put(buf)) return false;
  }
  return true;
}

esp_err_t history_get_handler(httpd_req_t *req) {
  // ~8 KB: too big for the httpd task stack, so borrow it from the heap per request.
  std::unique_ptr<TelemetryHistory::Sample[]> samples(
      new (std::nothrow) TelemetryHistory::Sample[TelemetryHistory::kCapacity]);
  if (!samples) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_send(req, "Out of memory", HTTPD_RESP_USE_STRLEN);
  }
  uint32_t step_s = TelemetryHistory::kDefaultIntervalMs / 1000u;
  const size_t n =
      g_uart ? g_uart->get_history(samples.get(), TelemetryHistory::kCapacity, &step_s) : 0;

  httpd_resp_set_type(req, "application/json");
  char head[64];
  std::snprintf(head, sizeof(head), "{\"step_s\":%lu,\"cap\":%u,\"t\":[",
                static_cast<unsigned long>(step_s), static_cast<unsigned>(TelemetryHistory::kCapacity));
  ChunkWriter w(req);
  const bool ok = w.put(head) &&
                  write_history_series(w, samples.get(), n, TelemetryHistory::kFlagIndoorTemp, 0) &&
                  w.put("],\"h\":[") &&
                  write_history_series(w, samples.get(), n, TelemetryHistory::kFlagIndoorHumidity, 1) &&
                  w.put("],\"o\":[") &&
                  write_history_series(w, samples.get(), n, TelemetryHistory::kFlagOutdoorTemp, 2) &&
                  w.put("]}\n") && w.flush();
  if (!ok) {
    httpd_resp_send_chunk(req, nullptr, 0);
    return ESP_FAIL;
  }
  return httpd_resp_send_chunk(req, nullptr, 0);
}

bool parse_int_strict(const char *s, int &out) {
  if (!s || s[0] == '\0') return false;
  char *end = nullptr;
  const long v = std::strtol(s, &end, 10);
  if (end == s || *end != '\0') return false;
  out = static_cast<int>(v);
  return true;
}

esp_err_t cmd_post_handler(httpd_req_t *req) {
  // CSRF guard: see http_ota.h. A plain cross-site <form> POST cannot carry this header.
  if (httpd_req_get_hdr_value_len(req, "X-TaiXia-UI") == 0) {
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Missing X-TaiXia-UI header");
    return ESP_FAIL;
  }
  if (!g_uart) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART unavailable");
    return ESP_FAIL;
  }

  char params[160] = {};
  if (httpd_req_get_url_query_len(req) > 0) {
    if (httpd_req_get_url_query_str(req, params, sizeof(params)) != ESP_OK) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Query too long");
      return ESP_FAIL;
    }
  } else if (req->content_len > 0) {
    if (static_cast<size_t>(req->content_len) >= sizeof(params)) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too long");
      return ESP_FAIL;
    }
    const int r = httpd_req_recv(req, params, static_cast<size_t>(req->content_len));
    if (r <= 0) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to read body");
      return ESP_FAIL;
    }
    params[r] = '\0';
  }

  const AirConditionerState cur = g_uart->get_state();
  const AirConditionerCapabilities caps = g_uart->get_capabilities();
  char val[24] = {};
  bool handled = false;
  bool ok = true;

  auto get_bool = [&](const char *key, bool &out) -> bool {
    if (httpd_query_key_value(params, key, val, sizeof(val)) != ESP_OK) return false;
    if (std::strcmp(val, "1") == 0 || std::strcmp(val, "true") == 0) {
      out = true;
      return true;
    }
    if (std::strcmp(val, "0") == 0 || std::strcmp(val, "false") == 0) {
      out = false;
      return true;
    }
    return false;
  };

  bool flag = false;
  if (get_bool("power", flag)) {
    handled = true;
    ok = ok && g_uart->set_power_and_mode(flag, cur.mode);
  }
  if (httpd_query_key_value(params, "mode", val, sizeof(val)) == ESP_OK) {
    AcMode m = AcMode::kCool;
    bool valid_mode = true;
    if (std::strcmp(val, "cool") == 0 && caps.mode_cool) m = AcMode::kCool;
    else if (std::strcmp(val, "dry") == 0 && caps.mode_dry) m = AcMode::kDry;
    else if (std::strcmp(val, "fan_only") == 0 && caps.mode_fan_only) m = AcMode::kFanOnly;
    else if (std::strcmp(val, "auto") == 0 && caps.mode_auto) m = AcMode::kAuto;
    else if (std::strcmp(val, "heat") == 0 && caps.mode_heat) m = AcMode::kHeat;
    else valid_mode = false;
    if (!valid_mode) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unsupported mode");
      return ESP_FAIL;
    }
    handled = true;
    ok = ok && g_uart->set_power_and_mode(true, m);
  }
  if (httpd_query_key_value(params, "temp", val, sizeof(val)) == ESP_OK) {
    int t = 0;
    if (!parse_int_strict(val, t)) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid temp");
      return ESP_FAIL;
    }
    if (t < caps.min_temp_c) t = caps.min_temp_c;
    if (t > caps.max_temp_c) t = caps.max_temp_c;
    handled = true;
    ok = ok && g_uart->set_target_temp(static_cast<int16_t>(t));
  }
  if (httpd_query_key_value(params, "fan", val, sizeof(val)) == ESP_OK) {
    FanSpeed f = FanSpeed::kAuto;
    bool valid_fan = true;
    if (std::strcmp(val, "auto") == 0) f = FanSpeed::kAuto;
    else if (std::strcmp(val, "quiet") == 0) f = FanSpeed::kQuiet;
    else if (std::strcmp(val, "low") == 0) f = FanSpeed::kLow;
    else if (std::strcmp(val, "medium") == 0) f = FanSpeed::kMedium;
    else if (std::strcmp(val, "high") == 0) f = FanSpeed::kHigh;
    else if (std::strcmp(val, "focus") == 0) f = FanSpeed::kFocus;
    else if (std::strcmp(val, "diffuse") == 0) f = FanSpeed::kDiffuse;
    else valid_fan = false;
    if (!valid_fan || !caps.supports_fan_speed(f)) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unsupported fan speed");
      return ESP_FAIL;
    }
    handled = true;
    ok = ok && g_uart->set_fan_speed(f);
  }
  // Reject features the AC did not advertise instead of silently writing them.
  auto unsupported = [&](const char *what) {
    char msg[48];
    std::snprintf(msg, sizeof(msg), "Unsupported: %s", what);
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, msg);
    return ESP_FAIL;
  };
  if (get_bool("swing_v", flag)) {
    if (!caps.swing_vertical) return unsupported("swing_v");
    handled = true;
    ok = ok && g_uart->set_swing_vertical(flag);
  }
  if (get_bool("swing_h", flag)) {
    if (!caps.swing_horizontal) return unsupported("swing_h");
    handled = true;
    ok = ok && g_uart->set_swing_horizontal(flag);
  }
  if (httpd_query_key_value(params, "swing_h_level", val, sizeof(val)) == ESP_OK) {
    int lv = 0;
    if (!parse_int_strict(val, lv) || lv < 0 || lv > 5) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid swing_h_level");
      return ESP_FAIL;
    }
    if (!caps.swing_horizontal) return unsupported("swing_h_level");
    handled = true;
    ok = ok && g_uart->set_swing_horizontal_level(static_cast<uint8_t>(lv));
  }
  if (get_bool("eco", flag)) {
    if (!caps.eco) return unsupported("eco");
    handled = true;
    ok = ok && g_uart->set_eco(flag);
  }
  if (get_bool("boost", flag)) {
    if (!caps.boost) return unsupported("boost");
    handled = true;
    ok = ok && g_uart->set_boost(flag);
  }
  if (get_bool("mildew", flag)) {
    if (!caps.mildew_proof) return unsupported("mildew");
    handled = true;
    ok = ok && g_uart->set_mildew_proof(flag);
  }
  if (get_bool("frost_wash", flag)) {
    if (!caps.frost_wash) return unsupported("frost_wash");
    handled = true;
    ok = ok && g_uart->set_frost_wash(flag);
  }
  if (get_bool("beeper", flag)) {
    if (!caps.beeper) return unsupported("beeper");
    handled = true;
    ok = ok && g_uart->set_beeper(flag);
  }

  if (!handled) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "No valid command parameter");
    return ESP_FAIL;
  }
  if (!ok) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Command queue full");
    return ESP_FAIL;
  }
  schedule_web_status_poll();
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, "{\"status\":\"ok\"}\n", HTTPD_RESP_USE_STRLEN);
}

esp_err_t ota_post_handler(httpd_req_t *req) {
  const char *expected = CONFIG_TAIXIA_OTA_TOKEN;
  const size_t expected_len = std::strlen(expected);
  if (expected_len == 0) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA token not configured");
    return ESP_FAIL;
  }

  const size_t hdr_len = httpd_req_get_hdr_value_len(req, "X-OTA-Token");
  if (hdr_len == 0 || hdr_len > 128) {
    httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Missing or invalid X-OTA-Token");
    return ESP_FAIL;
  }

  char token_buf[130] = {};
  if (httpd_req_get_hdr_value_str(req, "X-OTA-Token", token_buf, sizeof(token_buf)) != ESP_OK ||
      !constant_time_eq(token_buf, hdr_len, expected, expected_len)) {
    httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Unauthorized");
    return ESP_FAIL;
  }

  {
    std::lock_guard<std::mutex> lock(g_ota_mutex);
    if (g_reboot_scheduled) {
      httpd_resp_set_status(req, "409 Conflict");
      httpd_resp_set_type(req, "application/json");
      httpd_resp_send(req, "{\"error\":\"OTA reboot already pending\"}\n", HTTPD_RESP_USE_STRLEN);
      return ESP_FAIL;
    }
  }

  if (req->content_len <= 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty firmware body");
    return ESP_FAIL;
  }

  const esp_partition_t *update_part = esp_ota_get_next_update_partition(nullptr);
  if (!update_part) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No target OTA partition");
    return ESP_FAIL;
  }

  if (static_cast<size_t>(req->content_len) > update_part->size) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Firmware exceeds OTA partition size");
    return ESP_FAIL;
  }

  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kOtaChunkSize]);
  if (!buf) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    return ESP_FAIL;
  }

  esp_ota_handle_t ota_handle = 0;
  esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_ota_begin failed: %s", esp_err_to_name(err));
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "esp_ota_begin failed");
    return ESP_FAIL;
  }

  ESP_LOGI(kTag, "Starting HTTP OTA (%d bytes) -> partition %s",
           req->content_len, update_part->label);

  int remaining = req->content_len;
  int consecutive_timeouts = 0;
  while (remaining > 0) {
    const size_t to_read = (static_cast<size_t>(remaining) < kOtaChunkSize)
                               ? static_cast<size_t>(remaining)
                               : kOtaChunkSize;
    const int received = httpd_req_recv(req, reinterpret_cast<char *>(buf.get()), to_read);
    if (received == HTTPD_SOCK_ERR_TIMEOUT) {
      if (++consecutive_timeouts >= kMaxConsecutiveRecvTimeouts) {
        ESP_LOGE(kTag, "HTTP OTA receive timed out (%d consecutive timeouts, remaining=%d)",
                 consecutive_timeouts, remaining);
        esp_ota_abort(ota_handle);
        httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "Receive timeout");
        return ESP_FAIL;
      }
      continue;
    }
    if (received <= 0) {
      ESP_LOGE(kTag, "HTTP OTA receive failed (ret=%d, remaining=%d)", received, remaining);
      esp_ota_abort(ota_handle);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Receive error");
      return ESP_FAIL;
    }

    consecutive_timeouts = 0;
    err = esp_ota_write(ota_handle, buf.get(), static_cast<size_t>(received));
    if (err != ESP_OK) {
      ESP_LOGE(kTag, "esp_ota_write failed: %s", esp_err_to_name(err));
      esp_ota_abort(ota_handle);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Flash write error");
      return ESP_FAIL;
    }
    remaining -= received;
  }

  buf.reset();

  err = esp_ota_end(ota_handle);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_ota_end failed: %s", esp_err_to_name(err));
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Firmware image verification failed");
    return ESP_FAIL;
  }

  err = esp_ota_set_boot_partition(update_part);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to switch boot partition");
    return ESP_FAIL;
  }

  // Keep the trend history across the reboot into the new image.
  if (g_uart) {
    g_uart->save_history_now();
  }

  bool reboot_armed = false;
  {
    std::lock_guard<std::mutex> lock(g_ota_mutex);
    if (!g_reboot_timer) {
      esp_timer_create_args_t args{};
      args.callback = reboot_timer_cb;
      args.name = "ota_reboot";
      esp_err_t timer_err = esp_timer_create(&args, &g_reboot_timer);
      if (timer_err != ESP_OK) {
        ESP_LOGE(kTag, "esp_timer_create(ota_reboot) failed: %s", esp_err_to_name(timer_err));
      }
    }
    if (g_reboot_timer) {
      esp_err_t start_err = esp_timer_start_once(g_reboot_timer, 1000 * 1000ULL);
      if (start_err == ESP_OK) {
        g_reboot_scheduled = true;
        reboot_armed = true;
      } else {
        ESP_LOGE(kTag, "esp_timer_start_once(ota_reboot) failed: %s", esp_err_to_name(start_err));
      }
    }
  }

  char resp[128];
  const int n = std::snprintf(resp, sizeof(resp),
                              "{\"status\":\"ok\",\"next_partition\":\"%s\",\"rebooting\":%s}\n",
                              update_part->label, reboot_armed ? "true" : "false");
  httpd_resp_set_type(req, "application/json");
  if (n > 0 && static_cast<size_t>(n) < sizeof(resp)) {
    httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
  } else {
    httpd_resp_send(req,
                    reboot_armed ? "{\"status\":\"ok\",\"rebooting\":true}\n"
                                 : "{\"status\":\"ok\",\"rebooting\":false}\n",
                    HTTPD_RESP_USE_STRLEN);
  }
  return ESP_OK;
}

}  // namespace

esp_err_t start_http_ota_server(TaiXiaUart *uart, StatusExtraFn extra, void *ctx,
                                const WebUiInfo *ui) {
  std::lock_guard<std::mutex> lock(g_ota_mutex);
  if (g_server) {
    return ESP_OK;
  }
  g_uart = uart;
  g_status_extra = extra;
  g_status_extra_ctx = ctx;

  g_ui_device_name[0] = '\0';
  g_ui_pairing_label[0] = '\0';
  g_ui_setup_code[0] = '\0';
  g_ui_setup_payload[0] = '\0';
  g_ui_pairing_open = ui ? ui->pairing_open : nullptr;
  if (ui) {
    if (ui->device_name) std::snprintf(g_ui_device_name, sizeof(g_ui_device_name), "%s", ui->device_name);
    if (ui->pairing_label) std::snprintf(g_ui_pairing_label, sizeof(g_ui_pairing_label), "%s", ui->pairing_label);
    if (ui->setup_code) std::snprintf(g_ui_setup_code, sizeof(g_ui_setup_code), "%s", ui->setup_code);
    if (ui->setup_payload) std::snprintf(g_ui_setup_payload, sizeof(g_ui_setup_payload), "%s", ui->setup_payload);
  }

  if (std::strcmp(CONFIG_TAIXIA_OTA_TOKEN, kDefaultOtaToken) == 0) {
    ESP_LOGW(kTag, "Using default X-OTA-Token; change CONFIG_TAIXIA_OTA_TOKEN via menuconfig");
  }

  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = CONFIG_TAIXIA_OTA_HTTP_PORT;
  cfg.max_uri_handlers = 8;
#if defined(CONFIG_LWIP_MAX_SOCKETS) && CONFIG_LWIP_MAX_SOCKETS >= 16
  cfg.max_open_sockets = 4;
#else
  cfg.max_open_sockets = 2;
#endif
  cfg.lru_purge_enable = true;
  cfg.stack_size = 6144;
  cfg.recv_wait_timeout = 15;
  cfg.send_wait_timeout = 15;

  esp_err_t err = httpd_start(&g_server, &cfg);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "httpd_start failed: %s", esp_err_to_name(err));
    g_server = nullptr;
    return err;
  }

  const httpd_uri_t index_uri = {
      .uri = "/",
      .method = HTTP_GET,
      .handler = index_get_handler,
      .user_ctx = nullptr,
  };
  const httpd_uri_t status_uri = {
      .uri = "/status",
      .method = HTTP_GET,
      .handler = status_get_handler,
      .user_ctx = nullptr,
  };
  const httpd_uri_t info_uri = {
      .uri = "/api/info",
      .method = HTTP_GET,
      .handler = info_get_handler,
      .user_ctx = nullptr,
  };
  const httpd_uri_t history_uri = {
      .uri = "/api/history",
      .method = HTTP_GET,
      .handler = history_get_handler,
      .user_ctx = nullptr,
  };
  const httpd_uri_t cmd_uri = {
      .uri = "/api/cmd",
      .method = HTTP_POST,
      .handler = cmd_post_handler,
      .user_ctx = nullptr,
  };
  const httpd_uri_t ota_uri = {
      .uri = "/ota",
      .method = HTTP_POST,
      .handler = ota_post_handler,
      .user_ctx = nullptr,
  };

  httpd_register_uri_handler(g_server, &index_uri);
  httpd_register_uri_handler(g_server, &status_uri);
  httpd_register_uri_handler(g_server, &info_uri);
  httpd_register_uri_handler(g_server, &history_uri);
  httpd_register_uri_handler(g_server, &cmd_uri);
  httpd_register_uri_handler(g_server, &ota_uri);

  ESP_LOGI(kTag, "HTTP web/OTA server started on port %d (/, /status, /api/*, /ota)",
           CONFIG_TAIXIA_OTA_HTTP_PORT);
  return ESP_OK;
}

void schedule_ota_rollback_confirm() {
  std::lock_guard<std::mutex> lock(g_ota_mutex);
  if (g_confirm_scheduled) {
    return;
  }
  const esp_partition_t *running = esp_ota_get_running_partition();
  if (!running) {
    return;
  }
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  if (esp_ota_get_state_partition(running, &state) != ESP_OK ||
      state != ESP_OTA_IMG_PENDING_VERIFY) {
    return;
  }

  ESP_LOGI(kTag, "New OTA image pending verify; will confirm after %d s",
           CONFIG_TAIXIA_OTA_CONFIRM_DELAY_SEC);
  if (!g_confirm_timer) {
    esp_timer_create_args_t args{};
    args.callback = confirm_timer_cb;
    args.name = "ota_confirm";
    if (esp_timer_create(&args, &g_confirm_timer) != ESP_OK) {
      return;
    }
  }
  if (esp_timer_start_once(
          g_confirm_timer,
          static_cast<uint64_t>(CONFIG_TAIXIA_OTA_CONFIRM_DELAY_SEC) * 1000000ULL) == ESP_OK) {
    g_confirm_scheduled = true;
  }
}

void schedule_unconfirmed_ota_reboot(uint32_t timeout_sec) {
  std::lock_guard<std::mutex> lock(g_ota_mutex);
  if (g_unconfirmed_timer || !running_image_pending_verify()) {
    return;
  }
  esp_timer_create_args_t args{};
  args.callback = unconfirmed_timer_cb;
  args.name = "ota_unconfirmed";
  if (esp_timer_create(&args, &g_unconfirmed_timer) != ESP_OK) {
    g_unconfirmed_timer = nullptr;
    return;
  }
  if (esp_timer_start_once(g_unconfirmed_timer, static_cast<uint64_t>(timeout_sec) * 1000000ULL) != ESP_OK) {
    ESP_LOGE(kTag, "failed to start unconfirmed-OTA reboot timer");
    return;
  }
  ESP_LOGI(kTag, "Pending-verify image: will reboot to roll back if unconfirmed after %u s",
           static_cast<unsigned>(timeout_sec));
}

}  // namespace taixia
