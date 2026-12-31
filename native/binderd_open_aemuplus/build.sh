#!/bin/sh
# Builds libbinderd_aemuplus.so (a PIE executable named like a library, as the app expects) with the Android NDK.
# usage: ANDROID_NDK=/path/to/ndk ./build.sh [armeabi-v7a] [arm64-v8a]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${ANDROID_NDK:?set ANDROID_NDK}"
bin=$(echo "$ANDROID_NDK"/toolchains/llvm/prebuilt/*/bin)
[ $# -gt 0 ] || set -- armeabi-v7a arm64-v8a
for abi; do
    case $abi in
        armeabi-v7a) cc=armv7a-linux-androideabi21-clang ;;
        arm64-v8a) cc=aarch64-linux-android21-clang ;;
        *) echo "unknown ABI $abi" >&2; exit 1 ;;
    esac
    out="$here/../../app/src/main/jniLibs/$abi"
    mkdir -p "$out"
    "$bin/$cc" -O2 -Wall -Wextra -fPIE -pie -D_FILE_OFFSET_BITS=64 -o "$out/libbinderd_aemuplus.so" "$here/binderd.c"
done
