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
constexpr uint16_t kCommissioningTimeoutSec = 300;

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
  taixia::start_http_ota_server(&g_uart);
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

  // Create Matter node (Endpoint 0) & register Hitachi AC endpoints (EP 1..10).
  node::config_t node_config;
  std::snprintf(node_config.root_node.basic_information.node_label,
                sizeof(node_config.root_node.basic_information.node_label),
                "%s", CONFIG_TAIXIA_NODE_LABEL);
  node_t *node = node::create(&node_config, app_attribute_update_cb, app_identification_cb);
  if (!node) {
    ESP_LOGE(kTag, "Failed to create Matter node");
    abort();
  }

  ESP_ERROR_CHECK(g_bridge.init(node, &g_uart));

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

  ESP_LOGI(kTag, "TaiXia Matter firmware started (free heap: %lu)",
           static_cast<unsigned long>(esp_get_free_heap_size()));

  // Reuse app_main task (larger stack, zero extra task RAM) for GPIO9 factory reset watcher.
  run_factory_reset_button_loop();
}
