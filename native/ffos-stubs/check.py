#!/usr/bin/env python3
# Added for AEmulator Plus, 2026-12-28. Checks the stand-ins against a Firefox OS tree (the folder that holds b2g/ and lib/):
#   check.py /path/to/system [libdir-with-the-built-libs]
# 1. every symbol the tree's Gecko closure imports from libmedia.so / libhardware_legacy.so is exported by the stand-ins;
# 2. every symbol the stand-ins import is defined by a library of the tree, and that library is a DT_NEEDED of the stand-in.
import glob, os, subprocess, sys, collections
tree = sys.argv[1]; built = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), '../../app/src/main/assets/engines/ffos-fill')
def readelf(a, p): return subprocess.run(['readelf', '-W'] + a + [p], capture_output=True, text=True).stdout
def syms(p):
    u, d = set(), set()
    for l in readelf(['--dyn-syms'], p).splitlines():
        q = l.split()
        if len(q) >= 8 and q[0].endswith(':'):
            (u if q[6] == 'UND' else d).add(q[7].split('@')[0])
    return u, d
def needed(p): return [l.split('[')[1].rstrip(']') for l in readelf(['-d'], p).splitlines() if 'NEEDED' in l]
libs = {os.path.basename(p): p for p in glob.glob(tree + '/lib/*.so') + glob.glob(tree + '/b2g/*.so')}
S = {n: syms(p) for n, p in libs.items()}
ok = True
roots = [tree + '/b2g/b2g', tree + '/b2g/libxul.so', tree + '/b2g/libmozsandbox.so', tree + '/b2g/liblgpllibs.so', tree + '/b2g/libnss3.so', tree + '/b2g/libmozglue.so']
seen, queue = {}, list(roots)
while queue:
    p = queue.pop()
    if p in seen or not os.path.exists(p): continue
    seen[p] = syms(p)
    for n in needed(p):
        if n in libs: queue.append(libs[n])
# what the Gecko closure imports and nothing in the tree (outside the stand-ins) defines
alldefs = set().union(*[d for u, d in seen.values()])
wanted = {s for u, d in seen.values() for s in u if s not in alldefs and not s.startswith(('replace_', '__cxa', '__gnu', '_Unwind'))}
exports = set()
for name in ('libmedia.so', 'libhardware_legacy.so'):
    exports |= syms(os.path.join(built, name))[1]
lack = sorted(wanted - exports)
print(f'Gecko closure: {len(seen)} files, {len(wanted)} symbols nothing in the tree defines; stand-ins export {len(wanted & exports)} of them, missing {len(lack)}')
for s in lack[:40]: print('   missing', s); ok = False
ok = ok and not lack
# Gecko resolves a table of functions by dlsym at start-up and MOZ_CRASHes when one is missing ("Symbol not found in shared library : X"):
# every such name must be defined by the tree or by the stand-ins
import re
xul = open(tree + '/b2g/libxul.so', 'rb').read()
dl = sorted({m.decode() for m in re.findall(rb'Symbol not found in shared library : ([A-Za-z_0-9]+)', xul)})
alldefs_tree = set().union(*[d for u, d in S.values()])
nodef = [n for n in dl if n not in alldefs_tree and n not in exports]
print(f'dlsym table of libxul: {len(dl)} names, {len(dl) - len(nodef)} defined by the tree or the stand-ins')
for n in nodef: print('   NOT DEFINED (Gecko would MOZ_CRASH):', n); ok = False
for name in ('libmedia.so', 'libhardware_legacy.so'):
    b = os.path.join(built, name); u, d = syms(b); need = set(needed(b)); bad = 0
    for s in sorted(u):
        owners = [n for n in S if s in S[n][1]]
        if not owners: print(f'   {name} imports {s}: defined nowhere in the tree'); bad += 1
        elif not any(n in need for n in owners): print(f'   {name} imports {s}: defined by {owners[0]}, not in its DT_NEEDED'); bad += 1
    print(f'{name}: {len(u)} imports, {bad} unresolvable; DT_NEEDED: {", ".join(sorted(need))}')
    ok = ok and not bad
print('OK' if ok else 'PROBLEMS'); sys.exit(0 if ok else 1)
