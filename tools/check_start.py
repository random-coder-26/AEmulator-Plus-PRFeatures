"""Validate guest OOBE handoff and Start navigation in a full or filtered device trace."""
import re
import sys
from pathlib import Path


def verify(path, settings=False):
    # Keep only the lifecycle records and touch input even on very long boots.
    with Path(path).open(errors="replace") as file:
        lines = [line for line in file if any(k in line for k in
                 ("loader complete", "app child ", "guest create ", "TouchClass delivered",
                  "open shared", "unhandled guest exception", "stop reason="))]
    trace = "".join(lines)
    def require(pattern, pos=0):
        found = re.compile(pattern, re.I).search(trace, pos)
        if not found:
            raise SystemExit("Missing " + pattern)
        return found
    setup = require(r"guest create P\d+ -> P(\d+) image=PROGRAMS\\OOBE\\oobe\.exe")
    done = require(rf"app child {setup[1]} \(PROGRAMS\\OOBE\\oobe\.exe\) exited 00000000",setup.end())
    host = require(r"P(\d+) PROGRAMS\\Start\\StartHost\.exe loader complete",done.end())
    surface = require(rf"P{host[1]} open shared device=",host.end())
    if re.search(rf"app child (?:252|{host[1]}) \(|P(?:252|{host[1]}) (?:unhandled guest exception|stop reason=)", trace):
        raise SystemExit("Shell process failed")
    contact = None
    left = up = False
    for phase,x,y in re.findall(r"TouchClass delivered \d+ ([DMU]) (\d+) (\d+)",trace[surface.end():]):
        x,y = int(x),int(y)
        if phase == "D":
            contact = (x,y)
        elif phase == "U" and contact:
            left |= contact[0]-x>300
            up |= left and contact[1]-y>300
            contact = None
    if not up:
        raise SystemExit("Missing Start swipe and app list scroll")
    print(f"Setup P{setup[1]} exited normally. StartHost P{host[1]} opened the compositor and the guest received both gestures.")
    if settings:
        launch = require(r"guest create P\d+ -> P(\d+) image=Programs\\Settings\\SettingsUI\.exe",surface.end())
        pid = launch[1]
        loaded = require(rf"P{pid} Programs\\Settings\\SettingsUI\.exe loader complete",launch.end())
        require(rf"P{pid} open shared device=",loaded.end())
        if re.search(rf"app child {pid} \(|P{pid} (?:unhandled guest exception|stop reason=)",trace[launch.end():]):
            raise SystemExit("Settings exited or failed during capture")
        print(f"SettingsUI P{pid} loaded and opened a shared surface.")
    print("Inspect the corresponding primary captures for visual results.")


if __name__ == "__main__":
    verify(sys.argv[1], "--settings" in sys.argv[2:])
