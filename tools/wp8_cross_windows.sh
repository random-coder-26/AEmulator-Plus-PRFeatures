#!/usr/bin/env bash
# Run from the RX100 workspace in MSYS2 MinGW64 after wp8_build_windows.sh.
set -euo pipefail
export PATH=/mingw64/bin:/usr/bin:/clang64/bin:$PATH
repo=$(cd "$(dirname "$0")/.." && pwd)
export TMPDIR=$PWD TMP=$(cygpath -m "$PWD") TEMP=$(cygpath -m "$PWD")
test "$(git -C fork rev-parse HEAD)" = a7b1226cabc7d0a2a866f27cd3b0223ca3fcb969
git -C fork apply --reverse --check "$repo/tools/wp8_qemu.patch"
mkdir -p armhost
(
cd armhost
while read -r hash archive; do
    url=https://dl-cdn.alpinelinux.org/alpine/v3.22/main/aarch64/$archive
    if [[ "$archive" == pixman.tar.gz ]]; then
        url=https://cairographics.org/releases/pixman-0.46.4.tar.gz
    fi
    test -f "$archive" || curl --retry 3 -fsSL "$url" -o "$archive"
    echo "$hash  $archive" | sha256sum -c -
done < "$repo/tools/wp8_arm64.sha256"
python - "$repo/tools/wp8_arm64.sha256" <<'PY'
import pathlib,shutil,tarfile,sys
for line in pathlib.Path(sys.argv[1]).read_text().splitlines():
    name = line.split()[1]
    if not name.endswith('.apk'):
        continue
    with tarfile.open(name, ignore_zeros=True) as archive:
        for item in archive:
            if not item.isfile() or '..' in item.name.split('/') or not item.name.startswith(('usr/include/','usr/lib/','lib/')):
                continue
            if '/include/' not in item.name and not item.name.endswith(('.pc','.h','.o','.a','.inc')):
                continue
            path = pathlib.Path('sysroot') / item.name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('wb') as target:
                shutil.copyfileobj(archive.extractfile(item), target)
PY
tar -xzf pixman.tar.gz
)
root=$(cygpath -m "$PWD/armhost/sysroot")
res=$root/usr/lib/llvm20/lib/clang/20
rt=$res/lib/aarch64-alpine-linux-musl
cp "$rt/libclang_rt.builtins-aarch64.a" "$rt/libclang_rt.builtins.a"
for suffix in "" S T;do
 cp "$rt/clang_rt.crtbegin-aarch64.o" "$root/usr/lib/crtbegin$suffix.o"
 cp "$rt/clang_rt.crtend-aarch64.o" "$root/usr/lib/crtend$suffix.o"
done
cp "$root/usr/lib/pkgconfig/libpng16.pc" "$root/usr/lib/pkgconfig/libpng.pc"
sed -i "s|^prefix=/usr|prefix=$root/usr|;s/-latomic //g" "$root"/usr/lib/pkgconfig/*.pc
export PKG_CONFIG_LIBDIR=$root/usr/lib/pkgconfig PKG_CONFIG_PATH=""
export CC="C:/msys64/clang64/bin/clang.exe --start-no-unused-arguments --target=aarch64-alpine-linux-musl --sysroot=$root -resource-dir=$res -isystem C:/msys64/clang64/lib/clang/22/include -rtlib=compiler-rt --unwindlib=none -fuse-ld=lld --end-no-unused-arguments"
export AR=llvm-ar NM=llvm-nm OBJCOPY=llvm-objcopy READELF=llvm-readelf RANLIB=llvm-ranlib STRIP=llvm-strip LD=ld.lld PKG_CONFIG=pkg-config
mkdir -p fork/arm-build
cd fork/arm-build
echo "int main(void){return 0;}" > probe.c
$CC -static-pie probe.c -o probe
llvm-readelf -h probe |grep Machine
pkg-config --static --libs glib-2.0 pixman-1 libpng
../configure --cross-prefix= --target-list=arm-softmmu --without-default-features --static --enable-pie --enable-tcg --enable-pixman --enable-fdt=internal --enable-png --disable-werror --disable-docs --disable-tools --disable-debug-info --python=/mingw64/bin/python.exe --extra-cflags="-O2 -fPIE" --extra-ldflags="-static-pie -Wl,-z,max-page-size=16384"
cd ../..
fork/arm-build/pyvenv/bin/python.exe -m mesonbuild.mesonmain setup armhost/pix-build armhost/pixman-0.46.4 --cross-file=fork/arm-build/config-meson.cross -Ddefault_library=static -Dauto_features=disabled -Dtests=disabled -Ddemos=disabled -Da64-neon=enabled -Dwerror=false
ninja -C armhost/pix-build -j5 pixman/libpixman-1.a
cp armhost/pix-build/pixman/libpixman-1.a armhost/sysroot/usr/lib/libpixman-1.a
ninja -C fork/arm-build -j4 qemu-system-arm
out="$repo/app/src/main/jniLibs/arm64-v8a/libwp8.so"
llvm-strip -o "$out" fork/arm-build/qemu-system-arm
llvm-readelf -h -l -d "$out" > armhost/elf.txt
grep -q AArch64 armhost/elf.txt
grep -q 'FLAGS_1.*PIE' armhost/elf.txt
if grep -Eq 'INTERP|NEEDED' armhost/elf.txt; then
    echo "Unexpected dynamic dependency" >&2
    exit 1
fi
echo "Built $out"

