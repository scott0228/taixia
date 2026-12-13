#pragma once

// HAP requires the Firmware Revision characteristic to be numeric "x[.y[.z]]".
// The app version is git-described ("1.0.0-129-g850920e[-dirty]", see
// firmware-common/version.cmake), so map it to "<major>.<minor>.<commit count>":
// still monotonically increasing across commits, and a change bumps HAP's c#.
// Pure: no ESP-IDF headers, unit-tested on the host.

#include <cstddef>

namespace taixia::hk {

// Falls back to the numeric base ("1.0.0-rc1" -> "1.0.0") or "0.0.0" if the
// version does not start with a digit. out is always NUL-terminated.
void make_hap_fw_rev(const char *app_version, char *out, size_t out_size);

}  // namespace taixia::hk
