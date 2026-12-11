#include <atomic>
#include <cstdio>
#include <cstring>

#include <app/server/CommissioningWindowManager.h>
#include <app/server/Server.h>
#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_matter.h>
#include <esp_matter_providers.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <platform/CHIPDeviceLayer.h>
#include <platform/ESP32/ConfigurationManagerImpl.h>
#include <platform/internal/GenericDeviceInstanceInfoProvider.h>

#include "http_ota.h"
#include "matter_ac_bridge.h"
#include "sdkconfig.h"
#include "taixia_uart.h"

using namespace esp_matter;

namespace {

constexpr const char *kTag = "taixia.main";
constexpr uint16_t kCommissioningTimeoutSec = 900;  // 15 min, the Matter default window
constexpr uint32_t kCapabilityProbeTimeoutMs = 5000;
constexpr const char *kCapNvsNamespace = "taixia_cap";
constexpr const char *kCapNvsKeyV1 = "caps_v1";
constexpr const char *kCapNvsKeyV2 = "caps_v2";
constexpr uint32_t kCapBlobMagicV1 = 0x54584331u;  // "TXC1"
constexpr uint32_t kCapBlobMagicV2 = 0x54584332u;  // "TXC2"

struct StoredCapabilitiesV1 {
  uint32_t magic;
  uint8_t flags1;
  uint8_t flags2;
  uint8_t flags3;
  uint8_t reserved;
  int16_t min_temp_c;
  int16_t max_temp_c;
};

struct StoredCapabilitiesV2 {
  StoredCapabilitiesV1 base;
  char brand[sizeof(taixia::AirConditionerCapabilities::brand)];
  char model[sizeof(taixia::AirConditionerCapabilities::model)];
};

StoredCapabilitiesV2 pack_capabilities(const taixia::AirConditionerCapabilities &c) {
  StoredCapabilitiesV2 s{};
  s.base.magic = kCapBlobMagicV2;
  s.base.flags1 = (c.detected ? (1u << 0) : 0) | (c.from_service_list ? (1u << 1) : 0) |
                  (c.mode_cool ? (1u << 2) : 0) | (c.mode_dry ? (1u << 3) : 0) |
                  (c.mode_fan_only ? (1u << 4) : 0) | (c.mode_auto ? (1u << 5) : 0) |
                  (c.mode_heat ? (1u << 6) : 0) | (c.fan_speed ? (1u << 7) : 0);
  s.base.flags2 = (c.swing_vertical ? (1u << 0) : 0) | (c.swing_horizontal ? (1u << 1) : 0) |
                  (c.indoor_humidity ? (1u << 2) : 0) | (c.outdoor_temp ? (1u << 3) : 0) |
                  (c.error_code ? (1u << 4) : 0) | (c.eco ? (1u << 5) : 0) |
                  (c.boost ? (1u << 6) : 0) | (c.mildew_proof ? (1u << 7) : 0);
  s.base.flags3 = (c.frost_wash ? (1u << 0) : 0) | (c.beeper ? (1u << 1) : 0);
  s.base.min_temp_c = c.min_temp_c;
  s.base.max_temp_c = c.max_temp_c;
  std::snprintf(s.brand, sizeof(s.brand), "%s", c.brand);
  std::snprintf(s.model, sizeof(s.model), "%s", c.model);
  return s;
}

taixia::AirConditionerCapabilities unpack_capabilities_v1(const StoredCapabilitiesV1 &s) {
  auto c = taixia::AirConditionerCapabilities::empty();
  c.detected = (s.flags1 & (1u << 0)) != 0;
  c.from_service_list = (s.flags1 & (1u << 1)) != 0;
  c.mode_cool = (s.flags1 & (1u << 2)) != 0;
  c.mode_dry = (s.flags1 & (1u << 3)) != 0;
  c.mode_fan_only = (s.flags1 & (1u << 4)) != 0;
  c.mode_auto = (s.flags1 & (1u << 5)) != 0;
  c.mode_heat = (s.flags1 & (1u << 6)) != 0;
  c.fan_speed = (s.flags1 & (1u << 7)) != 0;
  c.swing_vertical = (s.flags2 & (1u << 0)) != 0;
  c.swing_horizontal = (s.flags2 & (1u << 1)) != 0;
  c.indoor_humidity = (s.flags2 & (1u << 2)) != 0;
  c.outdoor_temp = (s.flags2 & (1u << 3)) != 0;
  c.error_code = (s.flags2 & (1u << 4)) != 0;
  c.eco = (s.flags2 & (1u << 5)) != 0;
  c.boost = (s.flags2 & (1u << 6)) != 0;
  c.mildew_proof = (s.flags2 & (1u << 7)) != 0;
  c.frost_wash = (s.flags3 & (1u << 0)) != 0;
  c.beeper = (s.flags3 & (1u << 1)) != 0;
  c.min_temp_c = (s.min_temp_c >= 10 && s.min_temp_c <= 30) ? s.min_temp_c : 16;
  c.max_temp_c = (s.max_temp_c > c.min_temp_c && s.max_temp_c <= 35) ? s.max_temp_c : 32;
  return c;
}

bool load_cached_capabilities(taixia::AirConditionerCapabilities &out) {
  nvs_handle_t h = 0;
  if (nvs_open(kCapNvsNamespace, NVS_READONLY, &h) != ESP_OK) {
    return false;
  }
  StoredCapabilitiesV2 blob2{};
  size_t len2 = sizeof(blob2);
  if (nvs_get_blob(h, kCapNvsKeyV2, &blob2, &len2) == ESP_OK && len2 == sizeof(blob2) &&
      blob2.base.magic == kCapBlobMagicV2) {
    nvs_close(h);
    out = unpack_capabilities_v1(blob2.base);
    blob2.brand[sizeof(blob2.brand) - 1] = '\0';
    blob2.model[sizeof(blob2.model) - 1] = '\0';
    std::memcpy(out.brand, blob2.brand, sizeof(out.brand));
    std::memcpy(out.model, blob2.model, sizeof(out.model));
    return out.detected;
  }
  StoredCapabilitiesV1 blob1{};
  size_t len1 = sizeof(blob1);
  const esp_err_t err = nvs_get_blob(h, kCapNvsKeyV1, &blob1, &len1);
  nvs_close(h);
  if (err != ESP_OK || len1 != sizeof(blob1) || blob1.magic != kCapBlobMagicV1) {
    return false;
  }
  out = unpack_capabilities_v1(blob1);
  return out.detected;
}

void save_cached_capabilities(const taixia::AirConditionerCapabilities &caps) {
  nvs_handle_t h = 0;
  if (nvs_open(kCapNvsNamespace, NVS_READWRITE, &h) != ESP_OK) {
    return;
  }
  const StoredCapabilitiesV2 blob = pack_capabilities(caps);
  if (nvs_set_blob(h, kCapNvsKeyV2, &blob, sizeof(blob)) == ESP_OK) {
    nvs_commit(h);
  }
  nvs_close(h);
}

static_assert(sizeof(CONFIG_TAIXIA_VENDOR_NAME) - 1 <= 32,
              "CONFIG_TAIXIA_VENDOR_NAME exceeds Matter 32-byte limit");
static_assert(sizeof(CONFIG_TAIXIA_PRODUCT_NAME) - 1 <= 32,
              "CONFIG_TAIXIA_PRODUCT_NAME exceeds Matter 32-byte limit");

CHIP_ERROR copy_matter_string(char *buf, size_t buf_size, const char *src) {
  const size_t len = std::strlen(src);
  if (len + 1 > buf_size) {
    return CHIP_ERROR_BUFFER_TOO_SMALL;
  }
  std::memcpy(buf, src, len + 1);
  return CHIP_NO_ERROR;
}

class TaiXiaDeviceInstanceInfoProvider final
    : public chip::DeviceLayer::Internal::GenericDeviceInstanceInfoProvider<
          chip::DeviceLayer::Internal::ESP32Config> {
 public:
  TaiXiaDeviceInstanceInfoProvider()
      : GenericDeviceInstanceInfoProvider(
            chip::DeviceLayer::ConfigurationManagerImpl::GetDefaultInstance()) {}

  CHIP_ERROR GetVendorName(char *buf, size_t buf_size) override {
    return copy_matter_string(buf, buf_size, CONFIG_TAIXIA_VENDOR_NAME);
  }
  CHIP_ERROR GetProductName(char *buf, size_t buf_size) override {
    return copy_matter_string(buf, buf_size, CONFIG_TAIXIA_PRODUCT_NAME);
  }
  CHIP_ERROR GetProductLabel(char *buf, size_t buf_size) override {
    return copy_matter_string(buf, buf_size, CONFIG_TAIXIA_PRODUCT_NAME);
  }
};

taixia::TaiXiaUart g_uart;
taixia::MatterAcBridge g_bridge;
TaiXiaDeviceInstanceInfoProvider g_device_instance_info_provider;
std::atomic<bool> g_has_ipv4{false};
std::atomic<bool> g_matter_started{false};

// Must run on the CHIP thread (accesses Server/FabricTable/CommissioningWindowManager).
void maybe_start_http_ota_on_chip_thread() {
  if (!g_has_ipv4.load(std::memory_order_acquire)) {
    return;
  }
  auto &server = chip::Server::GetInstance();
  // Defer HTTP OTA server (~6 KB stack + socket) until BLE commissioning finishes
  // so PASE/CASE crypto retains maximum heap headroom on ESP32-C3.
  if (server.GetFabricTable().FabricCount() == 0 ||
      server.GetCommissioningWindowManager().IsCommissioningWindowOpen()) {
    return;
  }
  taixia::start_http_ota_server(&g_uart, &g_bridge);
}

void apply_supermini_wifi_fixes() {
  // ESP32-C3 SuperMini antenna has TX distortion at high power; lower TX power eliminates packet loss.
  esp_err_t err = esp_wifi_set_max_tx_power(CONFIG_TAIXIA_WIFI_MAX_TX_POWER_QDBM);
  if (err == ESP_OK) {
    ESP_LOGI(kTag, "Applied Wi-Fi max TX power: %.2f dBm",
             CONFIG_TAIXIA_WIFI_MAX_TX_POWER_QDBM * 0.25f);
  } else {
    ESP_LOGW(kTag, "esp_wifi_set_max_tx_power failed: %s", esp_err_to_name(err));
  }

  // Disable Wi-Fi power saving so mDNS / DNS-SD & IPv6 multicast stay responsive for Matter.
  err = esp_wifi_set_ps(WIFI_PS_NONE);
  if (err == ESP_OK) {
    ESP_LOGI(kTag, "Applied Wi-Fi power save mode: NONE");
  } else {
    ESP_LOGW(kTag, "esp_wifi_set_ps(WIFI_PS_NONE) failed: %s", esp_err_to_name(err));
  }
}

void wifi_ip_event_handler(void *, esp_event_base_t base, int32_t event_id, void *) {
  if (base == WIFI_EVENT &&
      (event_id == WIFI_EVENT_STA_START || event_id == WIFI_EVENT_STA_CONNECTED)) {
    apply_supermini_wifi_fixes();
  } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
    g_has_ipv4.store(false, std::memory_order_release);
  } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    g_has_ipv4.store(true, std::memory_order_release);
    apply_supermini_wifi_fixes();
    taixia::schedule_ota_rollback_confirm();
    if (g_matter_started.load(std::memory_order_acquire)) {
      chip::DeviceLayer::SystemLayer().ScheduleLambda([]() {
        maybe_start_http_ota_on_chip_thread();
      });
    }
  }
}

void run_factory_reset_button_loop() {
  const auto gpio = static_cast<gpio_num_t>(CONFIG_TAIXIA_FACTORY_RESET_GPIO);
  gpio_config_t io_cfg{};
  io_cfg.pin_bit_mask = (1ULL << gpio);
  io_cfg.mode = GPIO_MODE_INPUT;
  io_cfg.pull_up_en = GPIO_PULLUP_ENABLE;
  io_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  io_cfg.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&io_cfg);

  int held_ticks = 0;
  while (true) {
    if (gpio_get_level(gpio) == 0) {
      ++held_ticks;
      if (held_ticks == 50) {  // 50 * 100ms = 5 seconds
        ESP_LOGW(kTag, "Factory reset button held for 5s — erasing Matter fabrics & rebooting!");
        esp_matter::factory_reset();
      }
    } else {
      held_ticks = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

void app_event_cb(const ChipDeviceEvent *event, intptr_t) {
  switch (event->Type) {
    case chip::DeviceLayer::DeviceEventType::kInterfaceIpAddressChanged:
      ESP_LOGI(kTag, "Interface IP address changed (free heap: %lu)",
               static_cast<unsigned long>(esp_get_free_heap_size()));
      apply_supermini_wifi_fixes();
      maybe_start_http_ota_on_chip_thread();
      break;

    case chip::DeviceLayer::DeviceEventType::kCommissioningComplete:
      ESP_LOGI(kTag, "Matter commissioning complete (free heap: %lu, min: %lu)",
               static_cast<unsigned long>(esp_get_free_heap_size()),
               static_cast<unsigned long>(esp_get_minimum_free_heap_size()));
      maybe_start_http_ota_on_chip_thread();
      break;

    case chip::DeviceLayer::DeviceEventType::kBLEDeinitialized:
      ESP_LOGI(kTag, "BLE deinitialized (free heap: %lu)",
               static_cast<unsigned long>(esp_get_free_heap_size()));
      maybe_start_http_ota_on_chip_thread();
      break;

    case chip::DeviceLayer::DeviceEventType::kFabricRemoved: {
      ESP_LOGI(kTag, "Matter fabric removed");
      if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) {
        auto &mgr = chip::Server::GetInstance().GetCommissioningWindowManager();
        if (!mgr.IsCommissioningWindowOpen()) {
          CHIP_ERROR err = mgr.OpenBasicCommissioningWindow(
              chip::System::Clock::Seconds16(kCommissioningTimeoutSec),
              chip::CommissioningWindowAdvertisement::kDnssdOnly);
          if (err != CHIP_NO_ERROR) {
            ESP_LOGE(kTag, "Failed to reopen commissioning window");
          }
        }
      }
      break;
    }

    default:
      break;
  }
}

esp_err_t app_identification_cb(identification::callback_type_t type,
                                uint16_t endpoint_id,
                                uint8_t effect_id,
                                uint8_t effect_variant,
                                void *) {
  ESP_LOGI(kTag, "Identify ep=%u type=%u effect=%u variant=%u",
           endpoint_id, static_cast<unsigned>(type), effect_id, effect_variant);
  return ESP_OK;
}

esp_err_t app_attribute_update_cb(attribute::callback_type_t type,
                                  uint16_t endpoint_id,
                                  uint32_t cluster_id,
                                  uint32_t attribute_id,
                                  esp_matter_attr_val_t *val,
                                  void *) {
  return g_bridge.on_attribute_update(type, endpoint_id, cluster_id, attribute_id, val);
}

}  // namespace

extern "C" void app_main() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  // Ensure default event loop exists so we can listen to Wi-Fi/IP events for SuperMini fixes.
  err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_ERROR_CHECK(err);
  }
  ESP_ERROR_CHECK(
      esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_ip_event_handler, nullptr));
  ESP_ERROR_CHECK(
      esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_ip_event_handler, nullptr));

  // Probe connected AC via TaiSEIA 0x00/0x07/0x08 before creating Matter endpoints
  // so unsupported modes and functions are automatically omitted. Fall back to NVS
  // cache (keeps endpoint IDs stable across reboots) or all-enabled defaults.
  taixia::AirConditionerCapabilities cached_caps{};
  const bool has_cached = load_cached_capabilities(cached_caps);
  taixia::AirConditionerCapabilities probed_caps{};
  taixia::AirConditionerCapabilities effective_caps =
      taixia::AirConditionerCapabilities::all_enabled();

  if (g_uart.probe_capabilities(kCapabilityProbeTimeoutMs, probed_caps)) {
    // If NVS already holds a more authoritative 0x00/0x07 service-list snapshot
    // and this boot only got 0x08 status, keep the cached capability flags.
    if (has_cached && cached_caps.from_service_list && !probed_caps.from_service_list) {
      effective_caps = cached_caps;
      if (probed_caps.brand[0] != '\0') {
        std::memcpy(effective_caps.brand, probed_caps.brand, sizeof(effective_caps.brand));
        std::memcpy(effective_caps.model, probed_caps.model, sizeof(effective_caps.model));
      }
      ESP_LOGI(kTag, "Kept cached 0x00/0x07 AC capabilities over 0x08-only probe");
    } else {
      effective_caps = probed_caps;
      if (effective_caps.brand[0] == '\0' && has_cached && cached_caps.brand[0] != '\0') {
        std::memcpy(effective_caps.brand, cached_caps.brand, sizeof(effective_caps.brand));
        std::memcpy(effective_caps.model, cached_caps.model, sizeof(effective_caps.model));
      }
    }
    const bool identity_changed =
        !has_cached || std::strcmp(cached_caps.brand, effective_caps.brand) != 0 ||
        std::strcmp(cached_caps.model, effective_caps.model) != 0;
    if (!has_cached || !cached_caps.equal_features(effective_caps) || identity_changed) {
      save_cached_capabilities(effective_caps);
      ESP_LOGI(kTag, "Saved updated AC capabilities to NVS");
    }
  } else if (has_cached) {
    effective_caps = cached_caps;
    if (probed_caps.brand[0] != '\0') {
      std::memcpy(effective_caps.brand, probed_caps.brand, sizeof(effective_caps.brand));
      std::memcpy(effective_caps.model, probed_caps.model, sizeof(effective_caps.model));
    }
    std::memcpy(effective_caps.services_hex, probed_caps.services_hex,
                sizeof(effective_caps.services_hex));
    ESP_LOGI(kTag, "Loaded cached AC capabilities from NVS");
  } else {
    ESP_LOGI(kTag, "Using default all-enabled AC capabilities");
  }
  g_uart.set_capabilities(effective_caps);

  // Create Matter node (Endpoint 0) & register Hitachi AC bridge endpoints.
  node::config_t node_config;
  std::snprintf(node_config.root_node.basic_information.node_label,
                sizeof(node_config.root_node.basic_information.node_label),
                "%s", CONFIG_TAIXIA_NODE_LABEL);
  node_t *node = node::create(&node_config, app_attribute_update_cb, app_identification_cb);
  if (!node) {
    ESP_LOGE(kTag, "Failed to create Matter node");
    abort();
  }

  ESP_ERROR_CHECK(g_bridge.init(node, &g_uart, effective_caps));

#if CONFIG_CUSTOM_DEVICE_INSTANCE_INFO_PROVIDER
  esp_matter::set_custom_device_instance_info_provider(&g_device_instance_info_provider);
#endif

  // Start Matter stack before starting UART polling so ScheduleLambda is ready.
  err = esp_matter::start(app_event_cb);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_matter::start failed: %s", esp_err_to_name(err));
    abort();
  }
  g_matter_started.store(true, std::memory_order_release);
  if (g_has_ipv4.load(std::memory_order_acquire)) {
    chip::DeviceLayer::SystemLayer().ScheduleLambda([]() {
      maybe_start_http_ota_on_chip_thread();
    });
  }

  // Start Hitachi TaiSEIA UART task.
  ESP_ERROR_CHECK(g_uart.start([](const taixia::AirConditionerState &st) {
    g_bridge.notify_ac_state(st);
  }));
  const taixia::AirConditionerState initial_state = g_uart.get_state();
  if (initial_state.valid) {
    g_bridge.notify_ac_state(initial_state);
  }

  ESP_LOGI(kTag, "TaiXia Matter firmware started (free heap: %lu)",
           static_cast<unsigned long>(esp_get_free_heap_size()));

  // Reuse app_main task (larger stack, zero extra task RAM) for GPIO9 factory reset watcher.
  run_factory_reset_button_loop();
}
