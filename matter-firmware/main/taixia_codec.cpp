#include "taixia_codec.h"

namespace taixia {

namespace {

inline uint16_t read_u16(const uint8_t *p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline int16_t read_i16(const uint8_t *p) {
  return static_cast<int16_t>(read_u16(p));
}

}  // namespace

uint8_t calc_checksum(const uint8_t *data, size_t len) {
  uint8_t crc = 0x00;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
  }
  return crc;
}

ShortFrame build_read_status_frame() {
  ShortFrame frame = {0x06, kSaIdAll, kServiceReadStatus, 0xFF, 0xFF, 0x00};
  frame[5] = calc_checksum(frame.data(), 5);
  return frame;
}

ShortFrame build_write_frame(uint8_t service_id, uint16_t value) {
  ShortFrame frame = {
      0x06,
      kSaIdClimate,
      static_cast<uint8_t>(kWriteBit | service_id),
      static_cast<uint8_t>((value >> 8) & 0xFF),
      static_cast<uint8_t>(value & 0xFF),
      0x00,
  };
  frame[5] = calc_checksum(frame.data(), 5);
  return frame;
}

ShortFrame build_beeper_frame(bool enabled) {
  // Hitachi TaiSEIA 0x1E is inverted: 0 = buzzer enabled, 1 = muted.
  return build_write_frame(kSvcBeeper, enabled ? 0x00 : 0x01);
}

bool verify_frame(const uint8_t *frame, size_t len) {
  if (frame == nullptr || len < kMinFrameLength || len > kMaxFrameLength) {
    return false;
  }
  if (frame[0] != len) {
    return false;
  }
  return calc_checksum(frame, len - 1) == frame[len - 1];
}

bool parse_status_frame(const uint8_t *frame, size_t len, AirConditionerState &state) {
  if (!verify_frame(frame, len) || len <= kMinFrameLength) {
    return false;
  }

  // Full status frame: reset transient preset flags before applying reported tuples
  // so turning off ECO/BOOST/COMFORT on the unit does not leave stale state.
  state.eco = false;
  state.boost = false;
  state.comfort = false;

  bool has_swing_v_flag = false;
  bool swing_v_flag = false;
  bool has_swing_v_level = false;
  uint8_t swing_v_level = 0xFF;

  bool has_swing_h_flag = false;
  bool swing_h_flag = false;
  bool has_swing_h_level = false;
  uint8_t swing_h_level = 0xFF;

  bool parsed_any = false;

  // Payload tuples start at byte 3, each tuple is (service_id, hi, lo).
  // Last byte (len - 1) is the XOR checksum.
  for (size_t i = 3; i + 3 < len; i += 3) {
    const uint8_t svc = frame[i];
    const uint8_t hi = frame[i + 1];
    const uint8_t lo = frame[i + 2];

    if (hi == 0xFF && lo == 0xFF) {
      continue;
    }

    parsed_any = true;
    const uint16_t uval = read_u16(&frame[i + 1]);
    const int16_t ival = read_i16(&frame[i + 1]);

    switch (svc) {
      case kSvcPower:
        state.power = (uval == 1);
        break;
      case kSvcMode:
        switch (lo) {
          case 0:
            state.mode = AcMode::kCool;
            break;
          case 1:
            state.mode = AcMode::kDry;
            break;
          case 2:
            state.mode = AcMode::kFanOnly;
            break;
          case 4:
            state.mode = AcMode::kHeat;
            break;
          case 3:
          default:
            state.mode = AcMode::kAuto;
            break;
        }
        break;
      case kSvcFanSpeed:
        switch (lo) {
          case 1:
            state.fan_speed = FanSpeed::kQuiet;
            break;
          case 2:
            state.fan_speed = FanSpeed::kLow;
            break;
          case 3:
            state.fan_speed = FanSpeed::kMedium;
            break;
          case 4:
            state.fan_speed = FanSpeed::kHigh;
            break;
          case 5:
            state.fan_speed = FanSpeed::kFocus;
            break;
          case 6:
            state.fan_speed = FanSpeed::kDiffuse;
            break;
          case 0:
          default:
            state.fan_speed = FanSpeed::kAuto;
            break;
        }
        break;
      case kSvcTargetTemp:
        state.target_temp_c = ival;
        break;
      case kSvcIndoorTemp:
        state.indoor_temp_c = ival;
        state.has_indoor_temp = true;
        break;
      case kSvcIndoorHumidity:
        state.indoor_humidity = uval;
        state.has_indoor_humidity = true;
        break;
      case kSvcOutdoorTemp:
        state.outdoor_temp_c = ival;
        state.has_outdoor_temp = true;
        break;
      case kSvcSwingVertical:
        has_swing_v_flag = true;
        swing_v_flag = (uval >= 1);
        break;
      case kSvcSwingVerticalLevel:
        has_swing_v_level = true;
        swing_v_level = lo;
        break;
      case kSvcSwingHorizontal:
        has_swing_h_flag = true;
        swing_h_flag = (uval >= 1);
        break;
      case kSvcSwingHorizontalLevel:
        has_swing_h_level = true;
        swing_h_level = lo;
        break;
      case kSvcEco:
        state.eco = (uval == 1);
        break;
      case kSvcBoost:
        state.boost = (uval == 1);
        break;
      case kSvcComfort:
        state.comfort = (uval == 1);
        break;
      case kSvcMildewProof:
        state.mildew_proof = (uval == 1);
        break;
      case kSvcFrostWash:
        state.frost_wash = (uval == 1);
        break;
      case kSvcBeeper:
        // Inverted: 0 = enabled, 1 = muted
        state.beeper = (lo == 0);
        break;
      default:
        break;
    }
  }

  // Prefer level indicator when present (0 = swinging, >0 = stationary);
  // fall back to boolean flag otherwise.
  if (has_swing_v_level) {
    state.swing_vertical = (swing_v_level == 0);
  } else if (has_swing_v_flag) {
    state.swing_vertical = swing_v_flag;
  }

  if (has_swing_h_level) {
    state.swing_horizontal = (swing_h_level == 0);
  } else if (has_swing_h_flag) {
    state.swing_horizontal = swing_h_flag;
  }

  if (parsed_any) {
    state.valid = true;
  }
  return parsed_any;
}

void FrameAccumulator::push_byte(uint8_t byte, uint32_t now_ms) {
  if (rx_.size() >= kRxBufferMax) {
    rx_.clear();
  }
  rx_.push_back(byte);
  last_byte_ms_ = now_ms;
}

void FrameAccumulator::clear() {
  rx_.clear();
  last_byte_ms_ = 0;
}

bool FrameAccumulator::pop_frame(std::vector<uint8_t> &out_frame, uint32_t now_ms) {
  while (!rx_.empty()) {
    const uint8_t len = rx_[0];
    if (len < kMinFrameLength || len > kMaxFrameLength) {
      rx_.erase(rx_.begin());
      continue;
    }

    if (rx_.size() < len) {
      if (now_ms - last_byte_ms_ > kRxStaleMs) {
        rx_.erase(rx_.begin());
        continue;
      }
      return false;
    }

    if (calc_checksum(rx_.data(), len - 1) == rx_[len - 1]) {
      out_frame.assign(rx_.begin(), rx_.begin() + len);
      rx_.erase(rx_.begin(), rx_.begin() + len);
      return true;
    }

    // Checksum mismatch: drop only the first byte and resynchronise.
    rx_.erase(rx_.begin());
  }
  return false;
}

}  // namespace taixia
