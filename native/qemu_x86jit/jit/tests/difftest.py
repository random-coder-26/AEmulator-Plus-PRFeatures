#!/usr/bin/env python3
"""Differential tester: random x86 / x86-64 instruction sequences, x86jit (under qemu-aarch64) vs Unicorn."""
import struct, subprocess, random, sys, os, collections
import unicorn, unicorn.x86_const as UX, capstone, keystone
from capstone import x86 as cx

HERE = os.path.dirname(os.path.abspath(__file__))
CODE, DATA, DOFF, DLEN = 0x10000000, 0x20000000, 0x6000, 0x4000
R64 = ['rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi'] + ['r%d' % i for i in range(8, 16)]
R32 = ['eax','ecx','edx','ebx','esp','ebp','esi','edi'] + ['r%dd' % i for i in range(8, 16)]
R16 = ['ax','cx','dx','bx','sp','bp','si','di'] + ['r%dw' % i for i in range(8, 16)]
R8L = ['al','cl','dl','bl','spl','bpl','sil','dil'] + ['r%db' % i for i in range(8, 16)]
R8H = ['al','cl','dl','bl','ah','ch','dh','bh']
UREG32 = [UX.UC_X86_REG_EAX, UX.UC_X86_REG_ECX, UX.UC_X86_REG_EDX, UX.UC_X86_REG_EBX, UX.UC_X86_REG_ESP, UX.UC_X86_REG_EBP, UX.UC_X86_REG_ESI, UX.UC_X86_REG_EDI]
UREG = [UX.UC_X86_REG_RAX, UX.UC_X86_REG_RCX, UX.UC_X86_REG_RDX, UX.UC_X86_REG_RBX, UX.UC_X86_REG_RSP, UX.UC_X86_REG_RBP,
        UX.UC_X86_REG_RSI, UX.UC_X86_REG_RDI] + [getattr(UX, 'UC_X86_REG_R%d' % i) for i in range(8, 16)]
FLAGBITS = {1: 0x1, 2: 0x4, 4: 0x10, 8: 0x40, 16: 0x80, 32: 0x800}     # my F_* -> EFLAGS
EF_MASK = 0x8d5 | 0x400
CF_BITS = [(cx.X86_EFLAGS_UNDEFINED_CF, 0x1), (cx.X86_EFLAGS_UNDEFINED_PF, 0x4), (cx.X86_EFLAGS_UNDEFINED_AF, 0x10),
           (cx.X86_EFLAGS_UNDEFINED_ZF, 0x40), (cx.X86_EFLAGS_UNDEFINED_SF, 0x80), (cx.X86_EFLAGS_UNDEFINED_OF, 0x800)]

INTERESTING = [0, 1, 2, 3, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0xffffffff,
               0x100000000, 0x7fffffffffffffff, 0x8000000000000000, 0xffffffffffffffff, 0xfffffffffffffffe, 0x55aa55aa55aa55aa]

class Gen:
    def __init__(self, rng, mode):
        self.r = rng; self.mode = mode; self.fix = {}; self.mask_of = False; self.mask_cf = False; self.pfx_ok = True; self.bad = False
        self.names = {8: R64, 4: R32, 2: R16}
        self.nreg = 16 if mode == 64 else 8
    def val(self, sz=8):
        r = self.r
        k = r.random()
        if k < 0.45: v = r.choice(INTERESTING)
        elif k < 0.6: v = r.getrandbits(8)
        elif k < 0.7: v = (-r.getrandbits(7)) & 0xffffffffffffffff
        else: v = r.getrandbits(64)
        return v
    def ri(self, avoid=()):
        c = [i for i in range(self.nreg) if i not in avoid]
        return self.r.choice(c)
    def reg(self, sz, avoid=()):
        i = self.ri(avoid)
        if sz == 1:
            if self.mode == 64 or self.r.random() < 0.6: return R8L[i] if (self.mode == 64 and i >= 4) or i < 4 else R8H[i]
            return R8H[i]
        return self.names[sz][i]
    def reg8(self):
        if self.mode == 64 and self.r.random() < 0.5:
            return self.r.choice(R8L)
        return self.r.choice(R8H[:4] if self.mode == 64 else R8H)
    def mem(self, sz):
        r = self.r
        pt = {1: 'byte', 2: 'word', 4: 'dword', 8: 'qword', 16: 'xmmword'}[sz]
        asz = 8 if self.mode == 64 else 4
        names = R64 if self.mode == 64 else R32
        used = set(self.fix)
        free = [i for i in range(self.nreg) if i not in used]
        form = r.random()
        base = idx = None; sc = r.choice([1, 2, 4, 8])
        if form < 0.15 and 4 not in used:
            base = 4                                   # rsp based (stack)
        else:
            if not free: free = [4]
            base = r.choice(free)
        disp = r.choice([0, 0, r.randint(-0x80, 0x7f), r.randint(-0x200, 0x200), r.randint(-0x1000, 0x1000)])
        if self.mode == 64 and form > 0.97:
            return '%s ptr [rip + 0x%x]' % (pt, 0x100)   # rip relative (target inside the code page)
        if r.random() < 0.45:
            cand = [i for i in range(self.nreg) if i != 4 and i != base and i not in self.fix]
            if cand: idx = r.choice(cand)
        if base != 4:
            self.fix[base] = ('base', (0x30000000 if self.bad else DATA + 0x8000) + r.randint(-0x400, 0x400))
        if idx is not None:
            self.fix[idx] = ('idx', r.randint(-0x40, 0x40))
        s = names[base]
        if idx is not None: s += ' + %s*%d' % (names[idx], sc)
        s += ' + %d' % disp if disp >= 0 else ' - %d' % -disp
        self.ea = (base, idx, sc, disp)
        return '%s ptr [%s]' % (pt, s)
    def imm(self, sz, signed_ext=False):
        r = self.r
        v = r.choice([0, 1, 2, 7, 0x7f, 0x80, 0xff, r.getrandbits(8), r.getrandbits(16), r.getrandbits(32), -1, -128])
        bits = {1: 8, 2: 16, 4: 32, 8: 32}[sz]
        v &= (1 << bits) - 1
        if sz == 8 and r.random() < 0.5 and v & 0x80000000: v -= 1 << 32
        return v if v < (1 << 31) or sz == 8 else v

    def op_sizes(self):
        return [1, 2, 4] + ([8] if self.mode == 64 else [])
    def rm(self, sz, mem_p=0.4):
        if self.r.random() < mem_p: return self.mem(sz)
        return self.reg8() if sz == 1 else self.reg(sz)

ALU = ['add', 'or', 'adc', 'sbb', 'and', 'sub', 'xor', 'cmp']
CC = ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']

def ptr_size(sz): return {1: 'byte', 2: 'word', 4: 'dword', 8: 'qword'}[sz]

def gen_insn(g):
    r = g.r; sz = r.choice(g.op_sizes()); fam = r.random()
    lock = ''
    def rm_(s=None, p=0.4): return g.rm(sz if s is None else s, p)
    if fam < 0.22:
        op = r.choice(ALU); k = r.random()
        if k < 0.3:
            d = rm_(); s = g.reg8() if sz == 1 else g.reg(sz)
            if 'ptr' in d and op != 'cmp' and r.random() < 0.15: lock = 'lock '
            if 'ptr' not in d and r.random() < 0.0: pass
            return '%s%s %s, %s' % (lock, op, d, s)
        if k < 0.55:
            d = g.reg8() if sz == 1 else g.reg(sz); return '%s %s, %s' % (op, d, rm_(p=0.5))
        d = rm_(); im = g.imm(sz)
        if 'ptr' in d and op != 'cmp' and r.random() < 0.15: lock = 'lock '
        return '%s%s %s, %d' % (lock, op, d, im)
    if fam < 0.27:
        d = rm_(); s = g.reg8() if sz == 1 else g.reg(sz)
        if r.random() < 0.3: return 'test %s, %d' % (d, g.imm(sz))
        return 'test %s, %s' % (d, s)
    if fam < 0.34:
        k = r.random()
        if k < 0.3: return 'mov %s, %s' % (rm_(), g.reg8() if sz == 1 else g.reg(sz))
        if k < 0.6: return 'mov %s, %s' % (g.reg8() if sz == 1 else g.reg(sz), rm_(p=0.5))
        if k < 0.85: return 'mov %s, %d' % (rm_(), g.imm(sz))
        if sz == 8 and g.mode == 64: return 'movabs %s, 0x%x' % (g.reg(8), g.val())
        return 'mov %s, %d' % (g.reg8() if sz == 1 else g.reg(sz), g.imm(sz))
    if fam < 0.39:
        sz2 = r.choice([2, 4] + ([8] if g.mode == 64 else []))
        ss = r.choice([1, 2] + ([4] if (sz2 == 8) else []))
        if ss >= sz2: ss = 1
        k = r.choice(['movzx', 'movsx']) if ss != 4 else 'movsxd'
        d = g.reg(sz2); s = g.reg8() if ss == 1 and r.random() < 0.6 else (g.mem(ss) if r.random() < 0.5 else g.reg(ss))
        return '%s %s, %s' % (k, d, s)
    if fam < 0.42: return 'lea %s, [%s]' % (g.reg(r.choice([2, 4] + ([8] if g.mode == 64 else []))), g.mem(4).split('[')[1].rstrip(']'))
    if fam < 0.45:
        k = r.choice(['inc', 'dec']); d = rm_()
        if 'ptr' in d and r.random() < 0.15: lock = 'lock '
        return '%s%s %s' % (lock, k, d)
    if fam < 0.48:
        k = r.choice(['neg', 'not']); d = rm_()
        if 'ptr' in d and k == 'not' and r.random() < 0.15: lock = 'lock '     # Unicorn's 'lock neg' flags are wrong (checked by hand)
        return '%s%s %s' % (lock, k, d)
    if fam < 0.52:
        k = r.choice(['mul', 'imul']); return '%s %s' % (k, rm_(p=0.3))
    if fam < 0.55:
        s2 = r.choice([2, 4] + ([8] if g.mode == 64 else []))
        if r.random() < 0.5: return 'imul %s, %s' % (g.reg(s2), g.mem(s2) if r.random() < .4 else g.reg(s2))
        return 'imul %s, %s, %d' % (g.reg(s2), g.mem(s2) if r.random() < .4 else g.reg(s2), g.imm(s2 if s2 != 8 else 4))
    if fam < 0.66:
        op = r.choice(['shl', 'shr', 'sar', 'rol', 'ror', 'rcl', 'rcr'])
        g.mask_of = True
        if sz < 4 and op in ('shl', 'shr', 'sar'): g.mask_cf = True
        d = rm_(); k = r.random()
        if k < 0.4: return '%s %s, %d' % (op, d, r.randint(1, 63 if sz == 8 else 31))
        if k < 0.6: return '%s %s, 1' % (op, d)
        return '%s %s, cl' % (op, d)
    if fam < 0.69:
        s2 = r.choice([2, 4] + ([8] if g.mode == 64 else []))
        op = r.choice(['shld', 'shrd']); g.mask_of = True
        d = g.mem(s2) if r.random() < 0.3 else g.reg(s2)
        c = r.randint(1, s2 * 8 - 1) if (r.random() < 0.6 or s2 == 2) else 'cl'
        return '%s %s, %s, %s' % (op, d, g.reg(s2), c)
    if fam < 0.73:
        s2 = r.choice([2, 4] + ([8] if g.mode == 64 else []))
        op = r.choice(['bt', 'bts', 'btr', 'btc']); d = g.reg(s2)
        return '%s %s, %s' % (op, d, r.choice([g.reg(s2), str(r.randint(0, s2 * 8 - 1))]))
    if fam < 0.77:
        s2 = r.choice([2, 4] + ([8] if g.mode == 64 else []))
        op = r.choice(['bsf', 'bsr', 'tzcnt', 'lzcnt', 'popcnt'])
        if op in ('tzcnt', 'lzcnt', 'popcnt') and s2 == 2 and r.random() < 0.0: pass
        return '%s %s, %s' % (op, g.reg(s2), g.mem(s2) if r.random() < .3 else g.reg(s2))
    if fam < 0.79:
        s2 = r.choice([4] + ([8] if g.mode == 64 else [])); return 'bswap %s' % g.reg(s2)
    if fam < 0.84:
        s2 = r.choice([2, 4] + ([8] if g.mode == 64 else []))
        return 'cmov%s %s, %s' % (r.choice(CC), g.reg(s2), g.mem(s2) if r.random() < .3 else g.reg(s2))
    if fam < 0.88:
        return 'set%s %s' % (r.choice(CC), g.mem(1) if r.random() < .3 else g.reg8())
    if fam < 0.90:
        return r.choice(['cbw', 'cwde', 'cwd', 'cdq'] + (['cdqe', 'cqo'] if g.mode == 64 else []))
    if fam < 0.93:
        s2 = r.choice([1, 2, 4] + ([8] if g.mode == 64 else []))
        k = r.choice(['xadd', 'cmpxchg', 'xchg']); d = rm_(s2, 0.5 if (k == 'cmpxchg' and s2 == 4 and g.mode == 64) else 0.5)
        if k == 'cmpxchg' and s2 == 4 and g.mode == 64 and 'ptr' not in d: d = g.mem(4)
        s = g.reg8() if s2 == 1 else g.reg(s2)
        if 'ptr' in d and r.random() < 0.3 and k != 'xchg': lock = 'lock '
        return '%s%s %s, %s' % (lock, k, d, s)
    if fam < 0.95:
        k = r.random()
        n = 8 if g.mode == 64 else 4
        if k < 0.3: return 'push %s' % g.reg(n)
        if k < 0.5: return 'pop %s' % g.reg(n)
        if k < 0.65: return 'push %d' % g.imm(4)
        if k < 0.8: return 'push %s' % g.mem(n)
        return 'pop %s' % g.mem(n)
    if fam < 0.97:
        return r.choice(['clc', 'stc', 'cmc', 'cld', 'std', 'lahf', 'sahf', 'pushfq' if g.mode == 64 else 'pushfd', 'nop', 'pause'])
    # string instructions
    op = r.choice(['movs', 'stos', 'lods', 'scas', 'cmps']); s2 = r.choice([1, 2, 4] + ([8] if g.mode == 64 else []))
    sfx = {1: 'b', 2: 'w', 4: 'd', 8: 'q'}[s2]
    rp = r.choice(['', '', 'rep ', 'repe ', 'repne ']) if op in ('scas', 'cmps') else r.choice(['', 'rep '])
    g.fix.update({6: ('str', 0), 7: ('str', 0), 1: ('cnt', 0)})
    return '%s%s%s' % (rp, op, sfx)


import struct as _st
F32 = [0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.0, 3.14159, 100.25, -77.5, 1e10, -1e10, 1e-10, 3e38, 1.17549435e-38, 123456.789, 7.0, 255.0, 65535.0, 2147483520.0, -2147483648.0, 4294967296.0, 0.1, 1e-45]
F64 = [0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.0, 3.14159265358979, 100.25, -77.5, 1e300, -1e300, 1e-300, 2147483647.5, -2147483648.0, 2147483648.0, 9.3e18, -9.3e18, 1e19, 123456789.123, 255.0, 4.9e-324, 2.5, 3.5, -2.5]
def f32b(x): return _st.unpack('<I', _st.pack('<f', x))[0]
def f64b(x): return _st.unpack('<Q', _st.pack('<d', x))[0]
def rand_xmm(r):
    k = r.random()
    if k < 0.35: return sum(f32b(r.choice(F32)) << (32 * j) for j in range(4))
    if k < 0.65: return sum(f64b(r.choice(F64)) << (64 * j) for j in range(2))
    if k < 0.75: return r.getrandbits(128)
    if k < 0.85: return sum(r.choice([0, 1, 0xff, 0x7f, 0x80, 0x8000, 0x7fff, 0xffff, 0xffffffff, 0x80000000, r.getrandbits(8)]) << (32 * j) for j in range(4))
    return sum(r.choice([0, 1, 0xff, 0x7f, 0x80, r.getrandbits(8)]) << (8 * j) for j in range(16))

SSE_ARITH = ['add', 'sub', 'mul', 'div', 'min', 'max']
def gen_sse(g):
    r = g.r; nx = 16 if g.mode == 64 else 8
    X = lambda: 'xmm%d' % r.randrange(nx)
    def msz(n): return {4: 'dword', 8: 'qword', 16: 'xmmword'}[n] + ' ptr'
    def src(n, p=0.35): return g.mem(n).replace(' ptr', ' ptr', 1) if r.random() < p else X()
    gsz = r.choice([4] + ([8] if g.mode == 64 else []))
    G = lambda: g.reg(gsz)
    f = r.random()
    if f < 0.14:
        k = r.choice(['movaps', 'movups', 'movapd', 'movupd', 'movdqa', 'movdqu', 'movaps', 'movdqu', 'lddqu', 'movntdq'])
        if k == 'lddqu': return 'lddqu %s, %s' % (X(), g.mem(16))
        if k == 'movntdq': return 'movntdq %s, %s' % (g.mem(16), X())
        if r.random() < 0.5: return '%s %s, %s' % (k, X(), src(16))
        return '%s %s, %s' % (k, g.mem(16) if r.random() < 0.5 else X(), X())
    if f < 0.22:
        k = r.choice(['movss', 'movsd']); n = 4 if k == 'movss' else 8
        c = r.random()
        if c < 0.35: return '%s %s, %s' % (k, X(), X())
        if c < 0.7: return '%s %s, %s' % (k, X(), g.mem(n))
        return '%s %s, %s' % (k, g.mem(n), X())
    if f < 0.30:
        c = r.random()
        if c < 0.25: return 'movd %s, %s' % (X(), g.reg(4) if r.random() < .6 else g.mem(4))
        if c < 0.5: return 'movd %s, %s' % (g.reg(4) if r.random() < .6 else g.mem(4), X())
        if c < 0.65 and g.mode == 64: return 'movq %s, %s' % (X(), g.reg(8))
        if c < 0.8 and g.mode == 64: return 'movq %s, %s' % (g.reg(8), X())
        if c < 0.9: return 'movq %s, %s' % (X(), X() if r.random() < .5 else g.mem(8))
        return 'movq %s, %s' % (g.mem(8), X())
    if f < 0.34:
        k = r.choice(['movlps', 'movhps', 'movlpd', 'movhpd'])
        if r.random() < 0.5: return '%s %s, %s' % (k, X(), g.mem(8))
        if r.random() < 0.7: return '%s %s, %s' % (k, g.mem(8), X())
        return '%s %s, %s' % (r.choice(['movhlps', 'movlhps']), X(), X())
    if f < 0.40:
        k = r.choice(['andps', 'andnps', 'orps', 'xorps', 'andpd', 'andnpd', 'orpd', 'xorpd', 'pand', 'pandn', 'por', 'pxor', 'pxor', 'xorps'])
        return '%s %s, %s' % (k, X(), src(16))
    if f < 0.52:
        op = r.choice(SSE_ARITH + ['sqrt']); sfx = r.choice(['ps', 'pd', 'ss', 'sd'])
        n = {'ps': 16, 'pd': 16, 'ss': 4, 'sd': 8}[sfx]
        return '%s%s %s, %s' % (op, sfx, X(), src(n))
    if f < 0.60:
        c = r.randrange(9); sz2 = gsz
        if c == 0: return 'cvtsi2sd %s, %s' % (X(), g.reg(sz2) if r.random() < .6 else (('dword ptr' if sz2 == 4 else 'qword ptr') + g.mem(sz2).split('ptr')[1]))
        if c == 1: return 'cvtsi2ss %s, %s' % (X(), g.reg(sz2) if r.random() < .6 else (('dword ptr' if sz2 == 4 else 'qword ptr') + g.mem(sz2).split('ptr')[1]))
        if c == 2: return '%s %s, %s' % (r.choice(['cvttsd2si', 'cvtsd2si']), g.reg(sz2), src(8))
        if c == 3: return '%s %s, %s' % (r.choice(['cvttss2si', 'cvtss2si']), g.reg(sz2), src(4))
        if c == 4: return r.choice(['cvtss2sd %s, %s' % (X(), src(4)), 'cvtsd2ss %s, %s' % (X(), src(8))])
        if c == 5: return r.choice(['cvtps2pd %s, %s' % (X(), src(8)), 'cvtpd2ps %s, %s' % (X(), src(16))])
        if c == 6: return 'cvtdq2ps %s, %s' % (X(), src(16))
        if c == 7: return '%s %s, %s' % (r.choice(['cvtps2dq', 'cvttps2dq']), X(), src(16))
        return 'cvtdq2pd %s, %s' % (X(), src(8))
    if f < 0.66:
        k = r.choice(['ucomiss', 'comiss', 'ucomisd', 'comisd']); n = 4 if k.endswith('ss') else 8
        return '%s %s, %s' % (k, X(), src(n))
    if f < 0.70:
        sfx = r.choice(['ps', 'pd', 'ss', 'sd']); n = {'ps': 16, 'pd': 16, 'ss': 4, 'sd': 8}[sfx]
        return 'cmp%s %s, %s, %d' % (sfx, X(), src(n), r.randrange(8))
    if f < 0.88:
        ops = ['paddb', 'paddw', 'paddd', 'paddq', 'psubb', 'psubw', 'psubd', 'psubq', 'paddusb', 'paddusw', 'psubusb', 'psubusw', 'paddsb', 'paddsw', 'psubsb', 'psubsw',
               'pcmpeqb', 'pcmpeqw', 'pcmpeqd', 'pcmpgtb', 'pcmpgtw', 'pcmpgtd', 'pmullw', 'pminub', 'pmaxub', 'pminsw', 'pmaxsw', 'pavgb', 'pavgw',
               'punpcklbw', 'punpcklwd', 'punpckldq', 'punpcklqdq', 'punpckhbw', 'punpckhwd', 'punpckhdq', 'punpckhqdq', 'packsswb', 'packuswb', 'packssdw',
               'pmulhuw', 'pmulhw', 'pmuludq', 'pmaddwd', 'psadbw', 'pshufb', 'unpcklps', 'unpckhps', 'unpcklpd', 'unpckhpd',
               'psllw', 'pslld', 'psllq', 'psrlw', 'psrld', 'psrlq', 'psraw', 'psrad']
        return '%s %s, %s' % (r.choice(ops), X(), src(16))
    if f < 0.93:
        c = r.randrange(7)
        if c == 0: return 'pshufd %s, %s, %d' % (X(), src(16), r.choice([0, 0x55, 0xaa, 0xff, 0xe4, 0x4e, r.randrange(256)]))
        if c == 1: return '%s %s, %s, %d' % (r.choice(['pshuflw', 'pshufhw']), X(), src(16), r.randrange(256))
        if c == 2: return '%s %s, %s, %d' % (r.choice(['shufps', 'shufpd']), X(), src(16), r.randrange(256) if r.random() < .8 else r.randrange(4))
        if c == 3: return '%s %s, %d' % (r.choice(['psllw', 'pslld', 'psllq', 'psrlw', 'psrld', 'psrlq', 'psraw', 'psrad']), X(), r.choice([0, 1, 3, 7, 15, 16, 31, 32, 63, 64, 200]))
        if c == 4: return '%s %s, %d' % (r.choice(['pslldq', 'psrldq']), X(), r.choice([0, 1, 4, 8, 15, 16, 20]))
        if c == 5: return 'palignr %s, %s, %d' % (X(), src(16), r.choice([0, 1, 4, 8, 15, 16, 20, 31, 32, 40]))
        return '%s %s, %s' % (r.choice(['pabsb', 'pabsw', 'pabsd']), X(), src(16))
    c = r.randrange(5)
    if c == 0: return 'pmovmskb %s, %s' % (g.reg(4), X())
    if c == 1: return '%s %s, %s' % (r.choice(['movmskps', 'movmskpd']), g.reg(4), X())
    if c == 2: return 'pextrw %s, %s, %d' % (g.reg(4), X(), r.randrange(8))
    if c == 3: return 'pinsrw %s, %s, %d' % (X(), g.reg(4) if r.random() < .7 else g.mem(2).replace('word ptr', 'word ptr'), r.randrange(8))
    return 'xorps %s, %s' % (X(), X())

def assemble(mode, text):
    ks = keystone.Ks(keystone.KS_ARCH_X86, keystone.KS_MODE_64 if mode == 64 else keystone.KS_MODE_32)
    enc, n = ks.asm(text, CODE)
    return bytes(enc) if enc else None

def make_vector(rng, mode, nins=None, chain=True, bad=False, sse=False):
    for _ in range(50):
        g = Gen(rng, mode); g.bad = bad
        n = nins or rng.choice([1, 1, 1, 2, 2, 3])
        lines = []
        if chain and rng.random() < 0.5 and n >= 2:
            # a flag producer followed by flag consumers
            lines.append(gen_insn(g))
            risky = g.mask_of or g.mask_cf
            for _ in range(n - 1):
                k = rng.random()
                if risky:
                    lines.append('%s%s %s' % (rng.choice(['set', 'cmov']), rng.choice(['e', 'ne', 's', 'ns']), (g.reg8() if False else 'al') ) if False else 'cmov%s %s, %s' % (rng.choice(['e', 'ne', 's', 'ns']), g.reg(4), g.reg(4)))
                    continue
                if k < 0.35: lines.append('%s %s, %s' % (rng.choice(['adc', 'sbb']), g.reg(rng.choice([1, 4] if mode == 32 else [1, 4, 8])) if False else g.reg(4), g.reg(4)))
                elif k < 0.6: lines.append('cmov%s %s, %s' % (rng.choice(CC), g.reg(4), g.reg(4)))
                elif k < 0.8: lines.append('set%s %s' % (rng.choice(CC), g.reg8()))
                else: lines.append('pushfq' if mode == 64 else 'pushfd')
        else:
            for _ in range(n): lines.append(gen_sse(g) if (sse and rng.random() < 0.85) else gen_insn(g))
        try:
            code = assemble(mode, '; '.join(lines))
        except keystone.KsError:
            continue
        if not code or len(code) > 120: continue
        vtmp = dict(mode=mode, code=code + b'\xcc')
        und = analyze(vtmp)
        if und is None: continue
        # register values
        regs = [g.val() for _ in range(16)]
        regs[4] = DATA + 0x8000 + rng.randrange(-0x600, 0x600, 8)
        for i, (kind, v) in g.fix.items():
            if kind == 'base': regs[i] = v
            elif kind == 'idx': regs[i] = v & 0xffffffffffffffff
            elif kind == 'str': regs[i] = DATA + 0x8000 + rng.randint(-0x300, 0x300)
            elif kind == 'cnt': regs[i] = rng.choice([0, 1, 2, 3, 5, 8, 16])
        if bad and any(k == 'str' for k, _ in g.fix.values()):
            regs[7] = DATA + 0x10000 - rng.randint(1, 12); regs[1] = rng.randint(2, 20)
        if 4 in g.fix and g.fix[4][0] != 'x': pass
        if mode == 32:
            regs = [x & 0xffffffff for x in regs]
            for i in range(8, 16): regs[i] = 0
        eflags = 0x202 | (rng.getrandbits(6) & 0x3f and 0)
        eflags = 0x2 | (rng.choice([0, 0x1]) | rng.choice([0, 0x4]) | rng.choice([0, 0x10]) | rng.choice([0, 0x40]) |
                        rng.choice([0, 0x80]) | rng.choice([0, 0x800]) | (0x400 if rng.random() < 0.2 else 0))
        data = bytes(rng.getrandbits(8) for _ in range(DLEN)) if not sse else b''.join(rand_xmm(rng).to_bytes(16, 'little') for _ in range(DLEN // 16))
        xmm = [rand_xmm(rng) for _ in range(16)]
        return dict(mode=mode, code=code + b'\xcc', regs=regs, eflags=eflags, data=data, xmm=xmm, text='; '.join(lines), mask_of=g.mask_of, mask_cf=g.mask_cf, und=und, sse=sse)
    return None

SHIFTS = {'shl', 'shr', 'sar', 'sal', 'rol', 'ror', 'rcl', 'rcr', 'shld', 'shrd'}
DEF_BITS = [(cx.X86_EFLAGS_MODIFY_CF | cx.X86_EFLAGS_RESET_CF | cx.X86_EFLAGS_SET_CF, 0x1), (cx.X86_EFLAGS_MODIFY_PF | cx.X86_EFLAGS_RESET_PF | cx.X86_EFLAGS_SET_PF, 0x4),
            (cx.X86_EFLAGS_MODIFY_AF | cx.X86_EFLAGS_RESET_AF | cx.X86_EFLAGS_SET_AF, 0x10), (cx.X86_EFLAGS_MODIFY_ZF | cx.X86_EFLAGS_RESET_ZF | cx.X86_EFLAGS_SET_ZF, 0x40),
            (cx.X86_EFLAGS_MODIFY_SF | cx.X86_EFLAGS_RESET_SF | cx.X86_EFLAGS_SET_SF, 0x80), (cx.X86_EFLAGS_MODIFY_OF | cx.X86_EFLAGS_RESET_OF | cx.X86_EFLAGS_SET_OF, 0x800)]
TEST_BITS = [(cx.X86_EFLAGS_TEST_CF, 0x1), (cx.X86_EFLAGS_TEST_PF, 0x4), (cx.X86_EFLAGS_TEST_AF, 0x10), (cx.X86_EFLAGS_TEST_ZF, 0x40), (cx.X86_EFLAGS_TEST_SF, 0x80), (cx.X86_EFLAGS_TEST_OF, 0x800)]

def analyze(vec, stop=None):
    """Walk the sequence tracking which flags hold architecturally undefined values. Returns the undefined mask at the end,
    or None if an instruction would consume an undefined flag (the vector is then meaningless)."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if vec['mode'] == 64 else capstone.CS_MODE_32)
    md.detail = True
    und = 0
    for ins in md.disasm(vec['code'], CODE):
        if stop is not None and ins.address >= stop: break
        m = ins.mnemonic
        test = 0
        for bit, ef in TEST_BITS:
            if ins.eflags & bit: test |= ef
        if m.startswith('pushf') or m.startswith('lahf'): test = 0x8d5
        if und & test: return None
        defined = 0
        for bit, ef in DEF_BITS:
            if ins.eflags & bit: defined |= ef
        if ('scas' in m or 'cmps' in m) and ins.prefix[0] in (0xf2, 0xf3): defined = 0     # a zero count writes nothing
        und &= ~defined
        for bit, ef in CF_BITS:
            if ins.eflags & bit: und |= ef
        if m in SHIFTS:
            cnt = ins.op_str.split(',')[-1].strip()
            if cnt != '1': und |= 0x800
            size = ins.operands[0].size
            if m in ('shl', 'shr', 'sar', 'sal', 'shld', 'shrd') and size < 4: und |= 0x1
    return und

class Oracle:
    def __init__(self):
        self.u = {32: unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_32), 64: unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_64)}
        for u in self.u.values():
            u.mem_map(CODE, 0x10000); u.mem_map(DATA, 0x10000)
    def run(self, v):
        u = self.u[v['mode']]
        u.mem_write(CODE, b'\x00' * 0x1000); u.mem_write(CODE, v['code'])
        u.mem_write(DATA, b'\x00' * 0x10000); u.mem_write(DATA + DOFF, v['data'])
        for i in range(16 if v['mode'] == 64 else 8): u.reg_write((UREG if v['mode'] == 64 else UREG32)[i], v['regs'][i])
        u.reg_write(UX.UC_X86_REG_EFLAGS, v['eflags'])
        for k in range(16 if v['mode'] == 64 else 8): u.reg_write(UX.UC_X86_REG_XMM0 + k, v.get('xmm', [0] * 16)[k])
        u.reg_write(UX.UC_X86_REG_MXCSR, 0x1f80)
        u.ctl_flush_tb()
        faulted = 0
        try:
            u.emu_start(CODE, CODE + len(v['code']) - 1, count=v.get('count', 64))
        except unicorn.UcError as e:
            if e.errno in (unicorn.UC_ERR_READ_UNMAPPED, unicorn.UC_ERR_WRITE_UNMAPPED): faulted = 1
            elif e.errno == unicorn.UC_ERR_EXCEPTION: faulted = 2
            else: return None
            if not v.get('want_fault'): return None
        if not faulted and u.reg_read(UX.UC_X86_REG_RIP if v['mode'] == 64 else UX.UC_X86_REG_EIP) != CODE + len(v['code']) - 1: return None
        regs = [u.reg_read((UREG if v['mode'] == 64 else UREG32)[i]) for i in range(16 if v['mode'] == 64 else 8)]
        if v['mode'] == 32: regs += [0] * 8
        rip = u.reg_read(UX.UC_X86_REG_RIP if v['mode'] == 64 else UX.UC_X86_REG_EIP)
        return dict(regs=regs, rip=rip, eflags=u.reg_read(UX.UC_X86_REG_EFLAGS) & EF_MASK, data=bytes(u.mem_read(DATA + DOFF, DLEN)), faulted=faulted, xmm=[u.reg_read(UX.UC_X86_REG_XMM0 + k) for k in range(16 if v['mode'] == 64 else 8)])

def pack(v):
    b = struct.pack('<IIII', v['mode'], len(v['code']), len(v['data']), 0)
    b += struct.pack('<16Q', *v['regs']) + struct.pack('<QII', CODE, v['eflags'], 0) + b''.join(x.to_bytes(16, 'little') for x in v.get('xmm', [0] * 16)) + v['code'] + v['data']
    return b

def run_harness(vecs, parallel=0):
    open('/tmp/vec.bin', 'wb').write(b''.join(pack(v) for v in vecs))
    p = subprocess.run(['qemu-aarch64', os.path.join(HERE, 'harness'), '/tmp/vec.bin', '/tmp/got.bin', str(parallel)], capture_output=True, text=True, timeout=1200)
    if p.returncode != 0: print('harness rc', p.returncode, p.stderr[-500:])
    raw = open('/tmp/got.bin', 'rb').read()
    res = []; off = 0
    rsz = 16 * 8 + 8 + 4 + 4 + 8 + 256 + DLEN
    while off + rsz <= len(raw):
        regs = list(struct.unpack_from('<16Q', raw, off)); off += 128
        rip, efl, reason, faddr = struct.unpack_from('<QIIQ', raw, off); off += 24
        xm = [int.from_bytes(raw[off + 16 * k: off + 16 * k + 16], 'little') for k in range(16)]; off += 256
        data = raw[off:off + DLEN]; off += DLEN
        res.append(dict(regs=regs, rip=rip, eflags=efl & EF_MASK, reason=reason, data=data, faddr=faddr, xmm=xm))
    return res

def compare(v, exp, got):
    mask = ~v['und'] & EF_MASK
    diffs = []
    if got['reason'] == 6 and exp.get('faulted') == 2: mask = 0
    nregs = 16 if v['mode'] == 64 else 8
    if got['reason'] == 5: return None      # unsupported first instruction: handled by TCG
    if exp.get('faulted'):
        want = 101 if exp['faulted'] == 1 else 6
        if got['reason'] != want: diffs.append('expected fault kind %d, got exit reason %d' % (exp['faulted'], got['reason']))
        if exp['rip'] != got['rip']: diffs.append('fault rip exp %x got %x' % (exp['rip'], got['rip']))
        if os.environ.get('FAST_FLAGS') == '1': mask = 0x400    # fast mode: flags dead at the faulting instruction are not materialised
        else:                                           # precise mode (default): every flag that is defined at the fault point must be exact
            u = analyze(v, stop=exp['rip'])
            mask = ~(u or 0) & EF_MASK
            # Unicorn's lazily computed flags are unreliable at a fault, so take the expected flags from a fault-free run of the prefix
            pre = dict(v, code=v['code'][:exp['rip'] - CODE] + b'\xcc', want_fault=False)
            global _PRE_ORACLE
            if '_PRE_ORACLE' not in globals(): _PRE_ORACLE = Oracle()
            pe = _PRE_ORACLE.run(pre)
            if pe is not None: exp = dict(exp, eflags=pe['eflags'])
            md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if v['mode'] == 64 else capstone.CS_MODE_32)
            fi = next(md.disasm(v['code'][exp['rip'] - CODE:], exp['rip']), None)
            if fi is not None and (fi.mnemonic.startswith('rep') and ('scas' in fi.mnemonic or 'cmps' in fi.mnemonic)) and pe is not None:
                # a faulting rep scas/cmps leaves the flags of the iterations that completed: replay exactly that many
                done = (pe['regs'][1] - got['regs'][1]) & (0xffffffffffffffff if v['mode'] == 64 else 0xffffffff)
                pre2 = dict(v, code=v['code'][:exp['rip'] - CODE] + b'\xb9' + done.to_bytes(4, 'little') + v['code'][exp['rip'] - CODE:exp['rip'] - CODE + fi.size] + b'\xcc', want_fault=False, count=1 << 20)
                if done < 1 << 32:
                    p2 = _PRE_ORACLE.run(pre2)
                    if p2 is not None: exp = dict(exp, eflags=p2['eflags'])
    elif got['reason'] != 8: diffs.append('exit reason %d rip %x' % (got['reason'], got['rip']))
    for i in range(nregs):
        if exp['regs'][i] != got['regs'][i] and not (v.get('sse') and not STRICT_NAN and any(_canon_n(exp['regs'][i], b) == _canon_n(got['regs'][i], b) for b in (32, 64))): diffs.append('%s exp %x got %x' % (R64[i], exp['regs'][i], got['regs'][i]))
    if (exp['eflags'] & mask) != (got['eflags'] & mask): diffs.append('eflags exp %x got %x (mask %x)' % (exp['eflags'] & mask, got['eflags'] & mask, mask))
    nx = 16 if v['mode'] == 64 else 8
    for k in range(nx):
        if exp.get('xmm') and exp['xmm'][k] != got['xmm'][k] and not exp.get('faulted'):
            if not xmm_equal_nan(v, exp['xmm'][k], got['xmm'][k]): diffs.append('xmm%d exp %032x got %032x' % (k, exp['xmm'][k], got['xmm'][k]))
    if exp['data'] != got['data'] and v.get('sse') and not STRICT_NAN and nan_sign_only(exp['data'], got['data']):
        pass                                           # only the sign of a NaN differs (documented)
    elif exp['data'] != got['data']:
        i = next(k for k in range(DLEN) if exp['data'][k] != got['data'][k]); diffs.append('data differs at +%x exp %02x got %02x' % (i + DOFF, exp['data'][i], got['data'][i]))
    return diffs

STRICT_NAN = os.environ.get('STRICT_NAN') == '1'          # compare NaN bits exactly (sign included)
def _canon(x, bits):
    m = (1 << bits) - 1; exp_mask = {32: 0x7f800000, 64: 0x7ff0000000000000}[bits]; man = {32: 0x7fffff, 64: 0xfffffffffffff}[bits]
    out = 0
    for j in range(128 // bits):
        l = (x >> (bits * j)) & m
        if (l & exp_mask) == exp_mask and (l & man): l = exp_mask | (1 << (bits - 2))      # any NaN
        out |= l << (bits * j)
    return out
def nan_sign_only(a, b):
    for i in range(len(a)):
        if a[i] == b[i]: continue
        if a[i] ^ b[i] != 0x80: return False
        ok = False
        for n, em, man in ((4, 0x7f800000, 0x7fffff), (8, 0x7ff0000000000000, 0xfffffffffffff)):
            if i + 1 >= n:
                l = int.from_bytes(a[i + 1 - n:i + 1], 'little') & ~(1 << (8 * n - 1))
                if (l & em) == em and (l & man): ok = True
        if not ok: return False
    return True
def _canon_n(x, bits):
    m = (1 << bits) - 1; em = {32: 0x7f800000, 64: 0x7ff0000000000000}[bits]; man = {32: 0x7fffff, 64: 0xfffffffffffff}[bits]
    l = x & m
    if (l & em) == em and (l & man): l = em | (1 << (bits - 2))
    return (x & ~m) | l
def _canon_bytes(b, bits):
    n = bits // 8; out = bytearray()
    for k in range(0, len(b) - n + 1, n):
        out += _canon_n(int.from_bytes(b[k:k + n], 'little'), bits).to_bytes(n, 'little')
    return bytes(out)
def xmm_equal_nan(v, a, b):
    if STRICT_NAN: return False
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if v['mode'] == 64 else capstone.CS_MODE_32)
    txt = ' '.join(i.mnemonic for i in md.disasm(v['code'], CODE))
    for bits in (32, 64):
        if _canon(a, bits) == _canon(b, bits): return True
    return False

def disasm(v):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if v['mode'] == 64 else capstone.CS_MODE_32)
    return '; '.join('%s %s' % (i.mnemonic, i.op_str) for i in md.disasm(v['code'], CODE))

def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
    modes = [int(x) for x in sys.argv[3].split(',')] if len(sys.argv) > 3 else [64, 32]
    parallel = int(sys.argv[4]) if len(sys.argv) > 4 else 0
    badmode = len(sys.argv) > 5 and sys.argv[5] == 'fault'
    ssemode = len(sys.argv) > 5 and sys.argv[5] == 'sse'
    rng = random.Random(seed); orc = Oracle()
    vecs, exps = [], []
    skipped = 0
    for k in range(count):
        v = make_vector(rng, modes[k % len(modes)], bad=badmode, sse=ssemode)
        if not v: continue
        v['want_fault'] = badmode
        e = orc.run(v)
        if e is None: skipped += 1; continue
        vecs.append(v); exps.append(e)
    got = run_harness(vecs, parallel)
    bad = 0; cats = collections.Counter()
    for v, e, g in zip(vecs, exps, got):
        d = compare(v, e, g)
        if d is None: cats['unsup'] += 1; continue
        if d:
            bad += 1
            if bad <= 25:
                print('MISMATCH mode%d: %s\n    bytes %s\n    %s' % (v['mode'], disasm(v), v['code'].hex(), '; '.join(d[:4])))
                if os.environ.get('VERBOSE'): print('    ' + ' '.join('xmm%d=%032x' % (q, v['xmm'][q]) for q in range(4)))
                if os.environ.get('VERBOSE'): print('    init regs', ' '.join('%x' % x for x in v['regs'][:8]), 'efl %x' % v['eflags'])
    print('vectors %d  skipped(oracle fault) %d  unsupported->TCG %d  mismatches %d  (seed %d)' % (len(vecs), skipped, cats['unsup'], bad, seed))
    return bad
if __name__ == '__main__': sys.exit(1 if main() else 0)
