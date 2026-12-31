#!/bin/sh
# Gralloc 5 for an x86-64 Android 17 guest, built with zig (pip install ziglang), no NDK:  sh build-x86_64.sh
# Writes the mapper, the allocator service and a gralloc with the mapper's note into engines/n64-37/x86_64.
set -eu
H=$(cd "$(dirname "$0")" && pwd)
ZIG=${ZIG:-python3 -m ziglang}
E=$H/../../app/src/main/assets/engines
OUT=$E/n64-37/x86_64
G2=$H/../x86_64/gralloc2
ZB=$H/../x86_64/zig-bionic.sh
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
# ZB_BY_PATH=1: without it zig drops the libdl.so stand-in, and the guest linker cannot find dlopen
ZB_BY_PATH=1 sh "$ZB" "$OUT/vendor#lib64#hw#mapper.aemu.so" mapper.aemu.so "$H/mapper.c"
ZB_BY_PATH=1 sh "$ZB" "$OUT/vendor#lib64#hw#gralloc.default.so" gralloc.default.so "$H/../grallocwrap/gralloc_wrap.c" -DAEMU_META
TG="--target=x86_64-linux-musl"
CC="$ZIG cc $TG -Os -fPIC -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables"
$CC -Wall -c "$H/allocator.c" -o "$T/a.o"
$CC -c "$G2/crt_begin.c" -o "$T/b.o"
$CC -c "$G2/crt_end.c" -o "$T/e.o"
standin() {  # soname, symbol list
    : > "$T/s.c"; for s in $2; do printf 'void %s(void){}\n' "$s" >> "$T/s.c"; done
    $CC -nostdlib -shared -Wl,-soname,$1 -Wl,--build-id=none -o "$T/$1" "$T/s.c"
}
U=$(nm -u "$T/a.o" "$T/b.o" | awk '$1=="U"{print $2}' | grep -vE '^(main|_GLOBAL_OFFSET_TABLE_)$' | sort -u)
BINDER=$(echo "$U" | grep -E '^(AIBinder|AServiceManager|ABinderProcess|AParcel|AStatus)' || true)
DL=$(echo "$U" | grep -E '^dl' || true)
LIBC=$(echo "$U" | grep -vE '^(AIBinder|AServiceManager|ABinderProcess|AParcel|AStatus|dl)' | grep -vx stderr || true)
standin libbinder_ndk.so "$BINDER"
standin libdl.so "$DL"
standin libc.so "$LIBC"
printf 'void *stderr;\n' >> "$T/s.c"
$CC -nostdlib -shared -Wl,-soname,libc.so -Wl,--build-id=none -o "$T/libc.so" "$T/s.c"
SVC="$OUT/vendor#bin#hw#android.hardware.graphics.allocator-service.aemu"
$ZIG cc $TG -nostdlib -pie -Wl,-dynamic-linker=/system/bin/linker64 -Wl,--build-id=none -Wl,-z,norelro -Wl,-s \
    "$T/b.o" "$T/a.o" "$T/e.o" "$T/libbinder_ndk.so" "$T/libdl.so" "$T/libc.so" -o "$SVC"
cp "$E/n64-36-gralloc5/vendor#etc#init#android.hardware.graphics.allocator-service.aemu.rc" \
   "$E/n64-36-gralloc5/vendor#etc#vintf#manifest#aemu-gralloc5.xml" "$OUT/"
