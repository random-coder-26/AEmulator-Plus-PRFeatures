#!/bin/sh
# usage: sh binder_area_high.sh [tag]      (default 27)       needs: pip install ziglang
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
TAG=${1:-27}
SRC=$HERE/../$TAG/bclient.c
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
# bhdr .. bfree   and   binder_mmap
{ awk '/^\/\/ buffers of delivered transactions live/ {on=1} /^static int is_binder_fd/ {on=0} on' "$SRC"
  awk '/^static long binder_mmap\(/ {on=1} /^static long bsendv\(/ {on=0} on' "$SRC"; } > "$T/bclient_cut.h"
[ "$(grep -c 'static void \*balloc' "$T/bclient_cut.h")" = 1 ] && [ "$(grep -c 'static long binder_mmap' "$T/bclient_cut.h")" = 1 ]
cp "$HERE/binder_area_high.c" "$T/"
python3 -m ziglang cc -target x86-linux-musl -O1 -static -w -I"$T" -o "$T/t" "$T/binder_area_high.c"
"$T/t"
