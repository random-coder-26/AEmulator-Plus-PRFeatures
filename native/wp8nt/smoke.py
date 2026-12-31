"""Device regression for the RM820 sparse fixture. No APK install or root."""
import argparse
from pathlib import Path
import secrets
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="output from tools/wp8_nt.py")
    parser.add_argument("--runner", type=Path, default=Path(__file__).resolve().parents[2] /
                        "app/src/main/jniLibs/arm64-v8a/libwp8nt.so")
    args = parser.parse_args()
    remote = "/data/local/tmp/wp8-" + secrets.token_hex(8)

    def shell(command, expected=0):
        proc = subprocess.run(["adb", "shell", command], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        if expected is not None and proc.returncode != expected:
            raise RuntimeError(proc.stdout)
        return proc.stdout

    blocks = args.directory / "blocks.bin"
    prepare = [f"cd {remote}", "chmod 700 libwp8nt.so", ": > phone.raw"]
    offset = 0
    for line in (args.directory / "blocks.txt").read_text().splitlines():
        first, count = map(int, line.split())
        if not (0 <= first < 8388608 and 0 < count <= 65536):
            raise ValueError("bad fixture extent")
        prepare.append(f"dd if=blocks.bin of=phone.raw bs=16384 skip={offset} "
                       f"seek={first} count={count} conv=notrunc 2>/dev/null")
        offset += count
    if not offset or blocks.stat().st_size != offset * 16384:
        raise ValueError("fixture length mismatch")

    shell("mkdir " + remote)
    try:
        subprocess.run(["adb", "push", args.runner, remote + "/libwp8nt.so"], check=True)
        subprocess.run(["adb", "push", blocks, remote + "/"], check=True)
        shell(" && ".join(prepare))
        run = f"cd {remote} && ./libwp8nt.so --disk "
        shell(run + "libwp8nt.so", 2)
        run += "phone.raw"
        probe = shell(run + " --test")
        if not all(item in probe for item in ("bound 186 imports", "NTDLL Thumb/TEB/SVC OK",
                                              "guest ACL allow and deny OK")):
            raise RuntimeError(probe)
        worker = shell(run + " --worker-test")
        if "worker callback OK" not in worker or "T1 NtWaitForWorkViaWorkerFactory" not in worker:
            raise RuntimeError(worker)
        print("Thumb, import, TEB, guest ACL and TpSimpleTryPost tests passed.")
        for _ in range(5):
            # The stop after the InitShutdown pipe is not known until a device run shows it.
            trace = shell(run, None)
            known = {line.split()[1].lower() for line in trace.split("ALPC key=")[0].splitlines()
                     if line.startswith("SEC_IMAGE ")}
            if known != {"ntdll.dll", "combase.dll", "rpcrt4.dll", "kernelbase.dll",
                         "sechost.dll", "msvcrt.dll", "mincoredload.dll", "kernel32legacy.dll"}:
                raise RuntimeError("unexpected KnownDLLs " + str(known) + "\n" + trace)
            if trace.count("unimplemented NT request:") > 1 or "session SMSS exited 00000000" not in trace:
                raise RuntimeError("unexpected guest stop or session status\n" + trace)
            pos = 0
            for milestone in ("SMSS critical=1", "NtCreateWorkerFactory[", "worker 1 TEB=",
                              "ALPC port", "T1 NtWaitForWorkViaWorkerFactory", "NtCreateUserProcess[",
                              "bootprep.exe mapped", "profile write 65536 bytes",
                              "session now has 22 Data entries", "BootPrep finished 00000000",
                              "NtInitializeRegistry[", "T1 NtOpenKey", "T1 NtWaitForWorkViaWorkerFactory",
                              "NtMapViewOfSection[", "KnownDllPath", "SEC_IMAGE ", "NtUnmapViewOfSection[",
                              "ALPC key=", "session SMSS inherited section", r"connecting to \SmApiPort",
                              "delivered LPC_CONNECTION_REQUEST", "SMSS accepted ALPC connection",
                              r"query \??\C:\Windows\system32\csrss.exe", "csrss.exe mapped",
                              "mapped CSRSRV.dll", "loader complete", "CSRSS priority=13",
                              r"object \Windows\SharedSection", "mapped basesrv.DLL", "IniFileMapping",
                              "NtEnumerateKey[", r"object \BaseNamedObjects",
                              r"object \Sessions\0\AppContainerNamedObjects",
                              r"directory \BaseNamedObjects associated with session 0",
                              "mapped minsrv.DLL", "mapped locale.nls", "mapped conkbd.DLL",
                              "NtFlushInstructionCache[", r"object \Device\ConDrv\Broker",
                              r"ALPC port \Windows\ApiPort", r"LPC port \Windows\SbApiPort",
                              "CSRSS connecting to SMSS", "SMSS accepted ALPC connection",
                              "CSRSS initial thread exited, API and SB listeners waiting",
                              r"LPC connect \Windows\SbApiPort", "NtCompleteConnectPort[",
                              "SMSS signaled subsystem ready", "wininit.exe (wininit.exe)",
                              "transfer WinInit handle 810", "transfer WinInit handle 814",
                              "delivered SB message type 1", "NtResumeThread[50] 00000824",
                              "wininit.exe mapped", "WinInit connection delivered to CSRSS",
                              "API accept 1", "WinInit mapped CSRSS shared section", "mapped profapi.dll",
                              "loader complete", "WinInit thread critical=1", r"object \BaseNamedObjects",
                              r"ALPC port \RPC Control\WMsgKRpc", "WNF subscribed",
                              "WinInit connecting to SMSS", "SMSS accepted ALPC connection",
                              "SM access check client=44 requested=1 remaining=0",
                              r"object System\CurrentControlSet\Services\Rpc\Linkage",
                              "NtCreateNamedPipeFile[", r"object \??\PIPE\InitShutdown",
                              "pipe INITSHUTDOWN instance 0 created type="):
                pos = trace.find(milestone, pos)
                if pos < 0:
                    raise RuntimeError("missing " + milestone + "\n" + trace)
                pos += len(milestone)
        if "unimplemented NT request: NtCreateNamedPipeFile" in trace:
            raise RuntimeError("named pipe creation still unsupported\n" + trace)
        stops = [line for line in trace.splitlines() if "unimplemented NT request:" in line]
        print(trace)
        print("Five runs created the WinInit InitShutdown named pipe.")
        print("Next stop:", stops[0] if stops else "none (guest is waiting or exited)")
    finally:
        shell("rm -rf " + remote)


if __name__ == "__main__":
    main()
