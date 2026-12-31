#!/bin/sh
# Loader smoke test on a PC: runs every libaemu32_<tag>.so under qemu-arm with a static ARM guest.
# qemu-user has no seccomp, so the engine runs with AEMU64_F=1 (no path redirection): this checks the ELF loader, the stack/auxv set-up,
# the guest's ids and the exit code, NOT the redirection or the binder. Needs: pip install ziglang; apt install qemu-user.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$HERE/../../app/src/main/jniLibs/armeabi-v7a}
T=$(mktemp -d); mkdir -p "$T/root/bin"
cat > "$T/hello.c" <<'C'
#include <stdio.h>
#include <unistd.h>
int main(int argc, char **argv) { printf("hello argc=%d uid=%d\n", argc, (int)getuid()); return 7; }
C
python3 -m ziglang cc --target=arm-linux-musleabi -mcpu=cortex_a7 -static -O2 -o "$T/root/bin/hello" "$T/hello.c"
bad=0
for so in "$OUT"/libaemu32_*.so; do
  out=$(AEMU64_ROOT="$T/root" AEMU64_F=1 qemu-arm "$so" hello /bin/hello a 2>&1 | tail -n 1) || rc=$?
  case "$out" in "hello argc=2 uid=0") echo "ok   $(basename "$so")";; *) echo "FAIL $(basename "$so"): $out"; bad=1;; esac
  rc=
done
rm -rf "$T"; exit $bad
