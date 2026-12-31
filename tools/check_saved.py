"""Check RM820 package workers and saved-session startup without loading the full trace."""
import re
import sys
from pathlib import Path


def verify(path, mode):
    workers, binders, xaml = {}, {}, {}
    launched = set()
    boot = start = resumed = coordinator = False
    with Path(path).open(errors="replace") as log:
        for line in log:
            if "WP8 resumed values=" in line:
                resumed = True
            if "guest create" in line and "oobe.exe" in line.lower():
                boot = True
            if mode == "resume" and re.search(r"app child \d+ .*StartHost\.exe\) exited", line, re.I):
                raise SystemExit("StartHost exited")
            if "starthost.exe loader complete" in line.lower():
                start = True
            if "guest create" in line:
                created = re.search(r"-> P(\d+) image=.*?\\(?:InstallerWorker|mdilbinder|XbfGenerator)\.exe ", line, re.I)
                if created:
                    launched.add(created[1])
            if "app child " in line:
                m = re.search(r"app child (\d+) \(.*?\\(InstallerWorker|mdilbinder|XbfGenerator|AppPreInstaller)\.exe\) exited ([0-9a-f]{8})", line, re.I)
                if m:
                    pid, image, status = m.groups()
                    if image.lower() == "apppreinstaller":
                        coordinator = status == "00000000"
                    else:
                        {"installerworker": workers, "mdilbinder": binders, "xbfgenerator": xaml}[image.lower()][pid] = status
            if re.search(r"P252 (unhandled guest exception|stop reason=)|app child 252 \(", line):
                raise SystemExit("MobileUI stopped")
    if mode == "resume":
        if not resumed or not start or boot:
            raise SystemExit("Expected restored state and Start without OOBE")
        print("Resumed to Start without OOBE")
    elif mode == "install":
        print("Installer workers", len(workers), "binder exits", len(binders))
        print("XAML compiler exits", len(xaml))
        if launched != set(workers) | set(binders) | set(xaml):
            raise SystemExit("Incomplete process trace")
        failed = {pid: status for pid, status in {**binders, **xaml}.items() if status != "00000000"}
        if failed or not binders or not xaml:
            raise SystemExit(f"Check compiler results {failed}")
        if not coordinator or len(workers) != 20 or set(workers.values()) != {"00000000"}:
            raise SystemExit("Incomplete package worker run")
        print("20 installer workers and coordinator succeeded. Check final manifests separately.")
    else:
        raise SystemExit("Use install or resume")


if __name__ == "__main__":
    verify(*sys.argv[1:])
