#include "taixia_codec.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace taixia {

namespace {

inline uint16_t read_u16(const uint8_t *p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline int16_t read_i16(const uint8_t *p) {
  return static_cast<int16_t>(read_u16(p));
}

void format_hex_bytes(const uint8_t *data, size_t len, char *out, size_t out_size) {
  if (!out || out_size == 0) {
    return;
  }
  out[0] = '\0';
  size_t pos = 0;
  for (size_t i = 0; i < len && pos + 3 < out_size; ++i) {
    const int written =
        std::snprintf(out + pos, out_size - pos, (i == 0) ? "%02X" : " %02X", data[i]);
    if (written <= 0) {
      break;
    }
    pos += static_cast<size_t>(written);
  }
}

bool apply_service_tuples(const uint8_t *data, size_t len, AirConditionerCapabilities &caps) {
  if (data == nullptr || len < 3 || (len % 3) != 0) {
    return false;
  }

  bool parsed_any = false;
  bool saw_mode_mask = false;

  for (size_t i = 0; i + 2 < len; i += 3) {
    const uint8_t svc = data[i] & 0x7F;
    const uint8_t hi = data[i + 1];
    const uint8_t lo = data[i + 2];

    if (hi == 0xFF && lo == 0xFF) {
      continue;
    }

    const uint16_t uval = read_u16(&data[i + 1]);
    switch (svc) {
      case kSvcPower:
        parsed_any = true;
        break;
      case kSvcMode:
        if (uval != 0) {
          caps.mode_cool = (uval & (1u << 0)) != 0;
          caps.mode_dry = (uval & (1u << 1)) != 0;
          caps.mode_fan_only = (uval & (1u << 2)) != 0;
          caps.mode_auto = (uval & (1u << 3)) != 0;
          caps.mode_heat = (uval & (1u << 4)) != 0;
          saw_mode_mask = true;
        }
        parsed_any = true;
        break;
      case kSvcFanSpeed:
        caps.fan_speed = true;
        caps.fan_speed_mask = (lo & 0x7F) ? static_cast<uint8_t>(lo & 0x7F)
                                          : AirConditionerCapabilities::kStandardFanSpeedMask;
        parsed_any = true;
        break;
      case kSvcTargetTemp: {
        const int16_t lo_t = std::min<int16_t>(hi, lo);
        const int16_t hi_t = std::max<int16_t>(hi, lo);
        if (lo_t >= 10 && hi_t <= 35 && (hi_t - lo_t) >= 5) {
          caps.min_temp_c = lo_t;
          caps.max_temp_c = hi_t;
        }
        parsed_any = true;
        break;
      }
      case kSvcIndoorTemp:
        parsed_any = true;
        break;
      case kSvcSwingVertical:
      case kSvcSwingVerticalLevel:
        caps.swing_vertical = true;
        parsed_any = true;
        break;
      case kSvcSwingHorizontal:
      case kSvcSwingHorizontalLevel:
        caps.swing_horizontal = true;
        parsed_any = true;
        break;
      case kSvcIndoorHumidity:
        caps.indoor_humidity = true;
        parsed_any = true;
        break;
      case kSvcOutdoorTemp:
        caps.outdoor_temp = true;
        parsed_any = true;
        break;
      case kSvcErrorCode:
        caps.error_code = true;
        parsed_any = true;
        break;
      case kSvcEco:
        caps.eco = true;
        parsed_any = true;
        break;
      case kSvcBoost:
        caps.boost = true;
        parsed_any = true;
        break;
      case kSvcMildewProof:
        caps.mildew_proof = true;
        parsed_any = true;
        break;
      case kSvcFrostWash:
        caps.frost_wash = true;
        parsed_any = true;
        break;
      case kSvcBeeper:
        caps.beeper = true;
        parsed_any = true;
        break;
      default:
        break;
    }
  }

  if (!parsed_any) {
    return false;
  }

  // If 0x01 was omitted or reported 0x0000, keep safe mode defaults so we never
  // hide every operating mode.
  if (!saw_mode_mask) {
    caps.mode_cool = true;
    caps.mode_dry = true;
    caps.mode_fan_only = true;
    caps.mode_auto = true;
    caps.mode_heat = true;
  } else if (!caps.mode_cool && !caps.mode_heat) {
    // At least cooling must remain selectable for Thermostat.
    caps.mode_cool = true;
  }

  return true;
}

}  // namespace

AirConditionerCapabilities AirConditionerCapabilities::all_enabled() {
  return AirConditionerCapabilities{};
}

AirConditionerCapabilities AirConditionerCapabilities::empty() {
  AirConditionerCapabilities c{};
  c.detected = false;
  c.from_service_list = false;
  c.mode_cool = false;
  c.mode_dry = false;
  c.mode_fan_only = false;
  c.mode_auto = false;
  c.mode_heat = false;
  c.fan_speed = false;
  c.fan_speed_mask = 0;
  c.swing_vertical = false;
  c.swing_horizontal = false;
  c.indoor_humidity = false;
  c.outdoor_temp = false;
  c.error_code = false;
  c.eco = false;
  c.boost = false;
  c.mildew_proof = false;
  c.frost_wash = false;
  c.beeper = false;
  return c;
}

bool AirConditionerCapabilities::equal_features(const AirConditionerCapabilities &o) const {
  return detected == o.detected && from_service_list == o.from_service_list &&
         mode_cool == o.mode_cool && mode_dry == o.mode_dry &&
         mode_fan_only == o.mode_fan_only && mode_auto == o.mode_auto &&
         mode_heat == o.mode_heat && min_temp_c == o.min_temp_c &&
         max_temp_c == o.max_temp_c && fan_speed == o.fan_speed &&
         fan_speed_mask == o.fan_speed_mask &&
         swing_vertical == o.swing_vertical && swing_horizontal == o.swing_horizontal &&
         indoor_humidity == o.indoor_humidity && outdoor_temp == o.outdoor_temp &&
         error_code == o.error_code && eco == o.eco && boost == o.boost &&
         mildew_proof == o.mildew_proof && frost_wash == o.frost_wash &&
         beeper == o.beeper;
}

uint8_t calc_checksum(const uint8_t *data, size_t len) {
  uint8_t crc = 0x00;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
  }
  return crc;
}

ShortFrame build_register_frame() {
  ShortFrame frame = {0x06, kSaIdAll, kServiceRegister, 0xFF, 0xFF, 0x00};
  frame[5] = calc_checksum(frame.data(), 5);
  return frame;
}

ShortFrame build_read_services_frame() {
  ShortFrame frame = {0x06, kSaIdAll, kServiceReadServices, 0xFF, 0xFF, 0x00};
  frame[5] = calc_checksum(frame.data(), 5);
  return frame;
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
  // Full status frame from climate unit: [len, SA_ID=0x00|0x01, 0x08, (svc, hi, lo)*N, xor].
  // Queries use SA_ID_ALL (0x00), so Hitachi units echo 0x00 in the response header.
  if ((frame[1] != kSaIdAll && frame[1] != kSaIdClimate) || frame[2] != kServiceReadStatus ||
      ((len - 4) % 3) != 0) {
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
    next.swing_horizontal_level = swing_h_level;
    next.has_swing_horizontal_level = true;
  } else if (has_swing_h_flag) {
    next.swing_horizontal = swing_h_flag;
  }

  next.valid = true;
  state = next;
  return true;
}

bool parse_register_frame(const uint8_t *frame, size_t len, AirConditionerCapabilities &caps) {
  // Layout: [len, SA_ID_ALL(0x00), 0x00, ver_hi, ver_lo, frag, sa_id_hi, sa_id_lo,
  //          brand\0, model\0, (svc, hi, lo)*N, xor]
  if (!verify_frame(frame, len) || len <= 11) {
    return false;
  }
  if (frame[1] != kSaIdAll || frame[2] != kServiceRegister) {
    return false;
  }
  const uint16_t sa_id = read_u16(&frame[6]);
  if (sa_id != kSaIdClimate) {
    return false;
  }

  const size_t payload_end = len - 1;  // exclude XOR checksum
  size_t pos = 8;

  // Null-terminated brand string
  size_t brand_end = pos;
  while (brand_end < payload_end && frame[brand_end] != 0x00) {
    ++brand_end;
  }
  if (brand_end >= payload_end) {
    return false;
  }
  const size_t brand_len = std::min(brand_end - pos, sizeof(caps.brand) - 1);

  // Null-terminated model string
  const size_t model_start = brand_end + 1;
  size_t model_end = model_start;
  while (model_end < payload_end && frame[model_end] != 0x00) {
    ++model_end;
  }
  if (model_end >= payload_end) {
    return false;
  }
  const size_t model_len = std::min(model_end - model_start, sizeof(caps.model) - 1);

  const size_t svc_start = model_end + 1;
  const size_t svc_len = (svc_start < payload_end) ? (payload_end - svc_start) : 0;

  AirConditionerCapabilities next = AirConditionerCapabilities::empty();
  std::memcpy(next.brand, &frame[pos], brand_len);
  next.brand[brand_len] = '\0';
  std::memcpy(next.model, &frame[model_start], model_len);
  next.model[model_len] = '\0';
  format_hex_bytes(&frame[svc_start], svc_len, next.services_hex, sizeof(next.services_hex));

  // Always preserve brand/model/raw hex for diagnostics even if service tuples fail to parse.
  std::memcpy(caps.brand, next.brand, sizeof(caps.brand));
  std::memcpy(caps.model, next.model, sizeof(caps.model));
  std::memcpy(caps.services_hex, next.services_hex, sizeof(caps.services_hex));

  if (!apply_service_tuples(&frame[svc_start], svc_len, next)) {
    return false;
  }

  next.detected = true;
  next.from_service_list = true;
  caps = next;
  return true;
}

bool parse_services_frame(const uint8_t *frame, size_t len, AirConditionerCapabilities &caps) {
  // Layout: [len, SA_ID_ALL(0x00), 0x07, (svc, hi, lo)*N, xor]
  if (!verify_frame(frame, len) || len <= kMinFrameLength) {
    return false;
  }
  if (frame[1] != kSaIdAll || frame[2] != kServiceReadServices) {
    return false;
  }

  const size_t svc_start = 3;
  const size_t svc_len = len - 4;

  AirConditionerCapabilities next = AirConditionerCapabilities::empty();
  std::memcpy(next.brand, caps.brand, sizeof(next.brand));
  std::memcpy(next.model, caps.model, sizeof(next.model));
  format_hex_bytes(&frame[svc_start], svc_len, next.services_hex, sizeof(next.services_hex));
  std::memcpy(caps.services_hex, next.services_hex, sizeof(caps.services_hex));

  if (!apply_service_tuples(&frame[svc_start], svc_len, next)) {
    return false;
  }

  next.detected = true;
  next.from_service_list = true;
  caps = next;
  return true;
}

bool merge_capabilities_from_status_frame(const uint8_t *frame, size_t len,
                                          AirConditionerCapabilities &caps) {
  if (!verify_frame(frame, len) || len <= kMinFrameLength) {
    return false;
  }
  if ((frame[1] != kSaIdAll && frame[1] != kSaIdClimate) || frame[2] != kServiceReadStatus ||
      ((len - 4) % 3) != 0) {
    return false;
  }

  AirConditionerCapabilities next =
      caps.from_service_list ? caps : AirConditionerCapabilities::empty();
  if (!caps.from_service_list) {
    // 0x08 only reports the active mode, not all supported modes: keep safe mode defaults.
    next.mode_cool = true;
    next.mode_dry = true;
    next.mode_fan_only = true;
    next.mode_auto = true;
    next.mode_heat = true;
    std::memcpy(next.brand, caps.brand, sizeof(next.brand));
    std::memcpy(next.model, caps.model, sizeof(next.model));
    std::memcpy(next.services_hex, caps.services_hex, sizeof(next.services_hex));
  }

  bool parsed_any = false;
  for (size_t i = 3; i + 3 < len; i += 3) {
    const uint8_t svc = frame[i];
    const uint8_t hi = frame[i + 1];
    const uint8_t lo = frame[i + 2];
    if (hi == 0xFF && lo == 0xFF) {
      continue;
    }

    switch (svc) {
      case kSvcPower:
      case kSvcMode:
      case kSvcTargetTemp:
      case kSvcIndoorTemp:
        parsed_any = true;
        break;
      case kSvcFanSpeed:
        next.fan_speed = true;
        if (next.fan_speed_mask == 0) {
          // 0x08 carries the current speed, not a capability mask.
          next.fan_speed_mask = AirConditionerCapabilities::kStandardFanSpeedMask;
        }
        parsed_any = true;
        break;
      case kSvcSwingVertical:
      case kSvcSwingVerticalLevel:
        next.swing_vertical = true;
        parsed_any = true;
        break;
      case kSvcSwingHorizontal:
      case kSvcSwingHorizontalLevel:
        next.swing_horizontal = true;
        parsed_any = true;
        break;
      case kSvcIndoorHumidity:
        next.indoor_humidity = true;
        parsed_any = true;
        break;
      case kSvcOutdoorTemp:
        next.outdoor_temp = true;
        parsed_any = true;
        break;
      case kSvcErrorCode:
        next.error_code = true;
        parsed_any = true;
        break;
      case kSvcEco:
        next.eco = true;
        parsed_any = true;
        break;
      case kSvcBoost:
        next.boost = true;
        parsed_any = true;
        break;
      case kSvcMildewProof:
        next.mildew_proof = true;
        parsed_any = true;
        break;
      case kSvcFrostWash:
        next.frost_wash = true;
        parsed_any = true;
        break;
      case kSvcBeeper:
        next.beeper = true;
        parsed_any = true;
        break;
      default:
        break;
    }
  }

  if (!parsed_any) {
    return false;
  }

  next.detected = true;
  caps = next;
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
