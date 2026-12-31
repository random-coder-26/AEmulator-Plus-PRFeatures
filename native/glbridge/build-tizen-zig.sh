#!/bin/sh
# Added for AEmulator Plus, 2026-12-26. GPL-3.0.
# The GLES bridge for Tizen (glibc 2.20, soft-float ARM): guest.c with X windows (x11win.h). One library is installed in the guest as
# libEGL.so.1, libGLESv2.so.2 and libGLESv1_CM.so.1 in a folder ahead of Mali's.
# Needs: pip install ziglang; the Khronos EGL / GLES headers (apt: libegl-dev libgles-dev, or KHR_INC=dir) and Xlib's (libx11-dev).
set -eu
cd "$(dirname "$0")"
OUT=${1:-../../app/src/main/assets/engines/tizen/libaemu_tizengl.so}
KHR=${KHR_INC:-/usr/include}
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
for d in EGL GLES GLES2 GLES3 KHR; do [ -d "$KHR/$d" ] && ln -s "$KHR/$d" "$W/$d"; done
ln -s "${X11INC:-/usr/include}/X11" "$W/X11"
mkdir -p "$(dirname "$OUT")"
python3 -m ziglang cc -target arm-linux-gnueabi.2.17 -mcpu=cortex_a7 -shared -fPIC -O2 -s -fvisibility=hidden -fno-stack-protector \
  -DAEMU_TIZEN=1 -D_GNU_SOURCE -U_FORTIFY_SOURCE -Wno-unused-function -I "$W" -I . \
  -Wl,-z,lazy -Wl,-soname,libEGL.so.1 -o "$OUT" castgl.c -lpthread -ldl
ls -l "$OUT"
