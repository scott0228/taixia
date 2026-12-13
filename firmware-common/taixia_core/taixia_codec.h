#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace taixia {

// TaiSEIA 101 protocol constants for Air Conditioner (SA_ID = 0x01)
constexpr uint8_t kWriteBit = 0x80;
constexpr uint8_t kSaIdAll = 0x00;
constexpr uint8_t kSaIdClimate = 0x01;

constexpr uint8_t kServiceRegister = 0x00;
constexpr uint8_t kServiceReadServices = 0x07;
constexpr uint8_t kServiceReadStatus = 0x08;

constexpr uint8_t kSvcPower = 0x00;
constexpr uint8_t kSvcMode = 0x01;
constexpr uint8_t kSvcFanSpeed = 0x02;
constexpr uint8_t kSvcTargetTemp = 0x03;
constexpr uint8_t kSvcIndoorTemp = 0x04;
constexpr uint8_t kSvcSwingVertical = 0x0E;
constexpr uint8_t kSvcSwingVerticalLevel = 0x0F;
constexpr uint8_t kSvcSwingHorizontal = 0x10;
constexpr uint8_t kSvcSwingHorizontalLevel = 0x11;
constexpr uint8_t kSvcIndoorHumidity = 0x14;
constexpr uint8_t kSvcMildewProof = 0x17;
constexpr uint8_t kSvcBoost = 0x1A;
constexpr uint8_t kSvcEco = 0x1B;
constexpr uint8_t kSvcBeeper = 0x1E;
constexpr uint8_t kSvcOutdoorTemp = 0x21;
constexpr uint8_t kSvcErrorCode = 0x29;
constexpr uint8_t kSvcFrostWash = 0x39;

constexpr uint8_t kMinFrameLength = 6;
constexpr uint8_t kMaxFrameLength = 200;
constexpr size_t kRxBufferMax = 512;
constexpr uint32_t kRxStaleMs = 250;

enum class AcMode : uint8_t {
  kCool = 0,
  kDry = 1,
  kFanOnly = 2,
  kAuto = 3,
  kHeat = 4,
};

enum class FanSpeed : uint8_t {
  kAuto = 0,
  kQuiet = 1,
  kLow = 2,
  kMedium = 3,
  kHigh = 4,
  kFocus = 5,
  kDiffuse = 6,
};

struct AirConditionerState {
  bool valid = false;
  bool power = false;
  AcMode mode = AcMode::kCool;
  FanSpeed fan_speed = FanSpeed::kAuto;

  int16_t target_temp_c = 26;
  int16_t indoor_temp_c = 25;
  bool has_indoor_temp = false;

  uint16_t indoor_humidity = 50;
  bool has_indoor_humidity = false;

  int16_t outdoor_temp_c = 25;
  bool has_outdoor_temp = false;

  bool swing_vertical = false;
  bool swing_horizontal = false;
  uint8_t swing_horizontal_level = 0;  // TaiSEIA 0x11: 0=swing, 1..5=left75..right75
  bool has_swing_horizontal_level = false;
  bool eco = false;
  bool boost = false;
  bool mildew_proof = false;
  bool frost_wash = false;
  bool beeper = true;  // true = buzzer enabled (TaiSEIA 0x1E == 0)

  uint16_t error_code = 0;  // 0 = no fault
  bool has_error_code = false;
};

struct AirConditionerCapabilities {
  static constexpr uint8_t kStandardFanSpeedMask = 0x1F;

  bool detected = false;
  bool from_service_list = false;  // true when populated from 0x00 or 0x07

  bool mode_cool = true;
  bool mode_dry = true;
  bool mode_fan_only = true;
  bool mode_auto = true;
  bool mode_heat = true;

  int16_t min_temp_c = 16;
  int16_t max_temp_c = 32;

  bool fan_speed = true;
  // Bit n set = FanSpeed value n is selectable (TaiSEIA 0x02 capability lo byte).
  // 0x1F = auto/quiet/low/medium/high; focus (bit 5) / diffuse (bit 6) are model-specific.
  uint8_t fan_speed_mask = kStandardFanSpeedMask;
  bool swing_vertical = true;
  bool swing_horizontal = true;
  bool indoor_humidity = true;
  bool outdoor_temp = true;
  bool error_code = true;
  bool eco = true;
  bool boost = true;
  bool mildew_proof = true;
  bool frost_wash = true;
  bool beeper = true;

  char brand[24] = {};
  char model[24] = {};
  char services_hex[192] = {};

  static AirConditionerCapabilities all_enabled();
  static AirConditionerCapabilities empty();
  bool equal_features(const AirConditionerCapabilities &other) const;
  bool supports_fan_speed(FanSpeed speed) const {
    const auto v = static_cast<uint8_t>(speed);
    return fan_speed && v < 8 && (fan_speed_mask & (1u << v)) != 0;
  }
};

using ShortFrame = std::array<uint8_t, 6>;

// XOR checksum over data[0..len-1]
uint8_t calc_checksum(const uint8_t *data, size_t len);

// Build 6-byte SA register request (SA_ID_ALL, 0x00, 0xFFFF)
ShortFrame build_register_frame();

// Build 6-byte request for supported service list (SA_ID_ALL, 0x07, 0xFFFF)
ShortFrame build_read_services_frame();

// Build 6-byte request for full appliance status (SA_ID_ALL, 0x08, 0xFFFF)
ShortFrame build_read_status_frame();

// Build 6-byte write command for climate service (SA_ID_CLIMATE, WRITE | service_id, value)
ShortFrame build_write_frame(uint8_t service_id, uint16_t value);

// Build 6-byte write command for beeper with Hitachi inverted logic (on=true -> 0x00, on=false -> 0x01)
ShortFrame build_beeper_frame(bool enabled);

// Verify a complete frame's length and XOR checksum
bool verify_frame(const uint8_t *frame, size_t len);

// Check whether a 6-byte frame is a valid climate ACK matching `expected_cmd`
// (compares SA_ID == kSaIdClimate and low 7-bit service ID).
bool is_ack_frame_for(const uint8_t *frame, size_t len, uint8_t expected_cmd);

// Parse a verified full-status response frame (len > 6) into AirConditionerState.
// Returns true if frame was a valid full-status payload and updated state.
bool parse_status_frame(const uint8_t *frame, size_t len, AirConditionerState &state);

// Parse a TaiSEIA 0x00 (SA Register) response into AirConditionerCapabilities.
// Returns true if frame was a valid climate register response with service tuples.
bool parse_register_frame(const uint8_t *frame, size_t len, AirConditionerCapabilities &caps);

// Parse a TaiSEIA 0x07 (Read Services) response into AirConditionerCapabilities.
// Returns true if frame was a valid service-list response with service tuples.
bool parse_services_frame(const uint8_t *frame, size_t len, AirConditionerCapabilities &caps);

// Infer or augment AirConditionerCapabilities from a verified 0x08 full-status frame.
// When `caps.from_service_list` is already true, only enables additional observed
// services without overwriting mode flags; otherwise initializes capabilities from
// the observed non-0xFFFF tuples while keeping safe mode defaults.
bool merge_capabilities_from_status_frame(const uint8_t *frame, size_t len,
                                          AirConditionerCapabilities &caps);

// Non-blocking byte stream accumulator & frame resynchroniser.
// Mirrors the field-tested receiver in components/taixia/taixia.cpp.
class FrameAccumulator {
 public:
  void push_byte(uint8_t byte, uint32_t now_ms);
  void clear();
  size_t buffered_bytes() const { return rx_.size(); }

  // Extracts the next valid frame into `out_frame`, returning true if one is ready.
  // Call in a loop until it returns false.
  bool pop_frame(std::vector<uint8_t> &out_frame, uint32_t now_ms);

 private:
  std::vector<uint8_t> rx_;
  uint32_t last_byte_ms_ = 0;
};

}  // namespace taixia
