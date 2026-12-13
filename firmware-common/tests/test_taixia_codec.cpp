#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "taixia_codec.h"

using namespace taixia;

namespace {

std::vector<uint8_t> make_status_frame(const std::vector<std::array<uint8_t, 3>> &tuples) {
  std::vector<uint8_t> frame;
  const uint8_t len = static_cast<uint8_t>(3 + tuples.size() * 3 + 1);
  frame.push_back(len);
  frame.push_back(kSaIdClimate);
  frame.push_back(kServiceReadStatus);
  for (const auto &t : tuples) {
    frame.push_back(t[0]);
    frame.push_back(t[1]);
    frame.push_back(t[2]);
  }
  frame.push_back(calc_checksum(frame.data(), frame.size()));
  return frame;
}

void test_short_frames() {
  auto read_req = build_read_status_frame();
  assert(read_req[0] == 0x06);
  assert(read_req[1] == 0x00);
  assert(read_req[2] == 0x08);
  assert(read_req[3] == 0xFF);
  assert(read_req[4] == 0xFF);
  assert(verify_frame(read_req.data(), read_req.size()));

  // Power ON
  auto pwr_on = build_write_frame(kSvcPower, 1);
  assert(pwr_on[1] == 0x01);
  assert(pwr_on[2] == 0x80);
  assert(pwr_on[4] == 0x01);
  assert(verify_frame(pwr_on.data(), pwr_on.size()));

  // Target temp 26C
  auto temp_26 = build_write_frame(kSvcTargetTemp, 26);
  assert(temp_26[2] == 0x83);
  assert(temp_26[3] == 0x00);
  assert(temp_26[4] == 26);
  assert(verify_frame(temp_26.data(), temp_26.size()));

  // Beeper inverted logic: enabled=true -> 0x00, enabled=false -> 0x01
  auto beep_on = build_beeper_frame(true);
  assert(beep_on[2] == (kWriteBit | kSvcBeeper));
  assert(beep_on[4] == 0x00);
  assert(verify_frame(beep_on.data(), beep_on.size()));

  auto beep_off = build_beeper_frame(false);
  assert(beep_off[4] == 0x01);
  assert(verify_frame(beep_off.data(), beep_off.size()));

  // ACK matching: accepts same SA_ID & service (with or without write bit)
  assert(is_ack_frame_for(temp_26.data(), temp_26.size(), kWriteBit | kSvcTargetTemp));
  ShortFrame cleared_write_bit_ack = {0x06, kSaIdClimate, kSvcTargetTemp, 0x00, 26, 0x00};
  cleared_write_bit_ack[5] = calc_checksum(cleared_write_bit_ack.data(), 5);
  assert(is_ack_frame_for(cleared_write_bit_ack.data(), cleared_write_bit_ack.size(),
                          kWriteBit | kSvcTargetTemp));
  // Reject wrong service ID, wrong SA_ID, or corrupted checksum
  assert(!is_ack_frame_for(pwr_on.data(), pwr_on.size(), kWriteBit | kSvcTargetTemp));
  assert(!is_ack_frame_for(read_req.data(), read_req.size(), kServiceReadStatus));
  auto bad_ack = temp_26;
  bad_ack[5] ^= 0xFF;
  assert(!is_ack_frame_for(bad_ack.data(), bad_ack.size(), kWriteBit | kSvcTargetTemp));
}

void test_parse_full_status_and_reset() {
  auto frame1 = make_status_frame({
      {kSvcPower, 0x00, 0x01},
      {kSvcMode, 0x00, 0x00},             // COOL
      {kSvcFanSpeed, 0x00, 0x04},         // HIGH
      {kSvcTargetTemp, 0x00, 25},         // 25C
      {kSvcIndoorTemp, 0x00, 27},         // 27C
      {kSvcIndoorHumidity, 0x00, 58},     // 58%
      {kSvcOutdoorTemp, 0x00, 33},        // 33C
      {kSvcSwingVertical, 0x00, 0x01},    // flag ON
      {kSvcSwingHorizontal, 0x00, 0x01},  // flag ON
      {kSvcSwingHorizontalLevel, 0x00, 0x03},  // level 3 = stationary center -> overrides flag!
      {kSvcEco, 0x00, 0x01},
      {kSvcBoost, 0x00, 0x01},
      {kSvcMildewProof, 0x00, 0x01},
      {kSvcFrostWash, 0x00, 0x01},
      {kSvcBeeper, 0x00, 0x01},           // 1 = muted -> beeper=false
      {0x29, 0xFF, 0xFF},                 // unsupported sentinel -> skipped
  });

  AirConditionerState st{};
  assert(parse_status_frame(frame1.data(), frame1.size(), st));
  assert(st.valid);
  assert(st.power == true);
  assert(st.mode == AcMode::kCool);
  assert(st.fan_speed == FanSpeed::kHigh);
  assert(st.target_temp_c == 25);
  assert(st.has_indoor_temp && st.indoor_temp_c == 27);
  assert(st.has_indoor_humidity && st.indoor_humidity == 58);
  assert(st.has_outdoor_temp && st.outdoor_temp_c == 33);
  assert(st.swing_vertical == true);
  assert(st.swing_horizontal == false);  // level=3 overrides flag=1
  assert(st.has_swing_horizontal_level && st.swing_horizontal_level == 3);
  assert(st.eco == true);
  assert(st.boost == true);
  assert(st.mildew_proof == true);
  assert(st.frost_wash == true);
  assert(st.beeper == false);

  // Second full status omits ECO/BOOST (or reports 0), turns beeper ON (0x00),
  // sets horizontal swing level = 0 (swinging), negative outdoor temp (-2C = 0xFFFE).
  auto frame2 = make_status_frame({
      {kSvcPower, 0x00, 0x00},
      {kSvcMode, 0x00, 0x04},             // HEAT
      {kSvcOutdoorTemp, 0xFF, 0xFE},      // -2C
      {kSvcSwingHorizontalLevel, 0x00, 0x00},  // swinging
      {kSvcMildewProof, 0x00, 0x00},
      {kSvcFrostWash, 0x00, 0x00},
      {kSvcBeeper, 0x00, 0x00},           // 0 = enabled -> beeper=true
  });

  assert(parse_status_frame(frame2.data(), frame2.size(), st));
  assert(st.power == false);
  assert(st.mode == AcMode::kHeat);
  assert(st.outdoor_temp_c == -2);
  assert(st.swing_horizontal == true);
  assert(st.has_swing_horizontal_level && st.swing_horizontal_level == 0);
  assert(st.eco == false);    // reset!
  assert(st.boost == false);  // reset!
  assert(st.mildew_proof == false);
  assert(st.frost_wash == false);
  assert(st.beeper == true);
}

void test_parse_rejects_invalid_and_unknown_only_frames() {
  AirConditionerState st{};
  st.valid = true;
  st.eco = true;
  st.boost = true;

  // Hitachi units echo SA_ID_ALL (0x00) in 0x08 full-status responses
  auto sa_all_status = make_status_frame({{kSvcPower, 0x00, 0x01}, {kSvcIndoorTemp, 0x00, 26}});
  sa_all_status[1] = kSaIdAll;
  sa_all_status.back() = calc_checksum(sa_all_status.data(), sa_all_status.size() - 1);
  AirConditionerState st_all{};
  assert(parse_status_frame(sa_all_status.data(), sa_all_status.size(), st_all));
  assert(st_all.valid && st_all.power && st_all.has_indoor_temp && st_all.indoor_temp_c == 26);

  // Wrong SA_ID (e.g. dehumidifier 0x04)
  auto bad_sa = make_status_frame({{kSvcPower, 0x00, 0x00}});
  bad_sa[1] = 0x04;
  bad_sa.back() = calc_checksum(bad_sa.data(), bad_sa.size() - 1);
  assert(!parse_status_frame(bad_sa.data(), bad_sa.size(), st));
  assert(st.eco && st.boost);

  // Wrong command byte (not kServiceReadStatus)
  auto bad_cmd = make_status_frame({{kSvcPower, 0x00, 0x00}});
  bad_cmd[2] = 0x07;
  bad_cmd.back() = calc_checksum(bad_cmd.data(), bad_cmd.size() - 1);
  assert(!parse_status_frame(bad_cmd.data(), bad_cmd.size(), st));
  assert(st.eco && st.boost);

  // Unaligned payload length (len - 4 not divisible by 3)
  std::vector<uint8_t> unaligned = {8, kSaIdClimate, kServiceReadStatus, 0x00, 0x00, 0x01, 0x00, 0};
  unaligned.back() = calc_checksum(unaligned.data(), unaligned.size() - 1);
  assert(!parse_status_frame(unaligned.data(), unaligned.size(), st));
  assert(st.eco && st.boost);

  // Unknown-only services must not clear eco/boost or report parsed_any=true
  auto unknown_only = make_status_frame({{0x7E, 0x00, 0x01}, {0x7F, 0x00, 0x02}});
  assert(!parse_status_frame(unknown_only.data(), unknown_only.size(), st));
  assert(st.eco && st.boost);
}

void test_accumulator_resync_and_stale() {
  FrameAccumulator acc;
  std::vector<uint8_t> out;

  auto valid = make_status_frame({
      {kSvcPower, 0x00, 0x01},
      {kSvcIndoorTemp, 0x00, 24},
  });

  // Leading garbage bytes (invalid length 0x02, 0xFF, and a bogus 0x06 frame with bad CRC)
  acc.push_byte(0x02, 100);
  acc.push_byte(0xFF, 101);
  for (uint8_t b : valid) {
    acc.push_byte(b, 105);
  }

  assert(acc.pop_frame(out, 110));
  assert(out == valid);
  assert(!acc.pop_frame(out, 110));
  assert(acc.buffered_bytes() == 0);

  // Truncated frame followed by stale timeout, then a real frame
  acc.push_byte(0x20, 200);  // claims 32 bytes, never arrives
  acc.push_byte(0x01, 201);
  assert(!acc.pop_frame(out, 300));  // within 250ms stale window
  for (uint8_t b : valid) {
    acc.push_byte(b, 600);
  }
  // Even without extra timeout, once stale > 250ms or CRC fails, resync recovers `valid`
  assert(acc.pop_frame(out, 900));
  assert(out == valid);

  // Buffer overflow recovery: pushing kRxBufferMax + 10 noise bytes (0xAA = 170,
  // plausible frame length) clears on overflow; once stale elapses, resync recovers `valid`.
  acc.clear();
  for (size_t i = 0; i < kRxBufferMax + 10; ++i) {
    acc.push_byte(0xAA, 1000);
  }
  for (uint8_t b : valid) {
    acc.push_byte(b, 1010);
  }
  assert(!acc.pop_frame(out, 1020));  // still waiting on plausible 0xAA length
  assert(acc.pop_frame(out, 1300));   // stale drops the 10 trailing 0xAA bytes
  assert(out == valid);
}

}  // namespace

void test_parse_error_code() {
  // Healthy unit reports error code 0.
  AirConditionerState st;
  auto ok_frame = make_status_frame({{kSvcPower, 0x00, 0x01}, {kSvcErrorCode, 0x00, 0x00}});
  assert(parse_status_frame(ok_frame.data(), ok_frame.size(), st));
  assert(st.has_error_code);
  assert(st.error_code == 0);

  // Non-zero code means the unit reports a fault.
  auto fault_frame = make_status_frame({{kSvcPower, 0x00, 0x01}, {kSvcErrorCode, 0x01, 0x23}});
  assert(parse_status_frame(fault_frame.data(), fault_frame.size(), st));
  assert(st.has_error_code);
  assert(st.error_code == 0x0123);

  // 0xFFFF = service unsupported: must not clear or invent a fault.
  AirConditionerState unsupported;
  auto na_frame = make_status_frame({{kSvcPower, 0x00, 0x01}, {kSvcErrorCode, 0xFF, 0xFF}});
  assert(parse_status_frame(na_frame.data(), na_frame.size(), unsupported));
  assert(!unsupported.has_error_code);
}

std::vector<uint8_t> make_register_frame(uint16_t sa_id, const char *brand, const char *model,
                                         const std::vector<std::array<uint8_t, 3>> &tuples) {
  std::vector<uint8_t> frame = {
      0x00, kSaIdAll, kServiceRegister, 0x04, 0x00, 0x00,
      static_cast<uint8_t>((sa_id >> 8) & 0xFF), static_cast<uint8_t>(sa_id & 0xFF),
  };
  for (const char *p = brand; *p; ++p) frame.push_back(static_cast<uint8_t>(*p));
  frame.push_back(0x00);
  for (const char *p = model; *p; ++p) frame.push_back(static_cast<uint8_t>(*p));
  frame.push_back(0x00);
  for (const auto &t : tuples) {
    frame.push_back(t[0]);
    frame.push_back(t[1]);
    frame.push_back(t[2]);
  }
  frame[0] = static_cast<uint8_t>(frame.size() + 1);
  frame.push_back(calc_checksum(frame.data(), frame.size()));
  return frame;
}

std::vector<uint8_t> make_services_frame(const std::vector<std::array<uint8_t, 3>> &tuples) {
  std::vector<uint8_t> frame = {0x00, kSaIdAll, kServiceReadServices};
  for (const auto &t : tuples) {
    frame.push_back(t[0]);
    frame.push_back(t[1]);
    frame.push_back(t[2]);
  }
  frame[0] = static_cast<uint8_t>(frame.size() + 1);
  frame.push_back(calc_checksum(frame.data(), frame.size()));
  return frame;
}

void test_capabilities_parsing() {
  // Verify 0x00 and 0x07 request frames
  auto reg_req = build_register_frame();
  assert(reg_req[1] == kSaIdAll && reg_req[2] == kServiceRegister);
  assert(verify_frame(reg_req.data(), reg_req.size()));

  auto svc_req = build_read_services_frame();
  assert(svc_req[1] == kSaIdAll && svc_req[2] == kServiceReadServices);
  assert(verify_frame(svc_req.data(), svc_req.size()));

  // Cool-only Hitachi unit via 0x00 Register (no heat bit4, no auto bit3, no horizontal swing,
  // no frost wash, custom temp bounds 16..30C)
  auto reg = make_register_frame(
      kSaIdClimate, "HITACHI", "RAS-22NK",
      {
          {static_cast<uint8_t>(kWriteBit | kSvcPower), 0x00, 0x01},
          {static_cast<uint8_t>(kWriteBit | kSvcMode), 0x00, 0x07},  // cool|dry|fan_only
          {static_cast<uint8_t>(kWriteBit | kSvcFanSpeed), 0x00, 0x1F},
          {static_cast<uint8_t>(kWriteBit | kSvcTargetTemp), 16, 30},
          {kSvcIndoorTemp, 0x00, 0x00},
          {static_cast<uint8_t>(kWriteBit | kSvcSwingVertical), 0x00, 0x01},
          {kSvcOutdoorTemp, 0x00, 0x00},
          {kSvcErrorCode, 0x00, 0x00},
          {static_cast<uint8_t>(kWriteBit | kSvcEco), 0x00, 0x01},
          {kSvcFrostWash, 0xFF, 0xFF},  // unsupported sentinel
      });

  AirConditionerCapabilities caps{};
  assert(parse_register_frame(reg.data(), reg.size(), caps));
  assert(caps.detected && caps.from_service_list);
  assert(std::strcmp(caps.brand, "HITACHI") == 0);
  assert(std::strcmp(caps.model, "RAS-22NK") == 0);
  assert(caps.mode_cool && caps.mode_dry && caps.mode_fan_only);
  assert(!caps.mode_auto && !caps.mode_heat);
  assert(caps.min_temp_c == 16 && caps.max_temp_c == 30);
  assert(caps.fan_speed && caps.swing_vertical && !caps.swing_horizontal);
  assert(!caps.indoor_humidity && caps.outdoor_temp && caps.error_code);
  assert(caps.eco && !caps.boost && !caps.mildew_proof && !caps.frost_wash && !caps.beeper);
  assert(caps.services_hex[0] != '\0');

  // 0x08 status frame augments observed service (e.g. mildew_proof) without clobbering
  // cool-only mode flags learned from 0x00.
  auto st_frame = make_status_frame({
      {kSvcPower, 0x00, 0x01},
      {kSvcMildewProof, 0x00, 0x00},
      {kSvcFrostWash, 0xFF, 0xFF},
  });
  assert(merge_capabilities_from_status_frame(st_frame.data(), st_frame.size(), caps));
  assert(caps.mildew_proof && !caps.frost_wash);
  assert(!caps.mode_heat && !caps.mode_auto);

  // 0x07 Read Services frame for heat-pump unit with horizontal swing
  auto svc = make_services_frame({
      {static_cast<uint8_t>(kWriteBit | kSvcMode), 0x00, 0x1F},  // all 5 modes
      {static_cast<uint8_t>(kWriteBit | kSvcSwingHorizontalLevel), 0x00, 0x05},
      {static_cast<uint8_t>(kWriteBit | kSvcBeeper), 0x00, 0x01},
  });
  AirConditionerCapabilities caps2{};
  assert(parse_services_frame(svc.data(), svc.size(), caps2));
  assert(caps2.detected && caps2.from_service_list);
  assert(caps2.mode_cool && caps2.mode_dry && caps2.mode_fan_only && caps2.mode_auto &&
         caps2.mode_heat);
  assert(!caps2.swing_vertical && caps2.swing_horizontal && caps2.beeper);

  // Fallback: 0x08-only detection without prior 0x00/0x07 keeps safe mode defaults
  AirConditionerCapabilities caps3{};
  auto st_only = make_status_frame({
      {kSvcPower, 0x00, 0x00},
      {kSvcFanSpeed, 0x00, 0x02},
      {kSvcIndoorHumidity, 0x00, 65},
      {kSvcOutdoorTemp, 0xFF, 0xFF},  // unsupported
  });
  assert(merge_capabilities_from_status_frame(st_only.data(), st_only.size(), caps3));
  assert(caps3.detected && !caps3.from_service_list);
  assert(caps3.mode_cool && caps3.mode_heat && caps3.mode_auto);
  assert(caps3.fan_speed && caps3.indoor_humidity && !caps3.outdoor_temp && !caps3.frost_wash);
}

void test_fan_speed_mask() {
  // 0x02 capability lo byte is a bitmask of supported FanSpeed values (bit n = value n).
  auto reg = make_register_frame(
      kSaIdClimate, "HITACHI", "RAS-40NJK",
      {{static_cast<uint8_t>(kWriteBit | kSvcFanSpeed), 0x00, 0x1F}});
  AirConditionerCapabilities caps{};
  assert(parse_register_frame(reg.data(), reg.size(), caps));
  assert(caps.fan_speed && caps.fan_speed_mask == 0x1F);
  assert(caps.supports_fan_speed(FanSpeed::kAuto) && caps.supports_fan_speed(FanSpeed::kHigh));
  assert(!caps.supports_fan_speed(FanSpeed::kFocus) && !caps.supports_fan_speed(FanSpeed::kDiffuse));

  auto svc = make_services_frame({{static_cast<uint8_t>(kWriteBit | kSvcFanSpeed), 0x00, 0x7F}});
  AirConditionerCapabilities caps2{};
  assert(parse_services_frame(svc.data(), svc.size(), caps2));
  assert(caps2.fan_speed_mask == 0x7F);
  assert(caps2.supports_fan_speed(FanSpeed::kFocus) && caps2.supports_fan_speed(FanSpeed::kDiffuse));

  // A zero mask carries no information: fall back to the five standard speeds.
  auto svc0 = make_services_frame({{static_cast<uint8_t>(kWriteBit | kSvcFanSpeed), 0x00, 0x00}});
  AirConditionerCapabilities caps3{};
  assert(parse_services_frame(svc0.data(), svc0.size(), caps3));
  assert(caps3.fan_speed && caps3.fan_speed_mask == 0x1F);

  // No fan service at all: nothing is selectable.
  auto svc_nofan = make_services_frame({{static_cast<uint8_t>(kWriteBit | kSvcPower), 0x00, 0x01}});
  AirConditionerCapabilities caps4{};
  assert(parse_services_frame(svc_nofan.data(), svc_nofan.size(), caps4));
  assert(!caps4.fan_speed && caps4.fan_speed_mask == 0);
  assert(!caps4.supports_fan_speed(FanSpeed::kAuto));

  // 0x08-only detection reports a current value, not a mask: standard speeds.
  AirConditionerCapabilities caps5{};
  auto st_only = make_status_frame({{kSvcFanSpeed, 0x00, 0x02}});
  assert(merge_capabilities_from_status_frame(st_only.data(), st_only.size(), caps5));
  assert(caps5.fan_speed_mask == 0x1F);

}

int main() {
  test_short_frames();
  test_parse_full_status_and_reset();
  test_parse_rejects_invalid_and_unknown_only_frames();
  test_accumulator_resync_and_stale();
  test_parse_error_code();
  test_capabilities_parsing();
  test_fan_speed_mask();
  std::printf("All taixia_codec unit tests PASSED.\n");
  return 0;
}
