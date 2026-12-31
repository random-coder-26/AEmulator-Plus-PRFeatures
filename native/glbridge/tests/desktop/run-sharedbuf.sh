#!/bin/sh
# The window buffers of Android 5.0 - 7.1 hosts (EGL images of textures) on host.c + llvmpipe.   sh run-sharedbuf.sh
set -eu
cd "$(dirname "$0")"
B=${TMPDIR:-/tmp}/aemu-gl-desktop; mkdir -p "$B"
gcc -O1 -g -D_GNU_SOURCE -I. -I.. -I../.. -Wall -Wno-unused-function -Wno-unused-variable -Wno-int-conversion -include hostshim.h -o "$B/sharedbuf-e2e" sharedbuf-e2e.c -lEGL -lGLESv2 -lpthread -ldl
LIBGL_ALWAYS_SOFTWARE=1 "$B/sharedbuf-e2e"
