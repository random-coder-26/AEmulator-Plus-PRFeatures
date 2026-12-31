#!/bin/sh
# Cross-build libwp8.so (AArch64 musl, static PIE) on an x86_64 Linux host with zig; no AArch64 builder needed.
# Needs: python3 + pip (ziglang meson ninja cmake), gcc, git, curl, pkg-config, make. Network: github.com, archive.ubuntu.com.
# Differs from wp8_engine.sh: no LTO, and pixman is built without its NEON assembly (0.42's needs GNU as).
set -eu
repo=$(cd "$(dirname "$0")/.." && pwd)
work=${WORK:-$(mktemp -d)}; cd "$work"
pip install --break-system-packages -q ziglang meson ninja cmake
mkdir -p bin P; P=$work/P; export PATH=$work/bin:$PATH
cat > bin/aarch64-cc <<'W'
#!/bin/sh
# zig cc ignores -static-pie; -static -pie is the same thing
args=""; for a in "$@"; do if [ "$a" = "-static-pie" ]; then args="$args -static -pie"; else args="$args $a"; fi; done
exec python3 -m ziglang cc -target aarch64-linux-musl -UNDEBUG $args
W
printf '#!/bin/sh\nexec python3 -m ziglang c++ -target aarch64-linux-musl "$@"\n' > bin/aarch64-c++
printf '#!/bin/sh\nexec python3 -m ziglang ar "$@"\n' > bin/aarch64-ar
printf '#!/bin/sh\nexec python3 -m ziglang ranlib "$@"\n' > bin/aarch64-ranlib
chmod +x bin/*
for t in nm strip objcopy objdump readelf; do ln -sf "$(command -v $t)" bin/aarch64-$t; done
export CC=aarch64-cc AR=aarch64-ar RANLIB=aarch64-ranlib CFLAGS="-O2 -fPIC"
export PKG_CONFIG=pkg-config PKG_CONFIG_LIBDIR=$P/lib/pkgconfig PKG_CONFIG_PATH=
clone() { git clone -q --depth 1 --branch "$2" "https://github.com/$1.git" "$3"; }
fetch() { curl -fsSL "$1" -o "$2"; }

clone madler/zlib v1.3.1 zlib
(cd zlib && ./configure --static --prefix="$P" && make -j"$(nproc)" && make install) >/dev/null
fetch https://github.com/libffi/libffi/releases/download/v3.4.6/libffi-3.4.6.tar.gz libffi.tgz; tar xf libffi.tgz
(cd libffi-3.4.6 && ./configure --host=aarch64-linux-musl --disable-shared --enable-static --with-pic --disable-docs --prefix="$P" && make -j"$(nproc)" && make install) >/dev/null
fetch https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.42/pcre2-10.42.tar.gz pcre2.tgz; tar xf pcre2.tgz
(cd pcre2-10.42 && ./configure --host=aarch64-linux-musl --disable-shared --enable-static --with-pic --prefix="$P" && make -j"$(nproc)" && make install) >/dev/null

cat > cross.txt <<X
[binaries]
c = ['aarch64-cc']
cpp = ['aarch64-c++']
ar = 'aarch64-ar'
ranlib = 'aarch64-ranlib'
pkg-config = 'pkg-config'
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
[properties]
needs_exe_wrapper = true
[built-in options]
pkg_config_path = ['$P/lib/pkgconfig']
X
clone GNOME/glib 2.84.4 glib
[ -f glib/subprojects/gvdb/meson.build ] || { rm -rf glib/subprojects/gvdb; git clone -q --depth 1 https://github.com/GNOME/gvdb.git glib/subprojects/gvdb; }
(cd glib && meson setup bld --cross-file ../cross.txt --prefix="$P" --default-library=static -Dnls=disabled -Dlibmount=disabled \
    -Dselinux=disabled -Dxattr=false -Dlibelf=disabled -Dtests=false -Dintrospection=disabled -Dsysprof=disabled \
    -Dman-pages=disabled -Ddocumentation=false -Dglib_debug=disabled --wrap-mode=nodownload >/dev/null && ninja -C bld install >/dev/null)

clone pnggroup/libpng v1.6.41 libpng
cat > tc.cmake <<X
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER aarch64-cc)
set(CMAKE_AR $work/bin/aarch64-ar)
set(CMAKE_RANLIB $work/bin/aarch64-ranlib)
set(CMAKE_FIND_ROOT_PATH $P)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
X
(cd libpng && cmake -S . -B bld -DCMAKE_TOOLCHAIN_FILE=../tc.cmake -DCMAKE_INSTALL_PREFIX="$P" -DPNG_SHARED=OFF -DPNG_STATIC=ON \
    -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_C_FLAGS=-fPIC \
    -DZLIB_ROOT="$P" -DCMAKE_PREFIX_PATH="$P" >/dev/null && cmake --build bld -j"$(nproc)" >/dev/null && cmake --install bld >/dev/null)
fetch http://archive.ubuntu.com/ubuntu/pool/main/p/pixman/pixman_0.42.2.orig.tar.gz pixman.tgz; tar xf pixman.tgz
(cd pixman-0.42.2 && meson setup bld --cross-file ../cross.txt --prefix="$P" --default-library=static -Dtests=disabled -Dgtk=disabled \
    -Dlibpng=disabled -Dopenmp=disabled -Da64-neon=disabled -Darm-simd=disabled -Dneon=disabled >/dev/null && ninja -C bld install >/dev/null)

rev=a7b1226cabc7d0a2a866f27cd3b0223ca3fcb969
clone BlueRain-debug/qemu-alpha qemu-winrt qemu
(cd qemu && git fetch -q --depth 1 origin "$rev" && git checkout -q --detach "$rev")
cd qemu
for patch in wp8_qemu.patch wp8_icount_charge.patch; do git apply --check "$repo/tools/$patch"; git apply "$repo/tools/$patch"; done
# QEMU's pinned dtc (the GitLab wrap is not reachable from every network)
rm -rf subprojects/dtc; mkdir subprojects/dtc; (cd subprojects/dtc && git init -q && git fetch -q --depth 1 https://github.com/dgibson/dtc.git b6910bec11614980a21e46fbccc35934b671bd81 && git checkout -q FETCH_HEAD && rm -rf .git)
# keycodemapdb likewise
[ -d subprojects/keycodemapdb/.git ] || { rm -rf subprojects/keycodemapdb; git clone -q https://github.com/qemu/keycodemapdb.git subprojects/keycodemapdb && git -C subprojects/keycodemapdb checkout -q f5772a62ec52591ff6870b7e8ef32482371f22c6; }
mkdir build && cd build
../configure --cross-prefix=aarch64- --cc=aarch64-cc --cxx=aarch64-c++ --host-cc=gcc --cpu=aarch64 --target-list=arm-softmmu \
    --static --enable-pie --without-default-features --enable-tcg --enable-pixman --enable-png --enable-fdt=internal \
    --disable-werror --disable-docs --disable-tools --disable-debug-info --disable-qom-cast-debug \
    --extra-cflags="-O2 -fPIC" --extra-ldflags="-static-pie -Wl,-z,max-page-size=16384"
ninja -j "${JOBS:-$(nproc)}" qemu-system-arm
# zig's objcopy cannot strip: relink with --strip-all from the kept response file
rm qemu-system-arm; ninja -d keeprsp qemu-system-arm >/dev/null
out=$repo/app/src/main/jniLibs/arm64-v8a/libwp8.so
aarch64-cc @qemu-system-arm.rsp -Wl,--strip-all -o "$out"
chmod 755 "$out"
readelf -h -l "$out" > elf.txt
grep -q AArch64 elf.txt
if grep -Eq 'INTERP|NEEDED' elf.txt; then echo "Unexpected dynamic dependency" >&2; exit 1; fi
grep -q "icount: charge is at most" "$out" || { echo "icount charge option missing" >&2; exit 1; }
echo "Built $out"
