#!/usr/bin/env python3
"""MMX differential test: random MMX sequences, x86jit (under qemu-aarch64) vs Unicorn. usage: mmxtest.py seed count [modes]
All eight mm registers are loaded from the data page first and stored back at the end, so every lane of every register is compared.
A vector that stops at an untranslated instruction would be skipped silently by difftest.compare, so 'unsupported' must stay 0."""
import sys, random, collections
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import difftest as D

BIN = ['punpcklbw', 'punpcklwd', 'punpckldq', 'packsswb', 'pcmpgtb', 'pcmpgtw', 'pcmpgtd', 'packuswb', 'punpckhbw', 'punpckhwd',
       'punpckhdq', 'packssdw', 'pcmpeqb', 'pcmpeqw', 'pcmpeqd', 'paddq', 'pmullw', 'psubusb', 'psubusw', 'pminub', 'pand',
       'paddusb', 'paddusw', 'pmaxub', 'pandn', 'pavgb', 'pavgw', 'pmulhuw', 'pmulhw', 'psubsb', 'psubsw', 'pminsw', 'por',
       'paddsb', 'paddsw', 'pmaxsw', 'pxor', 'pmuludq', 'pmaddwd', 'psadbw', 'psubb', 'psubw', 'psubd', 'psubq', 'paddb',
       'paddw', 'paddd']
SHREG = ['psrlw', 'psrld', 'psrlq', 'psraw', 'psrad', 'psllw', 'pslld', 'psllq']
SHIMM = ['psrlw', 'psrld', 'psrlq', 'psraw', 'psrad', 'psllw', 'pslld', 'psllq']
NOIMMQ = ('psraq',)

def gen(g, mode):
    r = g.r
    M = lambda: 'mm%d' % r.randrange(8)
    f = r.random()
    if f < 0.50:
        return '%s %s, %s' % (r.choice(BIN), M(), g.mem(8) if r.random() < 0.3 else M())
    if f < 0.62:
        return '%s %s, %s' % (r.choice(SHREG), M(), g.mem(8) if r.random() < 0.3 else M())
    if f < 0.74:
        n = r.choice(SHIMM)
        return '%s %s, %d' % (n, M(), r.choice([0, 1, 2, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 255, r.randrange(256)]))
    if f < 0.80: return 'movd %s, %s' % (M(), g.reg(4)) if r.random() < 0.6 else 'movd %s, %s' % (M(), g.mem(4))
    if f < 0.86: return 'movd %s, %s' % (g.reg(4), M()) if r.random() < 0.6 else 'movd %s, %s' % (g.mem(4), M())
    if f < 0.88 and mode == 64: return 'movq %s, %s' % (M(), g.reg(8))
    if f < 0.90 and mode == 64: return 'movq %s, %s' % (g.reg(8), M())
    if f < 0.95: return 'movq %s, %s' % (M(), g.mem(8) if r.random() < 0.5 else M())
    if f < 0.99: return 'movq %s, %s' % (g.mem(8), M())
    return 'emms'

def make(rng, mode):
    for _ in range(50):
        g = D.Gen(rng, mode)
        lines = ['movq mm%d, qword ptr [0x%x]' % (k, D.DATA + D.DOFF + 8 * k) for k in range(8)]
        for _ in range(rng.choice([1, 2, 3, 5, 8, 12])): lines.append(gen(g, mode))
        lines.append('emms')                       # the stores below re-enter MMX state; this keeps the tag state comparable
        lines += ['movq qword ptr [0x%x], mm%d' % (D.DATA + D.DOFF + 0x3f00 + 8 * k, k) for k in range(8)]
        lines.append('emms')
        code = D.assemble(mode, '; '.join(lines))
        if code is None: continue
        regs = [g.val() for _ in range(16)]
        regs[4] = D.DATA + 0x8000 + rng.randrange(-0x600, 0x600, 8)
        for i, (kind, v) in g.fix.items():
            if kind == 'base': regs[i] = v
            elif kind == 'idx': regs[i] = v & 0xffffffffffffffff
            elif kind == 'str': regs[i] = D.DATA + 0x8000 + rng.randint(-0x300, 0x300)
            elif kind == 'cnt': regs[i] = rng.choice([0, 1, 2, 3, 5, 8, 16])
        if mode == 32:
            regs = [x & 0xffffffff for x in regs]
            for i in range(8, 16): regs[i] = 0
        eflags = 0x2 | rng.choice([0, 1]) | rng.choice([0, 4]) | rng.choice([0, 0x40]) | rng.choice([0, 0x80]) | rng.choice([0, 0x800])
        # interesting lanes: bias the data towards saturation / sign boundaries
        pool = [0, 0xff, 0x7f, 0x80, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 1, 0xfffe]
        data = bytearray(rng.getrandbits(8) for _ in range(D.DLEN))
        for off in range(0, 0x40, 2):
            if rng.random() < 0.5: data[off:off + 2] = rng.choice(pool).to_bytes(4, 'little')[:2]
        return dict(mode=mode, code=code + b'\xcc', regs=regs, eflags=eflags, data=bytes(data), xmm=[0] * 16, text='; '.join(lines),
                    mask_of=g.mask_of, mask_cf=g.mask_cf, und=0, sse=False)
    return None

def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
    modes = [int(x) for x in sys.argv[3].split(',')] if len(sys.argv) > 3 else [64, 32]
    rng = random.Random(seed); orc = D.Oracle()
    vecs, exps = [], []; skipped = 0
    for k in range(count):
        v = make(rng, modes[k % len(modes)])
        if not v: continue
        v['want_fault'] = False
        e = orc.run(v)
        if e is None: skipped += 1; continue
        vecs.append(v); exps.append(e)
    got = run_harness = D.run_harness(vecs, 0)
    bad = 0; cats = collections.Counter()
    for v, e, g in zip(vecs, exps, got):
        d = D.compare(v, e, g)
        if d is None: cats['unsup'] += 1; continue
        if d:
            bad += 1
            if bad <= 15: print('MISMATCH mode%d: %s\n    %s' % (v['mode'], v['text'][v['text'].index('emms') - 0:][:300] if False else D.disasm(v)[-400:], '; '.join(d[:4])))
    print('vectors %d  skipped(oracle) %d  unsupported->TCG %d  mismatches %d  (seed %d)' % (len(vecs), skipped, cats['unsup'], bad, seed))
    return bad + cats['unsup']
if __name__ == '__main__': sys.exit(1 if main() else 0)
