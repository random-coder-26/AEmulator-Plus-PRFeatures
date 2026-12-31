# Tizen 2.2 watches (Galaxy Gear, SM-V700)

Added for AEmulator Plus, 2026-12-30. Reference firmware: V700XXUCPK1 (X server 1.13.0, glibc 2.13, soft-float, 320x320).

* The Odin package has `rootfs.img` and `csc.img` only. `csc.img` goes to `opt/system/csc`; the session runs `csc-util --cmboot full` once (PC test: code 0). `/opt` is restored from `usr/system/RestoreDir/opt.zip`, as a factory reset does.
* `assets/engines/tizen2`: its own `session.sh`, and the X drivers built for server 1.13 (`sh native/tizen/build-113.sh <xorg-server-1.13.0>`).
* Samsung's server calls `screen->ConfigNotify` without a null check; `aemu_drv` installs a no-op (otherwise SIGSEGV at the first window).
* Enlightenment profile: `samsung`. Home app: `com.samsung.w-launcher-app` (`idle-clock-digital` exits with "Unknown operation").

* The preload answers reads of `security.*` attributes with "none": Android refuses them, and launchpad then starts nothing (black screen).

* Touch goes to the server as pointer motion and button 1, not XI 2.2 touch events.

Tested in an ARM chroot under qemu-arm on a PC: X, Enlightenment, amd and the launcher start and the launcher draws.
Not tested: the Kotlin changes (not compiled), anything in the app or on a phone, the watch face, the Kotlin side of the `csc.img` import.
A PC tap on an icon opens Music Player. The phone crash on touch has not been confirmed fixed. Buttons: not tried.
* The session writes reports to its log at 10, 20, 40, 70 and 130 s, and starts the home app again (twice at most) if it has exited.
* No OpenGL: the Mali driver aborts on other GPUs, so Evas gl_x11 is moved aside and the preload reports no EGL display.
