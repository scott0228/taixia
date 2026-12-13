#include "fw_revision.h"

#include <cstdio>

namespace taixia::hk {

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// Parses a run of digits at *p; advances p. Returns false if none.
bool parse_uint(const char *&p, unsigned long &out) {
  if (!is_digit(*p)) return false;
  out = 0;
  while (is_digit(*p)) {
    out = out * 10 + static_cast<unsigned long>(*p - '0');
    ++p;
  }
  return true;
}

}  // namespace

void make_hap_fw_rev(const char *app_version, char *out, size_t out_size) {
  if (!out || out_size == 0) return;

  const char *p = app_version ? app_version : "";
  unsigned long comps[3] = {0, 0, 0};
  int n = 0;
  while (n < 3 && parse_uint(p, comps[n])) {
    ++n;
    if (*p != '.') break;
    ++p;
  }
  if (n == 0) {
    std::snprintf(out, out_size, "0.0.0");
    return;
  }

  // "-<count>" followed by "-" or end: git-described build.
  unsigned long count = 0;
  const char *q = p;
  if (*q == '-') {
    ++q;
    if (parse_uint(q, count) && (*q == '-' || *q == '\0')) {
      std::snprintf(out, out_size, "%lu.%lu.%lu", comps[0], comps[1], count);
      return;
    }
  }

  if (n == 1) {
    std::snprintf(out, out_size, "%lu", comps[0]);
  } else if (n == 2) {
    std::snprintf(out, out_size, "%lu.%lu", comps[0], comps[1]);
  } else {
    std::snprintf(out, out_size, "%lu.%lu.%lu", comps[0], comps[1], comps[2]);
  }
}

}  // namespace taixia::hk
