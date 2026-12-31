"""Run the headless core and offline radio test against an RM820 disk already on an ARM64 device."""
import argparse
from pathlib import Path
import secrets
import shlex
import subprocess
import sys
import threading
import time
from check_boot import verify


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", help="absolute path on the Android device")
    parser.add_argument("--boot-ui", action="store_true", help="allow guest service startup and verify the shell")
    parser.add_argument("--display", action="store_true", help="show the live ARM32 guest framebuffer in a desktop window")
    parser.add_argument("--strict", action="store_true", help="also reject failed child processes")
    parser.add_argument("--seconds", type=int, default=150)
    parser.add_argument("--fb", type=Path, default=None, help="save WP8_FB framebuffer to this PNG path")
    parser.add_argument("--trace", type=Path, default=Path("headless.log"))
    parser.add_argument("--runner", type=Path, default=Path(__file__).resolve().parents[1] /
                        "app/src/main/jniLibs/arm64-v8a/libwp8nt.so")
    parser.add_argument("--require-oobe", action="store_true", help="verify firmware startup of setup during UI boot")
    parser.add_argument("--require-primary", action="store_true", help="check the final RM820 English welcome frame and both buttons")
    parser.add_argument("--reset", action="store_true", help="erase the saved NT overlay before boot")
    parser.add_argument("--reset-only", action="store_true", help="erase the NT overlay and exit")
    args = parser.parse_args()
    if args.require_primary:
        if not args.fb or args.fb.exists():
            parser.error("--require-primary needs a new --fb PNG path")
        args.require_oobe = True
    if args.display or args.require_oobe or args.reset:
        args.boot_ui = True
    if not args.disk.startswith("/") or not 1 <= args.seconds <= 3600:
        parser.error("Use an absolute disk path and 1 to 3600 seconds.")
    if not args.reset_only and args.trace.exists():
        parser.error("Choose a new trace path.")
    remote = "/data/local/tmp/wp8-test-" + secrets.token_hex(8)
    disk = shlex.quote(args.disk)
    def adb(*argv, timeout=60):
        return subprocess.run(["adb", *argv], check=True, timeout=timeout,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout
    viewer = None
    adb("shell", f"test -r {disk} && mkdir {remote}")
    try:
        adb("push", str(args.runner), remote + "/engine")
        adb("shell", f"chmod 700 {remote}/engine")
        if args.reset or args.reset_only:
            print(adb("shell", f"{remote}/engine --disk {disk} --reset").decode().strip())
            if args.reset_only:
                return
        for mode, marker in [("--kernel-test", b"RM820 native dispatcher checks OK"), ("--test", b"guest ACL allow and deny OK"), ("--worker-test", b"worker callback OK"), ("--gfx-test", b"frames OK")]:
            result = adb("shell", f"cd {remote} && ./engine --disk {disk} {mode}")
            if marker not in result:
                raise RuntimeError(mode + " failed")
        # Only the readiness pipe is forwarded. The detailed trace stays on
        # the device until the observation period ends.
        mode = " --boot-ui" if args.boot_ui else ""
        fb_env = f"WP8_FB={remote}/fb.raw " if args.fb or args.display else ""
        if args.boot_ui and (args.fb or args.display):
            adb("shell", f"touch {remote}/touch")
            print("Device session", remote, flush=True)
            fb_env += f"WP8_CLIENT_FB={remote}/client.raw WP8_TOUCH={remote}/touch "
        # Record only this session's engine PID for a clean viewer close.
        prefix = """sh -c 'echo $$ > runner.pid; exec "$@"' sh """ if args.display else ""
        command = (f"cd {remote} && {fb_env}WP8_HEADLESS=1 WP8_TIME=0 WP8_STATUS=1 timeout {args.seconds} "
                   f"{prefix}./engine --disk {disk}{mode} 2>trace; echo exit=$?")
        if args.display:
            import live_display  # Check optional Pillow and Tk dependencies first.
            viewer = subprocess.Popen([sys.executable, "-B", live_display.__file__, remote])
        start = time.monotonic()
        lines = []
        with subprocess.Popen(["adb", "shell", command], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as run:
            guard = threading.Timer(args.seconds+30, run.kill)
            guard.start()
            try:
                for raw in run.stdout:
                    line = raw.strip()
                    lines.append(line)
                    if line.startswith((b"WP8_CORE_READY ", b"exit=")):
                        elapsed = time.monotonic()-start
                        print(f"{elapsed:.1f}s", line.decode(errors="replace"), flush=True)
                if run.wait():
                    raise SystemExit("ADB disconnected or the device test timed out.")
            finally:
                guard.cancel()
                if run.poll() is None:
                    run.terminate()
        adb("pull", remote+"/trace", str(args.trace))
        if args.fb:
            raw_fb = args.fb.with_suffix(".raw")
            try:
                adb("pull", remote+"/fb.raw", str(raw_fb))
                subprocess.run([sys.executable, str(Path(__file__).with_name("fb_png.py")), str(raw_fb), str(args.fb)], check=True)
            except Exception as exc:
                print(f"WP8_FB capture skipped: {exc}")
        if args.fb and args.boot_ui:
            client = args.fb.with_name(args.fb.stem + "-oobe.png")
            try:
                adb("pull", remote+"/client.raw", str(client.with_suffix(".raw")))
                print("OOBE client render target (draw count, separate from display)")
                subprocess.run([sys.executable, str(Path(__file__).with_name("fb_png.py")),
                                str(client.with_suffix(".raw")), str(client)], check=True)
            except subprocess.SubprocessError:
                print("No complete OOBE client surface capture")
        if args.display and b"exit=143" in lines and adb("shell", f"if test -f {remote}/closed; then echo yes; fi").strip() == b"yes":
            print("Display closed. Guest changes remain in the local overlay.")
            return
        if b"exit=124" not in lines:
            raise SystemExit("Runner ended before the test deadline. Inspect the trace.")
        events = [line.split() for line in lines if line.startswith(b"WP8_CORE_READY ")]
        if (len(events) != 1 or len(events[0]) != 2 or not events[0][1].isdigit()
                or not verify(args.trace, radio=True, strict=args.strict, ready_count=int(events[0][1]))):
            raise SystemExit("Headless radio check failed. Inspect the trace.")
        if args.boot_ui:
            from check_ui import check_ui
            check_ui(args.trace)
        if args.require_oobe:
            from check_provisioning import check
            check(args.trace)
            from check_oobe import check_oobe
            check_oobe(args.trace)
            from check_input import check_input
            check_input(args.trace)
        if args.require_primary:
            from check_primary import check_primary
            check_primary(args.fb)
    finally:
        if viewer and viewer.poll() is None:
            viewer.terminate()
            viewer.wait()
        adb("shell", f"cd {remote} && rm -f engine runner.pid closed status trace fb.raw client.raw snapshot.raw touch && cd / && rmdir {remote}")


if __name__ == "__main__":
    main()
