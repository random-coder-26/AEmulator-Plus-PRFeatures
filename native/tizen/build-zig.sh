#!/bin/sh
# Added for AEmulator Plus, 2026-12-26. GPL-3.0.
# Builds aemu_drv.so (Tizen's X video driver) with zig. Needs the headers of X server 1.16.0 and of pixman / x11proto:
#   sh native/tizen/build-zig.sh path/to/xorg-server-1.16.0 [out-dir]
# X11INC (default /usr/include) is where X11/*.h and pixman-1/ are. The guest is soft-float ARM (glibc 2.20).
set -eu
XS=$1
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${2:-$HERE/../../app/src/main/assets/engines/tizen}
X11INC=${X11INC:-/usr/include}
ZIG=${ZIG:-"python3 -m ziglang"}
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
ln -s "$X11INC/X11" "$T/X11"
mkdir -p "$OUT"
I="-I$HERE/xinc -I$T -I$X11INC/pixman-1"
for d in include Xi xkb dix hw/xfree86/common hw/xfree86/os-support hw/xfree86/os-support/bus hw/xfree86/modes hw/xfree86/ramdac hw/xfree86/parser hw/xfree86/ddc hw/xfree86/i2c \
         mi fb miext/damage render randr Xext; do I="$I -I$XS/$d"; done
for n in aemu_drv aemuinput_drv; do
$ZIG cc -target arm-linux-gnueabi.2.17 -mcpu=cortex_a7 -shared -fPIC -O2 -s -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -fno-stack-protector \
    -Wno-unused-parameter $I -o "$OUT/$n.so" "$HERE/$n.c" -Wl,-z,lazy -Wl,--allow-shlib-undefined
ls -l "$OUT/$n.so"
done
# the empty compositor module (no headers needed)
$ZIG cc -target arm-linux-gnueabi.2.17 -mcpu=cortex_a7 -shared -fPIC -O2 -s -Wl,-z,lazy -o "$OUT/nocomp_module.so" "$HERE/nocomp.c"
$ZIG cc -target arm-linux-gnueabi.2.17 -mcpu=cortex_a7 -shared -fPIC -O2 -s -fno-stack-protector -Wl,-z,lazy -o "$OUT/libaemu_tizen.so" "$HERE/shim.c" -ldl
