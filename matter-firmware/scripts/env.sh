#!/usr/bin/env bash
# Source this file before running idf.py:
#   source matter-firmware/scripts/env.sh

if [ -d "$HOME/.local/share/uv/python/cpython-3.12.12-macos-aarch64-none/bin" ]; then
  export PATH="$HOME/.local/share/uv/python/cpython-3.12.12-macos-aarch64-none/bin:$PATH"
fi

export IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf}"
export IDF_CCACHE_ENABLE=1

if [ ! -f "$IDF_PATH/export.sh" ]; then
  echo "ERROR: IDF_PATH ($IDF_PATH) not found." >&2
  return 1 2>/dev/null || exit 1
fi

# shellcheck disable=SC1091
source "$IDF_PATH/export.sh"
