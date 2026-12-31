# Tizen 5.x (Wayland) guests

Added for AEmulator Plus, 2026-12-28. Status: **experimental. In a PC test the watch home screen starts and draws; not yet run in the app.**

Tizen 2.4 phones (see `tizen.md`) run X.Org. Tizen 3 and later do not: Enlightenment is a Wayland compositor on top of libtdm (display)
and libtbm (buffers), and the firmware's backends for both need the SoC. This path replaces them, using the firmware's own programs
otherwise. It is chosen when `usr/bin/Xorg` is missing (`Tizen.isWayland`). Reference firmware: Galaxy Watch3 (SM-R845F, Tizen 5.5
wearable, 360x360 round, 282 dpi; the panel is read from `etc/config/model-config.xml`).

## What replaces what

| Firmware | Engine | Source |
| --- | --- | --- |
| `libtbm-exynos-tgm` (DRM buffers) | `libtbm_aemu.so`, memfd buffers shared as file descriptors (backend ABI 3.0 of libtbm 1.0.0) | `native/tizen5/tbm_aemu.c` |
| `libtdm-exynos-deconfb` (display controller) | the image's own `libtdm-dummy.so` as default backend, turned into the panel by `libaemu_tizen5.so` | `native/tizen5/display_shim.c` |
| Mali EGL | nothing: Enlightenment falls back to `software_tbm`, apps use `wayland_shm` | |
| systemd socket activation (cynara, security-manager) | `aemu-activate` binds the sockets and passes them as `LISTEN_FDS` | `native/tizen5/activate.c` |
| udev / evdev | the Ubuntu Touch input preparation (`UbuntuTouch.prepareTouchInput`, `evdevid.so`), read by Enlightenment's libinput | |

`libaemu_tizen5.so` is preloaded into Enlightenment only. It registers the dummy backend's function tables again with three entries
replaced (found by the dummy's own exported symbol names, so no table layout of libtdm is assumed): the output capability and current
mode (the app's screen size, from `AEMU_FB_WIDTH` / `AEMU_FB_HEIGHT` / `AEMU_DPI`), and `layer_set_buffer`, which copies the buffer
to `/dev/graphics/fb0`. With `AEMU_TRACE=1` it also prints what Tizen sends to dlog (`=2`: including debug lines), which is how the
compositor is debugged: its messages go nowhere otherwise.

Build: `sh native/tizen5/build-zig.sh` (zig only, no firmware headers); the results are in `assets/engines/tizen5`.

## What was verified (and how)

The real firmware binaries ran on a PC: first under `qemu-arm` in user mode, then in a chroot of the unpacked rootfs with a static
`qemu-arm-static` registered through binfmt_misc (`session.sh` is run unchanged). Result: Enlightenment starts in about 1 s; `buxton2d`,
`cynara`, `security-manager`, `launchpad-process-pool` and `amd` stay up; `launch_app com.samsung.w-home` returns the pid of the home
screen, and the framebuffer file shows the Galaxy Watch3 clock face with its first-run tutorial (360x360).

Things the platform needed that a device gets from the kernel or systemd, all done in `session.sh` or `libaemu_tizen5.so`:

* socket activation of cynara and security-manager (`aemu-activate`), and the policy loader's flag file for security-manager;
* the runtime directories of `tmpfiles.d`, and `/run/aul/{daemons,apps}/<uid>`;
* SMACK labels: `SO_PEERSEC` and `/proc/PID/attr/current` answer "System"; the security-manager client's namespace switching is stubbed;
* the user: every program is uid 5001 (`owner`), gid 100, also as seen by the peer of a socket; `/opt/usr` appears in the mount table;
* buxton2d runs with `BUXTON_CYNARA_PERMISSIVE_MODE=1`.

Debugging: start daemons one at a time, and kill them all between runs (stale copies of a daemon answered with misleading errors for a long
time). `AEMU_TRACE=1` prints what the firmware sends to dlog, `=2` includes debug lines.

## What was not verified

* Nothing here was run in the app or on a phone, and the Kotlin changes were not compiled.
* Strings: the translations are in `usr/share/usr_share_locale.squash`; `Tizen.unpackLocales` (already called for 5.x) unpacks them. In the PC test the tutorial showed message keys (`WDS_TTRL_HEADER_...`) until the image was unpacked with `unsquashfs`, and then showed its text; the app's own unpacking was not run.
* Touch and buttons after the fix below: Enlightenment's libinput on `/dev/input/event0` was not run against the translator's device on a PC.
* The fb0 format the translator reports (the shim handles 32-bit RGBA and RGB565), refresh rate, rotation, the bezel.
* Memory and speed on a phone: the PC test ran under a full CPU emulator.

## Input (2026-12-28, from the first phone log)

First run in the app: the home screen drew, but neither touch nor the buttons did anything. The log showed
`ld.so: object '/opt/aemu-ut/evdevid.so' from /etc/ld.so.preload cannot be preloaded (internal error): ignored` for every guest program,
and `input: guest connected` followed by no clients and not one touch event sent.

* **Touch.** `evdevid.so` (the touch preload of the Ubuntu Touch engine) was built for hard-float ARM; Tizen is soft-float and its loader
  refuses it. Without it the descriptor the translator hands out is a socket, libinput finds no udev device for it and drops it. Tizen
  gets its own build (`assets/engines/tizen5/evdevid.so`, `build-zig.sh`: same source, `arm-linux-gnueabi`); reproduced and fixed on the PC
  (the loader message, then loads). Enlightenment's libinput 1.13 has mtdev, which the device's protocol A needs.
* **Buttons.** libinput gives a device keys only when udev tags it `ID_INPUT_KEY`, and the device declared only BTN_TOUCH:
  `prepareTouchInput(..., keys = true)` adds the codes InputService sends to the capabilities and the tag. Tizen's key layout of the
  image (`usr/share/X11/xkb/tizen_key_layout.txt.wearable`) maps Linux key 139 to XF86Home and 158 to XF86Back: `Tizen.keyCode` reads it
  and `input.homeCode` becomes 139 (the log showed 139 and 158 being sent, with Home on 102). The "menu" button sends 139 as well,
  so it is Home on a watch. The rotating bezel is below.

## The rotating bezel (2026-12-29)

A Galaxy Watch's bezel reaches apps as a *detent*: Enlightenment's `e_devicemgr` turns a libinput wheel event into a Wayland `tizen_detent`
event for the focused client when the device is named exactly `tizen_detent` (`e_devicemgr_detent_is_detent` is a `strcmp`), and EFL
Extension's `eext_rotary_event_handler_add` receives it as `ECORE_EVENT_DETENT_ROTATE`. libinput has no special case for it.

* **Device.** Not the translator's: the app serves a socket (`dev/aemu_rotary`, 16-byte `input_event`s: `RotaryProtocol`,
  `InputService.rotate`), and `libaemu_tizen5.so` ("bezel" in `display_shim.c`) makes `open("/dev/input/event1")` a connection to it and
  answers the EVIOC* ioctls (name, id, bits), with `stat`/`fstat` saying "character device 13:65". `Tizen.prepareBezel` writes the node, the
  sysfs entry and the udev record. To libinput it is a mouse (REL_X/Y declared, `ID_INPUT_MOUSE`) that only sends `REL_WHEEL`.
* **Controls.** Two navigation buttons (`bezel_ccw`, `bezel_cw`; a round panel's default strip is back, home and these), and the phone's
  volume rocker while the guest has a bezel (volume down: clockwise). One press, one detent.
* **Direction.** Clockwise is `REL_WHEEL -1` (Enlightenment then sends `DETENT : -1`). Found with the firmware's first-run tutorial,
  "Turn the bezel clockwise for widgets": six `-1` events made it react (the clock behind it went away), six `+1` events did nothing.
* **Verified on the PC** with the real Enlightenment and home screen under qemu: libinput accepts the device, each wheel event becomes
  `Wheel (direction: 0, value: ±15)` and `DETENT : ±1 => E_Client ... (pname: Tutorial)`. The Kotlin that writes the device files was run
  and produces the tree that was tested, byte for byte. Not verified: the phone (the app's socket path under the translator, `UnixServer`),
  how far the tutorial goes on a real clockwise turn, apps other than the tutorial.
