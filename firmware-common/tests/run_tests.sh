#!/usr/bin/env bash
# Build and run host-side unit tests; works from any cwd.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CORE="$DIR/../taixia_core"
HK="$DIR/../../homekit-firmware"
OUT="${TMPDIR:-/tmp}"

run() {
  local name="$1"; shift
  local src="${SRC_DIR:-$DIR}/$name.cpp"
  clang++ -std=c++17 -Wall -Wextra -Werror -I "$CORE" -I "$HK/main" "$@" "$src" -o "$OUT/$name"
  "$OUT/$name"
}

run test_taixia_codec "$CORE/taixia_codec.cpp"
run test_sync_policy "$CORE/sync_policy.cpp"
run test_capability_cache "$CORE/capability_cache.cpp" "$CORE/taixia_codec.cpp"
run test_telemetry_history "$CORE/telemetry_history.cpp"
run test_telemetry_store "$CORE/telemetry_store.cpp" "$CORE/telemetry_history.cpp"
SRC_DIR="$HK/tests" run test_homekit_mapping "$HK/main/homekit_mapping.cpp" "$CORE/taixia_codec.cpp"
SRC_DIR="$HK/tests" run test_device_identity "$HK/main/device_identity.cpp"
SRC_DIR="$HK/tests" run test_fw_revision "$HK/main/fw_revision.cpp"
"$DIR/test_version_cmake.sh"
