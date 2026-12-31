#!/bin/sh
# AEmulator Plus addition, 2026-12-30: the phone-side libraries for 32-bit ARM phones (armeabi-v7a). GPL-3.0.
#
#   sh native/arm32/build.sh [aemuarc] [aemugl] [aemuvk] [aemuhost] [aemuseld] [tund]      (default: all)
#
# The arm64 zig scripts compile against musl headers and link to stand-in libraries. That must NOT be copied to ARM32:
# musl has a 64-bit time_t and off_t there, bionic has 32-bit ones, so struct timespec / stat would not match the phone's libc.
# The libraries that load into the app (bionic) are therefore compiled with clang against BIONIC'S OWN headers, and every
# import is checked against bionic's export lists (libc.map.txt) for 32-bit ARM at minSdk 26 (21 for libaemugl.so).
# The two standalone programs (aemuseld, tund) are static musl executables, like their arm64 versions.
#
# Needs: clang lld llvm, gcc-arm-linux-gnueabi (only for libgcc.a), python3 + pip install ziglang, git,
#        libegl-dev libgles-dev libvulkan-dev. BIONIC=<checkout of aosp-mirror/platform_bionic> to skip the download.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
N=$(dirname "$here")
OUTDIR=${OUTDIR:-$N/../app/src/main/jniLibs/armeabi-v7a}
API=26
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$OUTDIR" "$W/khr" "$W/inc/android" "$W/stub"
ZIG=${ZIG:-python3 -m ziglang}

BIONIC=${BIONIC:-}
if [ -z "$BIONIC" ]; then
  BIONIC=$W/bionic
  git clone -q --depth 1 https://github.com/aosp-mirror/platform_bionic "$BIONIC"
fi
L=$BIONIC/libc
LIBGCC=$(arm-linux-gnueabi-gcc -march=armv7-a -print-libgcc-file-name)
for d in EGL GLES GLES2 GLES3 KHR vulkan vk_video; do [ -d "/usr/include/$d" ] && ln -s "/usr/include/$d" "$W/khr/$d"; done

# the few NDK headers that are not part of bionic (the same stand-ins as ../glbridge/build-host-zig.sh)
for h in log.h hardware_buffer.h native_window_jni.h; do
  awk -v f="$h" '$0 ~ "android/" f "\" <<" {on=1; next} on && /^EOT/ {exit} on' "$N/glbridge/build-host-zig.sh" > "$W/inc/android/$h"
  [ -s "$W/inc/android/$h" ]
done

CC="clang --target=armv7a-linux-androideabi$API -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mthumb -fPIC \
 -nostdlibinc -isystem $L/include -isystem $L/kernel/uapi -isystem $L/kernel/uapi/asm-arm -isystem $L/kernel/android/uapi \
 -fno-stack-protector -fno-addrsig -D_FORTIFY_SOURCE=0"

# link <soname> <needed libs> <objects...>; OPT_LINK adds linker options
link() {
  so=$1; needed=$2; shift 2
  # our own __aeabi_mem*: bionic only has them for apps from Android 7.0 (see aeabi.c)
  # shellcheck disable=SC2086
  $CC -O2 -fno-builtin -c "$here/aeabi.c" -o "$W/aeabi.o"
  set -- "$@" "$W/aeabi.o"
  # a partial link first: what libgcc's division helpers import (raise) is only seen once they are pulled in
  ld.lld -r -o "$W/all.o" "$@" "$LIBGCC"
  llvm-nm -u "$W/all.o" | awk 'NF==2 && $1=="U" && $2!="_GLOBAL_OFFSET_TABLE_" {print $2}' | sort -u > "$W/imports"
  rm -f "$W"/stub/*
  python3 "$here/stubs.py" "$W/imports" "$BIONIC" "$API" "$W/stub" "$needed"
  libs=""

  for n in $needed; do
    ver=""; [ -s "$W/stub/$n.map" ] && ver="-Wl,--version-script,$W/stub/$n.map"
    # shellcheck disable=SC2086
    $CC -shared -nostdlib -fuse-ld=lld -w -fno-builtin $ver -Wl,-soname,lib$n.so -o "$W/stub/lib$n.so" "$W/stub/$n.c"
    libs="$libs $W/stub/lib$n.so"
  done
  # shellcheck disable=SC2086
  $CC -shared -nostdlib -fuse-ld=lld -Wl,--no-undefined -Wl,-z,max-page-size=16384 -Wl,--build-id=none -Wl,--hash-style=both -Wl,-s \
    -Wl,--exclude-libs,ALL -Wl,-soname,$so ${OPT_LINK:-} -o "$OUTDIR/$so" "$@" "$LIBGCC" -Wl,--no-as-needed $libs
  ls -l "$OUTDIR/$so"
}

build_aemuarc() (
  # loads on Android 5.0+
  CC=$(printf '%s' "$CC" | sed "s/androideabi$API/androideabi21/"); API=21
  ARC_DIR=$N/archive; . "$ARC_DIR/sources.sh"; cd "$ARC_DIR"; mkdir -p "$W/arc"
  cc_group() { name=$1; inc=$2; def=$3; shift 3
    for f in "$@"; do
      # shellcheck disable=SC2086
      $CC -O3 -DNDEBUG -fvisibility=hidden -DBZ_NO_STDIO -fno-builtin-bcmp -w $def $inc -c "$f" -o "$W/arc/$name-$(echo "$f" | tr / _).o"
    done; }
  cc_group zlib "-I$TP/zlib" "-DHAVE_UNISTD_H -DHAVE_STDARG_H" $(for f in $SRC_ZLIB; do echo "$TP/zlib/$f"; done)
  cc_group bz2  "-I$TP/bzip2" "" $(for f in $SRC_BZIP2; do echo "$TP/bzip2/$f"; done)
  cc_group lz4  "-I$TP/lz4" "" $(for f in $SRC_LZ4; do echo "$TP/lz4/$f"; done)
  cc_group zstd "-I$TP/zstd -I$TP/zstd/common -I$TP/zstd/decompress" "-DZSTD_DISABLE_ASM -DZSTD_LEGACY_SUPPORT=0 -DXXH_NAMESPACE=ZSTD_ -DZSTD_STRIP_ERROR_STRINGS" $(for f in $SRC_ZSTD; do echo "$TP/zstd/$f"; done)
  cc_group brotli "-I$TP/brotli/include -I$TP/brotli" "" $(for f in $SRC_BROTLI; do echo "$TP/brotli/$f"; done)
  cc_group sdk  "-I$TP/lzma-sdk" "-DZ7_ST" $(for f in $SRC_SDK; do echo "$TP/lzma-sdk/$f"; done)
  cc_group arc  "-Iinclude -Isrc -I$TP/zlib -I$TP/bzip2 -I$TP/lz4 -I$TP/zstd -I$TP/brotli/include -I$TP/lzma-sdk" "-DZ7_ST" $ARC_CORE
  cc_group jni  "-Iinclude -Isrc -Ijni" "" $ARC_JNI
  OPT_LINK="-Wl,--version-script=$ARC_DIR/exports.map" link libaemuarc.so "c" "$W"/arc/*.o
)

build_aemugl() (
  cd "$N/glbridge"; mkdir -p "$W/gl"
  for f in host.c emutls.c; do
    # shellcheck disable=SC2086
    $CC -O2 -fvisibility=hidden -femulated-tls -DANDROID -Wall -Wno-unused-function ${EXTRA_CFLAGS:-} -I "$W/inc" -I "$N/archive/jni" -I "$W/khr" -I . \
      -c "$f" -o "$W/gl/${f%.c}.o"
  done
  # the GPU bridge loads on Android 5.0+ (AHardwareBuffer is looked up at run time, see host.c): API 21, not 26
  CC=$(printf '%s' "$CC" | sed "s/androideabi$API/androideabi21/"); API=21
  OPT_LINK="-Wl,-z,norelro" link libaemugl.so "c dl EGL GLESv3 log android" "$W"/gl/*.o
)

build_aemuvk() (
  mkdir -p "$W/vk"
  # (__thread is emulated below API 29: the same pthread-key runtime as the GL bridge)
  for f in "$N/vkbridge/host.c" "$N/glbridge/emutls.c"; do
    # shellcheck disable=SC2086
    $CC -O2 -fvisibility=hidden -femulated-tls -Wall -Wno-unused-function ${EXTRA_CFLAGS:-} -I "$W/inc" -I "$N/archive/jni" -I "$W/khr" -I "$N/vkbridge" \
      -c "$f" -o "$W/vk/$(basename "${f%.c}").o"
  done
  link libaemuvk.so "c dl log" "$W"/vk/*.o
)

build_aemuhost() (
  cd "$N/hostjni"; mkdir -p "$W/host"
  # shellcheck disable=SC2086
  $CC -Os -I "$N/archive/jni" -c hostjni.c -o "$W/host/hostjni.o"
  link libaemuhost.so "c dl" "$W/host/hostjni.o"
)

build_aemuseld() ( sh "$N/aemu_selinux/build-zig.sh" arm-linux-musleabi "$OUTDIR/libaemuseld.so" )

build_tund() (
  cd "$N/tund"
  $ZIG cc --target=arm-linux-musleabi -mcpu=generic+v7a -O2 -static -Wall -Wextra -Wl,-s -Wl,--build-id=none \
    -o "$OUTDIR/libtund64.so" tund.c engines.c stack.c   # (the app looks for this name on either ABI)
  ls -l "$OUTDIR/libtund64.so"
)

[ $# -gt 0 ] || set -- aemuarc aemugl aemuvk aemuhost aemuseld tund
for t in "$@"; do echo "== $t"; "build_$t"; done
