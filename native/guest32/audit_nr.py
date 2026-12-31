#!/usr/bin/env python3
"""Checks the native32 sources against the real ARM EABI system call table.

  python3 audit_nr.py <dir with bits/syscall.h of arm-linux-musl> [files...]

1. every NR_<name> in abi_arm.h must equal __NR_<name> of ARM (a few names are spelled differently: ALIASES);
2. in the given sources, a system call written as a bare arm64 number (S3(63, ...), sc(56 /*openat*/, ...), `case 7 /* fsetxattr */:`)
   is reported when the number's comment names a call whose ARM number differs.
Prints the problems and exits 1 if there are any."""
import os, re, sys

# the 32-bit-uid forms are the ones bionic's ARM libc calls (the legacy 16-bit numbers are different calls); statfs is statfs64 on purpose
UID32 = ("getuid getgid geteuid getegid setreuid setregid getgroups setgroups fchown setresuid getresuid setresgid getresgid setuid "
         "setgid setfsuid setfsgid").split()
# numbers the musl header does not name (it only has the 64-bit time forms of these)
KNOWN = {"clock_gettime": 263, "umount": 22}
ALIASES = {**{n: n + "32" for n in UID32}, "statfs": "statfs64", "fstat": "fstat64", "fcntl": "fcntl64", "mmap": "mmap2", "newfstatat": "fstatat64", "uname_": "uname", "sysinfo_": "sysinfo",
           "lchown32": "lchown32", "chown32": "chown32"}


def table(d):
    p = os.path.join(d, "bits", "syscall.h") if os.path.isdir(d) else d
    t = {}
    for m in re.finditer(r"#define\s+__NR_(\w+)\s+(\d+)", open(p).read()):
        t[m.group(1)] = int(m.group(2))
    return t


def main():
    arm = table(sys.argv[1])
    here = os.path.dirname(os.path.abspath(__file__))
    bad = 0
    abi = open(os.path.join(here, "abi_arm.h")).read()
    for m in re.finditer(r"\bNR_(\w+)\s*=\s*(\d+)", abi):
        name, num = m.group(1), int(m.group(2))
        key = ALIASES.get(name, name)
        if key not in arm and key in KNOWN:
            if KNOWN[key] != num:
                print(f"abi_arm.h: NR_{name} = {num} but ARM {key} = {KNOWN[key]}")
                bad += 1
            continue
        if key not in arm:
            # musl's table lacks names newer than its headers (faccessat2 ...): only say so
            print(f"abi_arm.h: NR_{name} = {num}: not in the musl table (check by hand)")
            continue
        if arm[key] != num:
            print(f"abi_arm.h: NR_{name} = {num} but ARM __NR_{key} = {arm[key]}")
            bad += 1
    # kfeat.h names its numbers KF_NR_<call>: check those too, and the S*(<n> /*name*/ ...) probes written beside them
    kp = os.path.join(here, "kfeat.h")
    if os.path.exists(kp):
        for m in re.finditer(r"#define\s+KF_NR_(\w+)\s+(\d+)", open(kp).read()):
            key = ALIASES.get(m.group(1), m.group(1))
            if key in arm and arm[key] != int(m.group(2)):
                print(f"kfeat.h: KF_NR_{m.group(1)} = {m.group(2)} but ARM __NR_{key} = {arm[key]}")
                bad += 1
    pat = re.compile(r"\b(?:S[0-6]|sc|JEQ)\(\s*(\d+)\s*/\*\s*([a-z0-9_]+)\s*\*/|case\s+(\d+)\s*/\*\s*([a-z0-9_]+)\s*\*/\s*:")
    for f in sys.argv[2:]:
        for path in ([f] if os.path.isfile(f) else []):
            for i, line in enumerate(open(path, errors="replace"), 1):
                for m in pat.finditer(line):
                    num = int(m.group(1) or m.group(3)); name = m.group(2) or m.group(4)
                    key = ALIASES.get(name, name)
                    if key in arm and arm[key] != num:
                        print(f"{path}:{i}: {num} /* {name} */ is the arm64 number (ARM: {arm[key]})")
                        bad += 1
    print(f"audit_nr: {bad} problem(s)")
    return 1 if bad else 0


sys.exit(main())
