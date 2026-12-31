#!/bin/sh
# Full x86jit test suite. Needs: aarch64-linux-gnu-gcc, qemu-aarch64 (qemu-user), python3 with unicorn, capstone, keystone-engine,
# and gcc for x86-64 (+ -m32 support for the 32-bit corpus). Optional: QEMU=/path/to/qemu-x86_64 (and QEMU32=.../qemu-i386) built with the patch.
set -e
cd "$(dirname "$0")"
SEEDS=${SEEDS:-"1 2 3"}
N=${N:-3000}
fail=0
step() { printf '\n== %s\n' "$*"; }
# run a python differential test; it passes when it reports zero mismatches
check() { out=$("$@" 2>&1 | grep -v warning); echo "$out" | tail -4; echo "$out" | grep -q "mismatches 0 " || fail=1; }
step "build"
sh build_harness.sh
aarch64-linux-gnu-gcc -O2 -static -Wl,-Ttext-segment=0x4000000000 -o jrun jrun.c ../x86jit.c -lpthread
aarch64-linux-gnu-gcc -O2 -static -Wl,-Ttext-segment=0x4000000000 -o smctest smctest.c ../x86jit.c -lpthread
gcc -O1 -shared -fPIC -o libdec.so decwrap.c
step "decoder vs capstone (lengths, flag effects) on x86-64 libc"
python3 dectest.py /lib/x86_64-linux-gnu/libc.so.6 1 600000 | head -2 | cut -c1-200
for s in $SEEDS; do
  step "integer differential, seed $s"; check python3 difftest.py $s $N 64,32 0
  step "integer differential, barriers on, seed $s"; check python3 difftest.py $s $N 64,32 1
  step "SSE differential, seed $s"; check python3 difftest.py $s $N 64,32 0 sse
  step "SSE3..SSE4.2 against the host CPU, seed $s"; gcc -O1 -w -o ssenative ssenative.c; check python3 ssetest.py $s $N
  step "MMX differential, seed $s"; check python3 mmxtest.py $s $N 64,32
  step "precise faults, seed $s"; check python3 difftest.py $s $N 64,32 0 fault
done
step "div / idiv"; out=$(python3 divtest.py 1 2>&1 | grep -v warning); echo "$out" | tail -2; echo "$out" | grep -q "mismatches 0" || fail=1
step "self-modifying code, chained-block invalidation, interrupts"; qemu-aarch64 ./smctest || fail=1
step "whole-program corpus"
CF="-O2 -static -nostdlib -ffreestanding -fno-stack-protector -fno-pic -fno-pie -no-pie -mgeneral-regs-only -mpopcnt -fno-builtin -fno-tree-loop-distribute-patterns"
gcc $CF -DM64 -o corpus64 crt.c corpus.c; gcc -m32 $CF -o corpus32 crt.c corpus.c
for m in 64 32; do ./corpus$m > native$m.txt; for cfg in "1 0" "1 1" "2 1"; do set -- $cfg; MO=$1 PARALLEL=$2 qemu-aarch64 ./jrun corpus$m | cmp - native$m.txt && echo "corpus$m MO=$1 PARALLEL=$2 identical" || fail=1; done; done
if [ -n "$QEMU" ]; then
  step "real QEMU (patched) with static glibc guests"
  gcc -O1 -static -o sys64 sys.c -lm -lpthread; ./sys64 > sys64.native
  qemu-aarch64 $QEMU -B 0 ./sys64 | diff - sys64.native && echo "sys64 identical" || fail=1
  gcc -O2 -static -o real64 real.c -lm; ./real64 > real64.native
  qemu-aarch64 $QEMU -B 0 ./real64 | diff - real64.native && echo "real64 identical" || fail=1
  if [ -n "$QEMU32" ]; then
    gcc -m32 -O1 -static -o sys32 sys.c -lm -lpthread; ./sys32 > sys32.native
    qemu-aarch64 $QEMU32 -B 0 ./sys32 | diff - sys32.native && echo "sys32 identical" || fail=1
  fi
fi
[ $fail = 0 ] && echo "ALL PASSED" || { echo "FAILURES"; exit 1; }
