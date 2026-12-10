#include "matter_ac_bridge.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "app/clusters/fan-control-server/FanControlCluster.h"
#include "app/data-model/Nullable.h"
#include "esp_log.h"
#include "esp_matter_providers.h"
#include "esp_timer.h"
#include "lib/support/CHIPMem.h"
#include "platform/CHIPDeviceLayer.h"
#include "platform/DeviceInfoProvider.h"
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

// Lightweight DeviceInfoProvider serving per-endpoint FixedLabel entries
// (e.g. "Swing Vertical", "ECO", "Buzzer") without pulling in NVS label storage.
class EndpointLabelProvider final : public chip::DeviceLayer::DeviceInfoProvider {
 public:
  void clear() { count_ = 0; }

  void add(chip::EndpointId ep, const char *name) {
    if (count_ < entries_.size() && name != nullptr) {
      entries_[count_++] = {ep, name};
    }
  }

  FixedLabelIterator *IterateFixedLabel(chip::EndpointId endpoint) override {
    for (size_t i = 0; i < count_; ++i) {
      if (entries_[i].endpoint == endpoint) {
        return chip::Platform::New<SingleLabelIterator>(entries_[i].name);
      }
    }
    return nullptr;
  }

  UserLabelIterator *IterateUserLabel(chip::EndpointId) override { return nullptr; }
  SupportedLocalesIterator *IterateSupportedLocales() override { return nullptr; }
  SupportedCalendarTypesIterator *IterateSupportedCalendarTypes() override { return nullptr; }

 protected:
  CHIP_ERROR SetUserLabelAt(chip::EndpointId, size_t, const UserLabelType &) override {
    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
  }
  CHIP_ERROR DeleteUserLabelAt(chip::EndpointId, size_t) override {
    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
  }
  CHIP_ERROR SetUserLabelLength(chip::EndpointId, size_t) override {
    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
  }
  CHIP_ERROR GetUserLabelLength(chip::EndpointId, size_t &) override {
    return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
  }

 private:
  struct Entry {
    chip::EndpointId endpoint = 0;
    const char *name = nullptr;
  };

  class SingleLabelIterator final : public FixedLabelIterator {
   public:
    explicit SingleLabelIterator(const char *name) : name_(name) {}
    size_t Count() override { return 1; }
    bool Next(FixedLabelType &output) override {
      if (done_) {
        return false;
      }
      done_ = true;
      output.label = chip::CharSpan::fromCharString("name");
      output.value = chip::CharSpan::fromCharString(name_);
      return true;
    }
    void Release() override { chip::Platform::Delete(this); }

   private:
    const char *name_;
    bool done_ = false;
  };

  std::array<Entry, 12> entries_{};
  size_t count_ = 0;
};

EndpointLabelProvider g_label_provider;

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

void MatterAcBridge::attach_fixed_label(endpoint_t *ep, const char *name) {
  if (!ep || !name) {
    return;
  }
  cluster::fixed_label::config_t fl_cfg;
  if (cluster::fixed_label::create(ep, &fl_cfg, CLUSTER_FLAG_SERVER)) {
    g_label_provider.add(endpoint::get_id(ep), name);
  }
}

uint16_t MatterAcBridge::create_switch_endpoint(node_t *node, const char *name, bool initial_on) {
  endpoint::on_off_plug_in_unit::config_t cfg;
  cfg.on_off.on_off = initial_on;
  endpoint_t *ep = endpoint::on_off_plug_in_unit::create(node, &cfg, ENDPOINT_FLAG_NONE, this);
  if (!ep) {
    ESP_LOGE(kTag, "Failed to create switch endpoint: %s", name);
    return 0;
  }
  attach_fixed_label(ep, name);
  const uint16_t id = endpoint::get_id(ep);
  ESP_LOGI(kTag, "Created switch endpoint #%u (%s)", id, name);
  return id;
}

esp_err_t MatterAcBridge::init(node_t *node, TaiXiaUart *uart) {
  if (!node || !uart) {
    return ESP_ERR_INVALID_ARG;
  }
  uart_ = uart;
  g_label_provider.clear();

  // EP 1: Thermostat (0x0301) + Fan Control (0x0202)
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

  endpoint_t *ep1 = endpoint::thermostat::create(node, &thermo_cfg, ENDPOINT_FLAG_NONE, this);
  if (!ep1) {
    ESP_LOGE(kTag, "Failed to create Thermostat endpoint");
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

  cluster::fan_control::config_t fan_cfg;
  fan_cfg.fan_mode = static_cast<uint8_t>(FanControl::FanModeEnum::kAuto);
  fan_cfg.fan_mode_sequence =
      static_cast<uint8_t>(FanControl::FanModeSequenceEnum::kOffLowMedHighAuto);
  fan_cfg.percent_setting = nullable<uint8_t>(50);
  fan_cfg.percent_current = 50;
  cluster_t *fan_cluster = cluster::fan_control::create(ep1, &fan_cfg, CLUSTER_FLAG_SERVER);
  if (fan_cluster) {
    cluster::fan_control::feature::fan_auto::add(fan_cluster);
  }
  ESP_LOGI(kTag, "Created Thermostat + FanControl endpoint #%u", ep_thermostat_);

#if CONFIG_TAIXIA_EP_INDOOR_HUMIDITY
  {
    endpoint::humidity_sensor::config_t hum_cfg;
    hum_cfg.relative_humidity_measurement.measured_value = nullable<uint16_t>();
    hum_cfg.relative_humidity_measurement.min_measured_value = nullable<uint16_t>(0);
    hum_cfg.relative_humidity_measurement.max_measured_value = nullable<uint16_t>(10000);
    endpoint_t *ep = endpoint::humidity_sensor::create(node, &hum_cfg, ENDPOINT_FLAG_NONE, this);
    if (ep) {
      attach_fixed_label(ep, "Indoor Humidity");
      ep_humidity_ = endpoint::get_id(ep);
      ESP_LOGI(kTag, "Created Indoor Humidity endpoint #%u", ep_humidity_);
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
    endpoint_t *ep = endpoint::temperature_sensor::create(node, &temp_cfg, ENDPOINT_FLAG_NONE, this);
    if (ep) {
      attach_fixed_label(ep, "Outdoor Temp");
      ep_outdoor_temp_ = endpoint::get_id(ep);
      ESP_LOGI(kTag, "Created Outdoor Temperature endpoint #%u", ep_outdoor_temp_);
    }
  }
#endif

#if CONFIG_TAIXIA_EP_SWING_VERTICAL
  ep_swing_vertical_ = create_switch_endpoint(node, "Swing Vertical", false);
#endif
#if CONFIG_TAIXIA_EP_SWING_HORIZONTAL
  ep_swing_horizontal_ = create_switch_endpoint(node, "Swing Horizontal", false);
#endif
#if CONFIG_TAIXIA_EP_ECO
  ep_eco_ = create_switch_endpoint(node, "ECO", false);
#endif
#if CONFIG_TAIXIA_EP_BOOST
  ep_boost_ = create_switch_endpoint(node, "BOOST", false);
#endif
#if CONFIG_TAIXIA_EP_MILDEW_PROOF
  ep_mildew_proof_ = create_switch_endpoint(node, "Mildew Proof", false);
#endif
#if CONFIG_TAIXIA_EP_FROST_WASH
  ep_frost_wash_ = create_switch_endpoint(node, "Frost Wash", false);
#endif
#if CONFIG_TAIXIA_EP_BEEPER
  ep_beeper_ = create_switch_endpoint(node, "Buzzer", true);
#endif

#if CONFIG_CUSTOM_DEVICE_INFO_PROVIDER
  esp_matter::set_custom_device_info_provider(&g_label_provider);
#else
  chip::DeviceLayer::SetDeviceInfoProvider(&g_label_provider);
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
            ESP_LOGI(kTag, "Matter -> AC: Power OFF");
            uart_->set_power_and_mode(false, last_active_mode_);
            break;
          case Thermostat::SystemModeEnum::kCool:
            last_active_mode_ = AcMode::kCool;
            ESP_LOGI(kTag, "Matter -> AC: COOL");
            uart_->set_power_and_mode(true, AcMode::kCool);
            break;
          case Thermostat::SystemModeEnum::kHeat:
            last_active_mode_ = AcMode::kHeat;
            ESP_LOGI(kTag, "Matter -> AC: HEAT");
            uart_->set_power_and_mode(true, AcMode::kHeat);
            break;
          case Thermostat::SystemModeEnum::kDry:
            last_active_mode_ = AcMode::kDry;
            ESP_LOGI(kTag, "Matter -> AC: DRY");
            uart_->set_power_and_mode(true, AcMode::kDry);
            break;
          case Thermostat::SystemModeEnum::kFanOnly:
            last_active_mode_ = AcMode::kFanOnly;
            ESP_LOGI(kTag, "Matter -> AC: FAN_ONLY");
            uart_->set_power_and_mode(true, AcMode::kFanOnly);
            break;
          case Thermostat::SystemModeEnum::kAuto:
          default:
            last_active_mode_ = AcMode::kAuto;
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
    } else if (cluster_id == FanControl::Id) {
      if (attribute_id == FanControl::Attributes::FanMode::Id) {
        const auto fan_mode = static_cast<FanControl::FanModeEnum>(val->val.u8);
        mark_matter_write();
        switch (fan_mode) {
          case FanControl::FanModeEnum::kOff:
            uart_->set_power_and_mode(false, last_active_mode_);
            break;
          case FanControl::FanModeEnum::kLow:
            uart_->set_fan_speed(FanSpeed::kLow);
            break;
          case FanControl::FanModeEnum::kMedium:
            uart_->set_fan_speed(FanSpeed::kMedium);
            break;
          case FanControl::FanModeEnum::kHigh:
          case FanControl::FanModeEnum::kOn:
            // FanControlCluster maps kOn -> kHigh per Matter spec.
            uart_->set_fan_speed(FanSpeed::kHigh);
            break;
          case FanControl::FanModeEnum::kAuto:
          case FanControl::FanModeEnum::kSmart:
          default:
            uart_->set_fan_speed(FanSpeed::kAuto);
            break;
        }
      } else if (attribute_id == FanControl::Attributes::PercentSetting::Id) {
        switch (percent_setting_action(val->val.u8)) {
          case PercentAction::kIgnore:
            // Null PercentSetting only accompanies FanMode=Auto, which is handled above.
            break;
          case PercentAction::kPowerOff:
            mark_matter_write();
            uart_->set_power_and_mode(false, last_active_mode_);
            break;
          case PercentAction::kLow:
            mark_matter_write();
            uart_->set_fan_speed(FanSpeed::kLow);
            break;
          case PercentAction::kMedium:
            mark_matter_write();
            uart_->set_fan_speed(FanSpeed::kMedium);
            break;
          case PercentAction::kHigh:
            mark_matter_write();
            uart_->set_fan_speed(FanSpeed::kHigh);
            break;
        }
      }
    }
    return ESP_OK;
  }

  if (cluster_id == OnOff::Id && attribute_id == OnOff::Attributes::OnOff::Id &&
      endpoint_id != 0) {
    const bool on = val->val.b;
    if (endpoint_id == ep_swing_vertical_) {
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
  // Poll fresh AC state once the settle window closes so failed/ignored commands revert
  // and successful writes confirm on the bus instead of relying on a stale snapshot.
  schedule_deferred_sync(kWriteSettleMs);
}

void MatterAcBridge::schedule_deferred_sync(uint32_t delay_ms) {
  auto &sys = chip::DeviceLayer::SystemLayer();
  if (deferred_sync_armed_) {
    sys.CancelTimer(&MatterAcBridge::on_deferred_sync_timer, this);
    deferred_sync_armed_ = false;
  }
  CHIP_ERROR err = sys.StartTimer(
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
  // Request a fresh status poll from the AC so the post-write sync reflects actual hardware state.
  self->uart_->request_status_poll();
}

void MatterAcBridge::sync_fan_control(const AirConditionerState &st) {
  auto *fan = FanControl::FindClusterOnEndpoint(ep_thermostat_);
  if (!fan) {
    ESP_LOGW(kTag, "FanControl cluster not found on endpoint %u", ep_thermostat_);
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

void MatterAcBridge::update_bool(uint16_t ep, uint32_t cluster_id, uint32_t attr_id, bool value) {
  if (ep == 0) return;
  esp_matter_attr_val_t val = esp_matter_bool(value);
  attribute::report(ep, cluster_id, attr_id, &val);
}

void MatterAcBridge::apply_state_on_chip_thread(const AirConditionerState &st) {
  const uint32_t wait_ms = sync_policy_.defer_ms(now_ms());
  if (wait_ms > 0) {
    // Let a recent Matter command settle on the AC; ensure a deferred poll is armed.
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

  if (first || st.power != last_synced_.power || st.fan_speed != last_synced_.fan_speed) {
    sync_fan_control(st);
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
  syncing_from_ac_ = false;
}

}  // namespace taixia
