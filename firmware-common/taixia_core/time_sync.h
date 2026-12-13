#pragma once

// Wall-clock time via SNTP (server: CONFIG_TAIXIA_SNTP_SERVER). Used to know how
// long the device was off so telemetry history keeps a linear time axis.

#include <cstdint>

namespace taixia {

// Starts SNTP once; safe to call on every IP event. Returns false if init failed.
bool start_time_sync();

// True once the clock holds a plausible wall-clock time (set by SNTP).
bool time_is_synced();

// Seconds since the Unix epoch, or 0 when time_is_synced() is false.
int64_t unix_time_now();

}  // namespace taixia
