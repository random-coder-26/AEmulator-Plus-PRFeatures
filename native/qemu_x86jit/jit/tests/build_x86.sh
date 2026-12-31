#!/bin/sh
# builds the JIT objects for AArch64
set -e
cd "$(dirname "$0")/.."
aarch64-linux-gnu-gcc -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -c x86jit.c -o /tmp/x86jit.o
