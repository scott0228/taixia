#include "matter_ac_bridge.h"

#include <algorithm>
#include <cstring>
#include <cmath>

#include "app/clusters/boolean-state-server/BooleanStateCluster.h"
#include "app/clusters/fan-control-server/FanControlCluster.h"
#include "app/data-model/Nullable.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "platform/CHIPDeviceLayer.h"
#include "sdkconfig.h"
#include "taixia_uart.h"

// esp_matter 1.6 serves these clusters from code-driven cluster objects, so
// attribute::update() cannot change their read-only attributes (it returns
// ESP_ERR_NOT_SUPPORTED). esp_matter defines these entry points in
// data_model_provider/clusters/*/integration.cpp, but that directory is not on
// the public include path, so they are declared here. A signature mismatch
// fails at link time.
namespace chip::app::Clusters {
namespace RelativeHumidityMeasurement {
CHIP_ERROR SetMeasuredValue(EndpointId endpointId, DataModel::Nullable<uint16_t> measuredValue);
}  // namespace RelativeHumidityMeasurement
namespace TemperatureMeasurement {
CHIP_ERROR SetMeasuredValue(EndpointId endpointId, DataModel::Nullable<int16_t> measuredValue);
}  // namespace TemperatureMeasurement
namespace FanControl {
FanControlCluster *FindClusterOnEndpoint(EndpointId endpointId);
}  // namespace FanControl
namespace BooleanState {
BooleanStateCluster *FindClusterOnEndpoint(EndpointId endpointId);
}  // namespace BooleanState
}  // namespace chip::app::Clusters

namespace taixia {

namespace {

using namespace esp_matter;
using namespace esp_matter::attribute;
using namespace chip::app::Clusters;

constexpr const char *kTag = "taixia.matter";
constexpr int16_t kMinTempC = 16;
constexpr int16_t kMaxTempC = 32;
constexpr int16_t kMinIndoorTempC = -10;
constexpr int16_t kMaxIndoorTempC = 60;
constexpr int16_t kMinOutdoorTempC = -20;
constexpr int16_t kMaxOutdoorTempC = 60;
// Extra slack so the deferred sync runs just after the settle window closes.
constexpr uint32_t kDeferredSyncSlackMs = 50;

inline uint32_t now_ms() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

uint8_t ac_mode_to_matter_system_mode(bool power, AcMode mode) {
  if (!power) {
    return static_cast<uint8_t>(Thermostat::SystemModeEnum::kOff);
  }
  switch (mode) {
    case AcMode::kCool:
      return static_cast<uint8_t>(Thermostat::SystemModeEnum::kCool);
    case AcMode::kHeat:
      return static_cast<uint8_t>(Thermostat::SystemModeEnum::kHeat);
    case AcMode::kDry:
      return static_cast<uint8_t>(Thermostat::SystemModeEnum::kDry);
    case AcMode::kFanOnly:
      return static_cast<uint8_t>(Thermostat::SystemModeEnum::kFanOnly);
    case AcMode::kAuto:
    default:
      return static_cast<uint8_t>(Thermostat::SystemModeEnum::kAuto);
  }
}

FanControl::FanModeEnum fan_speed_to_matter_mode(bool power, FanSpeed speed) {
  if (!power) {
    return FanControl::FanModeEnum::kOff;
  }
  switch (speed) {
    case FanSpeed::kQuiet:
    case FanSpeed::kLow:
      return FanControl::FanModeEnum::kLow;
    case FanSpeed::kMedium:
      return FanControl::FanModeEnum::kMedium;
    case FanSpeed::kHigh:
    case FanSpeed::kFocus:
    case FanSpeed::kDiffuse:
      return FanControl::FanModeEnum::kHigh;
    case FanSpeed::kAuto:
    default:
      return FanControl::FanModeEnum::kAuto;
  }
}

uint8_t fan_speed_to_percent(bool power, FanSpeed speed) {
  if (!power) {
    return 0;
  }
  switch (speed) {
    case FanSpeed::kQuiet:
    case FanSpeed::kLow:
      return 33;
    case FanSpeed::kMedium:
      return 66;
    case FanSpeed::kHigh:
    case FanSpeed::kFocus:
    case FanSpeed::kDiffuse:
      return 100;
    case FanSpeed::kAuto:
    default:
      return 50;
  }
}

int16_t clamp_temp_c(int16_t temp_c) {
  return std::max(kMinTempC, std::min(kMaxTempC, temp_c));
}

}  // namespace

// Creates a Bridged Node endpoint under the aggregator whose
// BridgedDeviceBasicInformation.NodeLabel carries the display name; the caller
// then adds the actual device type (thermostat, sensor, plug-in unit) to it.
endpoint_t *MatterAcBridge::create_bridged_endpoint(node_t *node, const char *unique_id,
                                                    const char *name) {
  endpoint::bridged_node::config_t cfg;
  strlcpy(cfg.bridged_device_basic_information.unique_id, unique_id,
          sizeof(cfg.bridged_device_basic_information.unique_id));
  endpoint_t *ep = endpoint::bridged_node::create(node, &cfg, ENDPOINT_FLAG_BRIDGE, this);
  if (!ep) {
    ESP_LOGE(kTag, "Failed to create bridged node: %s", unique_id);
    return nullptr;
  }

  cluster_t *info = cluster::get(ep, BridgedDeviceBasicInformation::Id);
  if (!info || !cluster::bridged_device_basic_information::attribute::create_node_label(
                   info, const_cast<char *>(name), strlen(name))) {
    ESP_LOGE(kTag, "Failed to set NodeLabel for bridged node: %s", unique_id);
    endpoint::destroy(node, ep);
    return nullptr;
  }

  if (endpoint::set_parent_endpoint(ep, aggregator_) != ESP_OK) {
    ESP_LOGE(kTag, "Failed to attach bridged node to aggregator: %s", unique_id);
    endpoint::destroy(node, ep);
    return nullptr;
  }
  return ep;
}

uint16_t MatterAcBridge::create_switch_endpoint(node_t *node, const char *unique_id,
                                                const char *name, bool initial_on) {
  endpoint_t *ep = create_bridged_endpoint(node, unique_id, name);
  if (!ep) {
    return 0;
  }
  // A slimmed-down On/Off Plug-in Unit: only Identify + OnOff. The stock
  // on_off_plug_in_unit::add also creates Groups, ScenesManagement and the
  // OnOff Lighting feature; across ten switch endpoints that costs enough heap
  // on the ESP32-C3 to make BLE commissioning run out of memory, and Apple
  // Home only needs OnOff to show a switch.
  endpoint::on_off_plug_in_unit::config_t cfg;
  cfg.on_off.on_off = initial_on;
  if (endpoint::add_device_type(ep, endpoint::on_off_plug_in_unit::get_device_type_id(),
                                endpoint::on_off_plug_in_unit::get_device_type_version()) !=
      ESP_OK) {
    ESP_LOGE(kTag, "Failed to add device type to bridged node: %s", unique_id);
    endpoint::destroy(node, ep);
    return 0;
  }
  cluster_t *identify = cluster::identify::create(ep, &cfg.identify, CLUSTER_FLAG_SERVER);
  // cluster::on_off::create() already registers Off, On, and Toggle commands.
  cluster_t *on_off = cluster::on_off::create(ep, &cfg.on_off, CLUSTER_FLAG_SERVER);
  if (!identify || !on_off) {
    ESP_LOGE(kTag, "Failed to create On/Off clusters on bridged node: %s", unique_id);
    endpoint::destroy(node, ep);
    return 0;
  }
  const uint16_t id = endpoint::get_id(ep);
  ESP_LOGI(kTag, "Created bridged switch endpoint #%u (%s)", id, unique_id);
  return id;
}

esp_err_t MatterAcBridge::init(node_t *node, TaiXiaUart *uart) {
  if (!node || !uart) {
    return ESP_ERR_INVALID_ARG;
  }
  uart_ = uart;

  // EP 1: Aggregator — every AC function below is a Bridged Node under it.
  endpoint::aggregator::config_t aggregator_cfg;
  aggregator_ = endpoint::aggregator::create(node, &aggregator_cfg, ENDPOINT_FLAG_NONE, nullptr);
  if (!aggregator_) {
    ESP_LOGE(kTag, "Failed to create Aggregator endpoint");
    return ESP_FAIL;
  }
  ESP_LOGI(kTag, "Created Aggregator endpoint #%u", endpoint::get_id(aggregator_));

  // EP 2: Thermostat (0x0301)
  endpoint::thermostat::config_t thermo_cfg;
  thermo_cfg.thermostat.local_temperature = nullable<int16_t>();
  thermo_cfg.thermostat.control_sequence_of_operation =
      static_cast<uint8_t>(Thermostat::ControlSequenceOfOperationEnum::kCoolingAndHeating);
  thermo_cfg.thermostat.system_mode = static_cast<uint8_t>(Thermostat::SystemModeEnum::kOff);
  thermo_cfg.thermostat.feature_flags = cluster::thermostat::feature::cooling::get_id() |
                                        cluster::thermostat::feature::heating::get_id() |
                                        cluster::thermostat::feature::auto_mode::get_id();
  thermo_cfg.thermostat.features.cooling.occupied_cooling_setpoint = 2600;
  thermo_cfg.thermostat.features.heating.occupied_heating_setpoint = 2600;
  thermo_cfg.thermostat.features.auto_mode.min_setpoint_dead_band = 0;

  endpoint_t *ep1 = create_bridged_endpoint(node, "taixia-ac", "冷氣");
  if (!ep1) {
    ESP_LOGE(kTag, "Failed to create Thermostat bridged node");
    return ESP_FAIL;
  }
  if (endpoint::thermostat::add(ep1, &thermo_cfg) != ESP_OK) {
    ESP_LOGE(kTag, "Failed to add Thermostat device type");
    endpoint::destroy(node, ep1);
    return ESP_FAIL;
  }
  ep_thermostat_ = endpoint::get_id(ep1);

  cluster_t *thermo_cluster = cluster::get(ep1, Thermostat::Id);
  if (thermo_cluster) {
    cluster::thermostat::attribute::create_abs_min_cool_setpoint_limit(thermo_cluster, kMinTempC * 100);
    cluster::thermostat::attribute::create_abs_max_cool_setpoint_limit(thermo_cluster, kMaxTempC * 100);
    cluster::thermostat::attribute::create_abs_min_heat_setpoint_limit(thermo_cluster, kMinTempC * 100);
    cluster::thermostat::attribute::create_abs_max_heat_setpoint_limit(thermo_cluster, kMaxTempC * 100);
    cluster::thermostat::attribute::create_min_cool_setpoint_limit(thermo_cluster, kMinTempC * 100);
    cluster::thermostat::attribute::create_max_cool_setpoint_limit(thermo_cluster, kMaxTempC * 100);
    cluster::thermostat::attribute::create_min_heat_setpoint_limit(thermo_cluster, kMinTempC * 100);
    cluster::thermostat::attribute::create_max_heat_setpoint_limit(thermo_cluster, kMaxTempC * 100);
  }

  ESP_LOGI(kTag, "Created Thermostat endpoint #%u", ep_thermostat_);

#if CONFIG_TAIXIA_EP_FAN
  {
    // Separate Fan tile: Apple Home shows a speed slider for it, which it does
    // not for a FanControl cluster sitting on the thermostat endpoint.
    endpoint::fan::config_t fan_cfg;
    fan_cfg.fan_control.fan_mode = static_cast<uint8_t>(FanControl::FanModeEnum::kOff);
    fan_cfg.fan_control.fan_mode_sequence =
        static_cast<uint8_t>(FanControl::FanModeSequenceEnum::kOffLowMedHighAuto);
    fan_cfg.fan_control.percent_setting = nullable<uint8_t>(0);
    fan_cfg.fan_control.percent_current = 0;
    endpoint_t *ep = create_bridged_endpoint(node, "taixia-fan", "風扇");
    if (ep) {
      if (endpoint::fan::add(ep, &fan_cfg) == ESP_OK) {
        cluster_t *fan_cluster = cluster::get(ep, FanControl::Id);
        if (fan_cluster) {
          cluster::fan_control::feature::fan_auto::add(fan_cluster);
        }
        ep_fan_ = endpoint::get_id(ep);
        ESP_LOGI(kTag, "Created Fan endpoint #%u", ep_fan_);
      } else {
        ESP_LOGE(kTag, "Failed to add Fan device type");
        endpoint::destroy(node, ep);
      }
    }
  }
#endif

#if CONFIG_TAIXIA_EP_MODE_FAN_ONLY
  ep_mode_fan_only_ = create_switch_endpoint(node, "taixia-mode-fan", "送風", false);
#endif
#if CONFIG_TAIXIA_EP_MODE_DRY
  ep_mode_dry_ = create_switch_endpoint(node, "taixia-mode-dry", "除濕", false);
#endif
#if CONFIG_TAIXIA_EP_MODE_AUTO
  ep_mode_auto_ = create_switch_endpoint(node, "taixia-mode-auto", "自動", false);
#endif

#if CONFIG_TAIXIA_EP_INDOOR_HUMIDITY
  {
    endpoint::humidity_sensor::config_t hum_cfg;
    hum_cfg.relative_humidity_measurement.measured_value = nullable<uint16_t>();
    hum_cfg.relative_humidity_measurement.min_measured_value = nullable<uint16_t>(0);
    hum_cfg.relative_humidity_measurement.max_measured_value = nullable<uint16_t>(10000);
    endpoint_t *ep = create_bridged_endpoint(node, "taixia-humidity", "室內濕度");
    if (ep) {
      if (endpoint::humidity_sensor::add(ep, &hum_cfg) == ESP_OK) {
        ep_humidity_ = endpoint::get_id(ep);
        ESP_LOGI(kTag, "Created Indoor Humidity endpoint #%u", ep_humidity_);
      } else {
        ESP_LOGE(kTag, "Failed to add Humidity Sensor device type");
        endpoint::destroy(node, ep);
      }
    }
  }
#endif

#if CONFIG_TAIXIA_EP_OUTDOOR_TEMP
  {
    endpoint::temperature_sensor::config_t temp_cfg;
    temp_cfg.temperature_measurement.measured_value = nullable<int16_t>();
    temp_cfg.temperature_measurement.min_measured_value =
        nullable<int16_t>(kMinOutdoorTempC * 100);
    temp_cfg.temperature_measurement.max_measured_value =
        nullable<int16_t>(kMaxOutdoorTempC * 100);
    endpoint_t *ep = create_bridged_endpoint(node, "taixia-outdoor-temp", "室外溫度");
    if (ep) {
      if (endpoint::temperature_sensor::add(ep, &temp_cfg) == ESP_OK) {
        ep_outdoor_temp_ = endpoint::get_id(ep);
        ESP_LOGI(kTag, "Created Outdoor Temperature endpoint #%u", ep_outdoor_temp_);
      } else {
        ESP_LOGE(kTag, "Failed to add Temperature Sensor device type");
        endpoint::destroy(node, ep);
      }
    }
  }
#endif

#if CONFIG_TAIXIA_EP_FAULT
  {
    // Contact Sensor: StateValue true = contact (closed) = normal; false = open = fault.
    endpoint::contact_sensor::config_t fault_cfg;
    fault_cfg.boolean_state.state_value = true;
    endpoint_t *ep = create_bridged_endpoint(node, "taixia-fault", "冷氣異常");
    if (ep) {
      if (endpoint::contact_sensor::add(ep, &fault_cfg) == ESP_OK) {
        ep_fault_ = endpoint::get_id(ep);
        ESP_LOGI(kTag, "Created Fault (contact sensor) endpoint #%u", ep_fault_);
      } else {
        ESP_LOGE(kTag, "Failed to add Contact Sensor device type");
        endpoint::destroy(node, ep);
      }
    }
  }
#endif

#if CONFIG_TAIXIA_EP_SWING_VERTICAL
  ep_swing_vertical_ = create_switch_endpoint(node, "taixia-swing-v", "上下擺風", false);
#endif
#if CONFIG_TAIXIA_EP_SWING_HORIZONTAL
  ep_swing_horizontal_ = create_switch_endpoint(node, "taixia-swing-h", "左右擺風", false);
#endif
#if CONFIG_TAIXIA_EP_ECO
  ep_eco_ = create_switch_endpoint(node, "taixia-eco", "節電模式", false);
#endif
#if CONFIG_TAIXIA_EP_BOOST
  ep_boost_ = create_switch_endpoint(node, "taixia-boost", "速冷模式", false);
#endif
#if CONFIG_TAIXIA_EP_MILDEW_PROOF
  ep_mildew_proof_ = create_switch_endpoint(node, "taixia-mildew", "機體防霉", false);
#endif
#if CONFIG_TAIXIA_EP_FROST_WASH
  ep_frost_wash_ = create_switch_endpoint(node, "taixia-frost-wash", "凍結洗淨", false);
#endif
#if CONFIG_TAIXIA_EP_BEEPER
  ep_beeper_ = create_switch_endpoint(node, "taixia-buzzer", "蜂鳴器", true);
#endif

  return ESP_OK;
}

esp_err_t MatterAcBridge::on_attribute_update(attribute::callback_type_t type,
                                              uint16_t endpoint_id,
                                              uint32_t cluster_id,
                                              uint32_t attribute_id,
                                              esp_matter_attr_val_t *val) {
  if (type != POST_UPDATE || !val || !uart_ || syncing_from_ac_) {
    return ESP_OK;
  }

  if (endpoint_id == ep_thermostat_) {
    if (cluster_id == Thermostat::Id) {
      if (attribute_id == Thermostat::Attributes::SystemMode::Id) {
        const auto sys_mode = static_cast<Thermostat::SystemModeEnum>(val->val.u8);
        mark_matter_write();
        switch (sys_mode) {
          case Thermostat::SystemModeEnum::kOff:
            set_expected_power_mode(false, last_active_mode_);
            ESP_LOGI(kTag, "Matter -> AC: Power OFF");
            uart_->set_power_and_mode(false, last_active_mode_);
            break;
          case Thermostat::SystemModeEnum::kCool:
            last_active_mode_ = AcMode::kCool;
            set_expected_power_mode(true, AcMode::kCool);
            ESP_LOGI(kTag, "Matter -> AC: COOL");
            uart_->set_power_and_mode(true, AcMode::kCool);
            break;
          case Thermostat::SystemModeEnum::kHeat:
            last_active_mode_ = AcMode::kHeat;
            set_expected_power_mode(true, AcMode::kHeat);
            ESP_LOGI(kTag, "Matter -> AC: HEAT");
            uart_->set_power_and_mode(true, AcMode::kHeat);
            break;
          case Thermostat::SystemModeEnum::kDry:
            last_active_mode_ = AcMode::kDry;
            set_expected_power_mode(true, AcMode::kDry);
            ESP_LOGI(kTag, "Matter -> AC: DRY");
            uart_->set_power_and_mode(true, AcMode::kDry);
            break;
          case Thermostat::SystemModeEnum::kFanOnly:
            last_active_mode_ = AcMode::kFanOnly;
            set_expected_power_mode(true, AcMode::kFanOnly);
            ESP_LOGI(kTag, "Matter -> AC: FAN_ONLY");
            uart_->set_power_and_mode(true, AcMode::kFanOnly);
            break;
          case Thermostat::SystemModeEnum::kAuto:
          default:
            last_active_mode_ = AcMode::kAuto;
            set_expected_power_mode(true, AcMode::kAuto);
            ESP_LOGI(kTag, "Matter -> AC: AUTO");
            uart_->set_power_and_mode(true, AcMode::kAuto);
            break;
        }
      } else if (attribute_id == Thermostat::Attributes::OccupiedCoolingSetpoint::Id ||
                 attribute_id == Thermostat::Attributes::OccupiedHeatingSetpoint::Id) {
        const int16_t temp_c = clamp_temp_c(static_cast<int16_t>(std::lround(val->val.i16 / 100.0f)));
        if (setpoint_dedup_.should_send(temp_c, now_ms())) {
          mark_matter_write();
          ESP_LOGI(kTag, "Matter -> AC: Target temp = %d C", static_cast<int>(temp_c));
          uart_->set_target_temp(temp_c);
        }
      }
    }
    return ESP_OK;
  }

  if (endpoint_id == ep_fan_ && cluster_id == FanControl::Id) {
    if (attribute_id == FanControl::Attributes::FanMode::Id) {
      switch (static_cast<FanControl::FanModeEnum>(val->val.u8)) {
        case FanControl::FanModeEnum::kOff:
          mark_matter_write();
          set_expected_power_mode(false, last_active_mode_);
          ESP_LOGI(kTag, "Matter -> AC: Fan OFF (power off)");
          uart_->set_power_and_mode(false, last_active_mode_);
          break;
        case FanControl::FanModeEnum::kLow:
          handle_fan_speed(FanSpeed::kLow);
          break;
        case FanControl::FanModeEnum::kMedium:
          handle_fan_speed(FanSpeed::kMedium);
          break;
        case FanControl::FanModeEnum::kHigh:
        case FanControl::FanModeEnum::kOn:
          // FanControlCluster maps kOn -> kHigh per Matter spec.
          handle_fan_speed(FanSpeed::kHigh);
          break;
        case FanControl::FanModeEnum::kAuto:
        case FanControl::FanModeEnum::kSmart:
        default:
          handle_fan_speed(FanSpeed::kAuto);
          break;
      }
    } else if (attribute_id == FanControl::Attributes::PercentSetting::Id) {
      switch (percent_setting_action(val->val.u8)) {
        case PercentAction::kIgnore:
          // Null PercentSetting only accompanies FanMode=Auto, which is handled above.
          break;
        case PercentAction::kPowerOff:
          mark_matter_write();
          set_expected_power_mode(false, last_active_mode_);
          uart_->set_power_and_mode(false, last_active_mode_);
          break;
        case PercentAction::kLow:
          handle_fan_speed(FanSpeed::kLow);
          break;
        case PercentAction::kMedium:
          handle_fan_speed(FanSpeed::kMedium);
          break;
        case PercentAction::kHigh:
          handle_fan_speed(FanSpeed::kHigh);
          break;
      }
    }
    return ESP_OK;
  }

  if (endpoint_id != 0 && cluster_id == OnOff::Id &&
      attribute_id == OnOff::Attributes::OnOff::Id) {
    const bool on = val->val.b;
    if (endpoint_id == ep_mode_fan_only_) {
      handle_mode_switch(endpoint_id, on, AcMode::kFanOnly);
    } else if (endpoint_id == ep_mode_dry_) {
      handle_mode_switch(endpoint_id, on, AcMode::kDry);
    } else if (endpoint_id == ep_mode_auto_) {
      handle_mode_switch(endpoint_id, on, AcMode::kAuto);
    } else if (endpoint_id == ep_swing_vertical_) {
      mark_matter_write();
      uart_->set_swing_vertical(on);
    } else if (endpoint_id == ep_swing_horizontal_) {
      mark_matter_write();
      uart_->set_swing_horizontal(on);
    } else if (endpoint_id == ep_eco_) {
      mark_matter_write();
      uart_->set_eco(on);
    } else if (endpoint_id == ep_boost_) {
      mark_matter_write();
      uart_->set_boost(on);
    } else if (endpoint_id == ep_mildew_proof_) {
      mark_matter_write();
      uart_->set_mildew_proof(on);
    } else if (endpoint_id == ep_frost_wash_) {
      mark_matter_write();
      uart_->set_frost_wash(on);
    } else if (endpoint_id == ep_beeper_) {
      mark_matter_write();
      uart_->set_beeper(on);
    }
  }

  return ESP_OK;
}

void MatterAcBridge::notify_ac_state(const AirConditionerState &state) {
  if (!state.valid) {
    return;
  }
  chip::DeviceLayer::SystemLayer().ScheduleLambda([this]() {
    if (this->uart_) {
      this->apply_state_on_chip_thread(this->uart_->get_state());
    }
  });
}

void MatterAcBridge::current_effective_power_mode(bool &power, AcMode &mode) const {
  if (has_expected_state_) {
    power = expected_power_;
    mode = expected_mode_;
    return;
  }
  const AirConditionerState st = uart_->get_state();
  power = st.power;
  mode = st.mode;
}

void MatterAcBridge::set_expected_power_mode(bool power, AcMode mode) {
  has_expected_state_ = true;
  expected_power_ = power;
  expected_mode_ = mode;
}

void MatterAcBridge::restore_mode_switch_async(uint16_t ep, AcMode target) {
  chip::DeviceLayer::SystemLayer().ScheduleLambda([this, ep, target]() {
    if (!this->uart_) {
      return;
    }
    bool power = false;
    AcMode mode = AcMode::kCool;
    this->current_effective_power_mode(power, mode);
    this->syncing_from_ac_ = true;
    this->update_bool(ep, OnOff::Id, OnOff::Attributes::OnOff::Id,
                      mode_switch_is_on(power, mode, target));
    this->syncing_from_ac_ = false;
  });
}

void MatterAcBridge::handle_mode_switch(uint16_t ep, bool on, AcMode target) {
  bool cur_power = false;
  AcMode cur_mode = AcMode::kCool;
  current_effective_power_mode(cur_power, cur_mode);
  switch (mode_switch_action(on, cur_power, cur_mode, target)) {
    case ModeSwitchAction::kPowerOnWithMode:
      mark_matter_write();
      last_active_mode_ = target;
      set_expected_power_mode(true, target);
      ESP_LOGI(kTag, "Matter -> AC: mode switch ON (mode %u)", static_cast<unsigned>(target));
      uart_->set_power_and_mode(true, target);
      break;
    case ModeSwitchAction::kPowerOff:
      mark_matter_write();
      set_expected_power_mode(false, cur_mode);
      ESP_LOGI(kTag, "Matter -> AC: mode switch OFF (power off)");
      uart_->set_power_and_mode(false, target);
      break;
    case ModeSwitchAction::kIgnore:
      restore_mode_switch_async(ep, target);
      break;
  }
}

void MatterAcBridge::handle_fan_speed(FanSpeed speed) {
  bool cur_power = false;
  AcMode cur_mode = AcMode::kCool;
  current_effective_power_mode(cur_power, cur_mode);
  mark_matter_write();
  if (!cur_power) {
    // Turning the Fan tile on while the AC is off starts fan-only mode.
    last_active_mode_ = AcMode::kFanOnly;
    set_expected_power_mode(true, AcMode::kFanOnly);
    ESP_LOGI(kTag, "Matter -> AC: Fan ON while off -> FAN_ONLY");
    uart_->set_power_and_mode(true, AcMode::kFanOnly);
  }
  uart_->set_fan_speed(speed);
}

void MatterAcBridge::update_u8(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, uint8_t value) {
  if (ep == 0) return;
  esp_matter_attr_val_t val = esp_matter_enum8(value);
  attribute::report(ep, cluster_id, attr_id, &val);
}

void MatterAcBridge::update_i16(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, int16_t value) {
  if (ep == 0) return;
  esp_matter_attr_val_t val = esp_matter_int16(value);
  attribute::report(ep, cluster_id, attr_id, &val);
}

void MatterAcBridge::update_nullable_i16(uint16_t ep, uint32_t cluster_id, uint32_t attr_id,
                                         nullable<int16_t> value) {
  if (ep == 0) return;
  esp_matter_attr_val_t val = esp_matter_nullable_int16(value);
  attribute::report(ep, cluster_id, attr_id, &val);
}

void MatterAcBridge::mark_matter_write() {
  sync_policy_.on_matter_write(now_ms());
  // Debounce post-write status polling until the last Matter write has settled on the AC.
  schedule_deferred_sync(kWriteSettleMs);
}

void MatterAcBridge::schedule_deferred_sync(uint32_t delay_ms) {
  auto &layer = chip::DeviceLayer::SystemLayer();
  if (deferred_sync_armed_) {
    layer.CancelTimer(&MatterAcBridge::on_deferred_sync_timer, this);
    deferred_sync_armed_ = false;
  }
  CHIP_ERROR err = layer.StartTimer(
      chip::System::Clock::Milliseconds32(delay_ms + kDeferredSyncSlackMs),
      &MatterAcBridge::on_deferred_sync_timer, this);
  if (err == CHIP_NO_ERROR) {
    deferred_sync_armed_ = true;
  } else {
    ESP_LOGW(kTag, "Failed to arm deferred sync timer: %" CHIP_ERROR_FORMAT, err.Format());
  }
}

void MatterAcBridge::on_deferred_sync_timer(chip::System::Layer *, void *ctx) {
  auto *self = static_cast<MatterAcBridge *>(ctx);
  self->deferred_sync_armed_ = false;
  if (!self->uart_) {
    return;
  }
  // Settle window has elapsed: poll the AC now so Matter reflects the post-command
  // state rather than a snapshot captured before the AC applied the write.
  self->uart_->request_status_poll();
}

void MatterAcBridge::sync_fan_control(const AirConditionerState &st) {
  auto *fan = FanControl::FindClusterOnEndpoint(ep_fan_);
  if (!fan) {
    ESP_LOGW(kTag, "FanControl cluster not found on endpoint %u", ep_fan_);
    return;
  }
  // SetFanMode derives PercentSetting itself (Auto -> null, Low/Med/High -> 33/66/100).
  // Writing PercentSetting here would make the cluster recompute FanMode from the
  // percentage and turn Auto into Medium.
  const auto status = fan->SetFanMode(fan_speed_to_matter_mode(st.power, st.fan_speed));
  if (status != chip::Protocols::InteractionModel::Status::Success) {
    ESP_LOGW(kTag, "FanControl SetFanMode failed: 0x%02x", static_cast<unsigned>(status));
  }
  fan->SetPercentCurrent(fan_speed_to_percent(st.power, st.fan_speed));
}

void MatterAcBridge::sync_measured_humidity(uint16_t humidity_pct) {
  const uint16_t clamped = std::min<uint16_t>(100, humidity_pct);
  CHIP_ERROR err = RelativeHumidityMeasurement::SetMeasuredValue(
      ep_humidity_, chip::app::DataModel::MakeNullable<uint16_t>(static_cast<uint16_t>(clamped * 100)));
  if (err != CHIP_NO_ERROR) {
    ESP_LOGW(kTag, "Humidity SetMeasuredValue failed: %" CHIP_ERROR_FORMAT, err.Format());
  }
}

void MatterAcBridge::sync_measured_outdoor_temp(int16_t temp_c) {
  chip::app::DataModel::Nullable<int16_t> measured;
  if (temp_c < kMinOutdoorTempC || temp_c > kMaxOutdoorTempC) {
    ESP_LOGW(kTag, "Outdoor temp %d C out of range [%d, %d]; reporting null",
             static_cast<int>(temp_c), static_cast<int>(kMinOutdoorTempC),
             static_cast<int>(kMaxOutdoorTempC));
    measured.SetNull();
  } else {
    measured.SetNonNull(static_cast<int16_t>(temp_c * 100));
  }
  CHIP_ERROR err = TemperatureMeasurement::SetMeasuredValue(ep_outdoor_temp_, measured);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGW(kTag, "Outdoor temp SetMeasuredValue failed: %" CHIP_ERROR_FORMAT, err.Format());
  }
}

void MatterAcBridge::sync_fault(bool fault) {
  auto *cluster = BooleanState::FindClusterOnEndpoint(ep_fault_);
  if (!cluster) {
    ESP_LOGW(kTag, "BooleanState cluster not found on endpoint %u", ep_fault_);
    return;
  }
  // Contact Sensor semantics: true = closed = normal, false = open = fault.
  cluster->SetStateValue(!fault);
}

void MatterAcBridge::update_bool(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, bool value) {
  if (ep == 0) return;
  esp_matter_attr_val_t val = esp_matter_bool(value);
  attribute::report(ep, cluster_id, attr_id, &val);
}

void MatterAcBridge::apply_state_on_chip_thread(const AirConditionerState &st) {
  const uint32_t wait_ms = sync_policy_.defer_ms(now_ms());
  if (wait_ms > 0) {
    // Discard in-flight status snapshots while a Matter write is settling;
    // the deferred timer will trigger a fresh poll once the window closes.
    if (!deferred_sync_armed_) {
      schedule_deferred_sync(wait_ms);
    }
    return;
  }

  syncing_from_ac_ = true;

  if (st.power) {
    last_active_mode_ = st.mode;
  }

  // After a Matter write, overwrite every attribute: a failed or ignored command
  // leaves the AC equal to last_synced_, which a diff-based sync would skip.
  const bool force_full = sync_policy_.take_force_full();
  const bool first = !has_last_synced_ || force_full;

  if (first || st.power != last_synced_.power || st.mode != last_synced_.mode) {
    update_u8(ep_thermostat_, Thermostat::Id, Thermostat::Attributes::SystemMode::Id,
              ac_mode_to_matter_system_mode(st.power, st.mode));
  }

  if (first || st.target_temp_c != last_synced_.target_temp_c) {
    const int16_t setpoint_c100 = clamp_temp_c(st.target_temp_c) * 100;
    update_i16(ep_thermostat_, Thermostat::Id,
               Thermostat::Attributes::OccupiedCoolingSetpoint::Id, setpoint_c100);
    update_i16(ep_thermostat_, Thermostat::Id,
               Thermostat::Attributes::OccupiedHeatingSetpoint::Id, setpoint_c100);
  }

  if (st.has_indoor_temp && (first || !last_synced_.has_indoor_temp ||
                             st.indoor_temp_c != last_synced_.indoor_temp_c)) {
    nullable<int16_t> local_temp;
    if (st.indoor_temp_c < kMinIndoorTempC || st.indoor_temp_c > kMaxIndoorTempC) {
      ESP_LOGW(kTag, "Indoor temp %d C out of range [%d, %d]; reporting null",
               static_cast<int>(st.indoor_temp_c), static_cast<int>(kMinIndoorTempC),
               static_cast<int>(kMaxIndoorTempC));
    } else {
      local_temp = nullable<int16_t>(static_cast<int16_t>(st.indoor_temp_c * 100));
    }
    update_nullable_i16(ep_thermostat_, Thermostat::Id,
                        Thermostat::Attributes::LocalTemperature::Id, local_temp);
  }

  if (ep_fan_ &&
      (first || st.power != last_synced_.power || st.fan_speed != last_synced_.fan_speed)) {
    sync_fan_control(st);
  }

  if (first || st.power != last_synced_.power || st.mode != last_synced_.mode) {
    update_bool(ep_mode_fan_only_, OnOff::Id, OnOff::Attributes::OnOff::Id,
                mode_switch_is_on(st.power, st.mode, AcMode::kFanOnly));
    update_bool(ep_mode_dry_, OnOff::Id, OnOff::Attributes::OnOff::Id,
                mode_switch_is_on(st.power, st.mode, AcMode::kDry));
    update_bool(ep_mode_auto_, OnOff::Id, OnOff::Attributes::OnOff::Id,
                mode_switch_is_on(st.power, st.mode, AcMode::kAuto));
  }

  const bool fault = st.has_error_code && st.error_code != 0;
  const bool last_fault = last_synced_.has_error_code && last_synced_.error_code != 0;
  if (ep_fault_ && (first || fault != last_fault)) {
    if (fault) {
      ESP_LOGW(kTag, "AC reports error code 0x%04x", static_cast<unsigned>(st.error_code));
    }
    sync_fault(fault);
  }

  if (ep_humidity_ && st.has_indoor_humidity &&
      (first || !last_synced_.has_indoor_humidity ||
       st.indoor_humidity != last_synced_.indoor_humidity)) {
    sync_measured_humidity(st.indoor_humidity);
  }

  if (ep_outdoor_temp_ && st.has_outdoor_temp &&
      (first || !last_synced_.has_outdoor_temp ||
       st.outdoor_temp_c != last_synced_.outdoor_temp_c)) {
    sync_measured_outdoor_temp(st.outdoor_temp_c);
  }

  if (ep_swing_vertical_ && (first || st.swing_vertical != last_synced_.swing_vertical)) {
    update_bool(ep_swing_vertical_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.swing_vertical);
  }
  if (ep_swing_horizontal_ && (first || st.swing_horizontal != last_synced_.swing_horizontal)) {
    update_bool(ep_swing_horizontal_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.swing_horizontal);
  }
  if (ep_eco_ && (first || st.eco != last_synced_.eco)) {
    update_bool(ep_eco_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.eco);
  }
  if (ep_boost_ && (first || st.boost != last_synced_.boost)) {
    update_bool(ep_boost_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.boost);
  }
  if (ep_mildew_proof_ && (first || st.mildew_proof != last_synced_.mildew_proof)) {
    update_bool(ep_mildew_proof_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.mildew_proof);
  }
  if (ep_frost_wash_ && (first || st.frost_wash != last_synced_.frost_wash)) {
    update_bool(ep_frost_wash_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.frost_wash);
  }
  if (ep_beeper_ && (first || st.beeper != last_synced_.beeper)) {
    update_bool(ep_beeper_, OnOff::Id, OnOff::Attributes::OnOff::Id, st.beeper);
  }

  last_synced_ = st;
  has_last_synced_ = true;
  set_expected_power_mode(st.power, st.mode);
  syncing_from_ac_ = false;
}

}  // namespace taixia
