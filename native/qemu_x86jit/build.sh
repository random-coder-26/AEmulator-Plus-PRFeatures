#!/bin/sh
# Builds libqemu_i386_jit.so and libqemu_x86_64_jit.so: QEMU 8.2.7 i386 / x86_64 linux-user (static-pie, AArch64) with x86jit as the CPU core.
# Needs: gcc-aarch64-linux-gnu libc6-dev-arm64-cross pkg-config flex bison curl python3, pip install meson ninja
# usage: ./build.sh [workdir]        (STAGE=prepare only unpacks and patches the tree, for tests)
set -e
HERE=$(cd "$(dirname "$0")" && pwd); W=${1:-$HERE/_work}; P=$W/prefix; mkdir -p "$W" "$P"; cd "$W"
A32=$HERE/../qemu_a32jit
get() { [ -f "$2" ] || curl -fsSL -o "$2" "$1"; tar xzf "$2"; }
get https://codeload.github.com/qemu/qemu/tar.gz/refs/tags/v8.2.7 qemu.tgz
cd qemu-8.2.7
# 1. the JIT and its glue, 2. the generic AEmulator Plus changes of the ARM build (same files, same order), 3. what the shipped x86
# translators got as binary patches (tools/patch_x86_translator_*.py), now in source: see qemu-8.2.7-aemu-x86.patch
patch -p1 -N < "$HERE/qemu-8.2.7-x86jit.patch"
for p in proc-stat-threads low-address fork-clone-lock so-mark lifeline; do patch -p1 -N < "$A32/qemu-8.2.7-$p.patch"; done
cp "$HERE"/../qemu_kk_new_aemuplus/src/guest_lifeline.[ch] linux-user/
patch -p1 -N < "$HERE/qemu-8.2.7-aemu-x86.patch"
patch -p1 -N < "$HERE/qemu-8.2.7-x86jit-step.patch"
patch -p1 -N < "$HERE/qemu-8.2.7-drop-reason.patch"
# the JIT sources of jit/ win over the copies inside the patch
cp "$HERE"/jit/*.h "$HERE"/jit/*.c "$HERE"/jit/*.inc linux-user/i386/x86jit/
find . -name '*.orig' -delete
cd ..
[ "$STAGE" = prepare ] && exit 0
get https://codeload.github.com/GNOME/glib/tar.gz/refs/tags/2.80.0 glib.tgz
get https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.42/pcre2-10.42.tar.gz pcre2.tgz
get https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz zlib.tgz
(cd zlib-1.3.1 && CHOST=aarch64-linux-gnu CC=aarch64-linux-gnu-gcc CFLAGS="-O2 -fPIE" ./configure --static --prefix="$P" && make -j4 install)
(cd pcre2-10.42 && ./configure --host=aarch64-linux-gnu --prefix="$P" --disable-shared --with-pic CFLAGS=-O2 && make -j4 install)
cat > cross.ini <<X
[binaries]
c = 'aarch64-linux-gnu-gcc'
cpp = 'aarch64-linux-gnu-g++'
ar = 'aarch64-linux-gnu-ar'
strip = 'aarch64-linux-gnu-strip'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = '$P/lib/pkgconfig'
needs_exe_wrapper = true
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
X
cd glib-2.80.0
sed -i "s/^subdir('gobject')$//; s/^subdir('gio')$//; s/^subdir('girepository')$//; s/^subdir('fuzzing')$//; s/^subdir('tests')$//; /gvdb/ s/^/#/; s/^libffi_dep = dependency.*/libffi_dep = dependency('', required : false)/" meson.build
rm -rf _b
meson setup _b --cross-file ../cross.ini --prefix="$P" --libdir=lib --default-library=static --buildtype=release -Dnls=disabled \
  -Dlibmount=disabled -Dselinux=disabled -Dxattr=false -Dlibelf=disabled -Dtests=false -Dglib_debug=disabled
meson install -C _b
cd ..
printf '#!/bin/sh\nPKG_CONFIG_LIBDIR=%s/lib/pkgconfig exec pkg-config --static "$@"\n' "$P" > aarch64-pkg-config
chmod +x aarch64-pkg-config
rm -rf build; mkdir build; cd build
PKG_CONFIG="$W/aarch64-pkg-config" ../qemu-8.2.7/configure --cross-prefix=aarch64-linux-gnu- --host-cc=gcc --static --enable-pie \
  --target-list=i386-linux-user,x86_64-linux-user --disable-system --disable-tools --disable-docs --disable-werror --disable-plugins \
  --disable-guest-agent --disable-fdt --disable-slirp --disable-capstone --disable-libnfs --extra-ldflags="-Wl,-z,max-page-size=65536"
ninja qemu-i386 qemu-x86_64     # ~5 minutes per core; ninja resumes after an interruption
OUT="$HERE/../../app/src/main/jniLibs/arm64-v8a"
aarch64-linux-gnu-strip -o "$OUT/libqemu_i386_jit.so" qemu-i386
aarch64-linux-gnu-strip -o "$OUT/libqemu_x86_64_jit.so" qemu-x86_64
echo "built libqemu_i386_jit.so libqemu_x86_64_jit.so"
