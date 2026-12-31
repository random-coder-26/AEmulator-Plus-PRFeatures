# SVE on a CPU without it (API 36 / 37 runners)

Android 16 images built for ARMv9 (a Pixel 10 / Tensor G5 GSI, for instance) have SVE instructions inline in bionic's `linker64` and `libc.so`.
A phone without SVE (ARMv8.2-A: Dimensity 700 .. 1100, Helio G-series, most Snapdragon 8xx up to Gen 3 ...) raised SIGILL in the first
64-bit process.

`native/guest64/svemu.h` does them in software, from the runner's SIGILL handler, next to the LSE / LRCPC / dotprod / PMU ones in `isaemu.h`.
It only runs after the CPU has said "illegal instruction", so a phone *with* SVE never executes it and is not slowed down.

How: the vector length is the architectural minimum, 128 bits. `rdvl`, `cntb`, `addvl` ... then tell the guest 16 bytes, and every loop it
has uses 16-byte vectors. Z0-Z31 are the NEON registers (the signal frame holds them); P0-P15 and FFR are kept per thread (key: tpidr_el0).

Done: integer arithmetic / logic / shifts (immediate, vector, wide) / compares (vector, wide, immediate) / reductions / multiply-add / divide /
counts (cnt, cntp, inc, dec, sqinc ...) / index / dup / cpy / sel / unpack / zip, uzp, trn, rev, tbl, ext / lasta, lastb / insr / movprfx / adr;
predicates (ptrue, pfalse, while, and / orr / eor ..., ptest, zip / uzp / trn / rev / punpk, rdffr / wrffr / setffr); loads and stores:
ld1 / st1 of every element size (signed too), ld2-4 / st2-4, ld1r, ld1rq, ldnt1 / stnt1, ldr / str of Z and P, gather loads, scatter stores,
prefetches (no-op).

Not done (still SIGILL, reported by the runner as before): floating point, SVE2, first-fault / non-fault loads, 128-bit-element permutes,
brk*, the 2-register tbl, and anything above VL = 128.

Known limits: P registers are not part of the signal frame, so a signal handler of the guest that itself runs SVE inside an SVE loop of the
interrupted code can leave P0-P3 changed. Each SVE instruction costs one signal round trip (microseconds): a phone does this ~10-100x slower
than a CPU with SVE, which for linker / libc start-up is milliseconds, for a long vectorised loop is not.

Tests (`native/guest64/tests/`, qemu-user): `svemu_diff.c` + `svemu_diff.py` run every SVE word of a given libc.so / linker64, and random
mutations of them, from random machine states on qemu's SVE model and through the emulator, and compare x0-x29, sp, NZCV, Z, P, FFR and
memory; `svemu_prog.c` runs compiler-vectorised C loops both ways and compares a hash.
