#include "board.h"

#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "sdkconfig.h"

namespace taixia {

namespace {
constexpr const char *kTag = "taixia.board";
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

  // Disable Wi-Fi power saving so mDNS / DNS-SD & IPv6 multicast stay responsive.
  err = esp_wifi_set_ps(WIFI_PS_NONE);
  if (err == ESP_OK) {
    ESP_LOGI(kTag, "Applied Wi-Fi power save mode: NONE");
  } else {
    ESP_LOGW(kTag, "esp_wifi_set_ps(WIFI_PS_NONE) failed: %s", esp_err_to_name(err));
  }
}

void run_factory_reset_button_loop(void (*on_long_press)()) {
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
        ESP_LOGW(kTag, "Factory reset button held for 5s");
        if (on_long_press) {
          on_long_press();
        }
      }
    } else {
      held_ticks = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

}  // namespace taixia
