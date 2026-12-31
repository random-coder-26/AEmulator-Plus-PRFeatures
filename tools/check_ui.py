"""Verify ordered shell startup milestones in an RM820 --boot-ui trace."""
from pathlib import Path
import re
import sys


def check_ui(path):
    log = Path(path).read_text(errors="replace")
    svc = re.search(r"P(\d+) mapped launchapplicationsvc\.dll at ", log, re.I)
    if not svc or "MobileUI BaseSrv CreateProcess" in log or "OOBE BaseSrv CreateProcess" in log:
        raise SystemExit("Expected guest LaunchApplicationSvc and no host bootstrap")
    parent = svc[1]
    steps = [
        rf"P{parent} T\d+ NtCreateUserProcess\[",
        rf"guest create P{parent} -> P252 image=Windows\\system32\\mobileui\.exe ",
        rf"CSRSS duplicated P{parent} handle \w+ \(pid 252\)",
        rf"P{parent} T\d+ NtResumeThread\[",
        r"started guest process 252 \(MobileUI\.exe\)",
        r"P252 MobileUI connected to ApiPort",
        r"P252 MobileUI mapped CSR section",
        r"P252 mapped UIXRender\.dll at \w+ status=(?:0|40000003)\b",
        r"P252 mapped CompServer\.dll at \w+ status=(?:0|40000003)\b",
        r"P252 MobileUI loader complete entry=0101445d",
        r"P252 T0 RegisterSessionProcess\[1008\] 00000000 -> 00000001",
        r"P252 T0 D3DKMTSetProcessSchedulingPriorityClass\[105a\] ffffffff -> 00000000",
        r"P252 T\d+ RegisterSessionWorkerThread\[1009\] 00000000 -> 00000001",
    ]
    pos = 0
    for step in steps:
        match = re.compile(step, re.I).search(log, pos)
        if not match:
            raise SystemExit("Missing MobileUI milestone: " + step)
        pos = match.end()
    if re.search(r"app child 252 \(|P252 (?:unhandled guest exception|stop reason=)", log) or "WP8 core ready failed_children=0" not in log:
        raise SystemExit("MobileUI exited or core startup failed")
    if log.count("started guest process 252 ") != 1:
        raise SystemExit("Unexpected MobileUI launch count")
    print("MobileUI loader, session and worker registration passed")


if __name__ == "__main__":
    check_ui(sys.argv[1])
