# x86 JIT for the native engine's x86 / x86-64 translators

QEMU 8.2.7 `i386-linux-user` / `x86_64-linux-user` with `jit/` (an x86 -> AArch64 JIT) as the CPU core, built as
`libqemu_i386_jit.so` and `libqemu_x86_64_jit.so`. The app uses them instead of `libqemu_i386.so` / `libqemu_x86_64.so`
when the per-image setting "x86 JIT" (`ImageSettings.x86Jit`, off by default) is on; see `GuestArch.withX86Jit`.
The runner finds a 32-bit x86 translator by "i386" in its file name: keep it in the name.

## What the build contains
1. `qemu-8.2.7-x86jit.patch`: the JIT glue (cpu_loop, translator selection, `aemu-jit.c`) and a copy of `jit/`.
2. the generic changes `../qemu_a32jit` also carries (thread count in /proc/self/stat, low-address fallback for `-B 0`,
   fork/clone lock, SO_MARK, lifeline).
3. `qemu-8.2.7-aemu-x86.patch`: what the shipped x86 translators got as binary patches (tools/patch_x86_translator_*.py),
   now in source: ioctl passthrough to the host, PR_SET_SECCOMP / PR_SET_VMA succeed, process_vm_readv/writev and bpf (x86-64)
   forwarded to the host, any netlink family goes to the host, MAP_32BIT (x86-64), the /proc/self/maps NULL guard,
   signal handlers entered with the ABI's stack alignment, and the `aemu-guest:` register line on a fatal signal.
   Extended attributes: xattr is on, as in the plain translators (Android needs it for SELinux labels).

`./build.sh` builds everything (needs the cross compiler, see its header) and writes both libraries to `app/src/main/jniLibs/arm64-v8a`.

## Tests
- `jit/tests/run_all.sh`: JIT differential tests against native (needs qemu-user + unicorn/capstone/keystone, see its header).
- `tests/aemu_behaviour.c`: build `gcc -O1 -fno-omit-frame-pointer -static` (and `-m32 -I/usr/include/x86_64-linux-gnu`) and run under each
  translator with `-B 0`; prints `ALL OK`. bpf / process_vm_readv / netlink are informational: they are the host kernel's answer.
  `CRASH=1` makes it fault to see the `aemu-guest:` line.

## State (2026-12-29)
Verified on a desktop under qemu-user only; not run on a phone yet. The JIT translates the integer, core x87 and SSE..SSE4.2
instructions (`jit/x86sse4.inc`). `jit/tests/ssetest.py <seed> <count>` compares the SSE3..SSE4.2 ones against the host x86-64 CPU
(build `ssenative` and the harness first; `FAULT=1` adds faulting memory operands). Known difference: the sign of a NaN result in
`dpps` / `dppd` when NaNs of both signs are added. `AEMU_JIT_LOG=1` lists the first 48 sites still handed to TCG (`cpuid` is expected).
AVX and BMI (VEX) are not translated; the guest CPU is Nehalem, which does not advertise them.
