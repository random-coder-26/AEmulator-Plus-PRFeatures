#!/usr/bin/env python3
"""AEmulator Plus addition, 2026-12-30. GPL-3.0.
stubs.py <imports> <bionic> <api> <outdir> "<libs>": stand-in libraries to link against (they are not shipped).
libc / libm / libdl imports must be listed in bionic's *.map.txt for 32-bit ARM at <api>, with the version tag found
there; anything else must belong to one of the named NDK libraries. An import that nobody exports fails the build
(on the phone it would be a dlopen error: the feature silently missing)."""
import re, sys

imports_file, bionic, api, out, libs = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5].split()
ARCHES = {"arm", "arm64", "x86", "x86_64", "riscv64"}


def available(tags):
    words = tags.split()
    named = ARCHES & set(words)
    if named and "arm" not in named:
        return False
    if "platform-only" in words or ("future" in words):
        return False
    level = {}
    for w in words:
        m = re.match(r"(introduced|introduced-arm)=(\w+)$", w)
        if m:
            level[m.group(1)] = int(m.group(2)) if m.group(2).isdigit() else 999
    # "versioned=N": the versioned symbol an app links against exists from API N only (__aeabi_mem*: see aeabi.c)
    versioned = [int(w[10:]) for w in words if w.startswith("versioned=") and w[10:].isdigit()]
    if versioned and versioned[0] > api:
        return False
    return level.get("introduced-arm", level.get("introduced", 0)) <= api


def exports(path):
    found, version, ok = {}, None, True
    for line in open(path):
        code, _, tags = line.partition("#")
        code = code.strip()
        m = re.match(r"(\w+)\s*\{$", code)
        if m:
            version = m.group(1)
            ok = available(tags) and "PRIVATE" not in version and "PLATFORM" not in version
        elif code.endswith(";") and re.match(r"\w+;$", code) and version and ok and available(tags):
            found[code[:-1]] = version
    return found


bionic_libs = {
    "c": exports(bionic + "/libc/libc.map.txt"),
    "m": exports(bionic + "/libm/libm.map.txt"),
    "dl": exports(bionic + "/libdl/libdl.map.txt"),
}
prefixes = {"EGL": "egl", "GLESv3": "gl", "log": "__android_log_", "nativewindow": "AHardwareBuffer_", "android": "ANativeWindow_"}
picked, bad = {n: [] for n in libs}, []
for sym in open(imports_file).read().split():
    # dl first: libc.map.txt and libdl.map.txt overlap for a few loader symbols
    for n in sorted(libs, key=lambda n: n != "dl"):
        if sym in bionic_libs.get(n, {}) or (n in prefixes and sym.startswith(prefixes[n])):
            picked[n].append(sym)
            break
    else:
        bad.append(sym)
if bad:
    sys.exit("error: not exported by %s for 32-bit ARM at API %d: %s" % (" ".join(libs), api, " ".join(bad)))
for n in libs:
    with open("%s/%s.c" % (out, n), "w") as f:
        f.write("".join("void %s(void) {}\n" % s for s in picked[n]))
    if n in bionic_libs:
        versions = {}
        for s in picked[n]:
            versions.setdefault(bionic_libs[n][s], []).append(s)
        with open("%s/%s.map" % (out, n), "w") as f:
            for v in sorted(versions, key=lambda v: (v != "LIBC", v)):
                f.write("%s { global: %s };\n" % (v, "".join(s + "; " for s in versions[v])))
print("imports checked against bionic (arm, API %d): %d" % (api, sum(map(len, picked.values()))))
