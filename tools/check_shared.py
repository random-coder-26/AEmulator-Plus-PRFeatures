"""Check the per-process RM820 graphics resource handoff, independently of visibility."""
import re
import sys
from pathlib import Path
from check_compositor import verify


def check_shared(path):
    verify(path)
    log = Path(path).read_text(errors="replace")
    pid = re.search(r"started guest process (\d+) \(Programs\\OOBE\\oobe\.exe\)", log, re.I)[1]
    steps = [
        rf"P{pid} compositor section Compositor\{{\w+\}}\.\w+\.State size=[1-9]",
        rf"P{pid} T\d+ D3DKMTOpenSynchronizationObject\[\w+\] \w+ -> 00000000",
        rf"P{pid} query shared device=\w+ global=([1-9a-f]\w*)",
        rf"P{pid} T\d+ D3DKMTQueryResourceInfo\[\w+\] \w+ -> 00000000",
        rf"P{pid} open shared device=\w+ global=HANDLE\b",
        rf"P{pid} T\d+ D3DKMTOpenResource2?\[\w+\] \w+ -> 00000000",
    ]
    handle = ""
    pos = 0
    for step in steps:
        match = re.compile(step.replace("HANDLE", handle), re.I).search(log, pos)
        if not match:
            raise SystemExit("Missing shared texture milestone " + step)
        if match.groups():
            handle = match[1]
        pos = match.end()
    print(f"OOBE P{pid} opened texture {handle}. Check the saved framebuffer for visible content.")


if __name__ == "__main__":
    check_shared(sys.argv[1])
