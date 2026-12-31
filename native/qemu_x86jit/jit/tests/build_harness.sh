#!/bin/sh
set -e
cd "$(dirname "$0")"
aarch64-linux-gnu-gcc -O2 -static -Wl,-Ttext-segment=0x4000000000 -o harness harness.c ../x86jit.c -lpthread
