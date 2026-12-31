"""Build and run the WP8 native checks on one connected ARM64 Android device."""
import os
from pathlib import Path
import secrets
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / "native/wp8nt"


def main():
    zig = os.environ.get("ZIG", "zig")
    remote = "/data/local/tmp/wp8-native-" + secrets.token_hex(8)
    tests = sorted(ROOT.glob("*_test.c"))
    if not tests:
        raise SystemExit("No tests found")

    def adb(*args):
        subprocess.run(["adb", *args], check=True, timeout=60)

    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "check"
        adb("shell", "mkdir " + remote)
        try:
            for src in tests:
                subprocess.run([zig, "cc", "-target", "aarch64-linux-musl", "-static", "-fPIE",
                                "-pie", "-O2", "-UNDEBUG", "-s", str(src), "-o", str(out)], check=True)
                adb("push", str(out), remote + "/check")
                adb("shell", f"cd {remote} && chmod 700 check && ./check")
                print(src.stem, "PASS", flush=True)
        finally:
            adb("shell", f"cd {remote} && rm -f check && cd / && rmdir {remote}")
    print(len(tests), "native checks passed")


if __name__ == "__main__":
    main()
