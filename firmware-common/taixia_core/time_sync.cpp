#include "time_sync.h"

#include <atomic>
#include <ctime>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "sdkconfig.h"

namespace taixia {

namespace {

constexpr const char *kTag = "time_sync";
// 2025-01-01T00:00:00Z: anything earlier means the RTC was never set.
constexpr int64_t kMinValidUnix = 1735689600;
std::atomic<bool> g_started{false};

}  // namespace

bool start_time_sync() {
  bool expected = false;
  if (!g_started.compare_exchange_strong(expected, true)) {
    return true;
  }
  esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_TAIXIA_SNTP_SERVER);
  cfg.sync_cb = [](struct timeval *tv) {
    ESP_LOGI(kTag, "Time synchronized: %lld", static_cast<long long>(tv->tv_sec));
  };
  const esp_err_t err = esp_netif_sntp_init(&cfg);
  if (err != ESP_OK) {
    ESP_LOGW(kTag, "SNTP init failed: %s", esp_err_to_name(err));
    g_started = false;
    return false;
  }
  ESP_LOGI(kTag, "SNTP started (%s)", CONFIG_TAIXIA_SNTP_SERVER);
  return true;
}

bool time_is_synced() { return static_cast<int64_t>(std::time(nullptr)) >= kMinValidUnix; }

int64_t unix_time_now() {
  const int64_t now = static_cast<int64_t>(std::time(nullptr));
  return now >= kMinValidUnix ? now : 0;
}

}  // namespace taixia
