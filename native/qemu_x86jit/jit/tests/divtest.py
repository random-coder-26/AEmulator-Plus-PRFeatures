import difftest as D, random, collections, sys
rng = random.Random(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
orc = D.Oracle()
vals = [0, 1, 2, 3, 7, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0x7fffffffffffffff, 0x8000000000000000, 0xffffffffffffffff, 12345, 0xdeadbeef]
vecs = []
for n in range(6000):
    mode = rng.choice([32, 64])
    sz = rng.choice([1, 2, 4] + ([8] if mode == 64 else []))
    op = rng.choice(['div', 'idiv'])
    reg = {1: 'bl', 2: 'bx', 4: 'ebx', 8: 'rbx'}[sz]
    mem = rng.random() < 0.3
    code = D.assemble(mode, '%s %s' % (op, ('%s ptr [esi]' % {1: 'byte', 2: 'word', 4: 'dword', 8: 'qword'}[sz]) if (mem and mode == 32) else ('%s ptr [rsi]' % {1: 'byte', 2: 'word', 4: 'dword', 8: 'qword'}[sz]) if mem else reg))
    regs = [0] * 16
    pick = lambda: rng.choice(vals + [rng.getrandbits(64)])
    mask = (1 << (8 * sz)) - 1 if sz < 8 else (1 << 64) - 1
    regs[0] = pick(); regs[2] = pick() if rng.random() < 0.6 else (0 if rng.random() < 0.5 else (-1 & 0xffffffffffffffff) if rng.random() < 0.5 else pick())
    regs[3] = pick(); regs[6] = D.DATA + 0x8000; regs[4] = D.DATA + 0x9000
    data = bytearray(rng.getrandbits(8) for _ in range(D.DLEN))
    if mem: data[0x2000:0x2008] = (pick() & mask).to_bytes(8, 'little')
    if mode == 32: regs = [x & 0xffffffff for x in regs]
    v = dict(mode=mode, code=code + b'\xcc', regs=regs, eflags=2, data=bytes(data), want_fault=True, und=0xffff, mask_of=False)
    e = orc.run(v)
    if e is None: continue
    vecs.append((v, e))
got = D.run_harness([v for v, _ in vecs])
bad = 0; cat = collections.Counter()
for (v, e), g in zip(vecs, got):
    n = 16 if v['mode'] == 64 else 8
    cat['de' if e['faulted'] == 2 else 'ok'] += 1
    d = []
    if e['faulted'] == 2:
        if g['reason'] != 6: d.append('expected #DE got reason %d' % g['reason'])
        if g['rip'] != e['rip']: d.append('rip')
    elif g['reason'] != 8: d.append('reason %d' % g['reason'])
    for i in range(n):
        if e['regs'][i] != g['regs'][i]: d.append('%s exp %x got %x' % (D.R64[i], e['regs'][i], g['regs'][i]))
    if d:
        bad += 1
        if bad < 12: print('MISMATCH', D.disasm(v), ' '.join('%x' % x for x in v['regs'][:4]), '|', '; '.join(d[:3]))
print("cases", dict(cat), "mismatches", bad)
