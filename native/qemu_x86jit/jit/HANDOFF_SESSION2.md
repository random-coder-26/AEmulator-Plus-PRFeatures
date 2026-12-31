# x86 -> AArch64 JIT for AEmulator-Plus / QEMU 8.2.7 linux-user: session 2 handoff

Read `HANDOFF.md` first (architecture, register map, block/cache design, test infrastructure). This file covers **only what changed in
session 2**, the current state, how to build and test it, and what is left. Everything below was run in the sandbox unless marked
**NOT RUN**.

## 0. What the session started with (the five open issues) and where each stands

| # | Issue | Status |
|---|-------|--------|
| 1 | NaN results from invalid operations (sqrt(-1) ...) had the opposite sign from x86 | **Fixed** (SSE add/sub/mul/div/sqrt, packed + scalar) |
| 2 | Flags that are dead at a fault are not reconstructed | **Fixed** by "precise flags" mode (default ON) |
| 3 | Flags assumed dead across call/ret/indirect jumps | **Fixed** by the same mode (default ON) |
| 4 | x87 / AVX / SSE4.2 string compares not translated | **x87 done** (core subset). **AVX and SSE4.2 (pcmpistri...) NOT started** |
| 5 | Default guest CPU model is Nehalem, not "max" | **NOT changed on purpose** (see 6.3) |

## 1. Repository layout (additions marked *new*)

```
jit/x86jit.{c,h}      engine, X86State (x87 fields appended at the end), API (x86jit_set_precise_flags is new)
jit/x86dec.h          decoder (now decodes D8-DF via x87_attr(), fwait = NOP)
jit/x86tr.inc         translator (precise flags, tr_x87, inline shift/rotate flags, pop [rsp+x] fix)
jit/x86sse.inc        SSE translation (nan_fix)
jit/x87.inc  (new)    software 80-bit FPU + h_x87 instruction helper. Included by x86tr.inc
jit/a64x.h            AArch64 encoder
jit/tests/            difftest.py, x87test.py (new), x87fuzz.c (new), harness.c, jrun.c, corpus/bench programs ...
qemu/                 aemu-jit.c (glue; AEMU_JIT_FLAGS + x87 import/export), qemu-8.2.7-x86jit.patch, build.sh
prebuilt/             REBUILT this session: qemu-x86_64-aemu-x86jit, qemu-i386-aemu-x86jit (static aarch64, from the patch below)
```

`qemu-8.2.7-x86jit.patch` applies cleanly (`patch -p1`) to a pristine QEMU v8.2.7 tree and reproduces the tree the prebuilt binaries
were built from byte for byte (verified when this zip was made). **The sandbox CAN download QEMU**: `codeload.github.com` is on the
network allow-list (`https://codeload.github.com/qemu/qemu/tar.gz/refs/tags/v8.2.7`); `download.qemu.org` is not. `qemu/build.sh`
already uses the former. Build notes: one core => `ninja qemu-x86_64 qemu-i386` took ~5 minutes; run it in steps <300 s per call
(ninja resumes). Prereqs installed in the sandbox: `gcc-aarch64-linux-gnu g++-aarch64-linux-gnu qemu-user libc6-dev-arm64-cross
libc6-dev-i386 flex bison pkg-config` and `pip install meson ninja unicorn capstone keystone-engine`. `gcc -m32` does **not** work
(gcc-multilib conflicts with the aarch64 cross gcc), so 32-bit static glibc test programs cannot be built here.

## 2. Issue 1: NaN sign (x86sse.inc, `nan_fix`)

x86 returns the negative "real indefinite" QNaN (0xFFC00000 / 0xFFF8...) for invalid operations on non-NaN inputs; A64 returns the
positive default NaN. `nan_fix(e, dbl, r, a, b)` fixes result `r` (v1) in place: lanes that are NaN while neither input lane is NaN
get their sign bit set (`fcmeq` inputs, `and`, `fcmeq` result, `bic`, `shl`, `eor`; v2/v3 are scratch). NaN inputs propagate
unchanged on both architectures, which is why the input check is needed (a positive qNaN input must stay positive).
Cost: ~7 extra NEON instructions per FP arithmetic op (**not measured**).
Also tidied: packed/scalar min/max now compute into a temp like the others.
Test: `STRICT_NAN=1 python3 difftest.py <seed> 2500 64,32 0 sse` (compares NaN bits exactly). Seeds 53, 54, 55: 0 mismatches.
**Residual** (pre-existing, previously hidden by the NaN-insensitive comparison): seed 52 has 1 mismatch, `divps` with a quiet-NaN
destination and a *signalling*-NaN source: x86 returns the destination operand, A64 returns the quieted SNaN.

## 3. Issues 2 and 3: precise flags (x86jit_set_precise_flags, default ON)

* `XJit.precise` (default 1). API: `x86jit_set_precise_flags(j, 0|1)` (set before the first run). Glue: `AEMU_JIT_FLAGS=fast`.
  Tests: `FAST_FLAGS=1` (harness, jrun, difftest).
* Liveness (`translate()`, `peek_live()`): in precise mode every instruction for which `may_fault()` is true counts as a reader of
  all arithmetic flags, so earlier producers keep them; call/ret/indirect jmp make all flags live (previously assumed dead by ABI).
  `may_fault` = explicit memory operand (except lea/nop/prefetch/fence), push/pop/call/ret/leave/pushf/popf, string ops, xlat, div/idiv,
  ldmxcsr/stmxcsr, x87 with a memory operand.
* call/ret/indirect now normalise the carry polarity (`flip_if_live` / `flip_if_live_r` with T1 scratch because T0 holds the key).
* **Fault map precision**: the map has one entry per instruction giving the polarity (`fk`) at its start. Polarity can change in the
  middle of an instruction (carry flip before a store, rep loops, pushf/popf), so `flip_c`, `flip_c_r` and `flags_from_state` now call
  `mark_insn()` again after the change (the lookup takes the last entry <= the faulting host pc).
* `rep scas/cmps` compute all flags in precise mode (a fault between iterations exposes them).
* Fixed pre-existing bug: faulting `pop [rsp+x]` left rsp bumped (the displacement now absorbs the increment).
* **Performance finding**: with flags live almost everywhere, every shift/rotate with live flags went through the C helper (spills all
  32 registers). `crc32` was 16x slower. Fixed by producing flags inline for **immediate-count shl/shr/sar/rol/ror on 32/64-bit
  register destinations** (CF from the operand, OF only for count 1, SF/ZF via `tst`, PF via pfres). Still helper-based when flags are
  live: shifts by `cl`, shld/shrd, 8/16-bit shifts, memory destinations, rcl/rcr. Good candidates for inline versions.
* Real-QEMU benchmark (`jit/tests/bench.c`, seconds; precise / fast / TCG): fib 0.032/0.019/0.060, crc32 0.031/0.015/0.041,
  qsort 0.271/0.196/0.859, matmul 0.040/0.039/0.119, mandelbrot 0.104/0.099/0.216. Precise costs 0-2x vs fast; still ~1.3-3x faster than TCG.
  Default is precise because accuracy was the stated goal; `AEMU_JIT_FLAGS=fast` restores the old behaviour.
* **Residual**: instruction-fetch faults (e.g. a direct jump to unmapped code) do not see the flags in a handler.

### Test-infrastructure findings (important if you touch the fault tests)
* The old fault tests compared **no flags at all** (mask 0x400). They now compare every flag defined at the fault point
  (`analyze(v, stop=rip)` gives the undefined mask at that point).
* Unicorn's fault-time EFLAGS are unreliable (lazy flags), so the expected value comes from a fault-free run of the *prefix*
  (`_PRE_ORACLE`). For a faulting `rep scas/cmps` the expected flags come from replaying exactly the completed iterations
  (`mov ecx, done` inserted before the rep instruction; the oracle gets `count=1<<20`).
* Results: fault seeds 41-45: 0 mismatches. Integer seeds 1-3 (mo 0 and 1): 0. SSE seeds 1, 2, 4: 0. divtest, smctest: pass.

## 4. Issue 4a: x87

### 4.1 Design
* Memory is accessed by **generated code** (so faults stay precise and use the existing fault map). `tr_x87` loads the operand
  (`mem_ld` into RA, RB for m80), calls `h_x87(state, key, lo, hi, cond)` with `key = (opcode<<8)|modrm`, then stores the result
  (`mem_st`; m80 high word comes back in `state->scratch[0]`) and pops **inline** (`x87_pop_inline`) so a faulting store leaves the
  FPU stack untouched. fnstsw ax inserts into x0[15:0]; fcomi/fucomi(p) build host NZCV + pfres/afv from the helper's EFLAGS image.
  If flags are live after the instruction and it does not define them, they are saved/restored around the helper call
  (`flags_to_state`/`flags_from_state`).
* `jit/x87.inc` is a self-contained **bit-exact software x87**: unpack/round/pack with all four rounding modes, precision control
  24/53/64, denormals, overflow/underflow, x87 NaN propagation (same choice as QEMU's softfloat), invalid-operand handling
  (unnormals / pseudo-NaN => indefinite), add/sub/mul/div/sqrt, compare, fist/fistp/fisttp (16/32/64), fild, frndint, IEEE32/64 <->
  extended conversion. Exception flags (IE DE ZE OE UE PE SF) are recorded in the status word; **all exceptions are assumed masked**
  (a guest that unmasks them via fldcw will not get a SIGFPE from JIT'd x87 code).
* `X86State` gained (at the end, only the helper touches them): `fpr[8]` (physical registers, QEMU layout), `fptag[8]` (1 = empty),
  `fptop`, `fpus` (without TOP), `fpuc`. The glue imports/exports them every run (`import_state` / `export_state`, with
  `cpu_set_fpuc()` when fldcw changed the control word), so the TCG fallback and the JIT always see the same FPU (also MMX, which aliases it).
* Decoder: `x87_attr(b, modrm)` (in x86dec.h) is the single source of truth for what is translated and how (bit0 supported, 1 store,
  2 pop after store, 3 load, 4 writes eflags, 5 result to AX). `0x9B` (fwait) decodes as NOP.

### 4.2 Translated
Memory forms: D8/DC/DA/DE arithmetic+compare (m32/m64/i32/i16 incl. fcom/fcomp), fld m32/m64/m80, fst/fstp m32/m64/m80,
fild m16/m32/m64, fist/fistp m16/m32 (+fistp m64), fisttp m16/m32/m64, fldcw, fnstcw, fnstsw m16.
Register forms: D8/DC/DE arithmetic (incl. the sub/div reversal rules and the popping DE forms), fcom/fcomp/fcompp, fucom/fucomp/
fucompp, fcomi/fucomi/fcomip/fucomip, fld sti, fxch, fst/fstp sti, ffree, fchs, fabs, ftst, fxam, fld1/fldl2t/fldl2e/fldpi/fldlg2/
fldln2/fldz, fdecstp/fincstp, fsqrt, frndint, fnstsw ax, fnclex, fninit, fnop.

### 4.3 NOT translated (still one instruction at a time on TCG, which is correct): 
fsin/fcos/fsincos/fptan/fpatan/f2xm1/fyl2x/fyl2xp1, fprem/fprem1/fscale/fxtract, fbld/fbstp, fcmov*, fldenv/fstenv/fnsave/frstor/
fxsave-related x87 parts. These are listed by omission in `x87_attr`; adding one means adding its case to both `x87_attr` and `h_x87`.
fldpi & co. use fixed round-to-nearest constants (they do not adjust for the rounding mode).

### 4.4 Testing (all three layers were run)
1. `jit/tests/x87fuzz.c` (native x86-64 only, `gcc -O1 -w -o /tmp/x87fuzz tests/x87fuzz.c && /tmp/x87fuzz 300000`):
   fuzzes the software core against the **host's real x87**: add/sub/mul/div/sqrt (all 4 rounding modes, specials, denormals, NaN
   propagation), fist 16/32/64, fsts/fstl, frndint, fild, flds/fldl, fucomi. 2M arithmetic + ~2M conversion checks, **0 mismatches**.
   NOTE the sandbox CPU ignores precision control, so PC=24/53 are checked against SSE float/double arithmetic on exactly
   representable operands instead (also 0 mismatches). Exception *flags* are not compared against hardware.
2. `jit/tests/x87test.py <seed> <count> [64,32]` (JIT through the aarch64 harness vs Unicorn): loads the FPU state with fldcw/fld m80,
   runs 1-4 random translated x87 instructions (depth-aware, so no stack under/overflow), then dumps fnstsw/fnstcw/fxam/fstp m80 into
   the compared data window. **Seeds 1-25 x 600 vectors, both modes: 0 mismatches** (after the oracle-quirk masks below).
   Known Unicorn(QEMU 5.0) vs hardware differences that the test deliberately masks or avoids (the JIT follows **hardware**):
   status exception flags, fsqrt C0/C2/C3, fcomi leaving OF/SF/AF unchanged, SNaN -> float conversion and fld m32/m64 of SNaN not
   quieted, fisttp overflow saturating instead of the integer indefinite, stale contents of empty registers, C1 after fxam.
3. Real QEMU: `x87real.c` (static glibc, long double printf/%La, sqrtl, powl, fmodl, conversions, NaN/inf formatting, double dot
   product) output is byte-identical to native with the JIT on, with `AEMU_JIT_FLAGS=fast`, and with the JIT off. A `-(long double)INFINITY`
   bug (C1 cleared by `fnstsw`, breaking `signbit`) was found and fixed this way; `x87test` now compares C1.

### 4.5 Performance
**Not measured.** Each x87 instruction costs a full spill/reload around the helper (`call_helper` saves all 32 guest registers), which
is still far cheaper than a TCG single-step exit. If x87-heavy code matters, the next optimisation is a lighter call sequence for
`h_x87` (it never reads guest GPR/XMM state) or inline fld/fstp/fxch/fadd on the common double path.

## 5. How to build and run the tests

```
cd jit/tests
sh build_harness.sh                      # builds harness (aarch64), libdec.so, etc.
python3 difftest.py <seed> 3000 64,32 0 [sse|fault]     # integer / sse / fault differentials; arg 5 = barrier mode
STRICT_NAN=1 python3 difftest.py 55 2500 64,32 0 sse    # exact NaN bits
FAST_FLAGS=1 python3 difftest.py 41 3000 64,32 0 fault  # old flag behaviour
python3 x87test.py 1 600                                # x87 differential
gcc -O1 -w -o /tmp/x87fuzz x87fuzz.c && /tmp/x87fuzz 300000   # software x87 vs host hardware (x86-64 host only)
python3 divtest.py 1; aarch64-linux-gnu-gcc -O2 -static -Wl,-Ttext-segment=0x4000000000 -o smctest smctest.c ../x86jit.c -lpthread && qemu-aarch64 ./smctest
```
Real QEMU: `qemu-aarch64 prebuilt/qemu-x86_64-aemu-x86jit -B 0 ./guest` (env: `AEMU_JIT=0` TCG only, `AEMU_JIT_FLAGS=fast`,
`AEMU_JIT_MO=<0|1|2>`).

## 6. State of verification, honestly

### 6.1 Run after the final code (x87 included)
x87test seeds 1-25; x87fuzz; x87real identical in two JIT configs and TCG; one integer differential (seed 1, 1500 vectors, 0).

### 6.2 NOT re-run after the x87 work (were green before it; the integer/SSE paths were not touched by x87 except the decoder switch and
`may_fault`): fault seeds 41-45, SSE seeds, barrier seeds, divtest, smctest, the `sys.c`/`real.c` real-QEMU guests and the
64-bit corpus. Re-run `jit/tests` fully before relying on a release build. 32-bit guests are only covered by the differential
tests (no 32-bit libc in the sandbox).

### 6.3 Open items, in suggested order
1. **Re-run the full regression** (6.2), then benchmark an x87-heavy guest and decide whether to slim `call_helper` for x87.
2. **SSE4.1/4.2**: pcmpistri/pcmpestri/pcmpistrm, ptest, pblendvb/blendps/blendpd, pmulld, roundss/sd/ps/pd, pmovzx/pmovsx, pmin/pmax
   variants, pextr/pinsr. Not started.
3. **VEX (AVX/AVX2/BMI1/BMI2/FMA)**: not started. BMI is also VEX-encoded (andn, shlx/shrx/sarx, bzhi, rorx, blsi/blsr/blsmsk, bextr,
   pdep/pext, mulx), so integer BMI needs the VEX decoder but no vector state. AVX needs somewhere for the upper ymm halves (state
   memory with load/store per op is the simple start).
4. **Default CPU model** stays Nehalem on purpose: switching to "max" before VEX is translated makes glibc pick AVX2 string/memory
   routines, every VEX instruction then falls back to one-at-a-time TCG, and the guest gets *slower*. Change it (probably via the
   QEMU cpu-model default in the glue) only after item 3.
5. Inline flags for the remaining helper-based shifts/rotates (6.3 / section 3), 8/16-bit and memory-destination forms.
6. x87: transcendental/fprem group, fcmov (needs the condition evaluated before the helper call), unmasked-exception support
   (fall back to TCG when `fpuc & 0x3f != 0x3f`).
7. Known residuals: SNaN-source `divps` priority (section 2), instruction-fetch fault flags (section 3).

## 7. Gotchas worth remembering
* Host x0-x15 are the guest GPRs, x19-x22 (RA..RD) are helper arguments/results, T0/T1 = x16/x17 scratch, S0..S1 ALU scratch.
  `call_helper` clobbers host NZCV: wrap with `flags_to_state`/`flags_from_state` when flags are live.
* A faulting access must happen in generated code, never inside a C helper (the fault handler only maps host pcs inside blocks).
* `tools`: bash calls are capped at 300 s and background jobs die when the call returns; run long builds in resumable steps.
