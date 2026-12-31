# native32: the ARM32 counterpart of the native64 engine

Runs a firmware's own **32-bit ARM** programs (Android 5.x - 17, tags 21 ... 37) natively on a 32-bit ARM phone: the same design as
`native/guest64` (guest keeps its own linker and bionic; a seccomp filter traps the calls that must see the guest's world into a
SIGSYS handler that redirects paths, ids and exec under the image root; binder/ashmem/ion/netlink/input/SELinux/TUN/vmount are
emulated by the runner), rewritten for the ARM EABI system call ABI, `struct stat64`, the 32-bit signal frame and 32-bit words.

## It is generated

`libaemu32_<tag>.so` is built from `<tag>/run32.c`, which `port.py` **generates** from `native/guest64/<tag>/run64.c`. Every ARM32
difference is one rule in `port.py`, so a fix made in guest64 reaches guest32 by running `python3 port.py`. A rule whose text is not
found is an error (the engines must not drift apart silently). Hand-written: `abi_arm.h`, `rt_arm.c`, `start.S`, `crash_arm.h`,
`memfd_arm.h`, `normalize_arm.h`, `audit_nr.py`, `build-zig.sh`, `tests/`.

The environment variables keep their `AEMU64_*` names on purpose: the host side that starts the runner sets one set of names.

## Build

    pip install ziglang
    python3 port.py                  # regenerate <tag>/run32.c and the headers
    sh build-zig.sh [tag ...]        # -> app/src/main/jniLibs/armeabi-v7a/libaemu32_<tag>.so + libbinderd32_<tag>.so
    python3 audit_nr.py <zig>/lib/libc/include/arm-linux-musl <tag>/run32.c *.h    # syscall numbers against the ARM table
    sh tests/smoke.sh                # loader test under qemu-arm

Static, no libc, linked at 0x9f000000 (the one range the filter lets through); ARMv7-A soft-float ABI, ARM mode, no divide
instruction assumed (`rt_arm.c` supplies `__aeabi_*div*`).

## Fixed in this round (found by the compiler's 32-bit warnings, all invisible to a plain "it builds")

- `sigaltstack` size: the arm64 initializer `{ sp, 0, 0, size }` left `ss_size` 0 on ARM's 3-field `stack_t`.
- SCM_RIGHTS reply in the SELinux client: the descriptor sits at `ctl[3]` of a 32-bit `cmsghdr`, not `ctl[2]`.
- SuperSU socket name: the 64-bit FNV-1a hash had been narrowed to a 32-bit word.
- `>> 32` on 32-bit `msg_controllen` (undefined behaviour) and on the 32-bit `dev_t` of `mknod`.

## Signal masks and startup diagnostics (2026-12-31)
* `~(1UL << n)` on the 64-bit signal set cleared signals 33-64 from every guest mask. `port.py` now uses `1ULL` there.
* `selftest_arm.h` (hand-written): fault reports from the loader on, and, with `AEMU64_SELFTEST` set (the app sets it for services
  on a 32-bit host), a `seccomp self-test` line in each service log saying whether the redirection works and, if not, where it died.
* Checked on a stock ARM Linux 3.10.108 under qemu-system-arm: all 16 runners, static guest; Android 8.1 shell/toybox on tag 27.
  Open: every service on a GM 5 d (Android 7.1.1, vendor 3.10.49) exits 159 (SIGSYS); not reproduced on the stock kernel.

## Status: what is and is not verified

Verified: all 16 tags build; `audit_nr.py` finds no wrong syscall number; every tag loads and runs a static ARM guest under
`qemu-arm` (argc, guest uid; the exit code 7 was checked by hand on tag 29), `libbinderd32_*` build, the division helpers pass a host test.

NOT verified (needs a real 32-bit ARM device and a firmware): the seccomp redirection path, binder with a real framework, zygote
boot, graphics/input/audio, anything beyond "the loader runs a program".

Requires `CONFIG_SECCOMP_FILTER` in the host kernel. Lollipop-era kernels usually have it; **KitKat-era kernels (3.4 and older)
often do not**, and the engine then stops with "seccomp filter refused". That is the central risk of running native32 on a 4.4 host.

The Kotlin side (added 2026-12-30) is `app/.../core/HostAbi.kt`, not a second engine: native32 is `Engine.N64` on a phone with no 64-bit ABI.
`Kernel64.runner` / `.binderd` resolve to `libaemu32_<tag>.so` / `libbinderd32_<tag>.so` there, `GuestRunner` sets no `AEMU64_QEMU*` (the runner has no
translator process), `GuestImage.effective()` forces the native engine for 32-bit firmware of 5.0+ and `GuestVm` refuses firmware with a 64-bit side.
Not in scope here: the other native components rebuilt for armeabi-v7a (GL host renderer, SELinux daemon, VPN hub, archive library).
