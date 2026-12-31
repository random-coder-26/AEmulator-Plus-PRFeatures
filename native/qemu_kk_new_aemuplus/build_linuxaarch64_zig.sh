#!/usr/bin/env bash
# Build libqemu_aemuplus_{arm,x86}.so (static aarch64 musl qemu-user 8.2.4) with zig.
# Meant for Debian inside proot (Termux). Run it from a full checkout (it also reads ../guest64 and ../archive):
#     bash build_linuxaarch64_zig.sh            # build (re-running resumes)
#     bash build_linuxaarch64_zig.sh --clean    # start over (downloads are kept)
# Overridable: WORK, OUT_DIR, JOBS
#     JIT=1 bash build_linuxaarch64_zig.sh       # libqemu_aemuplus_{arm,x86}_jit.so (a32jit / x86jit as the CPU core, see jit/)
set -Eeuo pipefail

QEMU_VER=8.2.4
QEMU_SHA=f446b29757094234c7a766a47af3d35a93d62d331f03befffd2e969d1c05ea56
ZIG_VER=0.17.1
GLIB_VER=2.76.6
PCRE2_VER=10.44
FFI_VER=3.4.6
ZLIB_VER=1.3.1
GVDB_REV=0854af0fdb6d527a8d1999835ac2c5059976c210
TRIPLE=aarch64-linux-musl

SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# Build inside the proot filesystem: /sdcard has no symlinks or exec bits.
WORK="${WORK:-$HOME/.cache/aemuplus-build}"
OUT_DIR="${OUT_DIR:-$SRC/../../app/src/main/jniLibs/arm64-v8a}"
if [ -z "${JOBS:-}" ]; then
    # about 1 GB of RAM per compile job, so Android does not kill the build
    mem=$(awk '/MemAvailable/{print int($2/1048576)}' /proc/meminfo 2>/dev/null || echo 2)
    JOBS=$(nproc 2>/dev/null || echo 2)
    [ "$mem" -ge 1 ] || mem=1
    [ "$JOBS" -le "$mem" ] || JOBS=$mem
fi

DL="$WORK/dl" B="$WORK/build" SYS="$WORK/sysroot" BIN="$WORK/bin" VENV="$WORK/venv"

log() { printf '\n\033[1;32m==> %s\033[0m\n' "$*"; }
die() { printf '\033[1;31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }
trap 'die "failed at line $LINENO: $BASH_COMMAND"' ERR

[ -d "$SRC/patches" ] && [ -d "$SRC/src" ] || die "put this script next to patches/ and src/"
[ "${1:-}" = "--clean" ] && rm -rf "$B" "$SYS" "$BIN"
mkdir -p "$DL" "$B" "$SYS" "$BIN" "$WORK/tmp"
export TMPDIR="$WORK/tmp"
unset CC CXX AR CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PKG_CONFIG_PATH   # Termux leftovers

# ---- 1. system packages -----------------------------------------------------
need=()
for p in make patch binutils curl xz-utils bzip2 pkg-config python3 python3-venv ca-certificates file; do
    dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q "install ok installed" || need+=("$p")
done
if [ ${#need[@]} -gt 0 ]; then
    log "installing: ${need[*]}"
    SUDO=""; [ "$(id -u)" = 0 ] || SUDO=sudo
    $SUDO apt-get update
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${need[@]}"
fi

# ---- 2. zig, meson, ninja (in a private venv) --------------------------------
if [ ! -f "$VENV/.ok-$ZIG_VER" ]; then
    log "installing zig $ZIG_VER, meson, ninja"
    rm -rf "$VENV"
    python3 -m venv "$VENV"
    "$VENV/bin/pip" install --retries 10 "ziglang==$ZIG_VER" meson==1.5.2 ninja packaging tomli setuptools
    touch "$VENV/.ok-$ZIG_VER"
fi
export PATH="$BIN:$VENV/bin:$PATH"
# nothing built by another zig version gets reused
if [ "$(cat "$WORK/.zigver" 2>/dev/null || true)" != "$ZIG_VER" ]; then
    rm -rf "$B" "$SYS" "$WORK/zig-cache"
    mkdir -p "$B" "$SYS"
    echo "$ZIG_VER" > "$WORK/.zigver"
fi
ZIGDIR=$("$VENV/bin/python" -c 'import ziglang,os;print(os.path.dirname(ziglang.__file__))')

# ---- 3. cross tool wrappers ---------------------------------------------------
wrap() { # name, zig command and args
    local n=$1; shift
    cat > "$BIN/$TRIPLE-$n" <<W
#!/bin/bash
export ZIG_LIB_DIR="$ZIGDIR/lib"
export ZIG_LOCAL_CACHE_DIR="$WORK/zig-cache" ZIG_GLOBAL_CACHE_DIR="$WORK/zig-cache"
W
    case $n in
    gcc|g++) cat >> "$BIN/$TRIPLE-$n" <<W
# meson does not know "zig ld"; it is LLD underneath, so say so
case "\$*" in *-Wl,--version*) echo "LLD 19.1.7 (compatible with GNU linkers)"; exit 0;; esac
args=()
for a in "\$@"; do
    case "\$a" in
    -static-pie) args+=(-static -pie) ;;
    # zig rejects qemu's ".fa" (whole-archive) suffix: hand it the same file as ".a"
    *.fa) if [ -f "\$a" ]; then ln -sf "\${a##*/}" "\$a.a"; a="\$a.a"; fi; args+=("\$a") ;;
    *) args+=("\$a") ;;
    esac
done
# -fPIE: everything ends up in a static PIE. zig adds NDEBUG (qemu refuses it) and UBSan on its own.
exec "$ZIGDIR/zig" $* -fPIE "\${args[@]}" -UNDEBUG -fno-sanitize=undefined
W
        ;;
    *) echo "exec \"$ZIGDIR/zig\" $* \"\$@\"" >> "$BIN/$TRIPLE-$n" ;;
    esac
    chmod +x "$BIN/$TRIPLE-$n"
}
wrap gcc cc -target $TRIPLE
wrap g++ c++ -target $TRIPLE
wrap ar ar
wrap ranlib ranlib
ln -sf /usr/bin/nm "$BIN/$TRIPLE-nm"       # zig has no nm; qemu's build files want one
# pkg-config that only sees our static libraries
cat > "$BIN/$TRIPLE-pkg-config" <<W
#!/bin/sh
export PKG_CONFIG_LIBDIR="$SYS/lib/pkgconfig" PKG_CONFIG_PATH=
exec /usr/bin/pkg-config --static "\$@"
W
chmod +x "$BIN/$TRIPLE-pkg-config"
T="$BIN/$TRIPLE"

# ---- 4. downloads ---------------------------------------------------------------
fetch() { # file, url, [sha256]
    if [ ! -f "$DL/$1" ]; then
        log "downloading $1"
        curl -fL --retry 10 --retry-all-errors -o "$DL/$1.part" "$2"
        mv "$DL/$1.part" "$DL/$1"
    fi
    if [ -n "${3:-}" ]; then
        echo "$3  $DL/$1" | sha256sum -c --quiet || { rm -f "$DL/$1"; die "bad checksum for $1, run again"; }
    fi
}
unpack() { # archive, dir
    rm -rf "$2"; mkdir -p "$2"; tar -xf "$DL/$1" -C "$2" --strip-components=1
}
GH=https://github.com
fetch qemu.tar.gz "$GH/qemu/qemu/archive/refs/tags/v$QEMU_VER.tar.gz" $QEMU_SHA
fetch zlib-$ZLIB_VER.tar.gz "$GH/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz" 9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
fetch pcre2-$PCRE2_VER.tar.bz2 "$GH/PCRE2Project/pcre2/releases/download/pcre2-$PCRE2_VER/pcre2-$PCRE2_VER.tar.bz2" d34f02e113cf7193a1ebf2770d3ac527088d485d4e047ed10e5d217c6ef5de96
fetch libffi-$FFI_VER.tar.gz "$GH/libffi/libffi/releases/download/v$FFI_VER/libffi-$FFI_VER.tar.gz" b0dea9df23c863a7a50e825440f3ebffabd65df1497108e5d437747843895a4e
fetch glib-$GLIB_VER.tar.gz "$GH/GNOME/glib/archive/refs/tags/$GLIB_VER.tar.gz"
fetch gvdb.tar.gz "$GH/GNOME/gvdb/archive/$GVDB_REV.tar.gz"

# ---- 5. static dependencies ----------------------------------------------------
export CC="$T-gcc" AR="$T-ar" RANLIB="$T-ranlib"
if [ ! -f "$SYS/.zlib" ]; then
    log "building zlib"
    unpack zlib-$ZLIB_VER.tar.gz "$B/zlib"
    (cd "$B/zlib" && CHOST=$TRIPLE ./configure --static --prefix="$SYS" && make -j"$JOBS" install)
    touch "$SYS/.zlib"
fi
autodep() { # name, archive, extra configure args...
    local n=$1 a=$2; shift 2
    [ -f "$SYS/.$n" ] && return 0
    log "building $n"
    unpack "$a" "$B/$n"
    (cd "$B/$n" &&
        ./configure --host=$TRIPLE --prefix="$SYS" --libdir="$SYS/lib" --disable-shared --enable-static "$@" &&
        make -j"$JOBS" && make install)
    touch "$SYS/.$n"
}
autodep pcre2 pcre2-$PCRE2_VER.tar.bz2
autodep libffi libffi-$FFI_VER.tar.gz --disable-docs
unset CC AR RANLIB

if [ ! -f "$SYS/.glib" ]; then
    log "building glib (static)"
    unpack glib-$GLIB_VER.tar.gz "$B/glib"
    unpack gvdb.tar.gz "$B/glib/subprojects/gvdb"   # not included in the GitHub archive
    cat > "$B/cross.ini" <<W
[binaries]
c = '$T-gcc'
cpp = '$T-g++'
ar = '$T-ar'
ranlib = '$T-ranlib'
pkg-config = '$T-pkg-config'
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
W
    meson setup "$B/glib/_b" "$B/glib" --cross-file "$B/cross.ini" --prefix="$SYS" --libdir=lib \
        --default-library=static --buildtype=release --wrap-mode=nodownload \
        -Dtests=false -Dnls=disabled -Dselinux=disabled -Dlibmount=disabled -Dxattr=false \
        -Dlibelf=disabled -Dglib_debug=disabled
    ninja -C "$B/glib/_b" -j"$JOBS"
    meson install -C "$B/glib/_b" --no-rebuild
    touch "$SYS/.glib"
fi

# ---- 6. qemu source + our changes ------------------------------------------------
JIT="${JIT:-}"
# ---- 6-8 run once for the plain build, once per architecture for JIT=1 ----------
build_variant() { # arch (empty: plain), jit dir suffix, jit name, targets, install pairs
ARCH=$1 JITNAME=$2 JITNAME_SHORT=$3 TARGETS=$4 PAIRS=$5
Q="$B/qemu${ARCH:+-jit-$ARCH}"
# compressed system files: zpack.c is shared with the 64-bit runners, the decoder with native/archive
ZPACK="$SRC/../guest64" ZSTD="$SRC/../archive/third_party/zstd"
[ -f "$ZPACK/zpack.c" ] && [ -f "$ZSTD/zstd.h" ] || die "needs ../guest64/zpack.c and ../archive/third_party/zstd (run from a full checkout)"
STAMP=$(cd "$SRC" && find patches src src-target ${JIT:+jit/$ARCH.patch ../qemu_${JITNAME}/jit} ../guest64/zpack.c ../guest64/zpack.h ../archive/third_party/zstd -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1)
if [ "$(cat "$Q/.stamp" 2>/dev/null || true)" != "$STAMP" ]; then
    log "unpacking qemu $QEMU_VER and applying patches"
    unpack qemu.tar.gz "$Q"
    while IFS= read -r p; do
        patch -d "$Q" -p1 --forward --batch --quiet < "$p" || die "patch failed: ${p##*/}"
    done < <(printf '%s\n' "$SRC"/patches/*.patch | LC_ALL=C sort)
    cp "$SRC"/src/* "$Q/linux-user/"
    cp "$ZPACK/zpack.c" "$ZPACK/zpack.h" "$Q/linux-user/"
    mkdir -p "$Q/linux-user/zstd"
    cp -r "$ZSTD"/*.h "$ZSTD/common" "$ZSTD/decompress" "$Q/linux-user/zstd/"
    cp "$SRC"/src-target/i386/target_proc.h "$Q/linux-user/i386/target_proc.h"
    # The GitHub archive has no subprojects. qemu-user needs none of them:
    # satisfy configure's keycodemapdb check and drop the softfloat test suite.
    if [ -n "$JIT" ]; then
        patch -d "$Q" -p1 --forward --batch --quiet < "$SRC/jit/$ARCH.patch" || die "patch failed: jit/$ARCH.patch"
        d="$Q/linux-user/$([ "$ARCH" = arm ] && echo arm || echo i386)/$JITNAME_SHORT"
        mkdir -p "$d"
        cp "$SRC/../qemu_${JITNAME}"/jit/*.h "$SRC/../qemu_${JITNAME}"/jit/*.inc "$SRC/../qemu_${JITNAME}/jit/$JITNAME_SHORT.c" "$d/"
    fi
    mkdir -p "$Q/subprojects/keycodemapdb" && touch "$Q/subprojects/keycodemapdb/README"
    sed -i "/subdir('fp')/d" "$Q/tests/meson.build"
    echo "$STAMP" > "$Q/.stamp"
fi

# ---- 7. configure + build ----------------------------------------------------------
if [ ! -f "$Q/build/.configured" ]; then
    log "configuring qemu"
    rm -rf "$Q/build"; mkdir -p "$Q/build"
    # Static PIE, so the kernel loads it high and the low 4 GB stays free for the 32-bit guest.
    # No libattr on purpose: with CONFIG_ATTR the guest SELinux xattr layer is bypassed.
    (cd "$Q/build" && ../configure \
        --python="$VENV/bin/python" \
        --cross-prefix="$T-" --cc="$T-gcc" --cxx="$T-g++" --host-cc=cc \
        --target-list="$TARGETS" \
        --static --enable-pie --disable-werror --disable-download \
        --disable-system --disable-tools --disable-docs --disable-guest-agent \
        --disable-attr --disable-capstone --disable-debug-info \
        --extra-ldflags="-s") ||
        die "configure failed, see $Q/build/meson-logs/meson-log.txt"
    touch "$Q/build/.configured"
fi
log "compiling qemu with $JOBS job(s)"
ninja -C "$Q/build" -j"$JOBS" $(for t in ${TARGETS//,/ }; do echo "qemu-${t%-linux-user}"; done)

# ---- 8. install ----------------------------------------------------------------------
log "copying to $OUT_DIR"
mkdir -p "$OUT_DIR"
for pair in $PAIRS; do
    bin="$Q/build/qemu-${pair%:*}" dst="$OUT_DIR/libqemu_aemuplus_${pair#*:}${JIT:+_jit}.so"
    file -b "$bin" | grep -q 'ARM aarch64.*static-pie linked' || die "unexpected binary: $(file -b "$bin")"
    # test where it was built: /sdcard does not allow running programs
    if [ "$(uname -m)" = aarch64 ]; then
        "$bin" --version >/dev/null || die "$bin does not run"
    fi
    cp -f "$bin" "$dst"
    chmod 755 "$dst" 2>/dev/null || true
    ls -lh "$dst"
done
}
if [ -z "$JIT" ]; then
    build_variant "" "" "" arm-linux-user,i386-linux-user "arm:arm i386:x86"
else
    build_variant arm a32jit a32jit arm-linux-user arm:arm
    build_variant x86 x86jit x86jit i386-linux-user i386:x86
fi
log "done"
