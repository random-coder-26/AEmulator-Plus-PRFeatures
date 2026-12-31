# binderd (libbinderd_aemuplus.so)

Open-source binder daemon of the KK engine. It replaced the prebuilt `libbinderd_kk.so`, which is gone from `jniLibs`; the library is now shipped as `libbinderd_aemuplus.so`.
Reverse engineered from the arm64 prebuilt and `../qemu_kk_new_aemuplus/src/binder_proto.h`; GPL-3.0-or-later.

Build: `ANDROID_NDK=... ./build.sh` (writes `libbinderd_aemuplus.so` to `jniLibs/armeabi-v7a` and `jniLibs/arm64-v8a`).

## Differences from the prebuilt

- up to 253 descriptors per message (was 8, the rest were lost);
- descriptors are closed after failed calls, dead connections and dead processes (were leaked or left for the next message);
- a parcel whose sizes exceed its message is refused for replies too, and a message before HELLO closes the connection;
- diagnostics are in English and shorter. The lines `BinderGuard.kt` parses are unchanged. The "reply starts with a
  pointer" heuristic and the servicemanager name trace are not reimplemented (log only).

## Testing

`difftest.py "<reference>" "<candidate>" [seeds] [steps]` sends the same random traffic to two daemons and compares
every reply. It was run against the prebuilt under qemu-aarch64 with a small bionic stand-in (not included), with
x86-64 and ARM32 glibc builds of this source. Not tested: an NDK build, or any run on a phone or with a real guest.
