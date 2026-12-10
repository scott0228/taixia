#pragma once

#include <cstdint>

#include "esp_err.h"
#include "esp_matter.h"
#include "sync_policy.h"
#include "system/SystemLayer.h"
#include "taixia_codec.h"

namespace taixia {

class TaiXiaUart;

// Maps Hitachi TaiSEIA AC state/commands onto Matter endpoints:
//   EP 1: Thermostat (0x0301) + Fan Control (0x0202)
//   EP 2: Humidity Sensor (0x0307)           [optional via Kconfig, default on]
//   EP 3: Temperature Sensor (0x0302)        [optional via Kconfig, default on]
//   EP 4..10: On/Off Plug-in Units (0x010A)  [Swing V/H, ECO, BOOST, Mildew, Frost Wash, Buzzer]
class MatterAcBridge {
 public:
  esp_err_t init(esp_matter::node_t *node, TaiXiaUart *uart);

  // Invoked by esp_matter attribute callback (runs on CHIP thread).
  esp_err_t on_attribute_update(esp_matter::attribute::callback_type_t type,
                                uint16_t endpoint_id,
                                uint32_t cluster_id,
                                uint32_t attribute_id,
                                esp_matter_attr_val_t *val);

  // Thread-safe entry point called from TaiXiaUart task whenever a new AC status arrives.
  void notify_ac_state(const AirConditionerState &state);

 private:
  void apply_state_on_chip_thread(const AirConditionerState &state);
  void schedule_deferred_sync(uint32_t delay_ms);
  static void on_deferred_sync_timer(chip::System::Layer *layer, void *ctx);
  void sync_fan_control(const AirConditionerState &state);
  void sync_measured_humidity(uint16_t humidity_pct);
  void sync_measured_outdoor_temp(int16_t temp_c);
  void mark_matter_write();
  void update_u8(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, uint8_t value);
  void update_i16(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, int16_t value);
  void update_nullable_i16(uint16_t ep, uint32_t cluster_id, uint32_t attr_id,
                           nullable<int16_t> value);
  void update_bool(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, bool value);

  void attach_fixed_label(esp_matter::endpoint_t *ep, const char *name);
  uint16_t create_switch_endpoint(esp_matter::node_t *node, const char *name, bool initial_on);

  TaiXiaUart *uart_ = nullptr;

  uint16_t ep_thermostat_ = 0;
  uint16_t ep_humidity_ = 0;
  uint16_t ep_outdoor_temp_ = 0;
  uint16_t ep_swing_vertical_ = 0;
  uint16_t ep_swing_horizontal_ = 0;
  uint16_t ep_eco_ = 0;
  uint16_t ep_boost_ = 0;
  uint16_t ep_mildew_proof_ = 0;
  uint16_t ep_frost_wash_ = 0;
  uint16_t ep_beeper_ = 0;

  bool syncing_from_ac_ = false;
  bool has_last_synced_ = false;
  AirConditionerState last_synced_{};
  // Settle window after a Matter-originated write before AC status is pushed back.
  static constexpr uint32_t kWriteSettleMs = 1500;
  MatterSyncPolicy sync_policy_{kWriteSettleMs};
  // Deduplicates EnsureDeadband() cascading a setpoint write onto its paired setpoint.
  SetpointDeduplicator setpoint_dedup_{100};
  bool deferred_sync_armed_ = false;
  AcMode last_active_mode_ = AcMode::kCool;
};

}  // namespace taixia
