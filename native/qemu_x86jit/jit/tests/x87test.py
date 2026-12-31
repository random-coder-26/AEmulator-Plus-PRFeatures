#!/usr/bin/env python3
"""x87 differential test: JIT (via qemu-aarch64 harness) vs Unicorn. The FPU state is loaded and dumped with translatable x87
instructions (fldcw / fld m80 ... fxam / fnstsw / fstp m80), so the whole state flows through the data window the harness compares.
usage: x87test.py seed count [modes=64,32] [maxrm=3]"""
import sys, os, random, struct, re
sys.argv, args = sys.argv[:1], sys.argv[1:]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import difftest as D
import capstone
seed = int(args[0]) if args else 1; count = int(args[1]) if len(args) > 1 else 500
modes = [int(x) for x in (args[2] if len(args) > 2 else '64,32').split(',')]
rng = random.Random(seed)
W = D.DATA + D.DOFF
OFF_CW, OFF_INIT, OFF_OP, OFF_ST, OFF_DUMP, OFF_DSW, OFF_DV = 0x00, 0x100, 0x200, 0x300, 0x400, 0x410, 0x500

def f80(sign, exp, mant): return struct.pack('<QH', mant, (sign << 15) | exp)
def rand80():
    k = rng.randrange(20); s = rng.getrandbits(1)
    if k < 6: return f80(s, 0x3fff + rng.randrange(-70, 70), (1 << 63) | rng.getrandbits(63))
    if k == 6: return f80(s, 0, 0)
    if k == 7: return f80(s, 0x7fff, 1 << 63)
    if k == 8: return f80(s, 0x7fff, (3 << 62) | rng.getrandbits(62))          # QNaN
    if k == 9: return f80(s, 0x7fff, (3 << 62) | rng.getrandbits(62))          # (SNaNs are covered by the native fuzz against the hardware)
    if k == 10: return f80(s, 0, rng.getrandbits(63))                          # denormal
    if k == 11: return f80(s, rng.choice([0x7ffe, 1, 0x3ffe, 0x3fff]), (1 << 63) | rng.getrandbits(63))
    if k < 15:
        v = rng.randrange(-70000, 70000); 
        if v == 0: return f80(0, 0, 0)
        m = abs(v); e = m.bit_length() - 1; return f80(v < 0, 0x3fff + e, (m << (63 - e)))
    if k < 17: return f80(s, 0x3fff + rng.randrange(60, 70), (1 << 63) | rng.getrandbits(63))    # near the int64 range
    return f80(s, 0x3fff + rng.randrange(-6, 40), (1 << 63) | (rng.getrandbits(20) << 43))        # few bits: exact ints / ties
def nosnan(b):
    if len(b) == 4:
        v = int.from_bytes(b, 'little')
        if (v & 0x7f800000) == 0x7f800000 and (v & 0x7fffff) and not v & 0x400000: v |= 0x400000
    elif len(b) == 8:
        v = int.from_bytes(b, 'little')
        if (v & 0x7ff0000000000000) == 0x7ff0000000000000 and (v & 0xfffffffffffff) and not v & 0x8000000000000: v |= 0x8000000000000
    else: return b
    return v.to_bytes(len(b), 'little')
def rand_op(n): return nosnan(_rand_op(n))
def _rand_op(n):                                                                 # an m32 / m64 / int operand
    k = rng.randrange(8)
    if n == 4 and k < 5: return struct.pack('<f', rng.choice([0.0, -0.0, 1.0, 0.5, 3.0, 1e30, 1e-40, float('inf'), float('nan')]) if k == 0 else rng.uniform(-1000, 1000) * (10 ** rng.randrange(-5, 6)) if k > 1 else float(rng.randrange(-100, 100)))
    if n == 8 and k < 5: return struct.pack('<d', rng.choice([0.0, -0.0, 1.0, 0.5, 1e300, 5e-324, float('inf'), float('nan')]) if k == 0 else rng.uniform(-1000, 1000) * (10 ** rng.randrange(-20, 21)) if k > 1 else float(rng.randrange(-100, 100)))
    if n == 2: return struct.pack('<h', rng.choice([0, 1, -1, 32767, -32768, rng.randrange(-300, 300)]))
    return rng.getrandbits(8 * n).to_bytes(n, 'little')

def mem(mode, reg, op, off):
    a = W + off
    if mode == 32: return bytes([op, (reg << 3) | 5]) + struct.pack('<I', a)
    return bytes([op, (reg << 3) | 4, 0x25]) + struct.pack('<I', a)
def regf(op, modrm): return bytes([op, modrm])

def gen_insn(mode, depth):
    """returns (bytes, delta) for an instruction that is valid at this stack depth (no underflow / overflow)"""
    while True:
        k = rng.randrange(100); slot = rng.randrange(6); i = rng.randrange(8)
        ld, st = OFF_OP + 16 * slot, OFF_ST + 16 * slot
        if k < 30:                                                               # memory arithmetic / compare
            op, n = rng.choice([(0xD8, 4), (0xDC, 8), (0xDA, 4), (0xDE, 2)]); reg = rng.randrange(8)
            need, d = 1, (-1 if reg == 3 else 0); b = mem(mode, reg, op, ld)
        elif k < 42:                                                             # loads
            op, reg = rng.choice([(0xD9, 0), (0xDD, 0), (0xDB, 5), (0xDF, 0), (0xDB, 0), (0xDF, 5)]); need, d = 0, 1; b = mem(mode, reg, op, ld)
        elif k < 56:                                                             # stores
            op, reg = rng.choice([(0xD9, 2), (0xD9, 3), (0xDD, 2), (0xDD, 3), (0xDB, 7), (0xDB, 2), (0xDB, 3), (0xDF, 2), (0xDF, 3), (0xDF, 7), (0xD9, 7)])
            pop = (op, reg) in [(0xD9, 3), (0xDD, 3), (0xDB, 7), (0xDB, 3), (0xDF, 3), (0xDF, 7)]
            need = 0 if (op, reg) == (0xD9, 7) else 1; d = -1 if pop else 0; b = mem(mode, reg, op, st)
        elif k < 58: need, d = 0, 0; b = mem(mode, 5, 0xD9, OFF_CW)             # fldcw
        elif k < 76:                                                             # register arithmetic
            op = rng.choice([0xD8, 0xD8, 0xDC, 0xDE]); reg = rng.choice([0, 1, 2, 3, 4, 5, 6, 7] if op == 0xD8 else [0, 1, 4, 5, 6, 7])
            need = i + 1; d = -1 if (op == 0xDE or (op == 0xD8 and reg == 3)) else 0; b = regf(op, 0xC0 | (reg << 3) | i)
        elif k < 79: need, d = i + 1, 1; b = regf(0xD9, 0xC0 | i)                # fld sti
        elif k < 82: need, d = i + 1, 0; b = regf(0xD9, 0xC8 | i)                # fxch
        elif k < 85:
            m = rng.choice([0xE0, 0xE1, 0xE4, 0xE5, 0xD0, 0xFA, 0xFC]); need = 0 if m in (0xE5, 0xD0) else 1; d = 0; b = regf(0xD9, m)
        elif k < 88: need, d = 0, 1; b = regf(0xD9, rng.choice([0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE]))
        elif k < 92:
            op = rng.choice([0xDB, 0xDF, 0xDB]); need = i + 1; d = -1 if op == 0xDF else 0; b = regf(op, rng.choice([0xE8, 0xF0]) | i)
        elif k < 94: need, d = 2, -2; b = regf(0xDA, 0xE9)
        elif k < 95: need, d = 2, -2; b = regf(0xDE, 0xD9)
        elif k < 97:
            m = rng.choice([0xD0, 0xD8, 0xE0, 0xE8]); need = i + 1; d = -1 if m in (0xD8, 0xE8) else 0; b = regf(0xDD, m | i)
            if m in (0xD0, 0xD8): need = max(need, 1)
        elif k < 98: need, d = 0, 0; b = regf(0xDF, 0xE0)                         # fnstsw ax
        else: need, d = 0, 0; b = regf(0xDB, 0xE2)                               # fnclex
        if depth >= need and 0 <= depth + d <= 8 and not (d == 1 and depth >= 8): return b, d

def gen(mode):
    data = bytearray(rng.getrandbits(8) for _ in range(D.DLEN)); data = bytearray(len(data))
    rm = rng.randrange(4); cw = 0x37f | (rm << 10) | (3 << 8)
    data[OFF_CW:OFF_CW + 2] = struct.pack('<H', cw)
    code = bytearray(b'\xDB\xE3')                                                # fninit
    code += mem(mode, 5, 0xD9, OFF_CW)                                           # fldcw
    nstack = rng.choice([0, 1, 2, 2, 3, 4, 5, 8, 8])
    for j in range(nstack):
        data[OFF_INIT + 16 * j:OFF_INIT + 16 * j + 10] = rand80(); code += mem(mode, 5, 0xDB, OFF_INIT + 16 * j)
    for s in range(6):
        data[OFF_OP + 16 * s:OFF_OP + 16 * s + 16] = rand_op(8).ljust(8, b'\0') + rand_op(8)[:8]
        if rng.random() < 0.4: data[OFF_OP + 16 * s:OFF_OP + 16 * s + 10] = rand80()
        if rng.random() < 0.5: data[OFF_OP + 16 * s:OFF_OP + 16 * s + 4] = rand_op(4)
        if rng.random() < 0.3: data[OFF_OP + 16 * s:OFF_OP + 16 * s + 2] = rand_op(2)
        b0 = OFF_OP + 16 * s
        data[b0:b0 + 8] = nosnan(bytes(data[b0:b0 + 8])); data[b0:b0 + 4] = nosnan(bytes(data[b0:b0 + 4]))
        m_ = int.from_bytes(data[b0:b0 + 8], 'little'); ex_ = int.from_bytes(data[b0 + 8:b0 + 10], 'little') & 0x7fff      # keep the 80-bit view valid (no unnormals / pseudo-denormals)
        if ex_ not in (0,) and not m_ >> 63: m_ |= 1 << 63
        if ex_ == 0 and m_ >> 63: m_ &= ~(1 << 63)
        if ex_ == 0x7fff and (m_ << 1) & ((1 << 64) - 1): m_ |= 1 << 62               # no signalling NaNs (Unicorn's old softfloat does not quiet them on conversion)
        data[b0:b0 + 8] = m_.to_bytes(8, 'little')
    body = bytearray(); texts = []
    depth = nstack
    for _ in range(rng.choice([1, 1, 2, 2, 3, 4])):
        b, dd = gen_insn(mode, depth); body += b; depth += dd
    code += body
    code += mem(mode, 7, 0xDD, OFF_DUMP) + mem(mode, 7, 0xD9, OFF_DUMP + 2)     # fnstsw / fnstcw
    for i in range(8): code += b'\xD9\xE5' + mem(mode, 7, 0xDD, OFF_DSW + 2 * i) + mem(mode, 7, 0xDB, OFF_DV + 16 * i)
    regs = [rng.getrandbits(64 if mode == 64 else 32) for _ in range(16)]; regs[4] = D.DATA + 0x3000; regs[5] = D.DATA + 0x3000
    if mode == 32: regs[:] = [r & 0xffffffff for r in regs]
    eflags = rng.choice([2, 0x8d7, 0x2, 0x41 | 2])
    return dict(mode=mode, code=bytes(code) + b'\xcc', regs=regs, eflags=eflags, data=bytes(data), xmm=[0] * 16, count=400, sse=False,
                body=bytes(body))

def dis(v):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if v['mode'] == 64 else capstone.CS_MODE_32)
    return '; '.join('%s %s' % (i.mnemonic, i.op_str.replace('0x2000', '[d+')) for i in md.disasm(v['body'], 0))

SWMASK = 0xffff & ~0x007f & ~(1 << 7) & ~(1 << 15)   # exception flags (Unicorn ignores them), C1, ES, B are not compared
def compare(v, e, g):
    out = []
    n = 16 if v['mode'] == 64 else 8
    swm = SWMASK
    if b'\xd9\xe5' in v['body'] and OFF_DUMP is not None: swm_c1 = True   # (loads after an fxam clear C1 on hardware, QEMU keeps it)
    fsq = b'\xd9\xfa' in v['body']
    if fsq: swm &= ~0x4500                                   # fsqrt: C0/C2/C3 are undefined (QEMU sets C2 for a negative operand)
    dis_ = dis(v); efm = D.EF_MASK
    if re.search(r'f(u)?com(p)?i|f(u)?compi', dis_): efm = 0x45                       # fcomi: Unicorn keeps OF/SF/AF, hardware clears them
    for i in range(n):
        if i == 0 and b'\xdf\xe0' in v['body']:                                        # fnstsw ax: exception flags are not compared
            am = ~0x7f & ~0x8080 & (~0x4500 if fsq else ~0)
            if (e['regs'][0] & am) != (g['regs'][0] & am): out.append('rax exp %x got %x' % (e['regs'][0], g['regs'][0]))
            continue
        if e['regs'][i] != g['regs'][i]: out.append('%s exp %x got %x' % (D.R64[i], e['regs'][i], g['regs'][i]))
    if (e['eflags'] & efm) != (g['eflags'] & efm): out.append('eflags exp %x got %x' % (e['eflags'] & efm, g['eflags'] & efm))
    a, b = e['data'], g['data']
    empty = set()
    for i in range(8):
        w = int.from_bytes(a[OFF_DSW + 2 * i:OFF_DSW + 2 * i + 2], 'little')
        if (w >> 8) & 1 and not (w >> 10) & 1 and (w >> 14) & 1: empty.add(i)
    for k in range(0, D.DLEN, 1):
        if a[k] == b[k]: continue
        o = k
        if OFF_DV <= o < OFF_DV + 128 and ((o - OFF_DV) // 16) in empty: continue
        if OFF_DUMP <= o < OFF_DUMP + 2 or OFF_DSW <= o < OFF_DSW + 16:           # status words: compare under the mask
            w = o & ~1; m2 = swm
            if w == OFF_DUMP and b'\xd9\xe5' in v['body']: m2 &= ~0x200
            if OFF_DSW <= w < OFF_DSW + 16 and ((w - OFF_DSW) // 2) in empty: m2 &= ~0x200       # fxam of an empty register: the sign of stale contents
            xw = int.from_bytes(a[w:w + 2], 'little')
            if (xw >> 8) & 1 and not (xw >> 10) & 1 and (xw >> 14) & 1 and b'\xd9\xe5' in v['body']: m2 &= ~0x200   # fxam of an empty register
            ea = int.from_bytes(a[w:w + 2], 'little') & m2; ga = int.from_bytes(b[w:w + 2], 'little') & m2
            if ea == ga: continue
            out.append('sw@%x exp %04x got %04x' % (w, ea, ga)); break
        out.append('data@%x exp %02x got %02x' % (o, a[k], b[k])); break
    return out

def main():
    o = D.Oracle(); bad = skipped = 0; tot = 0
    vecs = []
    for it in range(count):
        v = gen(modes[it % len(modes)]); vecs.append(v)
    exps = [o.run(v) for v in vecs]
    live = [(v, e) for v, e in zip(vecs, exps) if e is not None]; skipped = len(vecs) - len(live)
    got = D.run_harness([v for v, _ in live])
    unsup = 0
    for (v, e), g in zip(live, got):
        tot += 1
        if g['reason'] == 5: unsup += 1; continue
        d = compare(v, e, g)
        if d:
            bad += 1
            if bad <= int(os.environ.get('SHOW', 12)): print('MISMATCH mode%d: %s\n    %s' % (v['mode'], dis(v), ' | '.join(d[:3])))
            if os.environ.get('DETAIL') and bad <= 3:
                print('    cw %s' % v['data'][OFF_CW:OFF_CW+2].hex()); print('    init', [v['data'][OFF_INIT+16*j:OFF_INIT+16*j+10][::-1].hex() for j in range(8)]); print('    ops ', [v['data'][OFF_OP+16*j:OFF_OP+16*j+10][::-1].hex() for j in range(6)])
    print('x87 vectors %d  skipped(oracle) %d  unsupported->TCG %d  mismatches %d  (seed %d)' % (tot, skipped, unsup, bad, seed))
    return 1 if bad else 0
sys.exit(main())
