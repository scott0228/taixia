#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <esp_app_desc.h>
#include <esp_err.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <hap.h>
#include <hap_apple_servs.h>
#include <mdns.h>
#include <nvs_flash.h>

#include "board.h"
#include "capability_cache.h"
#include "device_identity.h"
#include "fw_revision.h"
#include "homekit_ac_bridge.h"
#include "http_ota.h"
#include "sdkconfig.h"
#include "taixia_uart.h"
#include "time_sync.h"

static_assert(sizeof(CONFIG_TAIXIA_WIFI_SSID) > 1,
              "Wi-Fi SSID is empty: set TaiXia HomeKit -> Wi-Fi SSID in menuconfig (idf.py menuconfig)");
static_assert(sizeof(CONFIG_TAIXIA_HAP_SETUP_CODE) == 11,
              "HomeKit setup code must be 10 characters in xxx-xx-xxx format");
static_assert(sizeof(CONFIG_TAIXIA_HAP_SETUP_ID) == 5,
              "HomeKit setup ID must be exactly 4 alphanumeric characters");

namespace {

constexpr const char *kTag = "taixia.hk";
constexpr uint32_t kCapabilityProbeTimeoutMs = 5000;
// A pending-verify image that never gets confirmed reboots so the bootloader rolls back.
constexpr uint32_t kUnconfirmedOtaRebootSec = 300;
// Default SDK queue depth is 8, smaller than our 18 characteristic slots; size it
// with headroom so a full-state sync never drops EVENT notifications.
constexpr uint8_t kHapMaxEventNotifChars = 24;

taixia::TaiXiaUart g_uart;
taixia::HomeKitAcBridge g_bridge;
std::atomic<bool> g_has_ip{false};
std::atomic<bool> g_hap_started{false};
// Filled before Wi-Fi / HAP starts; lives for the full process lifetime.
taixia::hk::DeviceIdentity g_identity{};
char g_setup_payload[48] = {};

// Called from the IP event and right after hap_start(); acts once both hold.
// start_http_ota_server() is mutex-protected and idempotent, so rollback is
// confirmed only after the status/OTA server is actually listening.
void maybe_mark_ready() {
  if (!g_has_ip.load() || !g_hap_started.load()) {
    return;
  }
  const taixia::WebUiInfo ui = {
      .device_name = g_identity.name,
      .pairing_label = "HomeKit 配對（加入「家庭」App）",
      .setup_code = CONFIG_TAIXIA_HAP_SETUP_CODE,
      .setup_payload = g_setup_payload[0] ? g_setup_payload : nullptr,
      .pairing_open = [] { return hap_get_paired_controller_count() == 0; },
  };
  const esp_err_t err = taixia::start_http_ota_server(
      &g_uart,
      [](char *b, size_t n, void *c) {
        return static_cast<const taixia::HomeKitAcBridge *>(c)->write_status_json(b, n);
      },
      &g_bridge, &ui);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "HTTP OTA server start failed: %s; not confirming OTA, will retry on next IP event",
             esp_err_to_name(err));
    return;
  }
  taixia::schedule_ota_rollback_confirm();
}

void wifi_event_handler(void *, esp_event_base_t base, int32_t id, void *) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    taixia::apply_supermini_wifi_fixes();
    esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
    taixia::apply_supermini_wifi_fixes();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    g_has_ip.store(false);
    ESP_LOGW(kTag, "wifi disconnected, retrying");
    esp_wifi_connect();
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    ESP_LOGI(kTag, "wifi got ip");
    taixia::apply_supermini_wifi_fixes();
    taixia::start_time_sync();
    g_has_ip.store(true);
    maybe_mark_ready();
  }
}

void start_wifi() {
  ESP_ERROR_CHECK(esp_netif_init());
  esp_err_t err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(err);
  }
  esp_netif_t *sta = esp_netif_create_default_wifi_sta();

  uint8_t mac[6] = {};
  ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
  g_identity = taixia::hk::make_device_identity(CONFIG_TAIXIA_BRIDGE_NAME, mac);
  // DHCP hostname, so the router's client list tells the boards apart.
  ESP_ERROR_CHECK(esp_netif_set_hostname(sta, g_identity.hostname));
  ESP_LOGI(kTag, "device name \"%s\", hostname %s, serial %s", g_identity.name, g_identity.hostname,
           g_identity.serial);

  wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
  // Credentials come from Kconfig only; never persist them to flash.
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr));

  wifi_config_t wifi_cfg = {};
  strlcpy(reinterpret_cast<char *>(wifi_cfg.sta.ssid), CONFIG_TAIXIA_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
  strlcpy(reinterpret_cast<char *>(wifi_cfg.sta.password), CONFIG_TAIXIA_WIFI_PASSWORD,
          sizeof(wifi_cfg.sta.password));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
  ESP_ERROR_CHECK(esp_wifi_start());
}

taixia::AirConditionerCapabilities resolve_and_log_capabilities() {
  taixia::AirConditionerCapabilities cached_caps{};
  const bool has_cached = taixia::load_cached_capabilities(cached_caps);
  taixia::AirConditionerCapabilities probed_caps{};
  const bool probed_ok = g_uart.probe_capabilities(kCapabilityProbeTimeoutMs, probed_caps);
  const auto resolution = taixia::resolve_capabilities(probed_ok, probed_caps, has_cached, cached_caps);
  switch (resolution.source) {
    case taixia::CapabilitySource::kKeptCached:
      ESP_LOGI(kTag, "Kept cached 0x00/0x07 AC capabilities over 0x08-only probe");
      break;
    case taixia::CapabilitySource::kCached:
      ESP_LOGI(kTag, "Loaded cached AC capabilities from NVS");
      break;
    case taixia::CapabilitySource::kDefaults:
      ESP_LOGI(kTag, "Using default all-enabled AC capabilities");
      break;
    case taixia::CapabilitySource::kProbed:
      break;
  }
  if (resolution.should_save) {
    taixia::save_cached_capabilities(resolution.caps);
    ESP_LOGI(kTag, "Saved updated AC capabilities to NVS");
  }
  return resolution.caps;
}

int bridge_identify(hap_acc_t *) {
  ESP_LOGI(kTag, "bridge identify");
  return HAP_SUCCESS;
}

[[noreturn]] void fatal_hap(const char *what, int code) {
  ESP_LOGE(kTag, "%s failed (code %d)", what, code);
  abort();
}

void add_bridge_accessory() {
  char fw_rev[16];  // copied by hap_acc_create
  taixia::hk::make_hap_fw_rev(esp_app_get_description()->version, fw_rev, sizeof(fw_rev));
  hap_acc_cfg_t cfg = {};
  cfg.name = g_identity.name;
  cfg.manufacturer = const_cast<char *>("TaiXia");
  cfg.model = const_cast<char *>("TXBridge1");
  cfg.serial_num = g_identity.serial;
  cfg.fw_rev = fw_rev;
  cfg.hw_rev = nullptr;
  cfg.pv = const_cast<char *>("1.1.0");
  cfg.identify_routine = bridge_identify;
  cfg.cid = HAP_CID_BRIDGE;
  hap_acc_t *bridge = hap_acc_create(&cfg);
  if (bridge == nullptr) {
    fatal_hap("hap_acc_create(bridge)", -1);
  }
  hap_add_accessory(bridge);
}

void log_setup_payload() {
  char *payload = esp_hap_get_setup_payload(const_cast<char *>(CONFIG_TAIXIA_HAP_SETUP_CODE),
                                            const_cast<char *>(CONFIG_TAIXIA_HAP_SETUP_ID), false, HAP_CID_BRIDGE);
  if (payload == nullptr) {
    ESP_LOGE(kTag, "failed to build setup payload");
    return;
  }
  std::snprintf(g_setup_payload, sizeof(g_setup_payload), "%s", payload);
  // DIY pairing needs this printed once at boot.
  ESP_LOGI(kTag, "setup payload: %s (code %s)", payload, CONFIG_TAIXIA_HAP_SETUP_CODE);
  free(payload);
}

}  // namespace

extern "C" void app_main() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  taixia::schedule_unconfirmed_ota_reboot(kUnconfirmedOtaRebootSec);
  start_wifi();

  const taixia::AirConditionerCapabilities caps = resolve_and_log_capabilities();
  g_uart.set_capabilities(caps);

  // hap_set_config() must run before hap_init().
  hap_cfg_t hap_cfg{};
  if (hap_get_config(&hap_cfg) == HAP_SUCCESS) {
    hap_cfg.max_event_notif_chars = kHapMaxEventNotifChars;
    int cfg_rc = hap_set_config(&hap_cfg);
    if (cfg_rc != HAP_SUCCESS) fatal_hap("hap_set_config", cfg_rc);
  }

  int rc = hap_init(HAP_TRANSPORT_WIFI);
  if (rc != HAP_SUCCESS) fatal_hap("hap_init", rc);
  add_bridge_accessory();
  err = g_bridge.init(&g_uart, caps, g_identity.mac4);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "bridge init failed: %s", esp_err_to_name(err));
    abort();
  }
  // Seed initial state from the capability probe and bring up the UART command
  // queue before hap_start() so early HomeKit reads/writes see real state.
  const taixia::AirConditionerState initial_state = g_uart.get_state();
  if (initial_state.valid) {
    g_bridge.notify_ac_state(initial_state);
  }
  err = g_uart.start([](const taixia::AirConditionerState &st) { g_bridge.notify_ac_state(st); });
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "uart start failed: %s", esp_err_to_name(err));
    abort();
  }

  hap_set_setup_code(CONFIG_TAIXIA_HAP_SETUP_CODE);
  rc = hap_set_setup_id(CONFIG_TAIXIA_HAP_SETUP_ID);
  if (rc != HAP_SUCCESS) fatal_hap("hap_set_setup_id", rc);
  log_setup_payload();

  rc = hap_start();
  if (rc != HAP_SUCCESS) fatal_hap("hap_start", rc);
  // The SDK hard-codes mDNS hostname "MyHost" inside hap_start(); several boards
  // would then fight over MyHost.local, so override it once mDNS is up.
  err = mdns_hostname_set(g_identity.hostname);
  if (err != ESP_OK) ESP_LOGW(kTag, "mdns_hostname_set failed: %s", esp_err_to_name(err));
  g_bridge.on_hap_started();
  g_hap_started.store(true);
  maybe_mark_ready();

  ESP_LOGI(kTag, "TaiXia HomeKit firmware started (free heap: %lu)",
           static_cast<unsigned long>(esp_get_free_heap_size()));

  taixia::run_factory_reset_button_loop([] {
    ESP_LOGW(kTag, "Erasing capability cache & HomeKit pairings");
    const esp_err_t e = taixia::erase_cached_capabilities();
    if (e != ESP_OK) {
      ESP_LOGE(kTag, "erase capability cache failed: %s", esp_err_to_name(e));
    }
    // Asynchronous; reboots by itself on success. Never switch to hap_reset_homekit_data() or
    // hap_reset_to_factory(): they call esp_wifi_restore() / erase the whole default nvs and
    // would wipe Matter data and other namespaces.
    if (hap_reset_pairings() != HAP_SUCCESS) {
      ESP_LOGE(kTag, "hap_reset_pairings failed, restarting");
      esp_restart();
    }
  });
}
