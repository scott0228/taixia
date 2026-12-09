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

bool is_ack_frame_for(const uint8_t *frame, size_t len, uint8_t expected_cmd) {
  if (len != kMinFrameLength || !verify_frame(frame, len)) {
    return false;
  }
  return frame[1] == kSaIdClimate && (frame[2] & 0x7F) == (expected_cmd & 0x7F);
}

bool parse_status_frame(const uint8_t *frame, size_t len, AirConditionerState &state) {
  if (!verify_frame(frame, len) || len <= kMinFrameLength) {
    return false;
  }
  // Full status frame from climate unit: [len, SA_ID=0x01, 0x08, (svc, hi, lo)*N, xor]
  if (frame[1] != kSaIdClimate || frame[2] != kServiceReadStatus || ((len - 4) % 3) != 0) {
    return false;
  }

  AirConditionerState next = state;

  // Full status frame: reset transient preset flags before applying reported tuples
  // so turning off ECO/BOOST on the unit does not leave stale state.
  next.eco = false;
  next.boost = false;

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

    const uint16_t uval = read_u16(&frame[i + 1]);
    const int16_t ival = read_i16(&frame[i + 1]);

    switch (svc) {
      case kSvcPower:
        next.power = (uval == 1);
        parsed_any = true;
        break;
      case kSvcMode:
        switch (lo) {
          case 0:
            next.mode = AcMode::kCool;
            break;
          case 1:
            next.mode = AcMode::kDry;
            break;
          case 2:
            next.mode = AcMode::kFanOnly;
            break;
          case 4:
            next.mode = AcMode::kHeat;
            break;
          case 3:
          default:
            next.mode = AcMode::kAuto;
            break;
        }
        parsed_any = true;
        break;
      case kSvcFanSpeed:
        switch (lo) {
          case 1:
            next.fan_speed = FanSpeed::kQuiet;
            break;
          case 2:
            next.fan_speed = FanSpeed::kLow;
            break;
          case 3:
            next.fan_speed = FanSpeed::kMedium;
            break;
          case 4:
            next.fan_speed = FanSpeed::kHigh;
            break;
          case 5:
            next.fan_speed = FanSpeed::kFocus;
            break;
          case 6:
            next.fan_speed = FanSpeed::kDiffuse;
            break;
          case 0:
          default:
            next.fan_speed = FanSpeed::kAuto;
            break;
        }
        parsed_any = true;
        break;
      case kSvcTargetTemp:
        next.target_temp_c = ival;
        parsed_any = true;
        break;
      case kSvcIndoorTemp:
        next.indoor_temp_c = ival;
        next.has_indoor_temp = true;
        parsed_any = true;
        break;
      case kSvcIndoorHumidity:
        next.indoor_humidity = uval;
        next.has_indoor_humidity = true;
        parsed_any = true;
        break;
      case kSvcOutdoorTemp:
        next.outdoor_temp_c = ival;
        next.has_outdoor_temp = true;
        parsed_any = true;
        break;
      case kSvcErrorCode:
        next.error_code = uval;
        next.has_error_code = true;
        parsed_any = true;
        break;
      case kSvcSwingVertical:
        has_swing_v_flag = true;
        swing_v_flag = (uval >= 1);
        parsed_any = true;
        break;
      case kSvcSwingVerticalLevel:
        has_swing_v_level = true;
        swing_v_level = lo;
        parsed_any = true;
        break;
      case kSvcSwingHorizontal:
        has_swing_h_flag = true;
        swing_h_flag = (uval >= 1);
        parsed_any = true;
        break;
      case kSvcSwingHorizontalLevel:
        has_swing_h_level = true;
        swing_h_level = lo;
        parsed_any = true;
        break;
      case kSvcEco:
        next.eco = (uval == 1);
        parsed_any = true;
        break;
      case kSvcBoost:
        next.boost = (uval == 1);
        parsed_any = true;
        break;
      case kSvcMildewProof:
        next.mildew_proof = (uval == 1);
        parsed_any = true;
        break;
      case kSvcFrostWash:
        next.frost_wash = (uval == 1);
        parsed_any = true;
        break;
      case kSvcBeeper:
        // Inverted: 0 = enabled, 1 = muted
        next.beeper = (lo == 0);
        parsed_any = true;
        break;
      default:
        break;
    }
  }

  if (!parsed_any) {
    return false;
  }

  // Prefer level indicator when present (0 = swinging, >0 = stationary);
  // fall back to boolean flag otherwise.
  if (has_swing_v_level) {
    next.swing_vertical = (swing_v_level == 0);
  } else if (has_swing_v_flag) {
    next.swing_vertical = swing_v_flag;
  }

  if (has_swing_h_level) {
    next.swing_horizontal = (swing_h_level == 0);
  } else if (has_swing_h_flag) {
    next.swing_horizontal = swing_h_flag;
  }

  next.valid = true;
  state = next;
  return true;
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
