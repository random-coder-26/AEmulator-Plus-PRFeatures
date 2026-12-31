"""Check the RM820 guest input pipeline in a full trace or checkpoint excerpt."""
from pathlib import Path
import re
import sys


def check_input(path):
    log = Path(path).read_text(errors="replace")

    def require(pattern, pos=0):
        match = re.compile(pattern, re.I).search(log, pos)
        if not match:
            raise SystemExit("Missing input milestone " + pattern)
        return match

    service = require(r"P(\d+) mapped InputService\.dll at ").group(1)
    navigation = require(r"P(\d+) mapped coreuinavigationservice\.dll at ").group(1)
    probe = require(rf"P{service} topology 4 len 0 status=c0000004")
    require(rf"P{service} topology 4 len 4c status=00000000", probe.end())
    for name, size in (("TouchClass0", 140), ("PointerClass0", 120), ("WPKeyboardClass", 120)):
        opened = require(rf"input opened \\Device\\{name} handle=")
        require(rf"input pending \\Device\\{name} bytes={size} event=", opened.end())

    app = require(r"started guest process (\d+) \(Programs\\OOBE\\oobe\.exe\)").group(1)
    for endpoint, server in ((r"System\TouchInputRouter", "252"),
                             ("TextInputServer", service),
                             (r"System\NavigationServer_WindowManager", navigation)):
        lookup = require(rf'CoreUIRegistrar P{app} id=\d+ str="{re.escape(endpoint)}"')
        request = require(rf"ALPC connection request (\d+) from P{app} on "
                          rf"(?:\\BaseNamedObjects|\\Sessions\\0\\AppContainerNamedObjects\\S-[0-9-]+)\\\[CoreUI\]-PID\(({server})\)", lookup.end())
        require(rf"ALPC accepted connection {request[1]} from P{app} ->", request.end())
        print(f"OOBE P{app} connected to {endpoint} on P{request[2]}")


if __name__ == "__main__":
    check_input(sys.argv[1])
