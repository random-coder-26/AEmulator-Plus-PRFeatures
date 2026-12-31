#!/bin/sh
# Added for AEmulator Plus, 2026-12-28. GPL-3.0.
# Builds the guest libraries of the Tizen 5.x (Wayland) path with zig. No headers of the firmware are needed.
#   sh native/tizen5/build-zig.sh [out-dir]
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/../../app/src/main/assets/engines/tizen5}
ZIG=${ZIG:-"python3 -m ziglang"}
mkdir -p "$OUT"
CC="$ZIG cc -target arm-linux-gnueabi.2.17 -mcpu=cortex_a7 -shared -fPIC -O2 -s -fno-stack-protector -Wl,-z,lazy -Wl,--allow-shlib-undefined"
$CC -o "$OUT/libtbm_aemu.so" "$HERE/tbm_aemu.c"
$CC -o "$OUT/libaemu_tizen5.so" "$HERE/display_shim.c" -ldl
# empty library: three Enlightenment modules link libtdm-exynos-deconfb.so by name (the real one is a backend loaded by path)
$CC -Wl,-soname,libtdm-exynos-deconfb.so -o "$OUT/libtdm-exynos-deconfb.so" "$HERE/stub.c"
$ZIG cc -target arm-linux-gnueabi.2.17 -mcpu=cortex_a7 -O2 -s -o "$OUT/aemu-activate" "$HERE/activate.c"
# the touch preload of the Ubuntu Touch engine (native/ubuntutouch/evdevid.c) for Tizen's soft-float ABI: the armhf build is refused by its loader
$CC -fvisibility=hidden -o "$OUT/evdevid.so" "$HERE/../ubuntutouch/evdevid.c" -ldl
ls -l "$OUT"
