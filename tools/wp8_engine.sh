#!/bin/sh
# Native AArch64 Linux build (musl, static PIE). No user-mode QEMU dependency.
set -eu
[ "$(uname -m)" = aarch64 ] || { echo "Use an AArch64 Linux builder" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/.." && pwd)
build=$(mktemp -d)
cd "$build"
git clone --branch qemu-winrt --depth 1 https://github.com/BlueRain-debug/qemu-alpha.git qemu
cd qemu
rev=a7b1226cabc7d0a2a866f27cd3b0223ca3fcb969
if [ "$(git rev-parse HEAD)" != "$rev" ]; then
    git fetch --depth 1 origin "$rev"
    git checkout --detach "$rev"
fi
for patch in wp8_qemu.patch wp8_icount_charge.patch; do
    git apply --check "$repo/tools/$patch"
    git apply "$repo/tools/$patch"
done
mkdir build
cd build
../configure --target-list=arm-softmmu --static --enable-pie --without-default-features \
    --enable-tcg --enable-pixman --enable-png --enable-fdt=system --disable-werror \
    --enable-lto --disable-qom-cast-debug --disable-debug-info --disable-docs --disable-tools \
    --extra-cflags="-O2" --extra-ldflags="-Wl,-z,max-page-size=16384"
ninja -j "${JOBS:-4}" qemu-system-arm
strip qemu-system-arm
if readelf -l qemu-system-arm | grep -q INTERP; then
    echo "Expected a self-contained executable" >&2
    exit 1
fi
./qemu-system-arm -M virt,help | grep winrt-qcom-synaptics-touch
grep -q "icount: charge is at most" qemu-system-arm || { echo "icount charge option missing" >&2; exit 1; }
./qemu-system-arm -device help | grep usb-tablet
./qemu-system-arm -device help | grep VGA
install -m 755 qemu-system-arm "$repo/app/src/main/jniLibs/arm64-v8a/libwp8.so"
echo "Build tree retained in $build"
