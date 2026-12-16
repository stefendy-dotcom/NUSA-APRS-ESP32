#!/bin/bash
# usage: STUBS=<dir> ESP_STUBS=<dir> ./hostbuild.sh <sketch-dir> <out-binary> [extra g++ flags]
# Host-only copy of the sketch sources (FIFO.h inline asm neutralised) built together with harness_c.cpp.
set -e
SK="$1"; OUT="$2"; shift 2
HERE="$(cd "$(dirname "$0")" && pwd)"
T=$(mktemp -d /tmp/hb.XXXXXX)
cp "$SK"/*.h "$SK"/*.cpp "$T"/
sed -i 's|^#define xt_rsil(level).*|#define xt_rsil(level) (0u)|; s|^#define xt_wsr_ps(state).*|#define xt_wsr_ps(state) ((void)(state))|' "$T/FIFO.h"
g++ -O2 -std=gnu++17 -DCONFIG_IDF_TARGET_ESP32 -I "${STUBS:-$HERE/stubs}" -I "${ESP_STUBS:?set ESP_STUBS to a dir with minimal ESP-IDF header stand-ins}" -I "$T" "$@" "${HARNESS:-$HERE/harness_c.cpp}" "$T/CRC-CCIT.cpp" -o "$OUT"
rm -rf "$T"
