# ffos-stubs

Stand-ins for `libhardware_legacy.so` and `libmedia.so` in Firefox OS trees built without the vendor-modified AOSP libraries
(`aries_blobfree`). See `docs/firefox-os.md`, section "Blob-free tree".

- `build.sh`: builds both for 32-bit ARM bionic into `app/src/main/assets/engines/ffos-fill/` (needs `pip install ziglang==0.13.0`, curl, network).
  Fetches Android 4.4.x sources (LineageOS cm-11.0, Apache-2.0) for headers and the unmodified files that are compiled in.
- `libmedia_stub.cpp`: the parts of libmedia that are stubbed (AudioSystem, AudioTrack, AudioRecord, MediaMetadataRetriever, ...).
- `wifi_stub.c`: the Wi-Fi entry points of libhardware_legacy (Gecko's WifiUtils MOZ_CRASHes without them); every call fails.
- `check.py <tree>/SYSTEM [libdir]`: checks exports and DT_NEEDED against a firmware tree (readelf only).

The committed binaries are what `build.sh` produces; rebuild after changing the stub.
