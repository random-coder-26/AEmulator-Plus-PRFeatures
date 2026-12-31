"""Verify guest startup separately from a visible setup screen."""
from pathlib import Path
import re
import sys


def check_oobe(path):
    log = Path(path).read_text(errors="replace")
    launch = re.findall(r"started guest process (\d+) \(Programs\\OOBE\\oobe\.exe\)", log, re.I)
    if len(launch) != 1:
        raise SystemExit(f"Expected one OOBE launch, found {len(launch)}")
    pid = launch[0]
    if "OOBE BaseSrv CreateProcess" in log:
        raise SystemExit("Host-launched OOBE is not a guest boot")
    parent = re.search(r"guest create P(\d+) -> P" + pid + r" image=Programs\\OOBE\\oobe\.exe ", log, re.I)
    if not parent:
        raise SystemExit("No guest parent for OOBE")
    transfer = re.search(rf"P{parent[1]} duplicated initial thread P{pid} into P(\d+) handle=(\w+)", log)
    if not transfer:
        raise SystemExit("Missing initial thread transfer to the execution manager")
    if not re.search(rf"P{parent[1]} mapped launchapplicationsvc\.dll at ", log, re.I):
        raise SystemExit("Unexpected guest process creator")
    if not re.search(rf"P{transfer[1]} mapped execmanserver\.dll at ", log, re.I):
        raise SystemExit("Unexpected initial thread recipient")
    steps = [
        rf"P{parent[1]} T\d+ NtCreateUserProcess\[",
        re.escape(parent[0]),
        rf"CSRSS duplicated P{parent[1]} handle \w+ \(pid {pid}\)",
        re.escape(transfer[0]),
        rf"P{transfer[1]} T\d+ NtResumeThread\[\w+\] {int(transfer[2],16):08x} ",
        rf"started guest process {pid} \(Programs\\OOBE\\oobe\.exe\)",
        rf"P{pid} Programs\\OOBE\\oobe\.exe loader complete entry=01001c09",
        rf"P{pid} mapped OobeEng\.dll at \w+ status=(?:0|40000003)\b",
        rf"P{pid} mapped dxgi\.dll at \w+ status=(?:0|40000003)\b",
        rf"P{pid} T0 NtWaitForMultipleObjects\[",
    ]
    pos = 0
    for step in steps:
        match = re.compile(step, re.I).search(log, pos)
        if not match:
            raise SystemExit("Missing RM820 OOBE milestone " + step)
        pos = match.end()
    failure = re.search(
        rf"OOBE (?:launch failed|exited)|P{pid} (?:unhandled guest exception|stop reason=)"
        rf"|P{pid} guest debug [^\r\n]*Splash Markup Error", log, re.I)
    if failure:
        raise SystemExit("OOBE startup failed: " + failure[0])
    if re.search(rf"P{pid} T\d+ NtTerminateProcess\[|app child {pid} \([^\r\n)]*\) exited",log,re.I):
        exit_event = re.search(rf"app child {pid} \(Programs\\OOBE\\oobe\.exe\) exited 00000000",log,re.I)
        if not exit_event or not re.search(r"P\d+ Programs\\Start\\StartHost\.exe loader complete",log[exit_event.end():],re.I):
            raise SystemExit("OOBE terminated without a successful handoff to Start")
        print(f"OOBE P{pid} exited successfully and StartHost loaded")
        return
    print(f"OOBE P{pid} reached a guest wait after loader startup. Visibility unverified.")


if __name__ == "__main__":
    check_oobe(sys.argv[1])
