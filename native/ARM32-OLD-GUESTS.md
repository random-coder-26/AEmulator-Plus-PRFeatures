# ARM32 hosts: the engine for Android 4.4 and earlier firmware

On arm64 phones the engine for Android 1.0 - 4.4 firmware is a patched QEMU 8.2.4 user-mode translator
(`libqemu_aemuplus_arm.so`) plus the binder daemon (`libbinderd_aemuplus.so`) and the dhd runner (`libdhdrun_aemuplus.so`).
This is the same set built for ARMv7-A phones:

| library | build | source |
|---|---|---|
| `libqemu_aemuplus_arm.so` | `bash native/qemu_kk_new_aemuplus/build_linuxarm32_zig.sh` (downloads QEMU 8.2.4, applies the 117 patches, builds glib/pcre2/libffi/zlib statically; needs `ziglang`, `meson`, network; about 15 min on one core) | `qemu_kk_new_aemuplus` |
| `libbinderd_aemuplus.so` | `sh native/binderd_open_aemuplus/build-zig-arm32.sh` | `binderd_open_aemuplus` |
| `libdhdrun_aemuplus.so` | `sh native/dhdrun_open_aemuplus/build-zig-arm32.sh` | `dhdrun_open_aemuplus` |

All three are static (musl), ARMv7-A, soft-float ABI, no NEON assumed, and land in `app/src/main/jniLibs/armeabi-v7a`. Only the ARM
and x86-32 guest translators are built (`libqemu_aemuplus_arm.so`, `libqemu_aemuplus_x86.so`), so x86 Android 1.x - 7.x runs on a 32-bit phone too (software GL below Android 8.0).

Changes needed for 32 bits: `native/guest32/port.py` now also generates a `zpack.c` whose hosted build (QEMU) uses the kernel's ARM
numbers and `struct stat64` (musl's `struct stat` has 64-bit time fields and no `SYS_mmap`).

## Tested (on a PC, nested: qemu-arm runs the ARM32 QEMU)

- `libqemu_aemuplus_arm.so --version` prints `qemu-arm version 8.2.4`; it runs a static ARM guest program and returns its exit code.
- `libbinderd_aemuplus.so` and `libdhdrun_aemuplus.so` start and print their usage.

## Kotlin side

Done 2026-12-30 (`core/HostAbi.kt`, see the README section on 32-bit phones): the engine selection, the runner / binder names, no translator
environment on the native32 engine, the unsupported-firmware refusal and the capability checks by file. Not compiled or run on a device here.

## Not tested / not done

- Booting any 1.0 - 4.4 firmware, binder traffic with a real guest (`binderd_open_aemuplus/difftest.py` against a reference), the
  framebuffer / input paths of the translator. No ARM32 device was available.
- Guest address space: an arm64 host reserves the guest's 4 GB; a 32-bit host cannot, so the guest shares the 3 GB user space with
  QEMU (a static PIE, loaded by the kernel at its ET_DYN base). Android 1.x/2.x executables linked at 0x8000 are the case to test first.
- Speed: this is TCG on an ARM32 host (the `libqemu_a32jit` JIT is an arm64-host feature and is not part of this port; on a 32-bit
  phone a native approach like native32 is the alternative for 5.0+ firmware).
- The phone-side libraries (GL and Vulkan bridge, `libaemuhost.so`, archive library, SELinux daemon, VPN hub) are built by
  `native/arm32/build.sh`, against bionic's own headers. Not run on a 32-bit phone.
  The guest-side libraries under `assets/engines` are already ARM32.
