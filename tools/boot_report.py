"""Summarize an RM820 WP8_STATUS=1 trace without printing private payloads."""
import argparse
import collections
import json
import re
from pathlib import Path


def summarize(path):
    processes = {}
    states = {}
    kernel_results = collections.Counter()
    failures = collections.Counter()
    milestones = []
    group = None
    ready = None
    faults = []
    dacl_reads = collections.Counter()
    denied_tokens = 0
    contexts = set()
    apc_returns = 0
    timer_calls = 0
    tcp_clients, uuid_owners = set(), set()
    absent, options, drivers = collections.Counter(), collections.Counter(), collections.Counter()
    with Path(path).open(errors="replace") as trace:
        for line in trace:
            match = re.search(r"kernel service 183 class 86 len 20 result ([0-9a-f]{8})",line)
            if match:
                kernel_results[match[1]] += 1
            match = re.search(r"P(\d+) AFD TCP endpoint ",line)
            if match:
                tcp_clients.add(int(match[1]))
            match = re.search(r"P(\d+) RPC UUID node initialized",line)
            if match:
                uuid_owners.add(int(match[1]))
            match = re.search(r"absent virtual device (\\\?\?\\[\w\\]+)",line)
            if match:
                absent[match[1]] += 1
            match = re.search(r"offline AFD transport option=([0-9a-f]+) size=\d+ status=(\w+)",line)
            if match and int(match[2],16):
                options[match[1]] += 1
            match = re.search(r"driver request .*?\\Services\\([\w.-]+)",line)
            if match:
                drivers[match[1]] += 1
            match = re.search(r"P(\d+) returned registry DACL size=(\d+)", line)
            if match:
                dacl_reads[int(match[1])] += 1
            match = re.search(r"P(\d+) ALPC identification context on \\RPC Control\\epmapper", line)
            if match:
                contexts.add(int(match[1]))
            denied_tokens += "identification token restricted" in line
            apc_returns += "P44 T1 guest APC resumed status=000000c0" in line
            timer_calls += "P44 T1 NtSetTimerEx" in line
            match = re.search(r'create suspended [^(]*svchost\.exe \([^)]* -k ([\w.-]+)\)', line, re.I)
            if match:
                group = match[1]
            match = re.search(r'started guest process (\d+) \(([\w.-]+)\)', line)
            if match:
                pid, image = int(match[1]), match[2]
                processes[pid] = {"image":image, "group":group if image.lower()=="svchost.exe" else None,
                                  "exit":None, "policy_requests":0}
                group = None
            match = re.search(r'P(\d+) T\d+ NtSetSystemInformation\[\w+\] 00000086 ', line)
            if match and int(match[1]) in processes:
                processes[int(match[1])]["policy_requests"] += 1
            match = re.search(r'guest child (\d+) exited ([0-9a-f]{8})', line)
            if match and int(match[1]) in processes:
                processes[int(match[1])]["exit"] = match[2]
            match = re.search(r'SCM status P(\d+) instance (\w{32}) type \w+ state (\d+) win32 (\d+)', line)
            if match:
                states[int(match[1]),match[2]]=(int(match[3]),int(match[4]))
            match = re.search(r'unimplemented NT request: (Nt\w+)', line)
            if match:
                failures[match[1]] += 1
            match = re.search(r'P(?:44|52|60) T\d+ signaled (\\?[A-Z_]+)', line)
            if match and match[1] in {"UMSSERVICESSTARTED","SC_AUTOSTARTCOMPLETE",
                                      "SECURITY_SERVICES_STARTED","LSA_SUBSYSTEM_INITIALIZED",
                                      "\\SAM_SERVICE_STARTED"}:
                milestones.append(match[1])
            match = re.search(r'WP8 core ready failed_children=(\d+)',line)
            if match:
                ready = int(match[1])
            match = re.search(r'P(?:4|12|20|28) unimplemented NT request: Nt\w+|P\d+ stop reason=\d+|fault \d+ at|unhandled guest exception \w+|NtRaiseHardError\[|WP8: ',line)
            if match:
                faults.append(match[0])
    for pid, item in processes.items():
        item["running_reports"] = sum(p==pid and status==(4,0) for (p,_),status in states.items())
        item["service_stop_errors"] = [hex(code) for (p,_),(state,code) in states.items()
                                       if p==pid and state==1 and code]
        if item["exit"] is not None:
            item["running_reports"] = 0
    failed = [p for p in processes.values() if p["exit"] not in (None, "00000000")]
    group_failures = collections.Counter(p["group"] or p["image"] for p in failed)
    return {"kernel_dispatch_results":dict(kernel_results),
            "service_stop_errors":sum(len(v["service_stop_errors"]) for v in processes.values()),
            "failed_launches":len(failed), "failed_by_group":dict(group_failures),
            "failed_after_policy_request":sum(bool(p["policy_requests"]) for p in failed),
            "wininit_apc_returns":apc_returns, "wininit_t1_timer_sets":timer_calls,
            "registry_dacl_reads_by_pid":dict(dacl_reads),
            "endpoint_mapper_identification_clients":sorted(contexts),
            "restricted_token_opens":denied_tokens,
            "offline_tcp_clients":sorted(tcp_clients),
            "uuid_initializers":sorted(uuid_owners),
            "absent_devices":dict(absent), "rejected_transport_options":dict(options),
            "driver_requests":dict(drivers),
            "milestones":milestones, "failed_children_at_readiness":ready,
            "last_running_reports":sum(p["running_reports"] for p in processes.values()),
            "processes":processes,"unsupported":dict(failures.most_common()),"faults":faults}


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace")
    args=parser.parse_args()
    print(json.dumps(summarize(args.trace),indent=2))
