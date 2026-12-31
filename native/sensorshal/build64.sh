#!/bin/sh
# The 64-bit sensors.default.so of the native (arm64) engine: same source as the 32-bit one (build.sh), built for aarch64 and
# copied over every arm64 copy under app/src/main/assets/engines (the n64-* kernels share one build).
set -eu
NDK=${NDK:-$ANDROID_NDK_HOME}
BIN="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin"
[ -x "$BIN/clang" ] || BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/sensors.default.so.arm64}
"$BIN/clang" --target=aarch64-linux-android21 -Os -fPIC -shared \
  -nostdlib -ffreestanding -fno-builtin -fvisibility=hidden -fno-stack-protector \
  -Wl,-z,max-page-size=16384 -Wl,-z,norelro -Wl,--build-id=none -Wl,--no-undefined -Wl,-soname,sensors.default.so \
  -o "$OUT" "$HERE/sensors_hal.c" -lc
"$BIN/llvm-strip" "$OUT" 2>/dev/null || true
if [ "${2:-}" = "install" ]; then
  for f in $(find "$HERE/../../app/src/main/assets/engines" -name '*lib64#hw#sensors.default.so'); do
    # only the aarch64 ones (e_machine 183)
    [ "$(od -An -tu1 -j18 -N1 "$f" | tr -d ' ')" = 183 ] && cp "$OUT" "$f"
  done
fi
