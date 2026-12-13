#include "homekit_ac_bridge.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <esp_app_desc.h>
#include <esp_log.h>
#include <hap_apple_chars.h>
#include <hap_apple_servs.h>
#include <nvs.h>

#include "fw_revision.h"
#include "sdkconfig.h"

namespace taixia {

namespace {

constexpr const char *kTag = "taixia.hk.bridge";
constexpr const char *kNvsNamespace = "taixia_hk";
constexpr const char *kNvsSchemaSigKey = "schema_sig";

inline uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL); }

inline float clamp_float(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

const char *aid_name(hk::Aid aid) {
  switch (aid) {
    case hk::Aid::kAc: return "冷氣";
    case hk::Aid::kModeFanOnly: return "送風";
    case hk::Aid::kModeDry: return "除濕";
    case hk::Aid::kHumidity: return "室內濕度";
    case hk::Aid::kOutdoorTemp: return "室外溫度";
    case hk::Aid::kFault: return "冷氣異常";
    case hk::Aid::kEco: return "節電";
    case hk::Aid::kBoost: return "速冷";
    case hk::Aid::kMildew: return "機體防霉";
    case hk::Aid::kFrostWash: return "凍結洗淨";
    case hk::Aid::kBeeper: return "蜂鳴器";
  }
  return "";
}

bool is_hvac_mode(AcMode m, const AirConditionerCapabilities &caps) {
  return m == AcMode::kCool || (m == AcMode::kHeat && caps.mode_heat) || (m == AcMode::kAuto && caps.mode_auto);
}

}  // namespace

// RAII wrapper; a null mutex (init() not called) makes it a no-op.
class HomeKitAcBridge::Lock {
 public:
  explicit Lock(SemaphoreHandle_t m) : m_(m) {
    if (m_) xSemaphoreTake(m_, portMAX_DELAY);
  }
  ~Lock() {
    if (m_) xSemaphoreGive(m_);
  }
  Lock(const Lock &) = delete;
  Lock &operator=(const Lock &) = delete;

 private:
  SemaphoreHandle_t m_;
};

bool HomeKitAcBridge::aid_enabled(hk::Aid aid) const {
  bool mask = true;
  switch (aid) {
    case hk::Aid::kAc: break;
#ifndef CONFIG_TAIXIA_HK_MODE_FAN_ONLY
    case hk::Aid::kModeFanOnly: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_MODE_DRY
    case hk::Aid::kModeDry: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_INDOOR_HUMIDITY
    case hk::Aid::kHumidity: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_OUTDOOR_TEMP
    case hk::Aid::kOutdoorTemp: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_FAULT
    case hk::Aid::kFault: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_ECO
    case hk::Aid::kEco: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_BOOST
    case hk::Aid::kBoost: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_MILDEW_PROOF
    case hk::Aid::kMildew: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_FROST_WASH
    case hk::Aid::kFrostWash: mask = false; break;
#endif
#ifndef CONFIG_TAIXIA_HK_BEEPER
    case hk::Aid::kBeeper: mask = false; break;
#endif
    default: break;
  }
  return mask && hk::accessory_supported(aid, caps_);
}

hap_acc_t *HomeKitAcBridge::make_accessory(hk::Aid aid, const char *name) {
  char serial[20];
  if (mac4_[0] != '\0') {
    std::snprintf(serial, sizeof(serial), "TXAC-%s-%02u", mac4_, static_cast<unsigned>(aid));
  } else {
    std::snprintf(serial, sizeof(serial), "TXAC%04u", static_cast<unsigned>(aid));
  }
  char fw_rev[16];  // copied by hap_acc_create
  hk::make_hap_fw_rev(esp_app_get_description()->version, fw_rev, sizeof(fw_rev));
  hap_acc_cfg_t cfg = {};
  cfg.name = const_cast<char *>(name);
  cfg.manufacturer = const_cast<char *>("TaiXia");
  cfg.model = const_cast<char *>("TXAC1");
  cfg.serial_num = serial;
  cfg.fw_rev = fw_rev;
  cfg.hw_rev = nullptr;
  cfg.pv = const_cast<char *>("1.1.0");
  cfg.identify_routine = [](hap_acc_t *) { return HAP_SUCCESS; };
  cfg.cid = HAP_CID_OTHER;
  return hap_acc_create(&cfg);
}

void HomeKitAcBridge::add_switch(hk::Aid aid, const char *name, Slot slot) {
  hap_acc_t *acc = make_accessory(aid, name);
  hap_serv_t *hs = hap_serv_switch_create(false);
  if (!acc || !hs) {
    if (hs) hap_serv_delete(hs);
    if (acc) hap_acc_delete(acc);
    ESP_LOGE(kTag, "failed to create switch accessory aid=%u", static_cast<unsigned>(aid));
    return;
  }
  hap_serv_add_char(hs, hap_char_name_create(const_cast<char *>(name)));
  ctx_[static_cast<unsigned>(aid)] = {this, aid};
  hap_serv_set_priv(hs, &ctx_[static_cast<unsigned>(aid)]);
  hap_serv_set_write_cb(hs, &HomeKitAcBridge::write_cb);
  bind_slot(slot, hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_ON));
  hap_acc_add_serv(acc, hs);
  hap_add_bridged_accessory(acc, static_cast<uint16_t>(aid));
  aid_mask_ |= (1u << static_cast<unsigned>(aid));
}

esp_err_t HomeKitAcBridge::build_ac() {
  const hk::Aid aid = hk::Aid::kAc;
  hap_acc_t *acc = make_accessory(aid, aid_name(aid));
  const float initial_c = static_cast<float>(hk::clamp_setpoint(26.0f, caps_));
  hap_serv_t *hs = hap_serv_heater_cooler_create(0, 25.0f, hk::kInactive, hk::kTargetCool);
  if (!acc || !hs) {
    if (hs) hap_serv_delete(hs);
    if (acc) hap_acc_delete(acc);
    ESP_LOGE(kTag, "failed to create AC accessory");
    return ESP_FAIL;
  }
  hap_serv_add_char(hs, hap_char_name_create(const_cast<char *>(aid_name(aid))));

  // Target state: advertise only the valid values.
  const hk::ValidTargets valid = hk::valid_target_states(caps_);
  uint8_t vals[3];
  size_t n = 0;
  if (valid.auto_mode) vals[n++] = hk::kTargetAuto;
  if (valid.heat) vals[n++] = hk::kTargetHeat;
  if (valid.cool) vals[n++] = hk::kTargetCool;
  hap_char_t *target = hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE);
  hap_char_add_valid_vals(target, vals, n);

  const hk::ThresholdRange range = hk::threshold_range(caps_);
  hap_char_t *cool = hap_char_cooling_threshold_temperature_create(initial_c);
  hap_char_t *heat = hap_char_heating_threshold_temperature_create(initial_c);
  hap_char_float_set_constraints(cool, range.min_c, range.max_c, range.step_c);
  hap_char_float_set_constraints(heat, range.min_c, range.max_c, range.step_c);
  hap_serv_add_char(hs, cool);
  hap_serv_add_char(hs, heat);

  hap_char_t *rot = nullptr;
  if (caps_.fan_speed) {
    rot = hap_char_rotation_speed_create(50.0f);
    hap_char_float_set_constraints(rot, 0.0f, 100.0f, 1.0f);
    hap_serv_add_char(hs, rot);
  }
  hap_char_t *swing = nullptr;
  if (caps_.swing_vertical || caps_.swing_horizontal) {
    swing = hap_char_swing_mode_create(0);
    hap_serv_add_char(hs, swing);
  }

  ctx_[static_cast<unsigned>(aid)] = {this, aid};
  hap_serv_set_priv(hs, &ctx_[static_cast<unsigned>(aid)]);
  hap_serv_set_write_cb(hs, &HomeKitAcBridge::write_cb);

  bind_slot(kSlotActive, hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_ACTIVE));
  bind_slot(kSlotCurTemp, hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_CURRENT_TEMPERATURE));
  bind_slot(kSlotCurState, hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_CURRENT_HEATER_COOLER_STATE));
  bind_slot(kSlotTarget, target);
  bind_slot(kSlotCool, cool);
  bind_slot(kSlotHeat, heat);
  bind_slot(kSlotRotation, rot);
  bind_slot(kSlotSwing, swing);

  hap_acc_add_serv(acc, hs);
  hap_add_bridged_accessory(acc, static_cast<uint16_t>(aid));
  aid_mask_ |= (1u << static_cast<unsigned>(aid));
  return ESP_OK;
}

esp_err_t HomeKitAcBridge::init(TaiXiaUart *uart, const AirConditionerCapabilities &caps, const char *mac4) {
  if (!uart) return ESP_ERR_INVALID_ARG;
  uart_ = uart;
  caps_ = caps;
  last_hvac_ = AcMode::kCool;
  mac4_[0] = '\0';
  if (mac4 && mac4[0] != '\0') {
    std::snprintf(mac4_, sizeof(mac4_), "%.4s", mac4);
  }

  mutex_ = xSemaphoreCreateMutex();
  if (!mutex_) return ESP_ERR_NO_MEM;

  esp_timer_create_args_t poll_args = {};
  poll_args.callback = &HomeKitAcBridge::write_poll_timer_cb;
  poll_args.arg = this;
  poll_args.name = "hk_write_poll";
  esp_err_t err = esp_timer_create(&poll_args, &write_poll_timer_);
  if (err != ESP_OK) return err;
  esp_timer_create_args_t defer_args = {};
  defer_args.callback = &HomeKitAcBridge::deferred_apply_timer_cb;
  defer_args.arg = this;
  defer_args.name = "hk_defer_apply";
  err = esp_timer_create(&defer_args, &deferred_apply_timer_);
  if (err != ESP_OK) return err;

  err = build_ac();
  if (err != ESP_OK) return err;

  struct Opt {
    hk::Aid aid;
    const char *name;
    Slot slot;
  };
  static const Opt kSwitches[] = {
      {hk::Aid::kModeFanOnly, aid_name(hk::Aid::kModeFanOnly), kSlotFanSwitch},
      {hk::Aid::kModeDry, aid_name(hk::Aid::kModeDry), kSlotDrySwitch},
  };
  for (const Opt &o : kSwitches) {
    if (aid_enabled(o.aid)) add_switch(o.aid, o.name, o.slot);
  }

  if (aid_enabled(hk::Aid::kHumidity)) {
    hap_acc_t *acc = make_accessory(hk::Aid::kHumidity, aid_name(hk::Aid::kHumidity));
    hap_serv_t *hs = hap_serv_humidity_sensor_create(50.0f);
    if (acc && hs) {
      hap_serv_add_char(hs, hap_char_name_create(const_cast<char *>(aid_name(hk::Aid::kHumidity))));
      bind_slot(kSlotHumidity, hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_CURRENT_RELATIVE_HUMIDITY));
      hap_acc_add_serv(acc, hs);
      hap_add_bridged_accessory(acc, static_cast<uint16_t>(hk::Aid::kHumidity));
      aid_mask_ |= (1u << static_cast<unsigned>(hk::Aid::kHumidity));
    } else {
      if (hs) hap_serv_delete(hs);
      if (acc) hap_acc_delete(acc);
    }
  }
  if (aid_enabled(hk::Aid::kOutdoorTemp)) {
    hap_acc_t *acc = make_accessory(hk::Aid::kOutdoorTemp, aid_name(hk::Aid::kOutdoorTemp));
    hap_serv_t *hs = hap_serv_temperature_sensor_create(25.0f);
    if (acc && hs) {
      hap_serv_add_char(hs, hap_char_name_create(const_cast<char *>(aid_name(hk::Aid::kOutdoorTemp))));
      hap_char_t *outdoor = hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_CURRENT_TEMPERATURE);
      // Outdoor air can be below the HAP default 0 °C minimum.
      hap_char_float_set_constraints(outdoor, -40.0f, 100.0f, 0.1f);
      bind_slot(kSlotOutdoor, outdoor);
      hap_acc_add_serv(acc, hs);
      hap_add_bridged_accessory(acc, static_cast<uint16_t>(hk::Aid::kOutdoorTemp));
      aid_mask_ |= (1u << static_cast<unsigned>(hk::Aid::kOutdoorTemp));
    } else {
      if (hs) hap_serv_delete(hs);
      if (acc) hap_acc_delete(acc);
    }
  }
  if (aid_enabled(hk::Aid::kFault)) {
    hap_acc_t *acc = make_accessory(hk::Aid::kFault, aid_name(hk::Aid::kFault));
    hap_serv_t *hs = hap_serv_contact_sensor_create(0);
    if (acc && hs) {
      hap_serv_add_char(hs, hap_char_name_create(const_cast<char *>(aid_name(hk::Aid::kFault))));
      bind_slot(kSlotFault, hap_serv_get_char_by_uuid(hs, HAP_CHAR_UUID_CONTACT_SENSOR_STATE));
      hap_acc_add_serv(acc, hs);
      hap_add_bridged_accessory(acc, static_cast<uint16_t>(hk::Aid::kFault));
      aid_mask_ |= (1u << static_cast<unsigned>(hk::Aid::kFault));
    } else {
      if (hs) hap_serv_delete(hs);
      if (acc) hap_acc_delete(acc);
    }
  }
  static const Opt kToggles[] = {
      {hk::Aid::kEco, aid_name(hk::Aid::kEco), kSlotEco},
      {hk::Aid::kBoost, aid_name(hk::Aid::kBoost), kSlotBoost},
      {hk::Aid::kMildew, aid_name(hk::Aid::kMildew), kSlotMildew},
      {hk::Aid::kFrostWash, aid_name(hk::Aid::kFrostWash), kSlotFrost},
      {hk::Aid::kBeeper, aid_name(hk::Aid::kBeeper), kSlotBeeper},
  };
  for (const Opt &o : kToggles) {
    if (aid_enabled(o.aid)) add_switch(o.aid, o.name, o.slot);
  }

  schema_sig_ = hk::accessory_schema_signature(aid_mask_, caps_);
  uint32_t stored = 0;
  nvs_handle_t h;
  bool have_stored = false;
  if (nvs_open(kNvsNamespace, NVS_READONLY, &h) == ESP_OK) {
    have_stored = nvs_get_u32(h, kNvsSchemaSigKey, &stored) == ESP_OK;
    nvs_close(h);
  }
  schema_changed_ = !have_stored || stored != schema_sig_;
  ESP_LOGI(kTag, "accessories built: aid_mask=0x%04lx schema=0x%08lx (stored %s0x%08lx)",
           static_cast<unsigned long>(aid_mask_), static_cast<unsigned long>(schema_sig_),
           have_stored ? "" : "none/", static_cast<unsigned long>(stored));
  return ESP_OK;
}

void HomeKitAcBridge::on_hap_started() {
  if (!schema_changed_) return;
  // hap_update_config_number() only works once the HAP loop runs (after hap_start()).
  if (hap_update_config_number() != HAP_SUCCESS) {
    ESP_LOGW(kTag, "config number bump failed; will retry next boot");
    return;
  }
  nvs_handle_t h;
  if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) == ESP_OK) {
    if (nvs_set_u32(h, kNvsSchemaSigKey, schema_sig_) == ESP_OK) nvs_commit(h);
    nvs_close(h);
  }
  schema_changed_ = false;
  ESP_LOGI(kTag, "accessory schema changed, config number bumped");
}

// ---- write path -----------------------------------------------------------

int HomeKitAcBridge::write_cb(hap_write_data_t write_data[], int count, void *serv_priv, void *) {
  auto *ctx = static_cast<ServCtx *>(serv_priv);
  if (!ctx || !ctx->self) return HAP_FAIL;
  HomeKitAcBridge *self = ctx->self;
  bool any_err = false;
  constexpr int kMaxBatch = 16;

  for (int base = 0; base < count; base += kMaxBatch) {
    const int n = (count - base < kMaxBatch) ? (count - base) : kMaxBatch;
    hap_write_data_t *chunk = &write_data[base];
    WriteOutcome outcomes[kMaxBatch];
    Plan plan;
    {
      Lock lock(self->mutex_);
      self->mark_write_locked();
      self->diag_write_count_ += static_cast<uint32_t>(n);
      self->diag_last_aid_ = static_cast<uint16_t>(ctx->aid);
      if (ctx->aid == hk::Aid::kAc) {
        self->handle_ac_batch_locked(chunk, n, plan, outcomes);
      } else {
        for (int i = 0; i < n; i++) {
          outcomes[i] = {true, chunk[i].val, HAP_STATUS_SUCCESS};
          self->handle_switch_write_locked(ctx->aid, &chunk[i], plan);
        }
      }
    }
    // UART setters may block briefly; never call them under the mutex.
    self->run_plan(plan);
    // Store accepted written values so a later push of the real AC state differs
    // from them and notifies the controller if the command did not take.
    for (int i = 0; i < n; i++) {
      if (outcomes[i].update) hap_char_update_val(chunk[i].hc, &outcomes[i].val);
      *(chunk[i].status) = outcomes[i].status;
      if (outcomes[i].status != HAP_STATUS_SUCCESS) any_err = true;
    }
  }
  return any_err ? HAP_FAIL : HAP_SUCCESS;
}

void HomeKitAcBridge::mark_write_locked() {
  sync_policy_.on_matter_write(now_ms());
  arm_write_poll_timer();
}

void HomeKitAcBridge::effective_power_mode_locked(bool &power, AcMode &mode) const {
  if (has_expected_) {
    power = expected_power_;
    mode = expected_mode_;
  } else if (has_state_) {
    power = last_state_.power;
    mode = last_state_.mode;
  } else {
    power = false;
    mode = last_hvac_;
  }
}

void HomeKitAcBridge::set_expected_locked(bool power, AcMode mode) {
  has_expected_ = true;
  expected_power_ = power;
  expected_mode_ = mode;
}

void HomeKitAcBridge::plan_power_locked(Plan &plan, bool power, AcMode mode) {
  set_expected_locked(power, mode);
  Action a;
  a.type = Action::kPowerMode;
  a.flag = power;
  a.mode = mode;
  plan.set(a);
}

void HomeKitAcBridge::plan_fan_locked(Plan &plan, FanSpeed speed) {
  bool power = false;
  AcMode mode = AcMode::kCool;
  effective_power_mode_locked(power, mode);
  if (!power) {
    // Setting a fan speed while off starts fan-only (or the last HVAC mode without it).
    plan_power_locked(plan, true, caps_.mode_fan_only ? AcMode::kFanOnly : last_hvac_);
  }
  Action a;
  a.type = Action::kFan;
  a.fan = speed;
  plan.set(a);
}

void HomeKitAcBridge::plan_mode_switch_locked(Plan &plan, bool on, AcMode target) {
  bool power = false;
  AcMode mode = AcMode::kCool;
  effective_power_mode_locked(power, mode);
  const auto next = mode_switch_next_mode(on, power, mode, target);
  if (!next.has_value()) return;  // the forced resync restores the switch
  if (is_hvac_mode(*next, caps_)) last_hvac_ = *next;
  plan_power_locked(plan, true, *next);
}

void HomeKitAcBridge::handle_ac_batch_locked(hap_write_data_t write_data[], int count, Plan &plan,
                                             WriteOutcome outcomes[]) {
  bool has_active = false;
  bool active_on = false;
  bool has_target = false;
  AcMode target_mode = AcMode::kCool;

  // Pass 1: settle power & HVAC target mode first so batch order (e.g.
  // [Active=1, TargetState=Heat] or [RotationSpeed=33, Active=1]) never emits
  // intermediate mode changes or reads a stale target mode.
  for (int i = 0; i < count; i++) {
    hap_write_data_t *w = &write_data[i];
    outcomes[i] = {true, w->val, HAP_STATUS_SUCCESS};
    const char *uuid = hap_char_get_type_uuid(w->hc);
    if (strcmp(uuid, HAP_CHAR_UUID_ACTIVE) == 0) {
      has_active = true;
      active_on = w->val.u != 0;
    } else if (strcmp(uuid, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE) == 0) {
      const auto mode = hk::target_state_to_mode(static_cast<uint8_t>(w->val.u), caps_);
      if (mode.has_value()) {
        has_target = true;
        target_mode = *mode;
      } else {
        ESP_LOGW(kTag, "ignoring unsupported target state %u", static_cast<unsigned>(w->val.u));
        outcomes[i].update = false;
        outcomes[i].status = HAP_STATUS_VAL_INVALID;
      }
    }
  }

  bool power = false;
  AcMode mode = AcMode::kCool;
  effective_power_mode_locked(power, mode);
  bool batch_power_off = false;
  if (has_target) {
    last_hvac_ = target_mode;
    if (has_active && !active_on) {
      batch_power_off = true;
      plan_power_locked(plan, false, target_mode);
    } else {
      plan_power_locked(plan, true, target_mode);
    }
  } else if (has_active) {
    if (active_on) {
      // R4: already running (any mode) -> no command, keep the current mode.
      if (!power) plan_power_locked(plan, true, last_hvac_);
    } else {
      batch_power_off = true;
      plan_power_locked(plan, false, mode);
    }
  }

  // Snapshot the pre-batch threshold baseline so both thresholds in one Auto
  // PUT compare against the same reported/expected value regardless of order.
  int16_t batch_reported_c = INT16_MIN;
  if (has_expected_temp_) {
    batch_reported_c = expected_temp_;
  } else if (cache_[kSlotCool].has) {
    batch_reported_c = static_cast<int16_t>(std::lround(cache_[kSlotCool].v));
  }

  // Pass 2: handle remaining characteristics against the settled power/mode.
  for (int i = 0; i < count; i++) {
    hap_write_data_t *w = &write_data[i];
    const char *uuid = hap_char_get_type_uuid(w->hc);
    if (strcmp(uuid, HAP_CHAR_UUID_ACTIVE) == 0 ||
        strcmp(uuid, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE) == 0) {
      continue;
    }
    if (strcmp(uuid, HAP_CHAR_UUID_COOLING_THRESHOLD_TEMPERATURE) == 0 ||
        strcmp(uuid, HAP_CHAR_UUID_HEATING_THRESHOLD_TEMPERATURE) == 0) {
      if (!std::isfinite(w->val.f)) {
        ESP_LOGW(kTag, "ignoring non-finite threshold write");
        outcomes[i].update = false;
        outcomes[i].status = HAP_STATUS_VAL_INVALID;
        continue;
      }
      const int16_t temp = hk::clamp_setpoint(w->val.f, caps_);
      outcomes[i].val.f = static_cast<float>(temp);
      effective_power_mode_locked(power, mode);
      const AcMode hvac = is_hvac_mode(mode, caps_) ? mode : last_hvac_;
      const uint8_t target = hvac == AcMode::kHeat   ? hk::kTargetHeat
                             : hvac == AcMode::kAuto ? hk::kTargetAuto
                                                     : hk::kTargetCool;
      const bool is_cooling = strcmp(uuid, HAP_CHAR_UUID_COOLING_THRESHOLD_TEMPERATURE) == 0;
      if (hk::should_apply_threshold_write(is_cooling, target, temp, batch_reported_c) &&
          setpoint_dedup_.should_send(temp, now_ms())) {
        has_expected_temp_ = true;
        expected_temp_ = temp;
        Action a;
        a.type = Action::kTemp;
        a.temp = temp;
        plan.set(a);
      }
    } else if (strcmp(uuid, HAP_CHAR_UUID_ROTATION_SPEED) == 0) {
      float f = w->val.f;
      if (!std::isfinite(f)) {
        ESP_LOGW(kTag, "ignoring non-finite rotation speed write");
        outcomes[i].update = false;
        outcomes[i].status = HAP_STATUS_VAL_INVALID;
        continue;
      }
      f = clamp_float(f, 0.0f, 100.0f);
      switch (percent_setting_action(static_cast<uint8_t>(std::lround(f)))) {
        case PercentAction::kIgnore:
          outcomes[i].update = false;
          outcomes[i].status = HAP_STATUS_VAL_INVALID;
          break;
        case PercentAction::kPowerOff:
          if (!batch_power_off) {
            effective_power_mode_locked(power, mode);
            plan_power_locked(plan, false, mode);
            batch_power_off = true;
          }
          break;
        case PercentAction::kLow:
          if (!batch_power_off) plan_fan_locked(plan, FanSpeed::kLow);
          break;
        case PercentAction::kMedium:
          if (!batch_power_off) plan_fan_locked(plan, FanSpeed::kMedium);
          break;
        case PercentAction::kHigh:
          if (!batch_power_off) plan_fan_locked(plan, FanSpeed::kHigh);
          break;
      }
    } else if (strcmp(uuid, HAP_CHAR_UUID_SWING_MODE) == 0) {
      Action a;
      a.type = hk::swing_uses_vertical(caps_) ? Action::kSwingV : Action::kSwingH;
      a.flag = w->val.u != 0;
      plan.set(a);
    } else {
      outcomes[i].update = false;
      outcomes[i].status = HAP_STATUS_VAL_INVALID;
    }
  }
}

void HomeKitAcBridge::handle_switch_write_locked(hk::Aid aid, hap_write_data_t *w, Plan &plan) {
  const bool on = w->val.b;
  Action a;
  a.flag = on;
  switch (aid) {
    case hk::Aid::kModeFanOnly: plan_mode_switch_locked(plan, on, AcMode::kFanOnly); return;
    case hk::Aid::kModeDry: plan_mode_switch_locked(plan, on, AcMode::kDry); return;
    case hk::Aid::kEco: a.type = Action::kEco; break;
    case hk::Aid::kBoost: a.type = Action::kBoost; break;
    case hk::Aid::kMildew: a.type = Action::kMildew; break;
    case hk::Aid::kFrostWash: a.type = Action::kFrost; break;
    case hk::Aid::kBeeper: a.type = Action::kBeeper; break;
    default: return;
  }
  plan.set(a);
}

void HomeKitAcBridge::run_plan(const Plan &plan) {
  if (!uart_) return;
  for (int i = 0; i < plan.n; i++) {
    const Action &a = plan.a[i];
    bool ok = false;
    switch (a.type) {
      case Action::kPowerMode: ok = uart_->set_power_and_mode(a.flag, a.mode); break;
      case Action::kTemp: ok = uart_->set_target_temp(a.temp); break;
      case Action::kFan: ok = uart_->set_fan_speed(a.fan); break;
      case Action::kSwingV: ok = uart_->set_swing_vertical(a.flag); break;
      case Action::kSwingH: ok = uart_->set_swing_horizontal(a.flag); break;
      case Action::kEco: ok = uart_->set_eco(a.flag); break;
      case Action::kBoost: ok = uart_->set_boost(a.flag); break;
      case Action::kMildew: ok = uart_->set_mildew_proof(a.flag); break;
      case Action::kFrost: ok = uart_->set_frost_wash(a.flag); break;
      case Action::kBeeper: ok = uart_->set_beeper(a.flag); break;
    }
    if (!ok) {
      ESP_LOGW(kTag, "UART command type=%u failed; next sync restores the real state",
               static_cast<unsigned>(a.type));
    }
  }
}

// ---- state sync -------------------------------------------------------------

void HomeKitAcBridge::arm_write_poll_timer() {
  if (!write_poll_timer_) return;
  esp_timer_stop(write_poll_timer_);  // ESP_ERR_INVALID_STATE when idle is fine
  esp_timer_start_once(write_poll_timer_, static_cast<uint64_t>(kWriteSettleMs + kTimerSlackMs) * 1000ULL);
}

void HomeKitAcBridge::arm_deferred_apply_timer(uint32_t delay_ms) {
  if (!deferred_apply_timer_) return;
  esp_timer_stop(deferred_apply_timer_);
  esp_timer_start_once(deferred_apply_timer_, static_cast<uint64_t>(delay_ms) * 1000ULL);
}

void HomeKitAcBridge::write_poll_timer_cb(void *arg) {
  auto *self = static_cast<HomeKitAcBridge *>(arg);
  // Settle window over: ask the AC for fresh state (answer arrives via notify_ac_state).
  if (self->uart_) self->uart_->request_status_poll();
}

void HomeKitAcBridge::deferred_apply_timer_cb(void *arg) {
  auto *self = static_cast<HomeKitAcBridge *>(arg);
  Lock lock(self->mutex_);
  if (!self->has_state_) return;
  const uint32_t wait = self->sync_policy_.defer_ms(now_ms());
  if (wait > 0) {
    self->arm_deferred_apply_timer(wait + kTimerSlackMs);
    return;
  }
  self->apply_state_locked(self->last_state_);
}

void HomeKitAcBridge::notify_ac_state(const AirConditionerState &state) {
  if (!state.valid) return;
  Lock lock(mutex_);
  last_state_ = state;
  has_state_ = true;
  const uint32_t wait = sync_policy_.defer_ms(now_ms());
  if (wait > 0) {
    arm_deferred_apply_timer(wait + kDeferredApplyExtraMs);
    return;
  }
  apply_state_locked(state);
}

void HomeKitAcBridge::push(Slot slot, Kind kind, float v, bool force) {
  hap_char_t *hc = chars_[slot];
  if (!hc) return;
  Cache &c = cache_[slot];
  if (!force && c.has && c.v == v) return;
  hap_val_t val = {};
  switch (kind) {
    case Kind::kU8: val.u = static_cast<uint32_t>(v); break;
    case Kind::kBool: val.b = v != 0.0f; break;
    case Kind::kFloat: val.f = v; break;
  }
  if (hap_char_update_val(hc, &val) != HAP_SUCCESS) {
    ESP_LOGW(kTag, "hap_char_update_val failed slot=%u value=%.1f", static_cast<unsigned>(slot), static_cast<double>(v));
    return;
  }
  c.has = true;
  c.v = v;
}

void HomeKitAcBridge::apply_state_locked(const AirConditionerState &st) {
  const bool force = sync_policy_.take_force_full();
  // The settle window is over, so the AC report is authoritative again.
  has_expected_ = false;
  has_expected_temp_ = false;
  diag_apply_count_++;

  if (is_hvac_mode(st.mode, caps_)) last_hvac_ = st.mode;

  const hk::HeaterCoolerView v = hk::heater_cooler_view(st, caps_, last_hvac_);
  push(kSlotActive, Kind::kU8, v.active, force);
  if (st.has_indoor_temp) {
    push(kSlotCurTemp, Kind::kFloat, clamp_float(static_cast<float>(st.indoor_temp_c), 0.0f, 100.0f), force);
  }
  push(kSlotCurState, Kind::kU8, v.current_state, force);
  push(kSlotTarget, Kind::kU8, v.target_state, force);
  const hk::ThresholdRange range = hk::threshold_range(caps_);
  const float thr = clamp_float(v.threshold_c, range.min_c, range.max_c);
  push(kSlotCool, Kind::kFloat, thr, force);
  push(kSlotHeat, Kind::kFloat, thr, force);
  push(kSlotRotation, Kind::kFloat, v.rotation_pct, force);
  push(kSlotSwing, Kind::kU8, v.swing, force);

  push(kSlotFanSwitch, Kind::kBool, mode_switch_is_on(st.power, st.mode, AcMode::kFanOnly), force);
  push(kSlotDrySwitch, Kind::kBool, mode_switch_is_on(st.power, st.mode, AcMode::kDry), force);
  if (st.has_indoor_humidity) {
    push(kSlotHumidity, Kind::kFloat, clamp_float(static_cast<float>(st.indoor_humidity), 0.0f, 100.0f), force);
  }
  if (st.has_outdoor_temp) {
    push(kSlotOutdoor, Kind::kFloat, clamp_float(static_cast<float>(st.outdoor_temp_c), -40.0f, 100.0f), force);
  }
  push(kSlotFault, Kind::kU8, hk::contact_state_for(st), force);
  push(kSlotEco, Kind::kBool, st.eco, force);
  push(kSlotBoost, Kind::kBool, st.boost, force);
  push(kSlotMildew, Kind::kBool, st.mildew_proof, force);
  push(kSlotFrost, Kind::kBool, st.frost_wash, force);
  push(kSlotBeeper, Kind::kBool, st.beeper, force);
}

int HomeKitAcBridge::write_status_json(char *buf, size_t len) const {
  unsigned long mask, writes, applies;
  unsigned last_aid;
  {
    Lock lock(mutex_);
    mask = aid_mask_;
    writes = diag_write_count_;
    applies = diag_apply_count_;
    last_aid = diag_last_aid_;
  }
  const int n = std::snprintf(buf, len, ",\"hk_aid_mask\":%lu,\"hk_writes\":%lu,\"hk_last_aid\":%u,\"hk_applies\":%lu",
                              mask, writes, last_aid, applies);
  if (n < 0 || static_cast<size_t>(n) >= len) return -1;
  return n;
}

}  // namespace taixia
