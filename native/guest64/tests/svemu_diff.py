#!/usr/bin/env python3
"""Differential test of svemu.h: every SVE word of the given ELF files (default: none, give libc.so / linker64 from the guest),
plus random mutations of their register / size / predicate fields, each from several random machine states, run natively by qemu's
SVE model and through the emulator on a CPU without SVE. Prints the number of words that agree and lists any that do not.
  needs: qemu-user, python3 capstone, zig (python3 -m ziglang)
  python3 svemu_diff.py libc.so linker64 [seeds=6]
"""
import struct, subprocess, sys, random, collections, os, tempfile
from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
here = os.path.dirname(os.path.abspath(__file__)); md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
def dis(v):
    r = list(md.disasm(v.to_bytes(4, 'little'), 0)); return (r[0].mnemonic, r[0].op_str) if r else ('?', '')
def words(path):
    d = open(path, 'rb').read(); out = set(); shoff = struct.unpack_from('<Q', d, 0x28)[0]; es, n, _ = struct.unpack_from('<HHH', d, 0x3a)
    for i in range(n):
        s = struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * es)
        if s[2] & 4:
            for p in range(0, s[5], 4):
                v = int.from_bytes(d[s[4] + p:s[4] + p + 4], 'little')
                if (v >> 25) & 15 == 2: out.add(v)
    return out
def ptr(w): return ((w >> 5) & 31, (w >> 16) & 31) if (w >> 24) in (0xa4, 0xa5, 0xe4, 0xe5, 0x84, 0x85, 0xc4, 0xc5) else (-1, -1)
def run(binp, ws, seeds):
    inp = ''.join('%08x %d %d %d\n' % ((w, s) + ptr(w)) for w in ws for s in seeds); o = {}
    for mode, cpu in (('native', 'max,sve128=on'), ('emu', 'neoverse-n1')):
        o[mode] = [l.split() for l in subprocess.run(['qemu-aarch64', '-cpu', cpu, binp, mode], input=inp, capture_output=True, text=True).stdout.splitlines()]
    return o
def main():
    files = [a for a in sys.argv[1:] if not a.isdigit()]; seeds = range(1, (int(sys.argv[-1]) if sys.argv[-1].isdigit() else 6) + 1)
    binp = os.path.join(tempfile.mkdtemp(), 'svediff')
    subprocess.check_call([sys.executable, '-m', 'ziglang', 'cc', '--target=aarch64-linux-musl', '-O2', '-static', '-o', binp, os.path.join(here, 'svemu_diff.c')])
    W = set()
    for f in files: W |= words(f)
    random.seed(1); base = list(W)
    for w in base:
        for _ in range(8):
            a, l = random.choice([(0, 5), (5, 5), (16, 5), (10, 3), (22, 2), (16, 4), (13, 3), (10, 6), (21, 3), (23, 3)]); m = ((1 << l) - 1) << a
            W.add((w & ~m) | (random.getrandbits(l) << a))
    W = sorted(w for w in W if not any(t in dis(w)[1] for t in ('x30', 'w30')))
    o = run(binp, W, seeds); res = collections.defaultdict(set)
    for a, b in zip(o['native'], o['emu']):
        w = int(a[0], 16)
        if a[2] == 'OK' and b[2] == 'OK': res['match' if a[3:9] == b[3:9] else 'MISMATCH'].add(w)
        elif a[2] == 'OK': res['not emulated'].add(w)
        elif b[2] == 'OK': res['EMULATED BUT INVALID'].add(w)
    print(len(W), 'words;', {k: len(v) for k, v in res.items()})
    for k in ('MISMATCH', 'EMULATED BUT INVALID'):
        for w in sorted(res[k])[:30]: print(k, '%08x' % w, *dis(w))
    miss = collections.Counter(dis(w)[0] for w in res['not emulated']); print('not emulated (mnemonic: words):', miss.most_common(25))
    sys.exit(1 if res['MISMATCH'] or res['EMULATED BUT INVALID'] else 0)
main()
