"""Report package registration milestones separately from process startup."""
from pathlib import Path
import re
import sys


def check(path):
    log = Path(path).read_text(errors="replace")
    launch = re.search(r"started guest process (\d+) \(.*?\\PhoneProvisioner\.exe\)", log, re.I)
    if not launch:
        raise SystemExit("Missing PhoneProvisioner startup")
    pid = launch[1]
    rpc = re.findall(r"P(\d+) mapped rpcss\.dll at ", log, re.I)
    if not any(f"P{r} restored query identity P{pid}" in log for r in rpc):
        raise SystemExit("Missing RPCSS client context")
    clients = re.findall(rf"P{pid} mapped pacmanclient\.dll at ", log, re.I)
    if not clients:
        raise SystemExit("Missing package manager client")
    print(f"PhoneProvisioner P{pid} loaded the package manager client {len(clients)} times")
    manifests = set(re.findall(r"opened manifest (\S+\.xml) size=[1-9]\d*", log, re.I))
    print("Distinct package manifests opened", len(manifests))
    if not any(n.lower() == "oobepackman.xml" for n in manifests):
        raise SystemExit("No access to OobePackMan.xml was observed")
    print("OOBE manifest opened. Use check_oobe.py to verify process startup.")


if __name__ == "__main__":
    check(sys.argv[1])
