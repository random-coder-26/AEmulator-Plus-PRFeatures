#!/bin/sh
# arm64 build for Android 5.x phones (static musl: their linker cannot load the bionic build). pip install ziglang==0.17.1
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${OUT:-$here/../../app/src/main/jniLibs/arm64-v8a}
mkdir -p "$out"
${ZIG:-python3 -m ziglang} cc --target=aarch64-linux-musl -O2 -Wall -Wextra -static-pie -fPIE -D_FILE_OFFSET_BITS=64 -fno-sanitize=undefined -s \
    -o "$out/libbinderd_aemuplus_compat.so" "$here/binderd.c"
