#pragma once

#include <cstddef>
#include <cstdint>

#include <esp_err.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <hap.h>

#include "homekit_mapping.h"
#include "sync_policy.h"
#include "taixia_codec.h"
#include "taixia_uart.h"

namespace taixia {

// Builds the fixed-aid HomeKit accessories and keeps them in two-way sync with
// the AC. One FreeRTOS mutex protects all state below; it is never held while
// calling into TaiXiaUart (whose setters may block up to 50 ms on a full queue).
class HomeKitAcBridge {
 public:
  HomeKitAcBridge() = default;
  HomeKitAcBridge(const HomeKitAcBridge &) = delete;
  HomeKitAcBridge &operator=(const HomeKitAcBridge &) = delete;

  // Must run after hap_init() and before hap_start().
  // mac4 (optional 4-char hex suffix) gives bridged accessories per-board serials.
  esp_err_t init(TaiXiaUart *uart, const AirConditionerCapabilities &caps, const char *mac4 = nullptr);

  // Call right after hap_start() succeeded. If the set of accessories changed
  // since the last boot, bumps the HAP config number (c#) and persists the mask.
  // (The SDK ignores hap_update_config_number() before hap_start().)
  void on_hap_started();

  // Callable from any task.
  void notify_ac_state(const AirConditionerState &state);

  // http_ota StatusExtraFn contract: leading comma, NUL-terminated, length or -1.
  int write_status_json(char *buf, size_t len) const;

 private:
  static constexpr uint32_t kWriteSettleMs = 1500;
  static constexpr uint32_t kTimerSlackMs = 50;
  // Extra delay for the deferred re-apply so the post-write status poll answers first.
  static constexpr uint32_t kDeferredApplyExtraMs = 200;
  static constexpr uint32_t kSetpointDedupMs = 100;

  enum Slot : uint8_t {
    kSlotActive,
    kSlotCurTemp,
    kSlotCurState,
    kSlotTarget,
    kSlotCool,
    kSlotHeat,
    kSlotRotation,
    kSlotSwing,
    kSlotFanSwitch,
    kSlotDrySwitch,
    kSlotHumidity,
    kSlotOutdoor,
    kSlotFault,
    kSlotEco,
    kSlotBoost,
    kSlotMildew,
    kSlotFrost,
    kSlotBeeper,
    kSlotCount
  };
  enum class Kind : uint8_t { kU8, kBool, kFloat };

  struct Cache {
    bool has = false;
    float v = 0;
  };

  struct ServCtx {
    HomeKitAcBridge *self = nullptr;
    hk::Aid aid = hk::Aid::kAc;
  };

  struct Action {
    enum Type : uint8_t {
      kPowerMode, kTemp, kFan, kSwingV, kSwingH, kEco, kBoost, kMildew, kFrost, kBeeper
    } type = kPowerMode;
    bool flag = false;
    AcMode mode = AcMode::kCool;
    int16_t temp = 0;
    FanSpeed fan = FanSpeed::kAuto;
  };
  struct Plan {
    static constexpr int kMaxActions = 4;
    Action a[kMaxActions];
    int n = 0;
    void set(const Action &x) {
      for (int i = 0; i < n; i++) {
        if (a[i].type == x.type) {
          a[i] = x;
          return;
        }
      }
      if (n < kMaxActions) a[n++] = x;
    }
  };

  struct WriteOutcome {
    bool update = false;
    hap_val_t val = {};
    hap_status_t status = HAP_STATUS_SUCCESS;
  };

  class Lock;
  friend class Lock;

  static int write_cb(hap_write_data_t write_data[], int count, void *serv_priv, void *write_priv);
  static void write_poll_timer_cb(void *arg);
  static void deferred_apply_timer_cb(void *arg);

  hap_acc_t *make_accessory(hk::Aid aid, const char *name);
  void add_switch(hk::Aid aid, const char *name, Slot slot);
  esp_err_t build_ac();
  void bind_slot(Slot slot, hap_char_t *hc) { chars_[slot] = hc; }

  // Locked helpers (mutex held by caller).
  void mark_write_locked();
  void effective_power_mode_locked(bool &power, AcMode &mode) const;
  void set_expected_locked(bool power, AcMode mode);
  void plan_power_locked(Plan &plan, bool power, AcMode mode);
  void plan_fan_locked(Plan &plan, FanSpeed speed);
  void plan_mode_switch_locked(Plan &plan, bool on, AcMode target);
  void handle_ac_batch_locked(hap_write_data_t write_data[], int count, Plan &plan, WriteOutcome outcomes[]);
  void handle_switch_write_locked(hk::Aid aid, hap_write_data_t *w, Plan &plan);
  void apply_state_locked(const AirConditionerState &st);
  void push(Slot slot, Kind kind, float v, bool force);
  void arm_write_poll_timer();
  void arm_deferred_apply_timer(uint32_t delay_ms);
  void run_plan(const Plan &plan);

  bool aid_enabled(hk::Aid aid) const;

  TaiXiaUart *uart_ = nullptr;
  AirConditionerCapabilities caps_ = AirConditionerCapabilities::all_enabled();
  mutable SemaphoreHandle_t mutex_ = nullptr;
  esp_timer_handle_t write_poll_timer_ = nullptr;
  esp_timer_handle_t deferred_apply_timer_ = nullptr;

  static constexpr size_t kMaxAidSlots = 13;
  static_assert(static_cast<size_t>(hk::Aid::kBeeper) < kMaxAidSlots, "ctx_ too small for Aid values");

  ServCtx ctx_[kMaxAidSlots];
  char mac4_[5] = {};
  hap_char_t *chars_[kSlotCount] = {};
  Cache cache_[kSlotCount];

  MatterSyncPolicy sync_policy_{kWriteSettleMs};
  SetpointDeduplicator setpoint_dedup_{kSetpointDedupMs};
  AcMode last_hvac_ = AcMode::kCool;
  bool has_expected_ = false;
  bool expected_power_ = false;
  AcMode expected_mode_ = AcMode::kCool;
  bool has_expected_temp_ = false;
  int16_t expected_temp_ = 26;
  bool has_state_ = false;
  AirConditionerState last_state_{};

  uint32_t aid_mask_ = 0;
  uint32_t schema_sig_ = 0;
  bool schema_changed_ = false;

  uint32_t diag_write_count_ = 0;
  uint16_t diag_last_aid_ = 0;
  uint32_t diag_apply_count_ = 0;
};

}  // namespace taixia
