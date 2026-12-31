#!/bin/sh
# Test build for running under qemu-aarch64 on an x86 host (no device needed).
# usage: ZIG="python3 -m ziglang" native/wp8nt/build_host.sh OUT
set -e
H=$(cd "$(dirname "$0")" && pwd); J=$H/../qemu_a32jit/jit
${ZIG:-zig} cc -target aarch64-linux-musl -static -fPIE -pie -O2 -g -DWP8_TEST_EXE -Wno-logical-not-parentheses -I "$J" "$J/a32jit.c" "$H/runner.c" -o "${1:-wp8nt_host}"
