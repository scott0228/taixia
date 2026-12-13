#pragma once

#include <cstdint>

#include "esp_err.h"
#include "esp_matter.h"
#include "sync_policy.h"
#include "system/SystemLayer.h"
#include "taixia_codec.h"

namespace taixia {

class TaiXiaUart;

// Maps Hitachi TaiSEIA AC state/commands onto Matter endpoints, exposed as a
// Matter Bridge so controllers (Apple Home, etc.) pick up each endpoint's name
// from BridgedDeviceBasicInformation.NodeLabel. EP 1 is the Aggregator; every
// AC function below is a Bridged Node under it (auto-filtered by detected AC
// capabilities and Kconfig):
//   冷氣      Thermostat (0x0301) [+ FanControl RockUpDown for vertical swing]
//   風扇      Fan (0x002B) [FanControl + RockLeftRight (or RockUpDown fallback)]
//   送風／除濕／自動  On/Off Plug-in Unit (0x010A)  modes Apple Home's dial cannot select
//   室內濕度  Humidity Sensor (0x0307)
//   室外溫度  Temperature Sensor (0x0302)
//   冷氣異常  Contact Sensor (0x0015)        open = AC reports a non-zero error code
//   節電模式／速冷模式／機體防霉／凍結洗淨／蜂鳴器
//             On/Off Plug-in Unit (0x010A)
class MatterAcBridge {
 public:
  esp_err_t init(esp_matter::node_t *node,
                 TaiXiaUart *uart,
                 const AirConditionerCapabilities &caps = AirConditionerCapabilities::all_enabled());

  // Invoked by esp_matter attribute callback (runs on CHIP thread).
  esp_err_t on_attribute_update(esp_matter::attribute::callback_type_t type,
                                uint16_t endpoint_id,
                                uint32_t cluster_id,
                                uint32_t attribute_id,
                                esp_matter_attr_val_t *val);

  // Thread-safe entry point called from TaiXiaUart task whenever a new AC status arrives.
  void notify_ac_state(const AirConditionerState &state);

  struct Diag {
    uint32_t cb_count = 0;
    uint16_t last_ep = 0;
    uint32_t last_cluster = 0;
    uint32_t last_attr = 0;
    uint32_t last_val = 0;
    uint16_t ep_thermostat = 0;
    uint16_t ep_fan = 0;
    uint16_t ep_mode_fan = 0;
    uint16_t ep_mode_dry = 0;
    uint16_t ep_mode_auto = 0;
    uint16_t ep_eco = 0;
    uint16_t ep_boost = 0;
    uint16_t ep_mildew = 0;
    uint16_t ep_frost_wash = 0;
    uint16_t ep_beeper = 0;
  };
  Diag get_diag() const;

  // Writes the bridge fields of the /status "diag" object as a comma-prefixed fragment.
  // Returns bytes written (excluding NUL) or -1 on error/truncation.
  int write_status_json(char *buf, size_t len) const;

 private:
  static constexpr uint32_t kWriteSettleMs = 1500;

  void apply_state_on_chip_thread(const AirConditionerState &state);
  void schedule_deferred_sync(uint32_t delay_ms);
  static void on_deferred_sync_timer(chip::System::Layer *layer, void *ctx);
  void sync_fan_control(const AirConditionerState &state);
  void sync_fan_endpoint(uint16_t ep, uint8_t rock_mask, const AirConditionerState &state);
  void sync_measured_humidity(uint16_t humidity_pct);
  void sync_measured_outdoor_temp(int16_t temp_c);
  void sync_fault(bool fault);
  void handle_fan_control_update(uint16_t ep, uint32_t attribute_id,
                                 const esp_matter_attr_val_t *val);
  void handle_mode_switch(uint16_t ep, bool on, AcMode target);
  void restore_mode_switch_async(uint16_t ep, AcMode target);
  void handle_fan_speed(FanSpeed speed);
  int16_t clamp_temp_c(int16_t temp_c) const;
  void current_effective_power_mode(bool &power, AcMode &mode) const;
  void set_expected_power_mode(bool power, AcMode mode);
  void mark_matter_write();
  void update_u8(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, uint8_t value);
  void update_i16(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, int16_t value);
  void update_nullable_i16(uint16_t ep, uint32_t cluster_id, uint32_t attr_id,
                           nullable<int16_t> value);
  void update_bool(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, bool value);

  esp_matter::endpoint_t *create_bridged_endpoint(esp_matter::node_t *node,
                                                  const char *unique_id,
                                                  const char *name);
  uint16_t create_switch_endpoint(esp_matter::node_t *node, const char *unique_id,
                                  const char *name, bool initial_on);

  TaiXiaUart *uart_ = nullptr;
  esp_matter::endpoint_t *aggregator_ = nullptr;
  AirConditionerCapabilities caps_ = AirConditionerCapabilities::all_enabled();

  uint16_t ep_thermostat_ = 0;
  bool thermostat_has_fan_ = false;
  uint8_t thermostat_rock_mask_ = 0;
  uint16_t ep_fan_ = 0;
  uint8_t fan_rock_mask_ = 0;
  uint16_t ep_mode_fan_only_ = 0;
  uint16_t ep_mode_dry_ = 0;
  uint16_t ep_mode_auto_ = 0;
  uint16_t ep_fault_ = 0;
  uint16_t ep_humidity_ = 0;
  uint16_t ep_outdoor_temp_ = 0;
  uint16_t ep_eco_ = 0;
  uint16_t ep_boost_ = 0;
  uint16_t ep_mildew_proof_ = 0;
  uint16_t ep_frost_wash_ = 0;
  uint16_t ep_beeper_ = 0;

  bool syncing_from_ac_ = false;
  bool has_last_synced_ = false;
  AirConditionerState last_synced_{};
  // Settle window after a Matter-originated write before requesting a fresh AC poll.
  MatterSyncPolicy sync_policy_{kWriteSettleMs};
  // Deduplicates EnsureDeadband() cascading a setpoint write onto its paired setpoint.
  SetpointDeduplicator setpoint_dedup_{100};
  bool deferred_sync_armed_ = false;
  AcMode last_active_mode_ = AcMode::kCool;
  // Tracks the latest intended power/mode on the CHIP thread so rapid back-to-back
  // Matter commands (before the AC settles and reports back) do not misread stale state.
  bool has_expected_state_ = false;
  bool expected_power_ = false;
  AcMode expected_mode_ = AcMode::kCool;

  volatile uint32_t diag_cb_count_ = 0;
  volatile uint16_t diag_last_ep_ = 0;
  volatile uint32_t diag_last_cluster_ = 0;
  volatile uint32_t diag_last_attr_ = 0;
  volatile uint32_t diag_last_val_ = 0;
};

}  // namespace taixia
