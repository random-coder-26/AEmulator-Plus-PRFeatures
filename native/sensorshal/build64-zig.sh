#!/bin/sh
# The 64-bit sensors.default.so of the native (arm64) engine, built with zig instead of the NDK (see tools/zig-bionic.sh).
# Same source and same install step as build64.sh.
#
#   pip install ziglang
#   sh native/sensorshal/build64-zig.sh                 # builds native/sensorshal/sensors.default.so.arm64
#   sh native/sensorshal/build64-zig.sh "" install      # ... and copies it over every arm64 copy under assets/engines
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-}; [ -n "$OUT" ] || OUT=$HERE/sensors.default.so.arm64
sh "$HERE/../../tools/zig-bionic.sh" arm64 "$OUT" sensors.default.so "$HERE/sensors_hal.c"
if [ "${2:-}" = "install" ]; then
  for f in $(find "$HERE/../../app/src/main/assets/engines" -name '*lib64#hw#sensors.default.so'); do
    # only the aarch64 ones (e_machine 183)
    [ "$(od -An -tu1 -j18 -N1 "$f" | tr -d ' ')" = 183 ] && cp "$OUT" "$f" && echo "installed $f"
  done
fi
