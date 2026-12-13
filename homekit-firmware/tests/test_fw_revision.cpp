#include <cassert>
#include <cstdio>
#include <cstring>

#include "fw_revision.h"

using taixia::hk::make_hap_fw_rev;

namespace {

bool rev_is(const char *app_version, const char *expected) {
  char out[16];
  make_hap_fw_rev(app_version, out, sizeof(out));
  if (std::strcmp(out, expected) != 0) {
    std::printf("make_hap_fw_rev(\"%s\") = \"%s\", expected \"%s\"\n", app_version, out, expected);
    return false;
  }
  return true;
}

void test_git_described_version_uses_commit_count_as_patch() {
  assert(rev_is("1.0.0-129-g850920e", "1.0.129"));
}

void test_dirty_suffix_is_ignored() {
  assert(rev_is("1.0.0-129-g850920e-dirty", "1.0.129"));
}

void test_plain_semver_passes_through() {
  assert(rev_is("1.2.3", "1.2.3"));
}

void test_single_component_base_gets_zero_minor() {
  assert(rev_is("2-7-gabcdef0", "2.0.7"));
}

void test_non_numeric_suffix_falls_back_to_base() {
  assert(rev_is("1.0.0-rc1", "1.0.0"));
}

void test_garbage_falls_back_to_zero() {
  assert(rev_is("", "0.0.0"));
  assert(rev_is(nullptr, "0.0.0"));
  assert(rev_is("v1.0.0", "0.0.0"));
}

void test_output_is_truncated_safely() {
  char out[4];
  make_hap_fw_rev("1.0.0-129-g850920e", out, sizeof(out));
  assert(std::strlen(out) < sizeof(out));
}

}  // namespace

int main() {
  test_git_described_version_uses_commit_count_as_patch();
  test_dirty_suffix_is_ignored();
  test_plain_semver_passes_through();
  test_single_component_base_gets_zero_minor();
  test_non_numeric_suffix_falls_back_to_base();
  test_garbage_falls_back_to_zero();
  test_output_is_truncated_safely();
  std::printf("All fw_revision unit tests PASSED.\n");
  return 0;
}
