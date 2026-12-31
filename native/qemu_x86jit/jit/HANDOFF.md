# x86 / x86-64 → AArch64 JIT for AEmulator Plus — handoff

Status as of this session: a working, heavily differential-tested JIT plus its QEMU 8.2.7 `linux-user` integration. It is the x86 counterpart of `native/qemu_a32jit` (same architecture, same integration pattern). **It has never been run on a real Android device or with a real Android x86 image**; all verification was done in an x86-64 sandbox using `qemu-aarch64` (qemu-user) to execute the AArch64 code.

## 1. What is in the zip

```
HANDOFF.md                       this file
jit/                             the JIT (standalone library, no QEMU dependency)
  x86jit.h                       public API + X86State layout (offsets are used by generated code)
  x86jit.c                       block cache, chaining, dispatch/enter/exit stubs, invalidation, fault map, run loop
  x86tr.inc                      integer translator, flag logic, EA generation, ALU emitter, C helpers, translate()
  x86sse.inc                     SSE/SSE2/SSSE3 translator (NEON)
  x86dec.h                       decoder (header only; also used by tests/tools)
  a64x.h                         AArch64 encoder: 32/64-bit GPR forms, NEON, scalar FP (every encoding checked vs Capstone)
  tests/                         see section 5
qemu/
  qemu-8.2.7-x86jit.patch        THE patch for pristine QEMU v8.2.7 (applies with -p1; dry-run verified)
  aemu-jit.c, aemu-jit-x86.h     the glue (already inside the patch; kept separately for reading)
  build.sh                       cross-build recipe (reconstructed from manual steps, not run end-to-end as a script)
prebuilt/
  qemu-x86_64-aemu-x86jit        patched QEMU 8.2.7, static AArch64 PIE executables (built here, glibc-static)
  qemu-i386-aemu-x86jit          run: qemu-x86_64 -B 0 ./guest      (AEMU_JIT=0 turns the JIT off)
```

## 2. Architecture (read this before touching the code)

**Guest address == host address** (`-B 0`, same as the existing engines). The JIT is invalid with a non-zero guest_base; the glue then falls back to plain TCG automatically.

**Registers while generated code runs**: guest rax..r15 = host x0..x15 (32-bit guests: upper 32 bits always 0); guest xmm0..15 = v16..v31; x28 = `X86State*`; x27 = per-thread dispatch table; x16/x17 short scratch (the dispatch stub takes the key in x16); x19..x22 operand temporaries; x23..x25 ALU scratch. x18 is never used (Android shadow-call-stack register). v0..v3 are SIMD temporaries. Enter/exit stubs load/store the 16 GPRs, 16 xmm, NZCV and FPCR.

**Flags** (the hard part of x86→ARM):
- Host NZCV holds SF/ZF/CF/OF. The carry has *static polarity* tracked per block in `t->fk`: after ADD-class ops host C == CF; after SUB/CMP-class ops host C == !CF. Conditions map to A64 conditions accordingly (`cond_host`); `BE/A` after an add-class op flip the carry first (`flip_c`: mrs/eor/msr). `adc` needs ADD polarity, `sbb` SUB polarity.
- At every block boundary the carry is normalised to x86 polarity iff CF is live. State field `nzcv` is always canonical (C = CF).
- **Liveness**: each instruction has `fr/fw/fund` masks in the decoder. `translate()` does a backward pass over the block, seeded by a forward `peek_live()` of the successor(s) (16 insns). Flags are only generated when live. Policy (deliberate, documented deviation): flags are assumed **dead across call/ret/indirect jumps** (ABI); they are live across syscalls and unsupported-instruction exits.
- **PF and AF are lazy**: `state.pfres` (result; PF = even parity of low byte) and `state.afv` (a^b^res, AF = bit 4) are stored only where liveness says they can be read. The `a^b` part of AF is computed *before* the operation (dest may alias a source — this was a real bug).
- `x86_get_eflags()/x86_set_eflags()` convert state ⇄ EFLAGS. PF/AF/SF/ZF for MUL/IMUL/LZCNT/TZCNT/POPCNT follow QEMU's choices, not the SDM's "undefined".
- ucomis/comis build ZF/PF/CF from `fcmp` (OF=SF=AF=0).

**Memory ordering (x86 TSO on ARM)**: `mo` policy 0 none / 1 default / 2 strict. Barriers (`dmb ishld` after loads, `dmb ish` before stores) are emitted only after the process became multi-threaded (`x86jit_set_parallel`, which the glue switches on when QEMU sets `CF_PARALLEL`, followed by a full cache flush); policy 1 exempts rsp-based accesses only (ebp is a general register). LOCK/XCHG use LL/SC (`ldaxr/stlxr`) followed by `dmb ish` once multi-threaded; **unaligned locked ops exit as UNSUPPORTED** (LL/SC faults on misalignment, x86 doesn't) and are executed by TCG.

**Effective addresses**: 32-bit guests use 32-bit wrap-around arithmetic whenever an index register is involved (negative indices are common in i386 code). Base+disp-only forms use the 64-bit add directly (accepted deviation: no wrap at 4 GB). fs/gs bases come from `state.fs_base/gs_base`.

**Precise faults**: every instruction gets a `MapEnt {host offset, guest pc delta, flag polarity}`; `x86jit_fault_info()` turns a host fault pc into guest pc + polarity. Instructions are written so all side effects happen after the last possible fault (push/pop/call/ret use pre/post-indexed addressing — a faulting access doesn't write back; `pop [mem]` stores before bumping rsp unless the address uses rsp). Dead flags are **not** materialised at a fault (a signal handler can't observe them except through the saved context; documented, same as a32jit).

**Block management** (ported from a32jit): shared code cache + per-thread dispatch tables keyed by 64-bit key; direct chaining with pending-link lists; `kill_block` patches the first instruction (a NOP) so invalidation is safe while other threads run; flush only with all threads stopped; page index (hash of guest page → blocks) for SMC; fetch hook (`page_get_flags` + `page_protect`, as TCG does) so a write to translated code faults and invalidates. Blocks end at every control transfer (max 64 insns).

**Untranslated instructions** are never wrong, only slow: the block exits with `X86_EXIT_UNSUPPORTED` at that rip and the glue executes exactly one instruction with `cpu_exec_step_atomic()` (this stops all other threads for that moment).

**Rare operations in C** (`h_shift`, `h_div64`, `h_getflags`, `h_setflags`, `h_sahf`): called via `call_helper` which spills all GPR/xmm, calls, reloads. Used for flag-live shifts/rotates, 128-bit divide, pushf/popf/lahf/sahf.

**SSE**: one NEON instruction per x86 instruction where possible; scalar results are merged into the destination lane (x86 preserves upper lanes, A64 scalar ops zero them). Constants (shuffle masks) are embedded as literal pools in the block. float→int conversions emulate x86's "integer indefinite" for NaN/overflow. MXCSR rounding mode → FPCR is recomputed **before every enter** (a bug fixed late: it was once computed per run call only); FPCR is reset to 0 on every exit and in the fault handler.

## 3. QEMU integration (patch contents)

New: `linux-user/aemu-jit-x86.h`, `linux-user/i386/aemu-jit.c` (glue), `linux-user/i386/x86jit/*` (the JIT). Hooks (all `#if defined(TARGET_I386) && defined(__aarch64__)` unless noted):
- `include/hw/core/cpu.h` + `hw/core/cpu-common.c`: `cpu->aemu_irq` poke flag set by `cpu_exit()` (**identical to the a32jit patch hunks** — don't apply both patches to one tree without dropping the duplicate).
- `linux-user/i386/cpu_loop.c`: run through `aemu_x86jit_exec()` instead of `cpu_exec()` when enabled.
- `accel/tcg/user-exec.c`: `aemu_x86jit_invalidate()` where TCG invalidates (page unprotect / code page changes).
- `linux-user/signal.c`: `aemu_x86jit_host_fault()` for SIGSEGV/SIGBUS raised inside generated code (siglongjmp back into the glue, which reports the guest fault).
- `linux-user/main.c`: fork prepare/parent/child hooks.
- `linux-user/i386/target_elf.h` and `linux-user/x86_64/target_elf.h`: default CPU model becomes **Nehalem** (SSE4.2, SSSE3, POPCNT, no AVX/BMI) instead of "max" when the JIT is on. Otherwise glibc/bionic pick VEX/AVX code paths that every instruction of would fall back to TCG. Override with `-cpu`/`QEMU_CPU` or `AEMU_JIT_CPU`.
- `linux-user/i386/meson.build`: sources added for `TARGET_I386` **and** `TARGET_X86_64` (meson keys differ) on aarch64 hosts only. `tests/fp/meson.build`: `subdir_done()` (the softfloat test subproject needs network).

Glue behaviour: one shared `XJit` per process, one `Ctx` per guest thread; state imported from / exported to `CPUX86State` around every trip (including xmm, mxcsr, fs/gs base, eflags via `cpu_compute_eflags`). Exits: SYSCALL → `EXCP_SYSCALL` (and rcx/r11 clobbered as the instruction does), INT80 → `0x80`, IRQ → `EXCP_INTERRUPT`, PREFETCH → SIGSEGV, DIVIDE → SIGFPE(INTDIV), everything else → one TCG step. `TF`/`VM` set → plain TCG.
Env vars: `AEMU_JIT=0` off; `AEMU_JIT_LOG=1` logs the first 48 distinct fallback sites (pc + bytes) — **the tool for finding what to translate next**; `AEMU_JIT_MO=0|1|2`; `AEMU_JIT_CPU=<model>`.

## 4. How to build / run

```
# tests only need: aarch64-linux-gnu-gcc, qemu-aarch64, gcc(+ -m32 libs), pip: unicorn capstone keystone-engine
sh jit/tests/run_all.sh                       # SEEDS="1 2 3" N=3000 by default; QEMU=/path/qemu-x86_64 QEMU32=/path/qemu-i386 adds the real-QEMU guests
sh qemu/build.sh                              # patched QEMU (see header comment of the script)
qemu-x86_64 -B 0 ./guest ; AEMU_JIT_LOG=1 ... # on device: the prebuilt binaries are static glibc/AArch64 and UNTESTED on Android
```
To integrate into AEmulator Plus: put this directory next to `native/qemu_a32jit`; the native engine currently ships stock QEMU 8.2.7 `libqemu_i386.so` / `libqemu_x86_64.so` launched with `-B 0` — the patched executables are intended as drop-in replacements (check how the engine names/launches them). The KK engine's 8.2.4 patch series is **not** covered.

## 5. Tests (all in `jit/tests`) and what they proved

- `enctest.c`/`neontest.c` + Capstone: every A64 encoder output disassembled; logical-immediate encoder brute-forced (2,233 values round-trip, 0 false rejects).
- `dectest.py`: decoder vs Capstone on real code (libc, libstdc++, libcrypto, python): ~1.4M instructions, **0 length mismatches**, flag masks cross-checked; 99.8% of libc instructions decode (rest: x87, AVX-512 mask ops, CET).
- `difftest.py` (+`harness.c`, run under qemu-aarch64): random sequences (1–3 insns, flag producer→consumer chains, memory operands with negative/wrapping indices, LOCK, REP, all integer families) executed by the JIT and by **Unicorn** (QEMU-based x86 oracle); compares GPRs, EFLAGS (minus architecturally undefined bits, tracked per instruction via Capstone), memory, XMM. Modes: normal, barriers on (`parallel=1`), `fault` (operands aimed at unmapped memory: fault-time registers/RIP/memory/partial REP progress compared), `sse` (all translated SSE families, NaN-sign-insensitive). Roughly 100k+ vectors over the session; final state: integer / barrier / fault seeds 41–43: 0 mismatches; SSE: one residual class (see 6.1).
- `divtest.py`, direct #DE checks: all widths, overflow, INT_MIN/-1: exact.
- `smctest.c`: chained-block invalidation, patched loops, async IRQ out of `jmp $` and a two-block loop.
- `corpus.c` via `jrun.c` (own ELF loader/syscalls) in 64- and 32-bit, MO 1/2, parallel on/off: byte-identical to native (crc, sha-like rotates, recursion, qsort, function pointers, switch tables, 8..128-bit division, popcnt/clz/ctz, rep movs/stos).
- `real.c`, `sys.c` (static glibc) through the **real patched QEMU**, 64- and 32-bit, byte-identical to native: printf/malloc/qsort/libm, SIGSEGV recovery (load/store/exec/after munmap), SIGFPE, setitimer breaking a tight loop, self-modifying code via RWX mmap (rewritten without flush), 4 threads with atomics+mutex, release/acquire message passing, fork+pipe, x87 long double, `fesetround`.
- `bench.c`: same checksum both engines. Under the same outer qemu-aarch64 (so only the *ratio* is meaningful): JIT vs stock TCG = fib 3.5×, crc32 2.7×, qsort 4.5×, matmul 8.8×, mandelbrot 10×, memcpy 2.7× faster. **Not measured on real hardware.**

### Oracle quirks found (don't "fix" the JIT for these)
Unicorn (QEMU 5.x) mis-computes flags for `lock neg` (verified by hand: neg 0x4523 → CF/PF/AF/SF = 0x95, JIT correct); zero-extends the destination of a *failing* 32-bit `cmpxchg r32,r32` (QEMU 8.2.7, the actual baseline, does not — JIT follows 8.2.7); keeps a stale TB cache when code is rewritten at the same address (call `ctl_flush_tb()`); the harness binary must not overlap guest addresses (linked at 0x4000000000).

## 6. Known deviations and limitations

1. **NaN sign**: invalid operations (0/0, ∞−∞, sqrt(−x), 0·∞) produce +qNaN on A64 but −qNaN (0xFFC00000) on x86. printf shows `nan` vs `-nan`; reinterpretation of the bits can change a later compare (the one remaining SSE differential mismatch, seed 52: `sqrtps` of negatives then `cmpltpd` on the same register). NaN *inputs* propagate fine. Fixing costs a check per FP op.
2. Dead flags are not materialised at faults; flags assumed dead across call/ret/indirect (ABI assumption — hand-written asm that returns status in flags would break; `peek_live` does not register code outside the block's own range as an invalidation dependency).
3. Narrow (8/16-bit) `adc/sbb` with live flags, `bt*` with memory operand + register bit offset, unaligned LOCK/XCHG/atomic, 16-bit addressing → fall back to TCG.
4. Not translated (TCG fallback): x87 transcendentals and the other x87 forms listed in x87.inc, MMX forms outside mmx.inc (pshufw, pextrw/pinsrw, pmovmskb, movntq, maskmovq, movq2dq), AVX/VEX/EVEX, SSE4.1/4.2 except what is listed (no `pcmpistri/pcmpestri`, `pblend*`, `pmulld`, `roundsd`, `ptest`, `pmovzx/sx`, …), `cvtpd2dq/cvttpd2dq`, `rcpps/rsqrtps`, `cmpxchg8b/16b`, `cpuid`, `xgetbv`, `xsave/fxsave`, `rdtscp`, `loop/jecxz`, `enter`, far control flow, `mov seg`, BCD, string I/O. glibc's SSE4.2 string functions (`strcspn` etc.) and all i386 x87 float code therefore hit the slow fallback (each fallback stops all other threads).
5. MXCSR exception flags are not maintained; DAZ not modelled; FTZ approximated by FPCR.FZ.
6. 32-bit base+disp addressing without index does not wrap at 4 GB. Guest `-B 0` required.
7. `ret` goes through the hash dispatch (no return-address cache). `jcc` ends the block (no superblocks).
8. Locked cmpxchg via LL/SC does not write memory on failure (hardware does).
9. `fetch_hook` sends the vsyscall page to TCG; TF/VM flags force the whole trip onto TCG.
10. Default CPU model Nehalem: guests that *require* AVX/BMI won't see them (by design).

## 7. Not verified / risks
Real Android device (Bionic loader, SELinux, W^X / `PROT_EXEC` on anonymous mappings for the code cache — the existing a32jit already uses an RWX mmap, same assumption); real Android x86 userland (ART, libc++, Skia/NEON-less SSE paths); long-running multithreaded stress; behaviour with the project's KK/8.2.4 patch series; applying this patch on top of the a32jit patch (duplicate hunks); `build.sh` end to end. Throughput claims above are relative and from an emulated host.

## 8. Suggested next steps (highest value first)
1. Run on a device with `AEMU_JIT_LOG=1` against a real Android x86/x86_64 image; translate the most frequent fallback sites first.
2. x87 (at least `fld/fst/fild/fistp/fadd/fmul/fnstcw/fldcw` via a C helper with a soft 80-bit) — i386 userland uses it constantly.
3. SSE4.1/4.2 subset (`pcmpistri`, `pblendvb`, `pmulld`, `roundss/sd`, `ptest`, `pmovzx/sx`, `pextr/pinsr*`), then optionally AVX2 via NEON pairs.
4. NaN-sign fixup for sqrt/div/mul (check result is the A64 default NaN with non-NaN inputs).
5. Return-address cache / inline `ret` prediction; superblocks over `jcc`; skip barriers for provably thread-local accesses; LSE atomics (`HWCAP_ATOMICS`).
6. Narrow `adc/sbb` flags, `cpuid`/`xgetbv`/`rdtscp` inline, `loop/jecxz`, `cmpxchg8b/16b` (`ldaxp/stlxp`).
7. Profile mode (`x86jit_set_profile` exists but counters are not wired).

## 9. Debugging notes / lessons
- A failing differential vector: set `VERBOSE=1` for initial registers/xmm; `AEMU_JIT_LOG=1` for fallbacks in QEMU.
- Anything touching `x16` (T0) inside an LL/SC loop is a bug: it holds the address (`flip_c` once broke `lock adc/sbb` that way — polarity is now fixed before the loop).
- When adding an instruction: (1) decoder entry with exact length and `fr/fw/fund`; (2) translator; (3) generator family in `difftest.py`; (4) check Capstone's undefined-flag data before trusting a mismatch.
- 64-bit pinned registers may have dirty upper bits when used as 32-bit values (`popcnt`, divide operands, `fmov x`): zero-extend explicitly.
- Writing 8/16-bit sub-registers must use the 64-bit `bfi` form in 64-bit mode.

## 10. Session 2 changes
- **NaN sign** (x86sse.inc `nan_fix`): add/sub/mul/div/sqrt, packed+scalar, flip the sign of a NaN result when neither input is NaN. ~7 extra NEON insns per op (unmeasured). Residual: dest=QNaN with source=SNaN returns the SNaN on A64 (x86 returns dest) — `STRICT_NAN=1 difftest.py 52 ... sse`.
- **Precise flags** (`x86jit_set_precise_flags`, default ON; `AEMU_JIT_FLAGS=fast` in the glue, `FAST_FLAGS=1` in tests): flags live across call/ret/indirect jmp and at every instruction that can fault (`may_fault`). Fault map gets a new entry after each mid-instruction polarity change (flip_c, flags_from_state); rep scas/cmps compute all flags. Residual: instruction-fetch faults at direct-branch targets. Corpus timing on a tiny run: ~12% slower than fast mode (indicative only).
- Fixed: faulting `pop [rsp+..]` left rsp bumped.
- Test changes: fault mode now compares flags (expected = fault-free replay of the prefix; rep scas/cmps replay the completed iterations because Unicorn's fault-time flags are unreliable). `STRICT_NAN=1` compares NaN bits exactly.
- Patch regenerated and verified: applies to pristine v8.2.7 (codeload.github.com is reachable from the sandbox; build.sh stages were run for real) and reproduces the built tree byte for byte. `prebuilt/` binaries are rebuilt from it. Real-QEMU guests (sys.c, real.c, 64-bit) byte-identical to native, precise and fast.
- Perf finding: precise mode made every live-flag shift/rotate call the C helper (crc32 16x slower). Immediate-count shl/shr/sar/rol/ror on 32/64-bit registers now produce flags inline (sweep of 1462 vectors vs Unicorn: 0 bad). Bench (real patched QEMU under qemu-aarch64, seconds; precise / fast / TCG): fib 0.032/0.019/0.060, crc32 0.031/0.015/0.041, qsort 0.271/0.196/0.859, matmul 0.040/0.039/0.119, mandelbrot 0.104/0.099/0.216. Still helper-based with live flags: shifts by cl, shld/shrd, 8/16-bit shifts, shifts with a memory destination, RCL/RCR — candidates for inline versions.
- 32-bit guests were only tested through the differential harness (no -m32 libgcc in the sandbox).
- Still open: x87, SSE4.1/4.2 (pcmpistri...), AVX/BMI (VEX), then switching the default CPU model from Nehalem to max.


> **Session 2 additions (NaN sign, precise flags, x87, QEMU build facts): see `HANDOFF_SESSION2.md`.** Section 10 above is superseded by it.


## Session 3: MMX (mmx.inc)
Finding: with the JIT on, 32-bit processes crawled (looked like a boot hang). BoringSSL's i386 `bn_mul_mont` (x86-mont.S, SSE2 path) is
written with MMX registers (`movd`, `pmuludq`, `paddq`, `psrlq`, `pand`, `pxor`, `emms`). Every MMX instruction used to leave the block as
X86_EXIT_UNSUPPORTED, stop all other threads and run through `cpu_exec_step_atomic`. Measured under qemu-aarch64 with a static i386 BoringSSL:
one 1024-bit `BN_mod_exp_mont` took 13.5 s with the JIT and 0.53 s with the stock translator (26x), and `BN_is_prime_ex` / RSA key generation
never finished. Fix: MMX is now executed by the C helper `h_mmx` on `fpr[]` (memory accessed by generated code, like x87). `tests/mmxtest.py`
(JIT vs Unicorn, both modes, every supported opcode, register/memory/imm forms) passes with 0 mismatches and 0 untranslated instructions; the
integer, SSE, fault and decoder suites are unchanged. Still TCG: the MMX forms listed above. Any remaining fallback still stops all other
threads: check `AEMU_JIT_LOG=1` on a device for the next most frequent fallback site.
