#!/usr/bin/env bash
# Checks that firmware-common/version.cmake re-evaluates the version on every
# build where the working tree changed — including unstaged-only edits, which
# previously kept the stale (non -dirty) version until a manual re-configure.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VERSION_CMAKE="$DIR/../version.cmake"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/taixia-version-test.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

REPO="$WORK/repo"
mkdir -p "$REPO/common"
cp "$VERSION_CMAKE" "$REPO/common/version.cmake"
cat > "$REPO/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.16)
include(${CMAKE_CURRENT_LIST_DIR}/common/version.cmake)
taixia_set_project_version("1.0.0")
project(vtest NONE)
file(WRITE "${CMAKE_BINARY_DIR}/version.txt" "${PROJECT_VER}")
EOF
echo one > "$REPO/src.cpp"

git -C "$REPO" init -q
git -C "$REPO" -c user.name=t -c user.email=t@t add -A
git -C "$REPO" -c user.name=t -c user.email=t@t commit -qm init

BUILD="$WORK/build"
cmake -S "$REPO" -B "$BUILD" -G Ninja >/dev/null

fail=0
expect() {
  local label="$1" pattern="$2"
  ninja -C "$BUILD" >/dev/null
  local got
  got="$(cat "$BUILD/version.txt")"
  if [[ "$got" =~ $pattern ]]; then
    echo "ok   $label: $got"
  else
    echo "FAIL $label: '$got' !~ $pattern"
    fail=1
  fi
}

expect "clean"               '^1\.0\.0-1-g[0-9a-f]{7}$'
if ninja -C "$BUILD" | rg -q "no work to do"; then
  echo "ok   no-change build skips re-configure"
else
  echo "FAIL no-change build re-configured"; fail=1
fi
sleep 1  # mtime granularity
echo two > "$REPO/src.cpp"
expect "unstaged edit"       '^1\.0\.0-1-g[0-9a-f]{7}-dirty$'
sleep 1
git -C "$REPO" checkout -q -- src.cpp
expect "edit reverted"       '^1\.0\.0-1-g[0-9a-f]{7}$'
sleep 1
rm "$REPO/src.cpp"
expect "unstaged delete"     '^1\.0\.0-1-g[0-9a-f]{7}-dirty$'
sleep 1
git -C "$REPO" -c user.name=t -c user.email=t@t commit -qam rm
expect "committed"           '^1\.0\.0-2-g[0-9a-f]{7}$'

if [[ $fail -ne 0 ]]; then exit 1; fi
echo "test_version_cmake: all passed"
