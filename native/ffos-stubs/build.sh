#!/usr/bin/env bash
# Added for AEmulator Plus, 2026-12-28.
# Builds libhardware_legacy.so and libmedia.so (32-bit ARM, bionic ABI) for Firefox OS trees that lack them (blob-free builds),
# into ../../app/src/main/assets/engines/ffos-fill/. Needs: python3 with the "ziglang" package (pip install ziglang==0.13.0),
# curl, tar, and network access to codeload.github.com. The AOSP sources are Android 4.4.x as in LineageOS cm-11.0 (Apache-2.0).
# The libraries are checked against the firmware afterwards with check.py (needs binutils' readelf).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=${WORK:-$here/.work}
out=${OUT:-$here/../../app/src/main/assets/engines/ffos-fill}
ZIG="python3 -m ziglang"
mkdir -p "$work" "$out"; cd "$work"

# 1. AOSP sources and headers (only what is compiled or included)
for r in frameworks_av frameworks_native system_core hardware_libhardware hardware_libhardware_legacy system_media bionic external_expat; do
  d=${r#external_}; [ -d "$d" ] && continue
  mkdir -p "$d"; curl -fsSL "https://codeload.github.com/LineageOS/android_$r/tar.gz/refs/heads/cm-11.0" | tar xz -C "$d" --strip-components=1
done
A=$work
# char16_t/char32_t are keywords for this compiler; utils/Unicode.h typedefs them for old compilers
mkdir -p inc/utils; sed -e 's|^typedef uint32_t char32_t;|/* keyword */|' -e 's|^typedef uint16_t char16_t;|/* keyword */|' system_core/include/utils/Unicode.h > inc/utils/Unicode.h
ln -sfn "$A/expat/lib" inc/libexpat

T="--target=thumb-linux-musleabi -mcpu=cortex_a8 -mfloat-abi=softfp -mfpu=vfpv3-d16"
# -I, not -isystem: zig puts musl's headers ahead of -isystem ones; these are bionic's
INC="-nostdinc -I$A/inc -I$A/bionic/libc/include -I$A/bionic/libc/arch-arm/include -I$A/bionic/libc/kernel/common -I$A/bionic/libc/kernel/arch-arm -I$A/bionic/libm/include -I$A/system_core/include -I$A/hardware_libhardware/include -I$A/hardware_libhardware_legacy/include"
DEFS="-DANDROID -D__BIONIC__ -DHAVE_PTHREADS -DHAVE_ANDROID_OS=1 -DHAVE_SYS_UIO_H -DARCH_ARM -DANDROID_SMP=1 -DNDEBUG -fno-short-enums -fPIC -Os -w -fno-unwind-tables -fno-asynchronous-unwind-tables"
CXXINC="$INC -I$A/bionic/libstdc++/include -I$A/frameworks_native/include -I$A/frameworks_av/include -I$A/frameworks_av/include/media/stagefright/openmax -I$A/frameworks_native/include/media/openmax -I$A/system_media/audio/include -I$A/system_media/audio_utils/include -I$A/frameworks_av/media/libmedia"
CXXF="$T $CXXINC $DEFS -std=gnu++03 -fno-rtti -fno-exceptions -include stdlib.h"

# 2. empty libraries with the right sonames: they only give the new libraries their DT_NEEDED entries. zig replaces -lc and -lstdc++
#    with its own, hence the *_stub names
mkdir -p stubs; (cd stubs; echo "" > e.c
  for l in libbinder libutils libcutils liblog libui libgui libstagefright_foundation libexpat; do $ZIG cc $T -fPIC -shared -nostdlib -Wl,-soname,$l.so -o ${l}_dep.so e.c; done
  for p in "libc c" "libstdc++ stdcxx" "libgabi++ gabixx"; do set -- $p; $ZIG cc $T -fPIC -shared -nostdlib -Wl,-soname,$1.so -o lib$2_stub.so e.c; done)

# 3. libhardware_legacy.so: the real power, vibrator and uevent code
HL=$A/hardware_libhardware_legacy
for f in power/power vibrator/vibrator uevent/uevent; do $ZIG cc $T $INC $DEFS -include stdlib.h -I$HL -c $HL/$f.c -o $(basename $f).o; done
$ZIG cc $T $INC $DEFS -I$HL -c "$here/wifi_stub.c" -o wifi_stub.o
LK="$T -fPIC -shared -nostdlib -Wl,--hash-style=sysv -Wl,-z,norelro -Wl,-z,lazy -Wl,--build-id=none -Wl,-z,max-page-size=4096 -Wl,--gc-sections -Wl,--no-as-needed -Wl,-s"
$ZIG cc $LK -Wl,-soname,libhardware_legacy.so -o "$out/libhardware_legacy.so" power.o vibrator.o uevent.o wifi_stub.o -Lstubs -lcutils_dep -llog_dep -lc_stub

# 4. libmedia.so: the stand-in plus the unmodified AOSP sources that need no service behind them
M=$A/frameworks_av/media/libmedia
for f in IOMX IMediaRecorderClient IStreamSource MediaScanner MediaProfiles; do $ZIG c++ $CXXF -c $M/$f.cpp -o $f.o; done
$ZIG c++ $CXXF -c "$here/libmedia_stub.cpp" -o libmedia_stub.o
$ZIG cc $LK -Wl,-soname,libmedia.so -o "$out/libmedia.so" libmedia_stub.o IOMX.o IMediaRecorderClient.o IStreamSource.o MediaScanner.o MediaProfiles.o \
  -Lstubs -lbinder_dep -lutils_dep -lcutils_dep -llog_dep -lui_dep -lgui_dep -lgabixx_stub -lstagefright_foundation_dep -lexpat_dep -lstdcxx_stub -lc_stub
ls -l "$out/libhardware_legacy.so" "$out/libmedia.so"
