#!/bin/sh
# Added for AEmulator Plus, 2026-12-30. GPL-3.0.
# Builds the X drivers for Tizen 2.2 watches (Galaxy Gear SM-V700: X server 1.13.0, glibc 2.13, soft-float ARM).
#   sh native/tizen/build-113.sh path/to/xorg-server-1.13.0 [out-dir]
# Same sources as build-zig.sh; only the headers (and xinc113/xorg-server.h) differ. X11INC as there.
set -eu
XS=$1
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${2:-$HERE/../../app/src/main/assets/engines/tizen2}
X11INC=${X11INC:-/usr/include}
ZIG=${ZIG:-"python3 -m ziglang"}
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
ln -s "$X11INC/X11" "$T/X11"
mkdir -p "$OUT"
I="-I$HERE/xinc113 -I$T -I$X11INC/pixman-1"
for d in include Xi xkb dix hw/xfree86/common hw/xfree86/os-support hw/xfree86/os-support/bus hw/xfree86/modes hw/xfree86/ramdac hw/xfree86/parser hw/xfree86/ddc hw/xfree86/i2c \
         mi fb miext/damage render randr Xext; do I="$I -I$XS/$d"; done
for n in aemu_drv aemuinput_drv; do
$ZIG cc -target arm-linux-gnueabi.2.13 -mcpu=cortex_a7 -shared -fPIC -O2 -s -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -fno-stack-protector \
    -Wno-unused-parameter $I -o "$OUT/$n.so" "$HERE/$n.c" -Wl,-z,lazy -Wl,--allow-shlib-undefined
ls -l "$OUT/$n.so"
done
# the preload of these watches: as for 2.4, plus "there is no EGL here"
$ZIG cc -target arm-linux-gnueabi.2.13 -mcpu=cortex_a7 -shared -fPIC -O2 -s -fno-stack-protector -DAEMU_NO_EGL -Wl,-z,lazy \
    -o "$OUT/libaemu_tizen.so" "$HERE/shim.c" -ldl
