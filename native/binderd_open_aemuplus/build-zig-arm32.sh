#!/bin/sh
# ARM32 build without the NDK: static musl, ARMv7-A, PIE named like a library (as the app expects). pip install ziglang
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${OUT:-$here/../../app/src/main/jniLibs/armeabi-v7a}
mkdir -p "$out"
${ZIG:-python3 -m ziglang} cc --target=arm-linux-musleabi -mcpu=generic+v7a -mfloat-abi=soft -O2 -Wall -Wextra -static-pie -fPIE -D_FILE_OFFSET_BITS=64 -fno-sanitize=undefined -s \
    -o "$out/libbinderd_aemuplus.so" "$here/binderd.c"
