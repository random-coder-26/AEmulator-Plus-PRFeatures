#!/bin/sh
# Builds libaemu32_<tag>.so (the native32 engine) and libbinderd32_<tag>.so with zig cc:
#   pip install ziglang ; sh build-zig.sh [tag ...]      OUT=<dir> to build elsewhere
# Static, no libc (binderd: static musl), linked at IMAGE_BASE (run32.c) which the seccomp filter lets through.
set -eu
ZIG=${ZIG:-python3 -m ziglang}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../../app/src/main/jniLibs/armeabi-v7a}
mkdir -p "$OUT"
TAGS=${*:-21 22 23 24 25 26 27 28 29 30 31 33 34 35 36 37}
ARCH="--target=arm-linux-musleabi -mcpu=cortex_a7 -mfloat-abi=soft -marm"
Z=$HERE/../archive/third_party/zstd
for TAG in $TAGS; do
  cd "$HERE/$TAG"
  ZPACK=""
  if grep -q zpack.h run32.c; then
    ZPACK="-I$HERE/../guest64/zshim ../zpack.c $(ls $Z/common/entropy_common.c $Z/common/error_private.c $Z/common/fse_decompress.c $Z/common/zstd_common.c $Z/common/xxhash.c $Z/decompress/*.c) -I$Z -I$Z/common -DZSTD_DISABLE_ASM -DZSTD_LEGACY_SUPPORT=0 -DDEBUGLEVEL=0"
  fi
  $ZIG cc $ARCH -O2 -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector -fno-sanitize=undefined \
    -fno-pic -no-pie -fno-strict-aliasing -Wall -Wno-unused-function -fno-unwind-tables -fno-asynchronous-unwind-tables \
    -Wl,--image-base=0x9f000000 -Wl,--build-id=none -Wl,-z,norelro -Wl,-z,max-page-size=4096 ${STRIP--Wl,-s} \
    -o "$OUT/libaemu32_$TAG.so" ../start.S run32.c ../rt_arm.c $ZPACK
  $ZIG cc --target=arm-linux-musleabi -mcpu=cortex_a7 -mfloat-abi=soft -O2 -static -Wall -fno-sanitize=undefined -s \
    -o "$OUT/libbinderd32_$TAG.so" binderd.c
  echo "built $TAG"
done
