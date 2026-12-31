"""Check the headless RPC milestone in a WP8_STATUS=1 native trace."""
from pathlib import Path
import re
import sys

def verify(path, power=False, devices=False, core=False, radio=False, strict=False, ready_count=None, transport=False, callbacks=False, endpoints=False, multimedia=False):
    strict = strict or multimedia
    endpoints = endpoints or multimedia
    callbacks = callbacks or endpoints
    transport = transport or callbacks
    radio = radio or strict or transport
    log = Path(path).read_text(errors="replace")
    markers = ["SCM reported registry initialization complete",
               "ALPC server port \\RPC Control\\actkernel ",
               "ALPC server port \\RPC Control\\epmapper ",
               "ALPC server port \\RPC Control\\samss lpc "]
    missing = [m for m in markers if m not in log]
    errors = re.findall(r"unhandled guest exception \w+|NtRaiseHardError\[|WP8: [^\n]{0,100}|fault \d+ at [^\n]{0,80}|P(?:4|12|20|28) unimplemented NT request: Nt\w+|P\d+ stop reason=[^\n]{0,60}", log)
    rpc = set(re.findall(r"P(\d+) mapped rpcss.dll at \w+ status=(?:0|40000003)\b", log))
    ep = set(re.findall(r"P(\d+) mapped rpcepmap.dll at \w+ status=(?:0|40000003)\b", log))
    exited = set(re.findall(r"guest child (\d+) exited", log))
    states = {}
    for pid, ident, state, code in re.findall(
            r"SCM status P(\d+) instance ([0-9a-f]{32}) type \w+ state (\d+) win32 (\d+)", log):
        states[pid, ident] = (state, code)
    running = {p: sum(k == p and v == ("4","0") for (k,_),v in states.items())
               for p in rpc - exited}
    print(path, "running RPC instances by PID", running, "missing", missing, "errors", errors[:5])
    if endpoints:
        owners=set(re.findall(r"P(\d+) RPC UUID node initialized", log))
        for pid in ["60","76"]:
            codes=re.findall(r"P"+pid+r" AFD ioctl=([0-9a-f]+) ", log)
            if ("P"+pid+" AFD TCP endpoint " not in log or codes.count("1207b")<2
                    or "12047" not in codes or "P"+pid+" offline AFD transport option=" not in log):
                print("missing offline Winsock setup",pid)
                return False
        if not owners & ep or owners-ep:
            print("missing or unexpected UUID node owner",owners)
            return False
    if callbacks:
        # A delivered update must wake the worker via firmware NtContinue.
        pos = 0
        for step in [r"P44 WNF temporary subscribe mask=5 active=1 status=00000000",
                     r"P44 T1 alertable delay ",
                     r"P44 WNF temporary delivered stamp=\d+ size=4",
                     r"P44 T1 guest APC dispatched",
                     r"P44 T1 guest APC resumed status=000000c0",
                     r"P44 T1 NtWaitForWorkViaWorkerFactory\["]:
            match = re.compile(step).search(log, pos)
            if not match:
                print("missing WinInit callback step", step)
                return False
            pos = match.end()
    if transport:
        # Verify the actual request and reply, not just successful allocation.
        patterns = [
            r"P52 ALPC NtAlpcCreatePortSection port=[0-9a-f]+ status=00000000",
            r"P52 ALPC NtAlpcCreateSectionView port=[0-9a-f]+ status=00000000",
            r"P60 ALPC received view from P52 bytes=14744\b",
            r"ALPC receive on \\RPC Control\\lsapolicylookup: type 1 id (\d+) len \d+ from P52",
            r"P60 ALPC NtAlpcDeleteSectionView port=[0-9a-f]+ status=00000000",
            r"ALPC send on \\RPC Control\\lsapolicylookup: reply id ID\b",
            r"ALPC receive on \\RPC Control\\lsapolicylookup: type 2 id ID len \d+ from P60",
        ]
        pos = 0
        request = ""
        for pattern in patterns:
            match = re.compile(pattern.replace("ID", request)).search(log, pos)
            if not match:
                print("missing large LSA exchange step", pattern)
                return False
            if match.groups():
                request = match[1]
            pos = match.end()
        if not re.search(r"P\d+ power source PoAc\b", log):
            print("missing external power query")
            return False
    if devices or radio:
        clients = set(re.findall(r"P(\d+) CM notification \d+ mask=5", log))
        ril = set(re.findall(r"started guest process (\d+) \(RILAdaptationService\.exe\)", log))
        oma = set(re.findall(r"P(\d+) mapped omadmdyncredssvc\.dll at", log))
        active = {p for (p,_),v in states.items() if v == ("4","0")} - exited
        if multimedia:
            builders=set(re.findall(r"P(\d+) mapped audioendpointbuilder\.dll at \w+ status=(?:0|40000003)\b",log,re.I))
            schedulers=set(re.findall(r"P(\d+) mapped mmcss\.dll at \w+ status=(?:0|40000003)\b",log,re.I))
            events=set(re.findall(r"P(\d+) T\d+ signaled MMCSSSTATUSEVENT\b",log))
            named=set(re.findall(r"P(\d+) registry name bytes=\d+ capacity=\d+",log))
            if not (builders & named & active and schedulers & events & active and
                    "ALPC server port \\MmcssApiPort " in log):
                print("missing active Audio Endpoint Builder or multimedia scheduler")
                return False
        if radio:
            attached = set(re.findall(r"P(\d+) attached guest modem mux",log))
            delivered = re.findall(r"P(\d+) WNF delivered interface arrival",log)
            if not any(delivered.count(pid)>=2 for pid in attached & ril & clients & active):
                print("missing active RIL process with mux and queue notifications")
                return False
            if "offline QMI service=2 message=20 result=0" not in log:
                print("missing QMI device capabilities response")
                return False
        if devices and not (ril & clients & active and oma & clients & active):
            print("missing active radio or OMA service with a notification subscription")
            return False
    if core or radio:
        for marker in ["P52 T0 signaled SC_AUTOSTARTCOMPLETE", "P52 T0 signaled SECURITY_SERVICES_STARTED",
                       "P44 T0 signaled UMSSERVICESSTARTED", "P44 main wait objects=1",
                       "P60 T0 exited 00000000", "P52 T0 exited 00000000", "LSA delivered "]:
            if marker not in log:
                print("missing", marker)
                return False
        if not re.search(r"P60 T\d+ signaled \\?SAM_SERVICE_STARTED\b",log):
            print("missing SAM signal")
            return False
        reports = re.findall(r"WP8 core ready failed_children=(\d+)", log)
        if len(reports) != 1:
            print("expected one readiness report", reports)
            return False
        if ready_count is not None and int(reports[0]) != ready_count:
            print("Readiness mismatch", reports[0], ready_count)
            return False
        failures = re.findall(r"guest child (\d+) exited (?!00000000)[0-9a-f]{8}", log)
        print("Unsuccessful guest children", failures)
        if strict and (int(reports[0]) or failures):
            print("Degraded service startup")
            return False
    if power or devices or core or radio:
        umpo = set(re.findall(r"P(\d+) mapped umpo.dll at \w+ status=(?:0|40000003)\b", log))
        if not any(running[p] >= 2 for p in umpo & running.keys() - ep):
            print("missing Power and DCOM running together")
            return False
    return (not missing and not errors and any(running[p] >= 2 for p in ep & running.keys())
            and any(running[p] for p in running.keys() - ep))

if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--multimedia", action="store_true", help="require strict endpoints, Audio Endpoint Builder and MMCSS")
    parser.add_argument("--endpoints", action="store_true", help="verify RM820 offline socket setup and RPC UUID initialization")
    parser.add_argument("--callbacks", action="store_true", help="verify the WinInit worker wakes and returns to its pool")
    parser.add_argument("--transport", action="store_true", help="check the RM820 large LSA exchange and power query")
    parser.add_argument("--strict", action="store_true", help="require radio and reject any failed child")
    parser.add_argument("--power", action="store_true")
    parser.add_argument("--radio", action="store_true")
    parser.add_argument("--core", action="store_true")
    parser.add_argument("--devices", action="store_true")
    parser.add_argument("logs", nargs="+")
    args = parser.parse_args()
    sys.exit(not all([verify(p, args.power, args.devices, args.core, args.radio, args.strict, transport=args.transport, callbacks=args.callbacks, endpoints=args.endpoints, multimedia=args.multimedia) for p in args.logs]))
