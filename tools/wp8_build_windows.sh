#!/usr/bin/env bash
# Run in a MinGW64 shell. The build directory lives on the same volume as the sources.
set -euo pipefail
export PATH=/mingw64/bin:/usr/bin:$PATH
patch_file=$(cd "$(dirname "$0")" && pwd)/wp8_qemu.patch
source_dir=${1:-fork}
if [ ! -e "$source_dir" ]; then
    git clone --depth 1 -b qemu-winrt https://github.com/BlueRain-debug/qemu-alpha.git "$source_dir"
fi
cd "$source_dir"
revision=a7b1226cabc7d0a2a866f27cd3b0223ca3fcb969
if [ "$(git rev-parse HEAD)" != "$revision" ]; then
    echo "Expected qemu-winrt revision $revision. Use a separate checkout at that revision." >&2
    exit 1
fi
if ! git apply --reverse --check "$patch_file" 2>/dev/null; then
    git apply --check "$patch_file"
    git apply "$patch_file"
fi
mkdir -p win-build
cd win-build
export TMPDIR="$PWD" TEMP="$(cygpath -m "$PWD")" TMP="$(cygpath -m "$PWD")"
if [ ! -f build.ninja ]; then
    ../configure --target-list=arm-softmmu --without-default-features \
        --enable-tcg --enable-pixman --enable-fdt=internal --disable-werror \
        --disable-docs --disable-tools --disable-debug-info --python=/mingw64/bin/python.exe
fi
ninja -j "${JOBS:-4}" qemu-system-arm.exe
./qemu-system-arm.exe --version
