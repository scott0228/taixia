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

#include "board.h"
#include "capability_cache.h"
#include "http_ota.h"
#include "matter_ac_bridge.h"
#include "sdkconfig.h"
#include "taixia_uart.h"
#include "time_sync.h"

using namespace esp_matter;

namespace {

constexpr const char *kTag = "taixia.main";
constexpr uint16_t kCommissioningTimeoutSec = 900;  // 15 min, the Matter default window
constexpr uint32_t kCapabilityProbeTimeoutMs = 5000;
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
  const taixia::WebUiInfo ui = {
      .device_name = CONFIG_TAIXIA_NODE_LABEL,
      .pairing_label = nullptr,
      .setup_code = nullptr,
      .setup_payload = nullptr,
  };
  taixia::start_http_ota_server(
      &g_uart,
      [](char *b, size_t n, void *c) {
        return static_cast<const taixia::MatterAcBridge *>(c)->write_status_json(b, n);
      },
      &g_bridge, &ui);
}

void wifi_ip_event_handler(void *, esp_event_base_t base, int32_t event_id, void *) {
  if (base == WIFI_EVENT &&
      (event_id == WIFI_EVENT_STA_START || event_id == WIFI_EVENT_STA_CONNECTED)) {
    taixia::apply_supermini_wifi_fixes();
  } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
    g_has_ipv4.store(false, std::memory_order_release);
  } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    g_has_ipv4.store(true, std::memory_order_release);
    taixia::apply_supermini_wifi_fixes();
    taixia::start_time_sync();
    taixia::schedule_ota_rollback_confirm();
    if (g_matter_started.load(std::memory_order_acquire)) {
      chip::DeviceLayer::SystemLayer().ScheduleLambda([]() {
        maybe_start_http_ota_on_chip_thread();
      });
    }
  }
}

void app_event_cb(const ChipDeviceEvent *event, intptr_t) {
  switch (event->Type) {
    case chip::DeviceLayer::DeviceEventType::kInterfaceIpAddressChanged:
      ESP_LOGI(kTag, "Interface IP address changed (free heap: %lu)",
               static_cast<unsigned long>(esp_get_free_heap_size()));
      taixia::apply_supermini_wifi_fixes();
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
  const bool has_cached = taixia::load_cached_capabilities(cached_caps);
  taixia::AirConditionerCapabilities probed_caps{};

  const bool probed_ok = g_uart.probe_capabilities(kCapabilityProbeTimeoutMs, probed_caps);
  const auto resolution =
      taixia::resolve_capabilities(probed_ok, probed_caps, has_cached, cached_caps);
  const taixia::AirConditionerCapabilities effective_caps = resolution.caps;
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
    taixia::save_cached_capabilities(effective_caps);
    ESP_LOGI(kTag, "Saved updated AC capabilities to NVS");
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
  taixia::run_factory_reset_button_loop([] {
    ESP_LOGW(kTag, "Erasing Matter fabrics & rebooting!");
    esp_matter::factory_reset();
  });
}
