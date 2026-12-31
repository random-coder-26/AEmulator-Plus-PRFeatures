#!/bin/sh
# The guest driver against a GLES 3 host and against a GLES 2.0 one (Mesa with MESA_GLES_VERSION_OVERRIDE=2.0).   sh run-es2-guest.sh
set -eu
cd "$(dirname "$0")"
B=${TMPDIR:-/tmp}/aemu-gl-desktop; mkdir -p "$B"
SOCK="$B/gl-es2.sock"
W="-Wall -Wno-unused-function -Wno-unused-variable -Wno-int-conversion"
gcc -O1 -g -D_GNU_SOURCE "-DAEMU_GL_SOCKET=\"$SOCK\"" -I. -I.. -I../.. $W -include hostshim.h -o "$B/hostmain-es2" hostmain.c -lEGL -lGLESv2 -lpthread
gcc -O1 -g -D_GNU_SOURCE "-DAEMU_GL_SOCKET=\"$SOCK\"" -I. -I.. -I../.. $W -o "$B/es2-guest-e2e" es2-guest-e2e.c -ldl -lpthread
rc=0
for mode in 3 2; do
    rm -f "$SOCK"
    if [ $mode = 2 ]; then export MESA_GLES_VERSION_OVERRIDE=2.0; else unset MESA_GLES_VERSION_OVERRIDE; fi
    LIBGL_ALWAYS_SOFTWARE=1 "$B/hostmain-es2" "$SOCK" > "$B/host-es2-$mode.log" 2>&1 < /dev/null &
    HOST=$!
    for i in $(seq 1 25); do [ -S "$SOCK" ] && break; sleep 0.2; done
    timeout 60 "$B/es2-guest-e2e" || rc=1
    kill $HOST 2>/dev/null || true; wait $HOST 2>/dev/null || true
done
exit $rc
