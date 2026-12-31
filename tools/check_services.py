"""Check an RM820 checkpoint 20 trace for service DLL loading and host exits."""
from pathlib import Path
import re
import sys

def verify(path):
    log = Path(path).read_text(errors="replace")
    markers = [
        "SCM opened sender 68 ", "SCM opened sender 76 ",
        "P68 mapped omadmdyncredssvc.dll", "P76 mapped qcremoteatsrvc8960.dll",
        "P52 T0 NtInitializeRegistry[",
        "guest child 68 exited 00000000", "guest child 76 exited 00000000",
    ]
    missing = [m for m in markers if m not in log]
    failures = re.findall(r"WP8: .*|fault [0-9]+ at .*|P52 T\d+ NtTerminateProcess.*|P\d+ stop reason=.*", log)
    print(path, "missing", missing, "failures", failures)
    return not missing and not failures

if __name__ == "__main__":
    if len(sys.argv)<2:
        sys.exit("usage: python tools/check_services.py trace.log [more.log ...]")
    sys.exit(not all([verify(p) for p in sys.argv[1:]]))
