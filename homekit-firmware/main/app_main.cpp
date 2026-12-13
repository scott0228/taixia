#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <esp_err.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <hap.h>
#include <hap_apple_chars.h>
#include <hap_apple_servs.h>
#include <nvs_flash.h>

#include "sdkconfig.h"

namespace {

constexpr const char *kTag = "taixia.hk";
constexpr int kSpikeSwitchAid = 99;

int BridgeIdentify(hap_acc_t *) {
  ESP_LOGI(kTag, "bridge identify");
  return HAP_SUCCESS;
}

int SwitchIdentify(hap_acc_t *) {
  ESP_LOGI(kTag, "spike switch identify");
  return HAP_SUCCESS;
}

int SwitchWrite(hap_write_data_t write_data[], int count, void *, void *) {
  for (int i = 0; i < count; i++) {
    hap_write_data_t *write = &write_data[i];
    if (strcmp(hap_char_get_type_uuid(write->hc), HAP_CHAR_UUID_ON) == 0) {
      ESP_LOGI(kTag, "spike switch write: on=%d", write->val.b);
      hap_char_update_val(write->hc, &write->val);
      *(write->status) = HAP_STATUS_SUCCESS;
    } else {
      *(write->status) = HAP_STATUS_RES_ABSENT;
    }
  }
  return HAP_SUCCESS;
}

void WifiEventHandler(void *, esp_event_base_t base, int32_t id, void *) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    ESP_LOGW(kTag, "wifi disconnected, retrying");
    esp_wifi_connect();
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    ESP_LOGI(kTag, "wifi got ip");
  }
}

void StartWifi() {
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();

  wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
  // Credentials come from Kconfig only; never persist them to flash.
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiEventHandler, nullptr));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &WifiEventHandler, nullptr));

  wifi_config_t wifi_cfg = {};
  strlcpy(reinterpret_cast<char *>(wifi_cfg.sta.ssid), CONFIG_TAIXIA_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
  strlcpy(reinterpret_cast<char *>(wifi_cfg.sta.password), CONFIG_TAIXIA_WIFI_PASSWORD,
          sizeof(wifi_cfg.sta.password));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
  ESP_ERROR_CHECK(esp_wifi_start());
}

void BuildAccessories() {
  hap_acc_cfg_t bridge_cfg = {};
  bridge_cfg.name = const_cast<char *>(CONFIG_TAIXIA_BRIDGE_NAME);
  bridge_cfg.manufacturer = const_cast<char *>("TaiXia");
  bridge_cfg.model = const_cast<char *>("TXBridge1");
  bridge_cfg.serial_num = const_cast<char *>("TXAC0001");
  bridge_cfg.fw_rev = const_cast<char *>("1.0.0");
  bridge_cfg.hw_rev = nullptr;
  bridge_cfg.pv = const_cast<char *>("1.1.0");
  bridge_cfg.identify_routine = BridgeIdentify;
  bridge_cfg.cid = HAP_CID_BRIDGE;
  hap_acc_t *bridge = hap_acc_create(&bridge_cfg);
  hap_add_accessory(bridge);

  hap_acc_cfg_t switch_cfg = bridge_cfg;
  switch_cfg.name = const_cast<char *>("Spike Switch");
  switch_cfg.model = const_cast<char *>("TXSpike1");
  switch_cfg.serial_num = const_cast<char *>("TXSW0001");
  switch_cfg.identify_routine = SwitchIdentify;
  hap_acc_t *sw = hap_acc_create(&switch_cfg);
  hap_serv_t *service = hap_serv_switch_create(false);
  hap_serv_add_char(service, hap_char_name_create(const_cast<char *>("Spike Switch")));
  hap_serv_set_write_cb(service, SwitchWrite);
  hap_acc_add_serv(sw, service);
  hap_add_bridged_accessory(sw, kSpikeSwitchAid);
}

void LogSetupPayload() {
  char *payload = esp_hap_get_setup_payload(const_cast<char *>(CONFIG_TAIXIA_HAP_SETUP_CODE),
                                            const_cast<char *>(CONFIG_TAIXIA_HAP_SETUP_ID), false, HAP_CID_BRIDGE);
  if (payload == nullptr) {
    ESP_LOGE(kTag, "failed to build setup payload");
    return;
  }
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

  ESP_ERROR_CHECK(hap_init(HAP_TRANSPORT_WIFI) == HAP_SUCCESS ? ESP_OK : ESP_FAIL);
  BuildAccessories();
  hap_set_setup_code(CONFIG_TAIXIA_HAP_SETUP_CODE);
  ESP_ERROR_CHECK(hap_set_setup_id(CONFIG_TAIXIA_HAP_SETUP_ID) == HAP_SUCCESS ? ESP_OK : ESP_FAIL);
  LogSetupPayload();

  StartWifi();
  ESP_ERROR_CHECK(hap_start() == HAP_SUCCESS ? ESP_OK : ESP_FAIL);
}
