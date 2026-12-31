# dhdrun (libdhdrun_aemuplus.so)

Open-source launcher of the KK engine. It replaced the prebuilt `libdhdrun_kk.so`, which is gone from `jniLibs`; the library is now shipped as `libdhdrun_aemuplus.so`. Reverse engineered from the old arm64 build. GPL-3.0-or-later.

Build: `ANDROID_NDK=... ./build.sh` (writes `libdhdrun_aemuplus.so` to `jniLibs/armeabi-v7a` and `jniLibs/arm64-v8a`).

Behaviour is the same; the messages are now in English. `difftest.py` compared x86-64 and ARM32 glibc builds with the
prebuilt under qemu-aarch64 (with a small bionic stand-in, not included). Not tested: an NDK build or a phone.
