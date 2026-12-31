# Firefox OS (B2G) firmware

AEmulator Plus imports and starts Firefox OS images: the ZTE Open (`ZTE_Open_MSM7627A_US_DEV_FFOS_V1.1.0B01`, Android 4.0.4 base,
Gecko 18.1) was the sample this was written against. Other Gonk builds of Firefox OS (Alcatel One Touch Fire, Geeksphone Keon/Peak,
LG Fireweb, the 1.x to 2.x builds of Mozilla's own reference devices) have the same layout.

## What a Firefox OS image is

Firefox OS ("B2G", the Gonk port) runs on an Android kernel and Android's native layer, but it has no Android framework: no
`app_process`, no zygote, no `framework.jar`, no `system_server`, no SurfaceFlinger. Its init starts the usual native daemons and then
one program, `/system/b2g/b2g` (Gecko), through `/system/bin/b2g.sh`. Gecko draws on the framebuffer itself and runs Gaia, the
web-app user interface. A vendor update is a CWM-style `update.zip` with a loose `system/` folder (`system/b2g/...`, `system/bin/...`),
`boot.img` and the radio/bootloader images, so it imports like any other CWM zip (including the zip-in-a-zip of the ZTE download).

## What the app does with it

- **Recognised** by `/system/b2g/b2g` next to `libxul.so` or `application.ini` (`core/FirefoxOs.kt`). The library entry says
  `Firefox OS <release>`, the release being read from the Gecko milestone in `system/b2g/platform.ini` (18.0 = 1.0, 18.1 = 1.1,
  26 = 1.2, 28 = 1.3, 30 = 1.4, 32 = 2.0, 34 = 2.1, 37 = 2.2, 44 = 2.5; any other milestone gives plain `Firefox OS`).
- **Starts at 320x480, 160 dpi**: the screen the platform was made for (Gaia 1.x lays out for it and for 480x800). Change it in the VM settings.
- **Boots through the framework-less path** (the one the ZTE factory-test builds use, `GuestVm.doMmi`), because the generic plan
  (servicemanager, SurfaceFlinger, zygote) has nothing to start: binderd and servicemanager, then `mediaserver` (Gecko's audio
  manager waits for AudioFlinger), then `/system/bin/b2g.sh`, which sets `LD_PRELOAD`, `LD_LIBRARY_PATH` and `GRE_HOME` and execs Gecko.
  fb0 and input come from the host. The VM is shown as running when Gecko has started. A Gecko that exits is started again, as init does,
  up to three times; after that the boot is reported as failed with the program's own log in the VM log.
- **Home, Back, volume and power** buttons are the default navigation strip (a Firefox OS phone has a Home key, not Back/Recents/Menu).
- The guest has no Android framework, so the features that live in it are off for this image, as for the factory-test builds: Wi-Fi,
  Bluetooth, GPS, NFC, camera, microphone, mouse/keyboard/gamepad input.

- **Two-page framebuffer** (`GUEST_FB_PAGES=2`). When EGL does not start, Gecko draws on fb0 itself and uses two screens of it
  whatever `yres_virtual` says. With a one-page fb0 the second buffer lies outside the mapping, and Gecko stayed on the boot logo.

## Not verified

This was written from the firmware and the importer/boot code, not run:

- The change was **not built with Gradle** and **not run on a phone or under the translator**. The new logic (`FirefoxOs.kt`, tested by
  `FirefoxOsTest`) was compiled and run on a JVM against the real ZTE Open tree (`Firefox OS 1.1`, start script `/system/bin/b2g.sh`);
  the edits to `GuestVm.kt`, `Analyzer.kt`, `NavControls.kt` and `VmActivity.kt` were only read through.
- **Graphics are the open question.** Gecko 18 tries EGL first and falls back on `/dev/graphics/fb0` (both strings are in its `libxul.so`).
  This path starts no GL server, so the first boot is expected to draw through fb0. If Gecko stops in its EGL start-up instead, the VM log
  (the `b2g` service log, and `run/strace.keep` for a system-call trace) shows where.
- Networking: nothing in the guest connects it to the host's network (Wi-Fi and the radio are Android-framework features here), so
  Gaia will report no connection.

## Screen size and home screen (2026-12-13, from a run on a phone)

- **Layout ran off the screen.** Gecko has no density property: it takes its DPI from the width/height in millimetres of fb0
  (`FBIOGET_VSCREENINFO`), and the translator's default is a 217 dpi panel whatever the VM's dpi. A 320x480 / 165 dpi VM
  (the real ZTE Open's panel) was therefore laid out at a larger pixel ratio and Gaia overflowed. `GuestVm` now passes
  `GUEST_FB_MM_W/H` computed from the density (`FirefoxOs.displayEnv`) and sets `ro.sf.lcd_density`.
- **Home screen never appeared.** The log shows Gecko forking a content process about every 40 ms and each one ending at once
  (`Channel error: cannot send/recv`, `waitpid ... errno:10`), so the home screen's `mozbrowser` frame never got its browser
  (`this.iframe.setVisible is not a function`). The root cause inside the child (fork + exec of `plugin-container` under the
  translator) was **not** found; without a run there is no strace of it. `FirefoxOs.pinPrefs` writes
  `dom.ipc.tabs.disabled=true` and `dom.ipc.processPrelaunch.enabled=false` into `/system/b2g/defaults/pref/user.js`, so every app
  runs in the main process. Create an empty `run/oop.keep` to leave the vendor settings alone and `run/strace.keep` to trace.
- The ZTE build's `system` app has a broken line in `js/battery_manager.js` (a stray run of spaces inside an identifier, line 88).
  It is in the vendor file, only that script fails to parse and nothing else uses it at start-up, so it is left as shipped.
- Not built or run here, as before.

## Black screen, Gecko idle (2026-12-15, from a log of the Nexus S `B2G-Nexus-S-012113` build, Gecko 18.0a1)

- **Symptom.** fb0 stays all zero, `gpu_frames_submitted` 0, every Gecko thread asleep, `b2g` log only "Opened socket on 9999", and the last
  logcat lines are `ServiceManager: Waiting to check permission android.permission.MODIFY_AUDIO_SETTINGS from uid=0 pid=<gecko>` repeating.
  The main thread of Gecko is in `unix_stream_read_generic` (waiting for a binder reply); binderd reports work "10 s undelivered".
- **Cause.** There is no system_server, so no "permission" service. libbinder's `checkPermission()` in mediaserver then retries
  `checkService("permission")` once a second without end, Gecko's audio-manager call into AudioPolicyService never returns, and Gecko never
  reaches loading the system app. The image's `init.b2g.rc` starts `fakeperm` (class main, root) for exactly this and the boot here did not.
- **Fix.** `GuestVm.doMmi` starts `FirefoxOs.fakeperm` after servicemanager and before mediaserver. Not built or run here.

## Radio: SIM status, incoming calls and messages, signal (2026-12-16)

- **What was missing.** `GuestVm.doMmi` (the framework-less path Firefox OS boots through) never started a modem. Gecko's RIL worker
  (`ril_worker.js`) connects to `/dev/socket/rilproxy` (on a phone: the `rilproxy` daemon in front of `rild`; on the ZTE Open `init.rc` just
  symlinks `rilproxy` to `rild`), found nothing, and Gaia had no radio, no SIM and no network. The menu entries "Fake incoming call" and
  "Fake SMS" were enabled but did nothing: the first asked the Android RIL stub (not running), the second fell back to
  `content insert`, which does not exist on Gonk.
- **What there is now.** `core/GeckoModem.kt` is the modem (no Android classes; the same file runs on a JVM) and `core/GeckoRilStub.kt` serves it on
  `/dev/socket/rilproxy`; `doMmi` starts it before Gecko, and only when the VM's *Radio* setting is on. It speaks the Android 4.x RIL socket
  protocol that Gecko's worker was written for and reports RIL version 6 on connect, so the worker takes the current parcel layouts.
  * **Radio.** Off until Gecko powers it on (airplane mode in Gaia works), then registered on the SIM's operator, with a signal level and a
    radio technology (GPRS, EDGE, UMTS, HSDPA, HSPA) that the menu changes while the VM runs. Gaia's 2G/3G preference limits the technology.
  * **SIM card**, changeable live from *Radio and SIM card*: ready, no card (Gaia shows "emergency calls only"), locked (PIN 1234; three wrong
    PINs block it, the retry count goes back to Gaia), blocked (PUK 12345678, a new PIN is taken). Turning the PIN lock on and off and changing the PIN (Gaia's
    settings) were checked against the ZTE worker, `tools/gecko-ril-check/t_extra.js`. The card's IMSI, ICCID, number and MCC/MNC come from the VM's SIM settings, as for the Android guests.
  * **Calls.** *Fake incoming call* rings in Gaia; answer, reject, hold and resume, and a second call as call waiting (the first goes on hold)
    work (checked against the workers); *Caller hangs up* makes a missed call or ends the call. Joining calls into a conference is implemented
    but was not run. Outgoing calls go through dialling and ringing to connected by themselves.
  * **Messages.** *Fake SMS* delivers to Gaia's Messages: GSM 7-bit (with the extension table), UCS-2, concatenated for long texts, a
    sender name or a number. What Gaia sends is decoded and written to the VM log.
  * USSD (answered with a short "not available" text), available networks, network selection and the data call (`rmnet0`) are answered.
- **The firmware's own quirks are honoured.** Vendor RILs deviate from AOSP's and a build declares it in `build.prop`;
  `GeckoQuirks.fromTree` reads `ro.moz.ril.simstate_extra_field` (ZTE Open: four more ints per SIM application),
  `callstate_extra_int` and `extra_int_2nd_call` (extra ints in the call list) and the modem emits those layouts. A dual-SIM build
  (`ro.moz.ril.numclients=2`, the Spice Mi-FX1) is started with `numclients=1`: the modem has one SIM slot.
- **How it was checked.** The three firmwares were taken apart (ZTE Open V1.1.0B01 and B2G Nexus S 012113: `update.zip`/`boot.img`,
  Spice Mi-FX1: the Spreadtrum `.pac`, its YAFFS2 `system.img`), their `init.rc`/`build.prop`/`ril_worker.js` read, and then
  **their own unmodified RIL workers were run under Node against the modem**: ZTE Open (Gecko 18.1), Nexus S (18.0a1) and Spice Mi-FX1 (28.1),
  39 checks each, all passing; the ZTE additionally with every quirk combination. That found and fixed, before any device: the signal strength
  is plain ints without a count, PIN/PUK application states are 2/3 (not 3/4), `SEND_SMS` carries the SMSC as a separate string (the PDU has no
  SMSC prefix), and Gecko 28 needs `EXIT_EMERGENCY_CALLBACK_MODE` (99), `GET_UNLOCK_RETRY_COUNT` (150) and voice radio tech as 108.
  `tools/gecko-ril-check` is that rig and `GeckoModemTest.kt` (22 tests) covers the modem itself.
- **Not verified.** Not built with Gradle and not run on a device or in qemu: the Compose dialog, `GuestVm` wiring and the socket are checked
  against the signatures they call only. What Gaia's own JavaScript does with the events (the XPCOM layer above the worker: notifications, the
  Messages app, the call screen) was not run; neither was the real Gonk `rilproxy` connection. Open points:
  * *Data connection:* the modem answers `SETUP_DATA_CALL` with `rmnet0`, but Gecko then configures that interface through netd, and there is no
    such interface in the VM; whether Gecko treats that as "connected" is unknown. The guest's network itself is not affected.
  * *Second SIM:* a dual-SIM Spice runs with one SIM; how Gecko 28 names the second client's socket was not determined.
  * *SIM files:* the card has ICCID, SPN, MSISDN and AD (shared with the Android guests); the service table is absent, so Gecko 18 shows the
    network name, not the SPN, and contacts or messages stored on the SIM are not available.
  * Gecko 28 did not read the MSISDN in the Node run (Gaia then shows no own number); Gecko 18 did.
  * Delivery reports for sent messages are not generated.

## Gecko 44 (Firefox OS 2.5, T2Mobile Flame) stops at "Sandboxing support is required" (2026-12-28, log 2ns77z)

- **Symptom.** Image `Qcom flame` (Gecko 44.0, KitKat base, API 19). binderd, servicemanager, mediaserver and `b2g` start, the guest log shows
  `Could not open boot animation` / `Show solid color frame for bootAnim`, `Could not read chrome manifest 'file:///system/b2g/chrome.manifest'`,
  and then, as the last line, `Sandboxing support is required on this platform.  Recompile kernel with CONFIG_SECCOMP_FILTER=y`.
  After that nothing: fb0 is all zero, the guest has no `b2g` process, and no home screen is ever drawn.
- **Cause.** That line is the `MOZ_CRASH` of `ContentParent::StartUp` (libxul.so, the load of the message string is at 0xf1ef12 in this
  build). It reads `SandboxInfo`'s flags from `libmozsandbox.so` and crashes when *content sandbox enabled* (1<<1) is set and *seccomp-bpf
  available* (1<<0) is not. `SandboxInfo` probes seccomp-bpf with `prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, NULL)` and wants EFAULT;
  qemu-user answers every `PR_SET_SECCOMP` with EINVAL on purpose, so the probe fails on any host. Gecko 18 to 28 have no such check,
  which is why the older Firefox OS images boot to their home screen and this one does not. `pinPrefs` cannot help: the check runs
  before prefs are read.
- **Fix.** `GuestVm.startService` gives the `b2g` service `MOZ_DISABLE_CONTENT_SANDBOX=1` (and the sibling switches), see
  `FirefoxOs.sandboxEnv`. `libmozsandbox.so` reads it when it is loaded and leaves the *enabled* flag clear, so the crash is not taken.
  The same variables were already set for KaiOS 3. Nothing is lost: apps run in the main process here, and a content process under
  seccomp would be killed at once (the system calls it filters are the translator's). 32-bit engines get the `DHD_ENV_` form.
- **Not verified.** Not built with Gradle and not run on a phone. Found by reading the log and disassembling the firmware's `libxul.so`
  and `libmozsandbox.so` (both contain `MOZ_DISABLE_CONTENT_SANDBOX`; `libxul.so` contains the crash message). If Gecko stops
  somewhere else after this, the next suspects are the services this image's `init.b2g.rc` starts and the app does not: `fakeappops`
  (the "appops" service; there is no `fakeperm` in this tree) and `gonksched`.

## Gecko 44 stops again, now at "Fanotify support must be enabled in the kernel" (2026-12-28, log 2ns77z, second round)

- **Symptom.** With the sandbox check out of the way (above), `b2g` starts, prints `MobileConnectionService: init complete` and
  `Warning: No fanotify support in this device's kernel.`, then dies with SIGSEGV at address 0 in `Gecko_IOThread`; init starts it again
  and the same happens three times. The VM is then `FAILED`, fb0 is all zero (`gpu_frames_submitted` 0). The translator's report of the
  fault shows `str r2, [r3]` with r3 = 0 and r2 = 0xbb in `libxul.so` +0x6a91bc: Gecko's own `MOZ_CRASH` (it writes the source line, 187,
  to NULL). Its string arguments, read from the firmware's `libxul.so` at the addresses in r0/r1, are
  `MOZ_CRASH(Fanotify support must be enabled in the kernel.)` and the warning above.
- **Cause.** Gecko's file-close watcher (IO thread) calls `syscall(__NR_fanotify_init)`. qemu-user does not implement fanotify, so the
  default answer is ENOSYS (38) ("kernel built without it"), and Gecko treats exactly ENOSYS as a fatal misconfiguration; any other errno
  only logs `Error calling fanotify_init()` and starts without the watcher (disassembly, Thumb-2, `libxul.so` +0x6a918c: `cmp r3, #0x26 / bne`).
  No pref or environment variable switches this off. Gecko 18 to 28 have no such routine.
- **Fix, in the translator, not in the firmware.** `native/qemu_kk_new_aemuplus/patches/0118-fanotify-init-eperm.patch`: `fanotify_init`
  answers EPERM, what a real kernel gives a caller without CAP_SYS_ADMIN, and `fanotify_mark` EBADF (no descriptor can exist). The host
  kernel's fanotify is not an option: an Android app's seccomp filter kills the process on the call. It is one `case` for every guest
  architecture (the syscall number comes from each target's table), and no firmware file is edited, so it holds for every Gecko build
  and every other program that probes fanotify. Nothing in Gecko needs the watcher to boot.
- **Needs a rebuilt engine.** The patch is in the translator source; the checked-in `libqemu_aemuplus_*.so` must be rebuilt
  (`native/qemu_kk_new_aemuplus/build_linuxaarch64_zig.sh`) before it takes effect.
- **Not verified.** The patch was applied on top of the whole series on a pristine QEMU 8.2.4 (checksum as pinned in the build script) and
  applies cleanly; the engine was **not rebuilt** and nothing was run on a phone. The log shows nothing past this point, so the next stop,
  if there is one, is not known. Seen in the same log and left alone: `Could not read chrome manifest 'file:///system/b2g/chrome.manifest'`,
  `Error connecting to vold` (no vold in the guest) and the AudioFlinger power-manager warnings are printed before the crash and are the
  usual noise of a framework-less Gonk boot.

## Gecko 44 boots, the screen stays black: gralloc runs out of framebuffer pages (2026-12-28, log 2ns77z, third round)

- **Progress seen.** With patch 0118 in the engine, the log shows `Error calling fanotify_init()` and Gecko keeps running: Marionette, the
  alarm and RIL services, Gaia's system app (`system-first-paint`, `webapps-launch`) and then `a GLES 2 context on the phone's GPU (1),
  thread Compositor` / `OpenGL compositor Initialized Succesfully` on the host's Adreno. State is RUNNING.
- **Symptom.** fb0 is still all zero, `gpu_frames_submitted` and `framebuffer_updates` 0. The first swap reads back 0% non-zero pixels, and
  straight after it: `GraphicBufferAllocator: alloc(320, 480, 2, 0x1b33) failed -12 (Out of memory)` (the allocation table lists two
  600 KiB buffers already, usage 0x1a00 and 0x1b33), `FramebufferSurface dequeueBuffer: SurfaceComposer::createGraphicBuffer failed` and
  `min undequeued buffer count (1) exceeded (dequeued=1 undequeudCount=0)` repeating. No second frame follows.
- **Cause.** The tree has no hwcomposer (`HwcHAL Error: Cannot load hwcomposer`), so Gecko's display goes through the framebuffer
  HAL of gralloc. That gralloc takes `numBuffers = yres_virtual / yres` from fb0 and gives out one HW_FB buffer per screen, then
  returns -ENOMEM. The translator answered `yres_virtual = 2 * yres` for `GUEST_FB_PAGES=2` (`forFirefoxOs`, written for Gecko 18 which
  draws on fb0 itself), so Gecko 44's FramebufferSurface, which needs more than two, starved. A real Flame reports three.
- **Fix.** (1) `guest_fb.c` accepts `GUEST_FB_PAGES` 2, 3 or 4 (it only knew 2) and reports that many screens in `yres_virtual`; the value 2
  gives exactly the old answer, and a client that negotiated 32 bpp is still told two (its `smem_len` holds two screens of 32 bpp).
  The fb0 file and `smem_len` already hold four 16 bpp screens. (2) `FirefoxOs.fbPages` picks four for Gecko milestone 32 and later, two
  for older builds (unchanged) and for an unreadable milestone; `GuestVm` passes it to the translator and `VmActivity` sets the host view's page
  count to it, since the view only watched two screens and would not have shown a frame Gecko posted to the third or fourth.
- **Needs the engine rebuilt again** (`guest_fb.c` is part of `libqemu_aemuplus_*.so`). An older libqemu ignores a value other than 2 and
  answers one page, which would break the older Firefox OS builds too; rebuild with both this and patch 0118.
- **Not verified.** Not built, not run. Whether four is enough, whether Gecko then draws to fb0 through the GL bridge (the log said
  `window buffer ... -> 16 bpp (framebuffer), converted by the host`, so it should) and what comes after that are not known. Also in the
  log, left alone: `Cannot load hwcomposer` (the stand-in composer is not used on this boot), `Fail to connect to Netd` and
  `Failed to open 'file:///proc/net/dev'` (no network manager; Gaia will show no connection), and `Error connecting to vold`.


## Blob-free tree (aries_blobfree, Xperia Z3 Compact, Gecko 44): `libhardware_legacy.so` not found (2026-12-29, log 2gpx3r)

- **Symptom.** The guest starts, then `b2g.log` has `CANNOT LINK EXECUTABLE: could not load library "libhardware_legacy.so" needed by
  "/system/b2g/b2g"; caused by library "libhardware_legacy.so" not found`, three times (the retries), and the state is FAILED. fb0 stays
  black; Gecko never runs. Reproduced outside the app: the firmware's own `/system/bin/linker` under `qemu-arm` prints the same line.
- **Cause.** The firmware zip is "blob-free": `blobs-toinject.txt` lists the vendor-modified AOSP libraries that were left out, and the
  tree has neither `libhardware_legacy.so` nor `libmedia.so`. It has no `libaudioflinger.so`, `mediaserver` or `fakeperm` either. `b2g` lists
  `libhardware_legacy.so` in its DT_NEEDED (it imports nothing from it). Behind that, `libxul.so`, `libstagefright.so` and
  `libstagefright_omx.so` need `libmedia.so`: 86 symbols in all that nothing else in the tree defines (AudioSystem/AudioTrack/AudioRecord,
  IOMX/BnOMX/IOMXObserver, MediaProfiles, MediaScanner, MediaMetadataRetriever, a few more, plus `vibrator_on`, `acquire_wake_lock`,
  `release_wake_lock`). Real libraries would not help: libmedia's AudioSystem waits for AudioFlinger without end, and there is none.
- **Fix.** Two stand-in libraries, built for ARM bionic by `native/ffos-stubs/build.sh` (zig, as `guestshim`) and kept in
  `assets/engines/ffos-fill/`. `FirefoxOs.installStandIns` copies each into `system/lib` only when no copy of it is anywhere in the tree
  and `b2g` is 32-bit ARM; `GuestVm.doMmi` calls it after the tree fixup and logs `Gecko: stand-in libraries installed ...`.
  - `libhardware_legacy.so`: the unmodified AOSP power, vibrator and uevent sources (LineageOS cm-11.0, Android 4.4.x, Apache-2.0).
    `vibrator_on` writes the timed_output node, which the app already serves.
  - `libmedia.so`: the unmodified AOSP IOMX, IMediaRecorderClient, IStreamSource, MediaScanner and MediaProfiles sources, plus
    `libmedia_stub.cpp`: AudioSystem calls answer at once; AudioTrack and AudioRecord exist but `initCheck()` fails, so Gecko reports
    "no audio output" and carries on; the metadata retriever and the media player service have nothing behind them.
- **Checked.** `native/ffos-stubs/check.py <tree>/SYSTEM` (readelf only): 86 of 86 symbols exported, every import of the stand-ins is
  defined by a library of the tree that the stand-in lists in its DT_NEEDED (a first build lacked libstdc++, libui, libgui, libgabi++: the
  firmware's linker said so, which is how they were found). With the stand-ins, `b2g` and the stock `screenrecord`, `drmserver` and `audiod`
  link through the firmware's linker under `qemu-arm`; `screenrecord` runs its own `main`, the other two stop at `open("/dev/binder")`
  (not there in that sandbox), `b2g` goes on to load `libmozglue.so`.
- **Not verified.** Not built into the APK (no Kotlin compiler here) and not run in the guest. Under `qemu-arm`, `b2g` then crashes inside
  `libmozglue.so` (its own allocator) before `libxul.so` is loaded, so the link of `libxul.so` against the stand-ins is checked
  statically only. Audio: Gecko's code reads `AudioTrack::mStatus` inline at the offset of the firmware's headers, which could not be
  found in `libxul.so` (the call sites are behind linker veneers); the stand-in's constructor writes NO_INIT over a window of the object
  (bytes 56-100 for AudioTrack, 48-96 for AudioRecord) around where CM11 has it. If a layout differs more, playing a sound can crash
  Gecko. Whatever comes after Gecko starts is not known; earlier rounds above show that the next stop is usually a different one.
- **Correction (2026-12-29, log 2gpx3r).** The first version of the stand-in lacked the Wi-Fi functions, on the assumption that Gecko
  copes with their absence. It does not: `WifiUtils` resolves a table of 24 functions by `dlsym` at start-up and ends in
  `MOZ_CRASH(Symbol not found in shared library : wifi_load_driver)` when one is missing. Eight `wifi_*` names are not in the tree
  (the other sixteen, `wpa_ctrl_*`, `dhcp_*`, `ifc_*`, are), so `b2g` got through 27 s of start-up, crashed and was restarted in a loop.
  `native/ffos-stubs/wifi_stub.c` now defines them (every call that would touch the hardware fails, which Gecko reports as "Wi-Fi could
  not be enabled"), and `check.py` reads the table out of `libxul.so` and fails when a name is defined by nothing; run against the first
  version it reports exactly those eight.
- **Without the app change.** Copying `libhardware_legacy.so` and `libmedia.so` from `assets/engines/ffos-fill/` into the tree's
  `system/lib` by hand has the same effect. Libraries from a stock Sony ROM (the intended way for this firmware) also work for the first, but
  the second would wait for AudioFlinger.


## Gecko 44 framebuffer: 32 bit pixels in a 16 bpp fb0 (2026-12-29, log 2gpx3r)

- **Symptom.** With the libraries above Gecko starts and draws, and the screen is garbage. `guest-fb-map-test` / `diag.txt`: fb0 is
  320x480, 16 bpp, four screens, and starts `000000ff 000000ff ...`. The non-zero bytes are exactly one in four over three screens
  (76800 / 153600 of 307200 per screen): opaque black 32 bit pixels (the boot animation's clear), in a framebuffer declared 16 bpp.
- **Cause.** Gecko 44's FramebufferSurface asks the gralloc for RGBX_8888 buffers (`alloc(320, 480, 2, 0x1b33)`, seen in the previous
  round) whatever fb0 says. The firmware's gralloc (AOSP's) cuts every HW_FB buffer out of fb0 in units of `line_length * yres`: 307200
  bytes at 16 bpp, for 614400 bytes of pixels. The buffers overlap, and the host's open bridge writes each frame into its own window
  buffer, so the picture lands in the wrong screens and rows. On a real device fb0 is 32 bpp and nothing overlaps. Four 16 bpp
  screens (the previous round) were enough to stop the allocation from failing, not to make it right.
- **Fix.** `GUEST_FB_DEEP=1` (with `GUEST_FB_PAGES=3/4`) in the translator (`guest_fb.c`): the default depth is 32 bpp, bytes R,G,B,A
  (red.offset 0, which the gralloc calls RGBX_8888), `yres_virtual` is that many screens, `smem_len` covers them, and a client that
  echoes 32 bpp back (the gralloc does, on its FBIOPUT_VSCREENINFO) is no longer cut down to two screens. Nothing else changes.
  App side: `FirefoxOs.fbDeep` (the same test as `fbPages`: `FirefoxOs.bufferQueueDisplay`, see below), `TranslatorModes.forFirefoxOs(pages, deep)`,
  `TreeFixer.makeFb` (the stand's fb0 file holds `pages` screens of 4 bytes: 2457600 bytes at 320x480, was 1228800) and `VmActivity`
  (the view decodes fb0 as format 1).
- **Checked.** `guest_fb.c` compiles against stub headers and its own `fill_var` / `fill_fix` were called under each setting: no
  variable, `PAGES=4` and `PAGES=2` answer exactly as before (16 bpp, 1 / 4 / 2 screens); `PAGES=4 DEEP=1` answers 32 bpp, 0/8/16 channel
  offsets, 4 screens, line_length 1280, smem_len 2457600, and keeps four screens after a 32 bpp FBIOPUT echo; `PAGES=2 DEEP=1` ignores DEEP.
- **Not verified.** Needs the translator rebuilt (a build without it ignores the variable and shows the same garbage as now, no
  worse); not run in the guest; the Kotlin side is not compiled here. That the cause is the depth mismatch is read from the numbers above
  (they fit 32 bpp into 16 bpp slots exactly), not seen on screen: there was no screenshot. If the picture is still wrong with 32 bpp, the
  next suspects are the byte order the bridge writes (format 1 assumed: R,G,B,A) and the gralloc's own `device.format`.
- **Which trees get it (2026-12-29, replaces "Gecko 32 and later").** The first version chose by Gecko milestone, which was a guess about
  where the display code changes. It is now read from the tree: the display code (libdisplay) is linked into `/system/b2g/b2g`, and a build
  with the BufferQueue display has `mozilla::GonkDisplayJB` and `android::FramebufferSurface` in it (the Gecko 44 `b2g` has 18 and 1
  such symbols; its `libxul.so` has none). `FirefoxOs.bufferQueueDisplay` looks for either name in `b2g` (at most 8 MB, cached by size and
  time) and, when found, the tree gets four 32 bpp screens (`GUEST_FB_PAGES=4`, `GUEST_FB_DEEP=1`, fb0 file 2457600 bytes at 320x480,
  host view format 1); otherwise (ICS display, Gecko's own framebuffer backend, no `b2g`, unreadable) it keeps two 16 bpp screens as
  before. Checked on the one tree available (found) and on the same binary with the two names removed (not found); an ICS or older tree
  was not available, so that the markers are absent there is reasoned from the class names, not seen.


## Third run: still crashes in Wi-Fi, picture doubled and flickering (2026-12-30, log 2gpx3r)

- **Still no boot.** The crash was the same one (`libxul.so +0x17055d2`, `MOZ_CRASH(Symbol not found in shared library : wifi_load_driver)`).
  The tree's `libhardware_legacy.so` was the 4380-byte first version: `installStandIns` only copied a library that was not there, so the
  corrected one never reached the tree. It now replaces a stand-in of its own: a copy counts as ours when it contains the string
  `aemu-ffos-standin` (both libraries carry it from this build) or is byte for byte one of the three builds shipped before
  (`LEGACY_STAND_IN_SHA256`); a library the firmware has is never touched. Run against the real tree (FirefoxOs.kt compiled with stubs for
  the project's other classes): clean tree installs both; a second run does nothing; the stale first version is updated (4380 to 5084
  bytes); a 1000-byte "firmware" libmedia.so stays; a `b2g` without the display markers gives two screens, no deep mode.
- **Picture.** fb0 now holds four 32 bpp screens (14745600 bytes at 720x1280, as designed) and the picture is recognisable, but
  `screen-timing.txt` shows 40-70 framebuffer updates a second and no GPU frames. The view picks the screen to show as "the one whose
  content changed last", and Gecko renders into one of four buffers while another is on screen, so the view jumped to buffers still being
  drawn into. The guest says which screen is on display: the gralloc posts with FBIOPUT_VSCREENINFO (`yoffset = screen * yres`).
  `guest_fb.c` already kept such a record for two screens (GUEST_FB_FLIP: "FLIP", screen, count, screens); with GUEST_FB_DEEP it now follows
  all of them (`fb_page_of`), `FirefoxOs.fbFlipFile` (`dhd.fbflip` in the image, reset by `makeFb` at every boot) is passed as GUEST_FB_FLIP, and
  `GuestScreen.flipPage` reads it. Until the first post the old guess applies. Called through the real `fb_page_of` / `fb_show_page`: yoffsets
  0, 1280, 2560, 3840 give screens 0 to 3 and the record reads FLIP, 3, 4, 4; 5120 and 1287 are refused; the two-screen mode answers as before.
- **Not verified.** That this is what "duplicated" was: there was no screenshot, and the explanation is the 40-70 updates a second plus the
  way the view chooses. Needs the translator rebuilt again (an old one ignores GUEST_FB_FLIP in deep mode and the picture stays as it is).
  The Kotlin of `GuestScreen`, `VmActivity`, `TreeFixer` and `GuestVm` was only parsed (no syntax errors), not type-checked or run.


## Fourth run: Gecko runs 20 s, then an audio assertion (2026-12-30, log 9dct2w)

- **State.** The stand-in log line reads `libhardware_legacy.so (updated), libmedia.so (updated)`, so the stale-copy fix worked, and `b2g.log` has
  no Wi-Fi crash: Gecko gets through the RIL, TimeKeep, Marionette and shell.html. fb0 is 2457600 bytes (four 32 bpp screens at 320x480),
  and the host sees 22-30 framebuffer updates a second (40-70 the run before).
- **Crash.** `F MOZ_Assert: Assertion failure: audio_is_output_device(device), at dom/system/gonk/AudioManager.cpp:1267`, then SIGSEGV
  (a MOZ_RELEASE_ASSERT: libxul has two, `aDevice` and `device`), the services die and `b2g` restarts, the same again.
  `AudioManager` takes one device out of `AudioSystem::getDevicesForStream()` and asserts it is an output device; the stand-in
  answered `AUDIO_DEVICE_NONE`. It now answers `AUDIO_DEVICE_OUT_SPEAKER` (what a device with nothing plugged in reports); the
  built library returns 2 there (`movs r0, #2; bx lr`).
- **Not known.** Whether there is another assertion of this kind further on (the other AudioSystem answers are 0 / NO_ERROR / false, none of
  which a string of libxul asserts on, but only this one has been seen to run), and so whether the picture can be judged yet: while Gecko
  restarts every 20 s the screen only shows the boot animation again and again.
