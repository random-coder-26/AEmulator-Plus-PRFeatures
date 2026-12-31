"""Check the real compositor exchange. This does not certify screen content."""
import re
import sys
from pathlib import Path
from check_ui import check_ui
from check_provisioning import check
from check_input import check_input
from check_oobe import check_oobe


def verify(path):
    check_ui(path)
    check(path)
    check_oobe(path)
    check_input(path)
    log = Path(path).read_text(errors="replace")
    app = re.search(r"started guest process (\d+) \(Programs\\OOBE\\oobe\.exe\)", log, re.I)[1]
    for pattern in (
        rf"P{app} ProcessTlsInformation op=1 index=0 applied=[1-9]\d*/",
        rf"P{app} mapped CompClient\.dll at ",
        rf"P252 ALPC identified P{app} on .*?\\CompositorAlpcPort",
        r"P252 T\d+ D3DKMTCreateSynchronizationObject2\[\w+\] \w+ -> 00000000",
        rf"P{app} compositor section Compositor\{{\w+\}}\.CommonState\.Map size=[1-9]",
    ):
        if not re.search(pattern, log, re.I):
            raise SystemExit("Missing compositor milestone " + pattern)
    print(f"OOBE P{app} opened MobileUI's compositor state. Screen content requires separate verification.")


if __name__ == "__main__":
    verify(sys.argv[1])
