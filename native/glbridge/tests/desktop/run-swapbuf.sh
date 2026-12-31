#!/bin/sh
# A window's frame into the host's shared buffer (swap_buf) on host.c + llvmpipe. With MESA_GLES_VERSION_OVERRIDE=2.0 the host is a
# GLES 2.0 one (g_es2).   sh run-swapbuf.sh
set -eu
cd "$(dirname "$0")"
B=${TMPDIR:-/tmp}/aemu-gl-desktop; mkdir -p "$B"
gcc -O1 -g -D_GNU_SOURCE -I. -I.. -I../.. -Wall -Wno-unused-function -Wno-unused-variable -Wno-int-conversion -include hostshim.h -o "$B/swapbuf-e2e" swapbuf-e2e.c -lEGL -lGLESv2 -lpthread -ldl
LIBGL_ALWAYS_SOFTWARE=1 "$B/swapbuf-e2e"
