#!/usr/bin/env python3
"""SSE3 / SSSE3 / SSE4.x differential test: JIT (harness under qemu-aarch64) against the host x86-64 CPU. usage: ssetest.py seed count"""
import random, struct, subprocess, sys, tempfile, os, collections
CODE, DATA, DLEN = 0x10000000, 0x20000000 + 0x6000, 256
# (name, prefix, map, opcode, kind)  kind: '' xmm,xmm/m  'i' with imm8  'm' memory only  'x' xmm->r/m  'p' r/m->xmm  'c' crc32
OPS = []
def add(pfx, mp, ops, kind=''):
    for o in ops: OPS.append(('%02x.%d.%02x' % (pfx or 0, mp, o), pfx, mp, o, kind))
add(0x66, 1, list(range(0, 0x0C)) + [0x10, 0x14, 0x15, 0x17, 0x1C, 0x1D, 0x1E, 0x28, 0x29, 0x2B, 0x37] + list(range(0x20, 0x26)) + list(range(0x30, 0x36)) + list(range(0x38, 0x42)))
add(0x66, 1, [0x2A], 'm')
add(0x66, 2, [0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x21, 0x40, 0x41, 0x42, 0x60, 0x61, 0x62, 0x63], 'i')
add(0x66, 2, [0x14, 0x15, 0x16, 0x17], 'x'); add(0x66, 2, [0x20, 0x22], 'p')
add(0xF2, 1, [0xF0, 0xF1], 'c')
add(0xF2, 0, [0x12, 0x7C, 0x7D, 0xD0]); add(0xF3, 0, [0x12, 0x16]); add(0x66, 0, [0x7C, 0x7D, 0xD0])
FLOATOPS = {(2, o) for o in (8, 9, 10, 11, 0x40, 0x41)} | {(0, 0x7C), (0, 0x7D), (0, 0xD0)}
FAULT = os.environ.get('FAULT')
def rand_vec(r, op):
    k = r.random()
    if (op[2], op[3]) in FLOATOPS:
        dbl = (op[2] == 0 and op[1] == 0x66) or (op[2] == 2 and op[3] in (9, 11, 0x41))
        def f(): return r.choice([0.0, -0.0, 0.5, -0.5, 1.5, -2.5, 3.0, float('inf'), float('-inf'), float('nan'), 1e30, r.uniform(-1e6, 1e6), r.uniform(-4, 4)])
        return struct.pack('<2d', f(), f()) if dbl else struct.pack('<4f', f(), f(), f(), f())
    if op[2] == 2 and op[3] >= 0x60 and k < 0.85:
        al = r.choice([b'\0ab', b'\0abcdxyz', b'ab', b'\0\x7f\x80\xffaz']); return bytes(r.choice(al) for _ in range(16))
    if k < 0.3: return bytes(r.choice([0, 1, 0x7f, 0x80, 0xff]) for _ in range(16))
    if k < 0.4: return bytes(16)
    return r.getrandbits(128).to_bytes(16, 'little')
def vector_int(r):
    """cmpxchg8b / cmpxchg16b and jrcxz / jecxz"""
    m32 = r.random() < 0.25
    regs = [r.getrandbits(64) for _ in range(16)]
    data = bytearray(r.getrandbits(8) for _ in range(DLEN))
    pre = (b'\x39\xd0' if m32 else b'\x48\x39\xd0') if r.random() < 0.5 else b''
    if r.random() < 0.5:
        W = 0 if m32 else r.getrandbits(1)
        off = r.choice([0, 16, 32, 48])
        regs[3] = DATA
        code = bytes([0xF0] if r.random() < 0.7 else []) + bytes([0x48] if W else []) + b'\x0f\xc7\x8b' + struct.pack('<i', off)
        half = 8 if W else 4
        if r.random() < 0.5:                                   # make it match
            for reg, at in ((0, off), (2, off + half)):
                v = int.from_bytes(data[at:at + half], 'little')
                regs[reg] = v if W else (regs[reg] & 0xffffffff00000000) | v
        name = 'cmpxchg16b' if W else 'cmpxchg8b'
    else:
        a32 = not m32 and r.random() < 0.4
        regs[1] = r.choice([0, 1 << 32, 5, r.getrandbits(64)])
        code = (b'\x67' if a32 else b'') + b'\xe3\x01\xcc'
        name = 'jrcxz'
    if m32: regs = [x & 0xffffffff for x in regs]
    code = pre + code + b'\xcc'
    hdr = struct.pack('<4I', 32 if m32 else 64, len(code), DLEN, 0) + struct.pack('<16Q', *regs) + struct.pack('<QII', CODE, 0x202 | (r.getrandbits(12) & 0x8d5), 0)
    hdr += b''.join(bytes(r.getrandbits(8) for _ in range(16)) for _ in range(16))
    return name, code, hdr + code + bytes(data)
def vector(r):
    if r.random() < 0.15: return vector_int(r)
    op = r.choice(OPS); name, pfx, mp, o, kind = op
    m32 = r.random() < 0.25
    reg, rm, W = r.randrange(16), r.randrange(16), 0
    mem = kind == 'm' or (kind != 'm' and r.random() < 0.4)
    if (mp, o) in ((2, 0x16), (2, 0x22)) or kind == 'c' or (mp == 2 and o >= 0x60): W = int(r.random() < 0.3)
    if kind in ('p', 'c') and not mem: rm = r.choice([0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15])
    if kind == 'x' and not mem: rm = r.choice([0, 1, 2, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15])
    if kind == 'c' and reg in (3, 4): reg = 8
    if mem: rm = 3                                           # [rbx + disp32]
    if m32:
        W, reg = 0, reg & 7
        rm &= 7
        if kind in ('p', 'c') and not mem and rm == 4: rm = 1
        if kind == 'x' and not mem and rm in (3, 4): rm = 1
        if kind == 'c' and reg in (3, 4): reg = 1
        if kind == 'x' and not mem and rm == 3: rm = 1
    b = bytearray([pfx] if pfx else [])
    if kind == 'c':
        if o == 0xF1 and not W and r.random() < 0.3: b.insert(0, 0x66)
    R, B = reg >> 3, 0 if mem else rm >> 3
    rex = 0x40 | W << 3 | R << 2 | B
    if rex != 0x40 or (kind == 'c' and o == 0xF0 and not mem and not m32): b.append(rex)
    if m32 and kind == 'c' and o == 0xF0 and not mem and rm >= 4: b[-1] = b[-1]; return vector(r)
    b.append(0x0F)
    if mp: b.append(0x38 if mp == 1 else 0x3A)
    b.append(o)
    b.append(((2 if mem else 3) << 6) | (reg & 7) << 3 | (rm & 7))
    if mem: b += struct.pack('<i', 0x100000 if FAULT and r.random() < 0.3 else r.choice([0, 16, 32, 48, 64]))
    if kind in ('i', 'x', 'p'): b.append(r.getrandbits(8))
    pre = (b'\x39\xd0' if m32 else b'\x48\x39\xd0') if r.random() < 0.5 else b''        # cmp rax, rdx: live flags across the instruction
    regs = [r.getrandbits(64) for _ in range(16)]
    for k in (0, 2):
        if r.random() < 0.8: regs[k] = r.randrange(-20, 21) & (0xffffffffffffffff if r.random() < 0.5 else 0xffffffff)
    if m32: regs = [x & 0xffffffff for x in regs]
    regs[3] = DATA
    xmm = [rand_vec(r, op) for _ in range(16)]
    data = b''.join(rand_vec(r, op) for _ in range(DLEN // 16))
    code = pre + bytes(b) + b'\xcc'
    hdr = struct.pack('<4I', 32 if m32 else 64, len(code), DLEN, 0) + struct.pack('<16Q', *regs) + struct.pack('<QII', CODE, 0x202 | (r.getrandbits(12) & 0x8d5), 0) + b''.join(xmm)
    return name, code, hdr + code + data
def main():
    seed, n = int(sys.argv[1]), int(sys.argv[2])
    r = random.Random(seed); vs = [vector(r) for _ in range(n)]
    with tempfile.TemporaryDirectory() as d:
        inp = os.path.join(d, 'in'); open(inp, 'wb').write(b''.join(v[2] for v in vs))
        subprocess.run(['./ssenative', inp, d + '/nat'], check=True)
        subprocess.run(['qemu-aarch64', './harness', inp, d + '/jit'], check=True)
        a, b = open(d + '/nat', 'rb').read(), open(d + '/jit', 'rb').read()
    sz = 128 + 24 + 256 + DLEN
    bad = collections.Counter(); first = {}
    assert len(a) == len(b) == sz * n, (len(a), len(b), sz * n)
    for k, (name, code, _) in enumerate(vs):
        x, y = a[k * sz:(k + 1) * sz], b[k * sz:(k + 1) * sz]
        y = y[:136] + struct.pack('<I', struct.unpack('<I', y[136:140])[0] & 0xcd5) + y[140:]     # IF and bit 1 are not the JIT's
        if x == y: continue
        bad[name] += 1
        if name not in first:
            parts = [('gpr%d' % i, i * 8, 8) for i in range(16)] + [('rip', 128, 8), ('efl', 136, 4), ('reason', 140, 4), ('fault', 144, 8)] + [('xmm%d' % i, 152 + 16 * i, 16) for i in range(16)] + [('data', 408, DLEN)]
            first[name] = code.hex() + ' ' + '; '.join('%s cpu=%s jit=%s' % (p, x[o:o+l].hex(), y[o:o+l].hex()) for p, o, l in parts if x[o:o+l] != y[o:o+l])[:400]
    print('seed %d: %d vectors, %d opcodes, mismatches %d ' % (seed, n, len(OPS), sum(bad.values())))
    for name, c in bad.most_common(): print(' ', name, c, first[name])
main()
