// Added for AEmulator Plus (2026-12-29). GPL-3.0; see LICENSE and NOTICE.md.
//
// FEAT_SVE in software, for guests built for ARMv9 (Android 16 on Tensor G5 / "frankel": bionic's linker64 and libc.so
// alone have ~2300 SVE instructions inline, auto-vectorised qsort / printf / zstd ...) on a phone whose CPU has no SVE.
//
// The same mechanism as isaemu.h and the same promise: the instruction is only done here when the CPU raised SIGILL on it,
// so a phone that has SVE never gets here and loses nothing.
//
// The vector length is the architectural minimum, 128 bits. That is what makes this small enough to be exact:
//   Z0..Z31   are the NEON registers V0..V31 (in the signal frame's fpsimd_context; the kernel puts them back on sigreturn)
//   P0..P15   16 bits each (one bit per byte of a vector), and FFR: kept here, per thread (key: tpidr_el0)
// A guest reads the length with rdvl / cntb / addvl, so every loop it has runs with 16-byte vectors.
//
// What is done: the integer instructions (arithmetic, logic, shifts, compares, reductions, counts, index, dup, unpack,
// zip / uzp / trn / rev, sel, lasta / lastb, movprfx, multiply-add), the predicate instructions (ptrue, pfalse, while*,
// and / orr / eor / sel ..., ptest, zip / uzp / trn / rev / punpk), and the contiguous loads and stores: ld1 / st1 of every
// element size, signed extending loads, ld2..ld4 / st2..st4, ldr / str of Z and P registers. The first-fault loads, gathers,
// scatters, FP and the SVE2 instructions are not here: they still raise SIGILL (and the runner reports them as before).
//
// No libc. isa_regs / u8..u64 come from isaemu.h. The same file is compiled for the host by tests/svemu_qemu_test.c.

#ifndef AEMU_SVEMU_H
#define AEMU_SVEMU_H

#define ISA_SVE 6
typedef unsigned __int128 sve_u128;
typedef __int128 sve_s128;
typedef long long sve_s64;

#define SVE_VLB 16                                   // bytes of a vector register
#define SVE_SLOTS 512

struct sve_state { u64 key; u16 p[16]; u16 ffr; };
static struct sve_state g_sve[SVE_SLOTS];
static const char *g_sve_name;                       // (what the last emulated word was, for the test)

static struct sve_state *sve_state(void) {
    u64 key; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(key));
    if (!key) key = 1;
    unsigned h = (unsigned)((key >> 4) * 2654435761u);
    for (int i = 0; i < 16; i++) {                   // open addressing; a table that is full evicts (a thread that died)
        struct sve_state *s = &g_sve[(h + (unsigned)i) % SVE_SLOTS];
        u64 k = __atomic_load_n(&s->key, __ATOMIC_ACQUIRE);
        if (k == key) return s;
        if (!k) { u64 z = 0; if (__atomic_compare_exchange_n(&s->key, &z, key, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return s; if (z == key) return s; }
    }
    struct sve_state *s = &g_sve[h % SVE_SLOTS];
    for (int i = 0; i < 17; i++) ((u16 *)s->p)[i < 16 ? i : 0] = 0;
    s->ffr = 0; __atomic_store_n(&s->key, key, __ATOMIC_RELEASE);
    return s;
}

typedef u16 __attribute__((may_alias)) sve_u16a;
typedef u32 __attribute__((may_alias)) sve_u32a;
typedef u64 __attribute__((may_alias)) sve_u64a;

#define SB(hi, lo) ((w >> (lo)) & ((1u << ((hi) - (lo) + 1)) - 1))

static inline u64 sve_get(const u8 *z, int i, int es) {
    switch (es) { case 1: return z[i]; case 2: return ((const sve_u16a *)z)[i]; case 4: return ((const sve_u32a *)z)[i]; default: return ((const sve_u64a *)z)[i]; }
}
static inline void sve_put(u8 *z, int i, int es, u64 v) {
    switch (es) { case 1: z[i] = (u8)v; break; case 2: ((sve_u16a *)z)[i] = (u16)v; break; case 4: ((sve_u32a *)z)[i] = (u32)v; break; default: ((sve_u64a *)z)[i] = v; break; }
}
static inline u64 sve_mask(int es) { return es == 8 ? ~0UL : ((1UL << (es * 8)) - 1); }
static inline u64 sve_sext(u64 v, int es) { int sh = 64 - es * 8; return (u64)((sve_s64)(v << sh) >> sh); }
static inline int sve_act(u16 pg, int i, int es) { return (pg >> (i * es)) & 1; }
static inline int sve_esz(u32 sz) { return 1 << sz; }

// ---- flags: PredTest(mask, result, esize)
static void sve_predtest(u64 *pstate, u16 mask, u16 res, int es) {
    int n = 16 / es, first = -1, last = -1, any = 0;
    for (int i = 0; i < n; i++) if (sve_act(mask, i, es)) { if (first < 0) first = i; last = i; if (sve_act(res, i, es)) any = 1; }
    u64 N = first >= 0 && sve_act(res, first, es), Z = !any, C = !(last >= 0 && sve_act(res, last, es));
    *pstate = (*pstate & ~0xf0000000UL) | N << 31 | Z << 30 | C << 29;
}

// decode pattern -> element count for a vector of n elements (pattern ALL, VLx, POW2, MULx)
static int sve_pat(int pat, int n) {
    int c;
    switch (pat) {
    case 0: c = 1; while (c * 2 <= n) c *= 2; return c;
    case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: return pat <= n ? pat : 0;
    case 9: return 16 <= n ? 16 : 0;
    case 10: return 32 <= n ? 32 : 0;
    case 11: return 64 <= n ? 64 : 0;
    case 12: return 128 <= n ? 128 : 0;
    case 13: return 256 <= n ? 256 : 0;
    case 29: return n - n % 4;
    case 30: return n - n % 3;
    case 31: return n;
    default: return 0;
    }
}

// bitmask immediate (N:immr:imms), as in the logical-immediate instructions of the base set
static int sve_bitmask(u32 imm13, u64 *out) {
    int N = (int)((imm13 >> 12) & 1), immr = (int)((imm13 >> 6) & 63), imms = (int)(imm13 & 63);
    u32 v = (u32)(N << 6 | (~imms & 63));
    if (!v) return 0;
    int len = 31 - __builtin_clz(v);
    if (len < 1) return 0;
    int esize = 1 << len, levels = esize - 1, S = imms & levels, R = immr & levels;
    if (S == levels) return 0;
    u64 welem = (1UL << (S + 1)) - 1;
    u64 emask = esize == 64 ? ~0UL : ((1UL << esize) - 1);
    u64 rot = R ? (((welem >> R) | (welem << (esize - R))) & emask) : welem;
    u64 r = 0;
    for (int i = 0; i < 64; i += esize) r |= rot << i;
    *out = r;
    return 1;
}

static inline u64 sve_xrd_sp(const struct isa_regs *r, int n) { return n == 31 ? r->sp : r->x[n]; }

// predicate bit i*es set in every active element: expand a per-element boolean into a predicate
#define SVE_ELEMS(es) (16 / (es))

// ---- contiguous loads and stores. nreg = 1..4 structure registers; msz = bytes in memory per element, esz = bytes in the register.
static void sve_ldst(u8 *v, u16 pg, u64 addr, int zt, int nreg, int msz, int esz, int sgn, int store) {
    int n = SVE_ELEMS(esz);
    for (int i = 0; i < n; i++) {
        if (!sve_act(pg, i, esz)) { if (!store) for (int k = 0; k < nreg; k++) sve_put(v + ((zt + k) & 31) * 16, i, esz, 0); continue; }
        for (int k = 0; k < nreg; k++) {
            u8 *z = v + ((zt + k) & 31) * 16;
            u64 a = addr + (u64)((i * nreg + k) * msz);
            if (store) {
                u64 x = sve_get(z, i, esz);
                switch (msz) { case 1: *(volatile u8 *)a = (u8)x; break; case 2: *(volatile sve_u16a *)a = (u16)x; break;
                               case 4: *(volatile sve_u32a *)a = (u32)x; break; default: *(volatile sve_u64a *)a = x; break; }
            } else {
                u64 x;
                switch (msz) { case 1: x = *(volatile u8 *)a; break; case 2: x = *(volatile sve_u16a *)a; break;
                               case 4: x = *(volatile sve_u32a *)a; break; default: x = *(volatile sve_u64a *)a; break; }
                if (sgn) x = sve_sext(x, msz);
                sve_put(z, i, esz, x & sve_mask(esz));
            }
        }
    }
}

// ld1 dtype: 4 bits -> (msz, esz, signed)
static int sve_dtype(int dt, int *msz, int *esz, int *sgn) {
    static const signed char T[16][3] = {
        {1, 1, 0}, {1, 2, 0}, {1, 4, 0}, {1, 8, 0}, {4, 8, 1}, {2, 2, 0}, {2, 4, 0}, {2, 8, 0},
        {2, 8, 1}, {2, 4, 1}, {4, 4, 0}, {4, 8, 0}, {1, 8, 1}, {1, 4, 1}, {1, 2, 1}, {8, 8, 0} };
    *msz = T[dt][0]; *esz = T[dt][1]; *sgn = T[dt][2];
    return 1;
}

// the integer ops of one element
static u64 sve_binop(int op, u64 a, u64 b, int es) {
    u64 m = sve_mask(es);
    switch (op) {
    case 0: return (a + b) & m;                                          // add
    case 1: return (a - b) & m;                                          // sub
    case 2: return (b - a) & m;                                          // subr
    case 3: return (a * b) & m;                                          // mul
    case 4: return (u64)(((sve_s64)sve_sext(a, es) > (sve_s64)sve_sext(b, es)) ? a : b);        // smax
    case 5: return a > b ? a : b;                                        // umax
    case 6: return (u64)(((sve_s64)sve_sext(a, es) < (sve_s64)sve_sext(b, es)) ? a : b);        // smin
    case 7: return a < b ? a : b;                                        // umin
    case 8: { sve_s64 x = (sve_s64)sve_sext(a, es), y = (sve_s64)sve_sext(b, es); return (u64)(x > y ? x - y : y - x) & m; }   // sabd
    case 9: return (a > b ? a - b : b - a) & m;                          // uabd
    case 10: { sve_s128 x = (sve_s64)sve_sext(a, es), y = (sve_s64)sve_sext(b, es); return (u64)((x * y) >> (es * 8)) & m; }                 // smulh
    case 11: { sve_u128 x = a, y = b; return (u64)((x * y) >> (es * 8)) & m; }                     // umulh
    case 12: { sve_s64 x = (sve_s64)sve_sext(a, es), y = (sve_s64)sve_sext(b, es);                 // sdiv
               if (y == 0) return 0; if (es == 8 && x == (sve_s64)(1UL << 63) && y == -1) return a; return (u64)(x / y) & m; }
    case 13: return b ? (a / b) & m : 0;                                 // udiv
    case 14: { sve_s64 x = (sve_s64)sve_sext(b, es), y = (sve_s64)sve_sext(a, es);                 // sdivr
               if (y == 0) return 0; if (es == 8 && x == (sve_s64)(1UL << 63) && y == -1) return b; return (u64)(x / y) & m; }
    case 15: return a ? (b / a) & m : 0;                                 // udivr
    case 16: return a | b;  case 17: return a ^ b;  case 18: return a & b;  case 19: return a & ~b & m;   // orr eor and bic
    case 20: { u64 s = (b > (u64)(es * 8)) ? (u64)(es * 8) : b; sve_s64 x = (sve_s64)sve_sext(a, es); if (s >= 64) s = 63; return (u64)(x >> s) & m; }   // asr (saturating the count)
    case 21: return b >= (u64)(es * 8) ? 0 : (a >> b);                  // lsr
    case 22: return b >= (u64)(es * 8) ? 0 : (a << b) & m;              // lsl
    case 24: { u64 s = a > (u64)(es * 8) ? (u64)(es * 8) : a; sve_s64 x = (sve_s64)sve_sext(b, es); if (s >= 64) s = 63; return (u64)(x >> s) & m; }  // asrr
    case 25: return a >= (u64)(es * 8) ? 0 : (b >> a);                  // lsrr
    case 26: return a >= (u64)(es * 8) ? 0 : (b << a) & m;              // lslr
    case 27: { u64 r = a + b; if (r > m || r < a) r = m; return es == 8 ? ((a + b) < a ? m : a + b) : (r > m ? m : r); }   // uqadd
    case 28: return a > b ? a - b : 0;                                   // uqsub
    case 29: { sve_s128 r = (sve_s128)(sve_s64)sve_sext(a, es) + (sve_s64)sve_sext(b, es); sve_s128 hi = ((sve_s128)1 << (es * 8 - 1)) - 1, lo = -hi - 1;
               if (r > hi) r = hi; if (r < lo) r = lo; return (u64)r & m; }   // sqadd
    case 30: { sve_s128 r = (sve_s128)(sve_s64)sve_sext(a, es) - (sve_s64)sve_sext(b, es); sve_s128 hi = ((sve_s128)1 << (es * 8 - 1)) - 1, lo = -hi - 1;
               if (r > hi) r = hi; if (r < lo) r = lo; return (u64)r & m; }   // sqsub
    }
    return 0;
}
#define SO_ADD 0
#define SO_SUB 1
#define SO_SUBR 2
#define SO_MUL 3
#define SO_SMAX 4
#define SO_UMAX 5
#define SO_SMIN 6
#define SO_UMIN 7
#define SO_SABD 8
#define SO_UABD 9
#define SO_SMULH 10
#define SO_UMULH 11
#define SO_SDIV 12
#define SO_UDIV 13
#define SO_SDIVR 14
#define SO_UDIVR 15
#define SO_ORR 16
#define SO_EOR 17
#define SO_AND 18
#define SO_BIC 19
#define SO_ASR 20
#define SO_LSR 21
#define SO_LSL 22
#define SO_ASRR 24
#define SO_LSRR 25
#define SO_LSLR 26
#define SO_UQADD 27
#define SO_UQSUB 28
#define SO_SQADD 29
#define SO_SQSUB 30

// compare: returns 1 when the condition holds. cc: 0 eq 1 ne 2 ge 3 gt 4 lt 5 le 6 hs 7 hi 8 lo 9 ls
static int sve_cmp(int cc, u64 a, u64 b, int es) {
    sve_s64 x = (sve_s64)sve_sext(a, es), y = (sve_s64)sve_sext(b, es);
    switch (cc) {
    case 0: return a == b; case 1: return a != b; case 2: return x >= y; case 3: return x > y; case 4: return x < y; case 5: return x <= y;
    case 6: return a >= b; case 7: return a > b; case 8: return a < b; default: return a <= b;
    }
}

static int sve_emulate(struct isa_regs *r, u64 *pstate, u8 *v, u32 w) {
    if (((w >> 25) & 15) != 2 && ((w >> 25) & 15) != 5 && ((w >> 25) & 15) != 7) return 0;     // SVE: 0010 (data processing, predicates), 0101 (loads), 0111 (stores)
    struct sve_state *S = sve_state();
    u16 *P = S->p;
    #define Z(n) (v + (n) * 16)
    #define DONE(nm) do { g_sve_name = nm; return ISA_SVE; } while (0)

    // ---- vector length: rdvl / addvl / addpl
    if ((w & 0xfffff800u) == 0x04bf5000u) { long imm = (long)SB(10, 5); if (imm > 31) imm -= 64; isa_wr(r, (int)SB(4, 0), (u64)(imm * 16)); DONE("rdvl"); }
    if ((w & 0xffe0f800u) == 0x04205000u || (w & 0xffe0f800u) == 0x04605000u) {
        long imm = (long)SB(10, 5); if (imm > 31) imm -= 64;
        u64 val = sve_xrd_sp(r, (int)SB(20, 16)) + (u64)(imm * ((w >> 22) & 1 ? 2 : 16));
        int rd = (int)SB(4, 0); if (rd == 31) r->sp = val; else r->x[rd] = val;
        DONE("addvl");
    }
    // ---- element counts: cntb/h/w/d, inc/dec (scalar and vector)
    if ((w & 0xff20f800u) == 0x0420e000u) {
        int es = sve_esz(SB(23, 22)), n = SVE_ELEMS(es), cnt = sve_pat((int)SB(9, 5), n) * ((int)SB(19, 16) + 1), rd = (int)SB(4, 0);
        if (!SB(20, 20)) { if (SB(10, 10)) return 0; isa_wr(r, rd, (u64)cnt); DONE("cnt"); }
        u64 cur = isa_rd(r, rd); isa_wr(r, rd, SB(10, 10) ? cur - (u64)cnt : cur + (u64)cnt); DONE("incdec");
    }
    if ((w & 0xff30f800u) == 0x0430c000u && SB(23, 22)) {
        int es = sve_esz(SB(23, 22)), n = SVE_ELEMS(es), cnt = sve_pat((int)SB(9, 5), n) * ((int)SB(19, 16) + 1), zd = (int)SB(4, 0);
        for (int i = 0; i < n; i++) { u64 x = sve_get(Z(zd), i, es); sve_put(Z(zd), i, es, (SB(10, 10) ? x - (u64)cnt : x + (u64)cnt) & sve_mask(es)); }
        DONE("incdec.z");
    }
    // ---- ptrue / ptrues / pfalse
    if ((w & 0xfffffff0u) == 0x2518e400u) { P[SB(3, 0)] = 0; DONE("pfalse"); }
    if ((w & 0xff3efc10u) == 0x2518e000u) {
        int es = sve_esz(SB(23, 22)), n = SVE_ELEMS(es), c = sve_pat((int)SB(9, 5), n), pd = (int)SB(3, 0);
        u16 m = 0; for (int i = 0; i < c; i++) m |= (u16)(1u << (i * es));
        P[pd] = m; if (SB(16, 16)) sve_predtest(pstate, m, m, es);      // (the mask of the test is the result itself)
        DONE("ptrue");
    }
    // ---- while<cc>: lt / le / lo / ls (the ge / gt ones are SVE2)
    if ((w & 0xff20e000u) == 0x25200000u && SB(10, 10)) {
        int es = sve_esz(SB(23, 22)), n = SVE_ELEMS(es), sf = (int)SB(12, 12), un = (int)SB(11, 11), eq = (int)SB(4, 4);
        u64 a = isa_rd(r, (int)SB(9, 5)), b = isa_rd(r, (int)SB(20, 16));
        if (!sf) { if (un) { a &= 0xffffffffUL; b &= 0xffffffffUL; } else { a = (u64)(sve_s64)(int)a; b = (u64)(sve_s64)(int)b; } }
        u16 m = 0; int ok = 1;
        for (int i = 0; i < n && ok; i++) {
            int c;
            if (un) { sve_u128 x = (sve_u128)a + (u64)i, y = b; c = eq ? x <= y : x < y; }
            else { sve_s128 x = (sve_s128)(sve_s64)a + i, y = (sve_s64)b; c = eq ? x <= y : x < y; }
            if (c) m |= (u16)(1u << (i * es)); else ok = 0;
        }
        P[SB(3, 0)] = m; sve_predtest(pstate, 0xffff, m, es);
        DONE("while");
    }
    // ---- predicate logical: and bic eor sel orr orn nor nand (+ flag setting forms)
    if ((w & 0xff30c000u) == 0x25004000u) {
        int op = (int)SB(23, 23), s = (int)SB(22, 22), o2 = (int)SB(9, 9), o3 = (int)SB(4, 4);
        u16 g = P[SB(13, 10)], n = P[SB(8, 5)], m = P[SB(19, 16)], res;
        if (!op && !s && o2 && o3) { res = (u16)((g & n) | (~g & m)); P[SB(3, 0)] = res; DONE("psel"); }   // sel
        u16 t;
        switch ((op << 2) | (o2 << 1) | o3) {
        case 0: t = n & m; break;           // and
        case 1: t = n & ~m; break;          // bic
        case 2: t = n ^ m; break;           // eor
        case 4: t = n | m; break;           // orr
        case 5: t = n | ~m; break;          // orn
        case 6: t = ~(n | m); break;        // nor
        case 7: t = ~(n & m); break;        // nand
        default: return 0;
        }
        res = (u16)(t & g); P[SB(3, 0)] = res;
        if (s) sve_predtest(pstate, g, res, 1);
        DONE("plogic");
    }
    if ((w & 0xffffc21fu) == 0x2550c000u) { sve_predtest(pstate, P[SB(13, 10)], P[SB(8, 5)], 1); DONE("ptest"); }
    // ---- predicate permutes: elements are es-bit chunks of the predicate, moved whole
    #define PCH(x, i) (((x) >> ((i) * es)) & ((1u << es) - 1))
    if ((w & 0xff30e210u) == 0x05204000u) {
        int es = sve_esz(SB(23, 22)), n = SVE_ELEMS(es), opc = (int)SB(12, 10);
        if (opc > 5) return 0;
        u16 a = P[SB(8, 5)], b = P[SB(19, 16)], res = 0;
        for (int i = 0; i < n; i++) {
            u32 c;
            switch (opc) {
            case 0: c = i & 1 ? PCH(b, i / 2) : PCH(a, i / 2); break;
            case 1: c = i & 1 ? PCH(b, n / 2 + i / 2) : PCH(a, n / 2 + i / 2); break;
            case 2: c = i < n / 2 ? PCH(a, 2 * i) : PCH(b, 2 * (i - n / 2)); break;
            case 3: c = i < n / 2 ? PCH(a, 2 * i + 1) : PCH(b, 2 * (i - n / 2) + 1); break;
            case 4: c = i & 1 ? PCH(b, i - 1) : PCH(a, i); break;
            default: c = i & 1 ? PCH(b, i) : PCH(a, i + 1); break;
            }
            res |= (u16)(c << (i * es));
        }
        P[SB(3, 0)] = res; DONE("pperm");
    }
    if ((w & 0xff3ffe10u) == 0x05344000u) {
        int es = sve_esz(SB(23, 22)), n = SVE_ELEMS(es); u16 a = P[SB(8, 5)], res = 0;
        for (int i = 0; i < n; i++) res |= (u16)(PCH(a, n - 1 - i) << (i * es));
        P[SB(3, 0)] = res; DONE("prev");
    }
    if ((w & 0xfffffe10u) == 0x05304000u || (w & 0xfffffe10u) == 0x05314000u) {                                                // punpklo / punpkhi
        u16 a = P[SB(8, 5)], res = 0; int hi = (int)SB(16, 16);
        for (int i = 0; i < 8; i++) if ((a >> (i + (hi ? 8 : 0))) & 1) res |= (u16)(1u << (2 * i));
        P[SB(3, 0)] = res; DONE("punpk");
    }
    // ---- loads and stores
    if ((w & 0xffc0e000u) == 0x85804000u || (w & 0xffc0e000u) == 0xe5804000u) {                                                // ldr / str Z
        long imm = (long)(SB(21, 16) << 3 | SB(12, 10)); if (imm & 0x100) imm -= 0x200;
        u64 a = sve_xrd_sp(r, (int)SB(9, 5)) + (u64)(imm * 16); u8 *z = Z(SB(4, 0));
        for (int i = 0; i < 16; i++) { if (w >> 31 & 1 && !(w >> 30 & 1)) z[i] = *(volatile u8 *)(a + (u64)i); else *(volatile u8 *)(a + (u64)i) = z[i]; }
        DONE("ldrstr.z");
    }
    if ((w & 0xffc0e010u) == 0x85800000u || (w & 0xffc0e010u) == 0xe5800000u) {                                                // ldr / str P
        long imm = (long)(SB(21, 16) << 3 | SB(12, 10)); if (imm & 0x100) imm -= 0x200;
        u64 a = sve_xrd_sp(r, (int)SB(9, 5)) + (u64)(imm * 2); u16 *pp = &P[SB(3, 0)];
        if (w >> 31 & 1 && !(w >> 30 & 1)) { u16 x; ((u8 *)&x)[0] = *(volatile u8 *)a; ((u8 *)&x)[1] = *(volatile u8 *)(a + 1); *pp = x; }
        else { *(volatile u8 *)a = (u8)*pp; *(volatile u8 *)(a + 1) = (u8)(*pp >> 8); }
        DONE("ldrstr.p");
    }
    if ((w & 0xfe408000u) == 0x84408000u) {                                                                                    // ld1r: one element, to every active lane
        int msz, esz, sgn, dt = (int)(SB(24, 23) << 2 | SB(14, 13)); sve_dtype(dt, &msz, &esz, &sgn);
        u64 a = sve_xrd_sp(r, (int)SB(9, 5)) + (u64)(SB(21, 16) * (u32)msz), x; u16 pg = P[SB(12, 10)];
        switch (msz) { case 1: x = *(volatile u8 *)a; break; case 2: x = *(volatile sve_u16a *)a; break; case 4: x = *(volatile sve_u32a *)a; break; default: x = *(volatile sve_u64a *)a; break; }
        if (sgn) x = sve_sext(x, msz);
        for (int i = 0; i < SVE_ELEMS(esz); i++) sve_put(Z(SB(4, 0)), i, esz, sve_act(pg, i, esz) ? x & sve_mask(esz) : 0);
        DONE("ld1r");
    }
    // ---- prefetches (prfb / prfh / prfw / prfd, every addressing mode): hints, nothing to do
    if ((w & 0xffa08010u) == 0x84200000u || (w & 0xffa08010u) == 0xc4200000u ||          // scalar + vector, 32-bit offsets
        (w & 0xfe60e010u) == 0x8400c000u ||                                              // scalar + scalar
        (w & 0xffc08010u) == 0x85c00000u ||                                              // scalar + imm6
        (w & 0xffe08010u) == 0xc4608000u ||                                              // scalar + vector, 64-bit scaled
        (w & 0xfe60e010u) == 0x8300e000u || (w & 0xfe60e010u) == 0xc300e000u)            // vector + imm5
        DONE("prf");
    // ---- gather loads (ld1 / ld1s, no first-fault) and scatter stores: 32-bit (.s) and 64-bit (.d) elements, offsets in a vector
    if (((w >> 25) & 127) == 0x42 || ((w >> 25) & 127) == 0x62 || ((w >> 25) & 127) == 0x72 || 0) {
        int top = (int)(w >> 25 & 127), ld = top != 0x72;                                  // 0x42: 84/85 (.s loads), 0x62: c4/c5 (.d loads), 0x72: e4/e5 stores (checked below)
        if (top == 0x72) { if ((w >> 29 & 7) != 7) goto not_gs; }
        int msz = (int)SB(24, 23), mb = 1 << msz, kind, esz, xs = 0, scaled = 0, sgn = 0;
        u16 pg = P[SB(12, 10)]; int zt = (int)SB(4, 0), rn = (int)SB(9, 5), zm = (int)SB(20, 16);
        if (ld) {
            esz = top == 0x42 ? 4 : 8;
            if (SB(13, 13)) goto not_gs;                                                 // first-fault forms
            sgn = !SB(14, 14);
            if (!SB(15, 15)) { kind = 0; xs = (int)SB(22, 22); scaled = (int)SB(21, 21); }                         // scalar + 32-bit offsets (uxtw / sxtw)
            else if (SB(22, 21) == 1) kind = 2;                                          // vector + imm5
            else if (esz == 8 && SB(22, 21) >= 2) { kind = 1; scaled = (int)SB(21, 21); }                         // scalar + 64-bit offsets
            else goto not_gs;
            if (msz >= (esz == 4 ? 3 : 4) || (msz == (esz == 4 ? 2 : 3) && sgn)) goto not_gs;
            if (kind == 1 && esz != 8) goto not_gs;
        } else {
            // stores: bits 22:21 + 15:13
            int b2221 = (int)SB(22, 21), b15 = (int)SB(15, 15), b14 = (int)SB(14, 14), b13 = (int)SB(13, 13);
            if (!b15) goto not_gs;
            if (b13 && b14) goto not_gs;
            // forms: .s offsets 32-bit (22:21 = 10 unscaled, 11 scaled; b13 = 0, xs = b14); .d unpacked 32-bit (22:21 = 00 / 01; b13 = 0, xs = b14);
            //        .d 64-bit offsets (22:21 = 00 unscaled / 01 scaled, b13 = 1, b14 = 0); vector + imm (22:21 = 11 (.s) or 10 (.d), b13 = 1, b14 = 0)
            if (!b13) { kind = 0; xs = b14; scaled = b2221 & 1; esz = (b2221 & 2) ? 4 : 8; }
            else if (b14) goto not_gs;
            else if (b2221 < 2) { kind = 1; scaled = b2221 & 1; esz = 8; }
            else { kind = 2; esz = b2221 == 3 ? 4 : 8; }
            if (msz > (esz == 4 ? 2 : 3)) goto not_gs;
            if (kind != 2 && (b2221 & 1) && msz == 0) goto not_gs;                       // no scaled form of st1b
        }
        u8 tmp[16];
        for (int i = 0; i < 16; i++) tmp[i] = Z(zt)[i];
        for (int i = 0; i < SVE_ELEMS(esz); i++) {
            if (!sve_act(pg, i, esz)) { if (ld) sve_put(tmp, i, esz, 0); continue; }
            u64 a;
            if (kind == 2) { u64 base = sve_get(Z(ld ? rn : rn), i, esz); a = base + (u64)(SB(20, 16) * (u32)mb); }
            else {
                u64 off = sve_get(Z(zm), i, esz);
                if (kind == 0) off = xs ? (u64)(sve_s64)(int)off : (u64)(u32)off;
                a = sve_xrd_sp(r, rn) + (off << (scaled ? msz : 0));
            }
            if (ld) {
                u64 x; switch (mb) { case 1: x = *(volatile u8 *)a; break; case 2: x = *(volatile sve_u16a *)a; break; case 4: x = *(volatile sve_u32a *)a; break; default: x = *(volatile sve_u64a *)a; break; }
                if (sgn) x = sve_sext(x, mb);
                sve_put(tmp, i, esz, x & sve_mask(esz));
            } else {
                u64 x = sve_get(Z(zt), i, esz);
                switch (mb) { case 1: *(volatile u8 *)a = (u8)x; break; case 2: *(volatile sve_u16a *)a = (u16)x; break; case 4: *(volatile sve_u32a *)a = (u32)x; break; default: *(volatile sve_u64a *)a = x; break; }
            }
        }
        if (ld) for (int i = 0; i < 16; i++) Z(zt)[i] = tmp[i];
        DONE(ld ? "gather" : "scatter");
    }
    not_gs:
    if ((w >> 25 & 127) == 0x52 || (w >> 25 & 127) == 0x72) {                                                                  // a4..a5 loads, e4..e5 stores
        int st = (int)(w >> 30 & 1) /*0xa4 -> 0, 0xe4 -> 1*/, sel = (int)SB(15, 13), rn = (int)SB(9, 5), zt = (int)SB(4, 0);
        if ((w >> 29 & 7) != (st ? 7u : 5u)) return 0;
        u16 pg = P[SB(12, 10)]; int msz, esz, sgn = 0, nreg = 1; u64 addr; long imm;
        if (!st) {                                                                                                              // loads
            if (sel == 2 || sel == 5) {                                                                                         // ld1 (scalar + scalar | scalar + imm)
                if (sel == 5 && SB(20, 20)) return 0;                                                                           // ldnf1 / ldnt1 imm
                sve_dtype((int)SB(24, 21), &msz, &esz, &sgn);
                int n = SVE_ELEMS(esz);
                if (sel == 2) { if (SB(20, 16) == 31) return 0; addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz)); }
                else { imm = (long)SB(19, 16); if (imm & 8) imm -= 16; addr = sve_xrd_sp(r, rn) + (u64)(imm * n * msz); }
                sve_ldst(v, pg, addr, zt, 1, msz, esz, sgn, 0);
                DONE("ld1");
            }
            if ((sel == 6 || (sel == 7 && !SB(20, 20))) && SB(22, 21) == 0) {                                                  // ldnt1
                msz = esz = sve_esz(SB(24, 23)); int n = SVE_ELEMS(esz);
                if (sel == 6) { if (SB(20, 16) == 31) return 0; addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz)); }
                else { imm = (long)SB(19, 16); if (imm & 8) imm -= 16; addr = sve_xrd_sp(r, rn) + (u64)(imm * n * msz); }
                sve_ldst(v, pg, addr, zt, 1, msz, esz, 0, 0); DONE("ldnt1");
            }
            if ((sel == 0 || (sel == 1 && !SB(20, 20))) && SB(22, 21) == 0) {                                                  // ld1rq (one quadword = the whole vector)
                msz = esz = sve_esz(SB(24, 23));
                if (sel == 0) { if (SB(20, 16) == 31) return 0; addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz)); }
                else { imm = (long)SB(19, 16); if (imm & 8) imm -= 16; addr = sve_xrd_sp(r, rn) + (u64)(imm * 16); }
                if (sel == 1 && SB(20, 20)) return 0;
                sve_ldst(v, pg, addr, zt, 1, msz, esz, 0, 0); DONE("ld1rq");
            }
            if ((sel == 6 || sel == 7) && SB(22, 21) != 0 && !(sel == 7 && SB(20, 20))) {                                        // ld2 / ld3 / ld4
                nreg = (int)SB(22, 21) + 1; msz = esz = sve_esz(SB(24, 23)); int n = SVE_ELEMS(esz);
                if (sel == 6) { if (SB(20, 16) == 31) return 0; addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz)); }
                else { imm = (long)SB(19, 16); if (imm & 8) imm -= 16; addr = sve_xrd_sp(r, rn) + (u64)(imm * n * msz * nreg); }
                sve_ldst(v, pg, addr, zt, nreg, msz, esz, 0, 0);
                DONE("ldN");
            }
            return 0;
        }
        // stores
        if (sel == 2 && SB(22, 21) >= (u32)0 && SB(24, 23) <= 3) {                                                              // st1 scalar + scalar
            msz = sve_esz(SB(24, 23)); esz = sve_esz(SB(22, 21)); if (esz < msz) return 0;
            if (SB(20, 16) == 31) return 0;
            addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz));
            sve_ldst(v, pg, addr, zt, 1, msz, esz, 0, 1); DONE("st1");
        }
        if (sel == 7 && !SB(20, 20)) {                                                                                          // st1 scalar + imm
            msz = sve_esz(SB(24, 23)); esz = sve_esz(SB(22, 21)); if (esz < msz) return 0;
            int n = SVE_ELEMS(esz); imm = (long)SB(19, 16); if (imm & 8) imm -= 16;
            addr = sve_xrd_sp(r, rn) + (u64)(imm * n * msz);
            sve_ldst(v, pg, addr, zt, 1, msz, esz, 0, 1); DONE("st1");
        }
        if (sel == 3 && SB(22, 21) == 0) {                                                                                      // stnt1 scalar + scalar
            msz = esz = sve_esz(SB(24, 23)); if (SB(20, 16) == 31) return 0;
            addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz));
            sve_ldst(v, pg, addr, zt, 1, msz, esz, 0, 1); DONE("stnt1");
        }
        if (sel == 7 && SB(20, 20) && SB(22, 21) == 0) {                                                                        // stnt1 scalar + imm
            msz = esz = sve_esz(SB(24, 23)); int n = SVE_ELEMS(esz); imm = (long)SB(19, 16); if (imm & 8) imm -= 16;
            addr = sve_xrd_sp(r, rn) + (u64)(imm * n * msz);
            sve_ldst(v, pg, addr, zt, 1, msz, esz, 0, 1); DONE("stnt1");
        }
        if (sel == 3 && SB(22, 21) != 0) {                                                                                      // st2 / st3 / st4 scalar + scalar
            nreg = (int)SB(22, 21) + 1; msz = esz = sve_esz(SB(24, 23));
            if (SB(20, 16) == 31) return 0;
            addr = sve_xrd_sp(r, rn) + (isa_rd(r, (int)SB(20, 16)) << __builtin_ctz((unsigned)msz));
            sve_ldst(v, pg, addr, zt, nreg, msz, esz, 0, 1); DONE("stN");
        }
        if (sel == 7 && SB(20, 20) && SB(22, 21) != 0) {                                                                        // st2 / st3 / st4 scalar + imm
            nreg = (int)SB(22, 21) + 1; msz = esz = sve_esz(SB(24, 23)); int n = SVE_ELEMS(esz);
            imm = (long)SB(19, 16); if (imm & 8) imm -= 16;
            addr = sve_xrd_sp(r, rn) + (u64)(imm * n * msz * nreg);
            sve_ldst(v, pg, addr, zt, nreg, msz, esz, 0, 1); DONE("stN");
        }
        return 0;
    }
    // ---- from here on: Z / P data processing, group 0x04 / 0x05 / 0x25 / 0x24
    int size = (int)SB(23, 22), es = sve_esz((u32)size), n = SVE_ELEMS(es);
    int zd = (int)SB(4, 0), zn = (int)SB(9, 5), zm = (int)SB(20, 16);
    u64 m = sve_mask(es);

    if ((w & 0xff20e000u) == 0x04200000u && SB(12, 10) != 2 && SB(12, 10) != 3) {                                              // add sub sqadd uqadd sqsub uqsub (unpredicated)
        static const signed char OP[8] = { SO_ADD, SO_SUB, -1, -1, SO_SQADD, SO_UQADD, SO_SQSUB, SO_UQSUB };
        int op = OP[SB(12, 10)]; for (int i = 0; i < n; i++) sve_put(Z(zd), i, es, sve_binop(op, sve_get(Z(zn), i, es), sve_get(Z(zm), i, es), es));
        DONE("addsub");
    }
    if ((w & 0xff20fc00u) == 0x04203000u) {                                                                                    // and orr eor bic (unpredicated)
        static const signed char OP[4] = { SO_AND, SO_ORR, SO_EOR, SO_BIC };
        u64 *a = (u64 *)Z(zn), *b = (u64 *)Z(zm), *d = (u64 *)Z(zd); int op = OP[SB(23, 22)];
        for (int i = 0; i < 2; i++) { u64 x = a[i], y = b[i]; d[i] = op == SO_AND ? x & y : op == SO_ORR ? x | y : op == SO_EOR ? x ^ y : x & ~y; }
        DONE("logic");
    }
    if ((w & 0xff20f000u) == 0x04206000u && SB(11, 10) != 1) {                                                                 // mul smulh umulh (unpredicated, SVE2)
        int op = SB(11, 10) == 0 ? SO_MUL : SB(11, 10) == 2 ? SO_SMULH : SO_UMULH;
        for (int i = 0; i < n; i++) sve_put(Z(zd), i, es, sve_binop(op, sve_get(Z(zn), i, es), sve_get(Z(zm), i, es), es));
        DONE("mul");
    }
    // predicated binary: add sub subr / smax umax smin umin sabd uabd / mul smulh umulh sdiv udiv sdivr udivr / orr eor and bic
    if ((w & 0xff20e000u) == 0x04000000u && SB(20, 19) <= 3) {
        static const signed char OP[4][8] = {
            { SO_ADD, SO_SUB, -1, SO_SUBR, -1, -1, -1, -1 },
            { SO_SMAX, SO_UMAX, SO_SMIN, SO_UMIN, SO_SABD, SO_UABD, -1, -1 },
            { SO_MUL, -1, SO_SMULH, SO_UMULH, SO_SDIV, SO_UDIV, SO_SDIVR, SO_UDIVR },
            { SO_ORR, SO_EOR, SO_AND, SO_BIC, -1, -1, -1, -1 } };
        int op = OP[SB(20, 19)][SB(18, 16)]; if (op < 0) return 0;
        if ((op == SO_SDIV || op == SO_UDIV || op == SO_SDIVR || op == SO_UDIVR) && size < 2) return 0;
        u16 pg = P[SB(12, 10)]; int zdn = (int)SB(4, 0), zmm = (int)SB(9, 5);
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) sve_put(Z(zdn), i, es, sve_binop(op, sve_get(Z(zdn), i, es), sve_get(Z(zmm), i, es), es));
        DONE("pbin");
    }
    // predicated reductions
    if ((w & 0xff20e000u) == 0x04002000u) {
        int g = (int)SB(20, 19), o = (int)SB(18, 16); u16 pg = P[SB(12, 10)];
        sve_u128 acc = 0; int ok = 1, first = 1; sve_s128 sacc = 0; int mode;     // mode: 0 uaddv 1 saddv 2 smax 3 umax 4 smin 5 umin 6 orv 7 eorv 8 andv
        if (g == 0 && o == 0 && size != 3) mode = 1; else if (g == 0 && o == 1) mode = 0;
        else if (g == 1 && o <= 3) mode = 2 + o;
        else if (g == 3 && o <= 2) mode = 6 + o; else return 0;
        u64 res = 0;
        for (int i = 0; i < n; i++) {
            if (!sve_act(pg, i, es)) continue;
            u64 x = sve_get(Z(zn), i, es); sve_s64 sx = (sve_s64)sve_sext(x, es);
            switch (mode) {
            case 0: acc += x; break;
            case 1: sacc += sx; break;
            case 2: if (first || sx > (sve_s64)res) res = (u64)sx; break;
            case 3: if (first || x > res) res = x; break;
            case 4: if (first || sx < (sve_s64)res) res = (u64)sx; break;
            case 5: if (first || x < res) res = x; break;
            case 6: res |= x; break;
            case 7: res ^= x; break;
            default: if (first) res = x; else res &= x; break;
            }
            first = 0;
        }
        (void)ok;
        if (mode == 0) res = (u64)acc; else if (mode == 1) res = (u64)sacc;
        else if (first) { if (mode == 2) res = (u64)(-(sve_s64)(1UL << (es * 8 - 1))) ; if (mode == 2) res = 1UL << (es * 8 - 1); else if (mode == 3 || mode == 6 || mode == 7) res = 0; else if (mode == 4) res = (1UL << (es * 8 - 1)) - 1; else if (mode == 5) res = m; else res = m; }
        res &= (mode == 0 || mode == 1) ? ~0UL : m;
        u64 *d = (u64 *)Z(zd); d[0] = res; d[1] = 0;
        DONE("reduce");
    }
    // predicated unary: sxt* uxt* abs neg cls clz cnt cnot not
    if ((w & 0xff30e000u) == 0x0410a000u) {
        int op = (int)SB(19, 16); u16 pg = P[SB(12, 10)];
        if (op >= 15) return 0;
        if (op <= 5) { int from = (op >> 1) + 1 == 1 ? 1 : (op >> 1) == 1 ? 2 : 4; if (from >= es) return 0; (void)from; }
        for (int i = 0; i < n; i++) {
            if (!sve_act(pg, i, es)) continue;
            u64 x = sve_get(Z(zn), i, es), o;
            switch (op) {
            case 0: o = sve_sext(x & 0xff, 1); break;  case 1: o = x & 0xff; break;
            case 2: o = sve_sext(x & 0xffff, 2); break; case 3: o = x & 0xffff; break;
            case 4: o = sve_sext(x & 0xffffffffUL, 4); break; case 5: o = x & 0xffffffffUL; break;
            case 6: { sve_s64 s = (sve_s64)sve_sext(x, es); o = (u64)(s < 0 ? -s : s); break; }
            case 7: o = (u64)(-(sve_s64)sve_sext(x, es)); break;
            case 8: { u64 s = sve_sext(x, es); u64 t = (s ^ (s << 1)) & ~1UL; (void)t; int c = 0; int sb = (int)((x >> (es * 8 - 1)) & 1); for (int b = es * 8 - 2; b >= 0; b--) { if (((x >> b) & 1) == (u64)sb) c++; else break; } o = (u64)c; break; }  // cls
            case 9: { int c = 0; for (int b = es * 8 - 1; b >= 0; b--) { if ((x >> b) & 1) break; c++; } o = (u64)c; break; }       // clz
            case 10: o = (u64)__builtin_popcountl(x & m); break;
            case 11: o = (x & m) == 0; break;
            case 14: o = ~x; break;
            default: return 0;
            }
            sve_put(Z(zd), i, es, o & m);
        }
        DONE("unary");
    }
    // multiply-add: mla mls (Zda += / -= Zn * Zm), mad msb (Zdn = Zdn * Zm +/- Za)
    if ((w & 0xff200000u) == 0x04000000u && SB(15, 15) == 0 && SB(14, 14) == 1) {
        int op = (int)SB(14, 13); (void)op; u16 pg = P[SB(12, 10)];
        int sub = (int)SB(13, 13);
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) {
            u64 a = sve_get(Z(zd), i, es), b = sve_get(Z(zn), i, es), c = sve_get(Z(zm), i, es);
            sve_put(Z(zd), i, es, (sub ? a - b * c : a + b * c) & m);
        }
        DONE("mla");
    }
    if ((w & 0xff20c000u) == 0x0400c000u) {                                                                                    // mad msb
        int sub = (int)SB(13, 13); u16 pg = P[SB(12, 10)]; int zdn = (int)SB(4, 0), zmm = (int)SB(20, 16), za = (int)SB(9, 5);
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) {
            u64 a = sve_get(Z(zdn), i, es), b = sve_get(Z(zmm), i, es), c = sve_get(Z(za), i, es);
            sve_put(Z(zdn), i, es, (sub ? c - a * b : c + a * b) & m);
        }
        DONE("mad");
    }
    // shifts by immediate (unpredicated)
    if ((w & 0xff20f000u) == 0x04209000u && SB(11, 10) != 2) {
        u32 tsz = SB(23, 22) << 2 | SB(20, 19), imm3 = SB(18, 16);
        if (!tsz) return 0;
        int lg = 31 - __builtin_clz(tsz); int e = 1 << lg; int bits = 8 << lg; u32 tv = tsz << 3 | imm3;
        u32 amt = SB(11, 10) == 3 ? tv - (u32)bits : (u32)(2 * bits) - tv;
        int op = SB(11, 10) == 0 ? SO_ASR : SB(11, 10) == 1 ? SO_LSR : SO_LSL;
        int nn = SVE_ELEMS(e);
        for (int i = 0; i < nn; i++) sve_put(Z(zd), i, e, sve_binop(op, sve_get(Z(zn), i, e), amt, e));
        DONE("shimm");
    }
    // shifts / asrd by immediate (predicated)
    if ((w & 0xff30e000u) == 0x04008000u && SB(18, 16) != 2 && (SB(19, 16) == 0 || SB(19, 16) == 1 || SB(19, 16) == 3 || SB(19, 16) == 4)) {
        u32 tsz = SB(23, 22) << 2 | SB(9, 8), imm3 = SB(7, 5); u16 pg = P[SB(12, 10)];
        if (!tsz) return 0;
        int lg = 31 - __builtin_clz(tsz); int e = 1 << lg; int bits = 8 << lg; u32 tv = tsz << 3 | imm3; int nn = SVE_ELEMS(e);
        int opc = (int)SB(19, 16);
        for (int i = 0; i < nn; i++) {
            if (!sve_act(pg, i, e)) continue;
            u64 x = sve_get(Z(zd), i, e), o;
            u32 amt = opc == 3 ? tv - (u32)bits : (u32)(2 * bits) - tv;
            if (opc == 4) {                                                      // asrd: divide by 2^amt rounding towards zero
                sve_s128 s = (sve_s64)sve_sext(x, e); sve_s128 d = (sve_s128)1 << amt; o = (u64)((s + (s < 0 ? d - 1 : 0)) >> amt);
            } else o = sve_binop(opc == 0 ? SO_ASR : opc == 1 ? SO_LSR : SO_LSL, x, amt, e);
            sve_put(Z(zd), i, e, o & sve_mask(e));
        }
        DONE("shimm.p");
    }
    // shifts by vector (predicated): asr lsr lsl asrr lsrr lslr
    if ((w & 0xff38e000u) == 0x04108000u && (SB(18, 16) <= 1 || SB(18, 16) == 3 || SB(18, 16) == 4 || SB(18, 16) == 5 || SB(18, 16) == 7)) {
        static const signed char OP[8] = { SO_ASR, SO_LSR, -1, SO_LSL, SO_ASRR, SO_LSRR, -1, SO_LSLR };
        int op = OP[SB(18, 16)]; u16 pg = P[SB(12, 10)]; int zdn = (int)SB(4, 0), zmm = (int)SB(9, 5);
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) sve_put(Z(zdn), i, es, sve_binop(op, sve_get(Z(zdn), i, es), sve_get(Z(zmm), i, es), es));
        DONE("shvec");
    }
    // immediate arithmetic: add sub subr sqadd uqadd sqsub uqsub (imm8, <<8), min / max (imm8), mul (imm8), dup (imm8, <<8)
    if ((w & 0xff00c000u) == 0x2500c000u && (SB(21, 21) || 1)) {
        if (!SB(21, 21)) goto not_imm;
        int grp = (int)SB(20, 19), o = (int)SB(18, 16), sh = (int)SB(13, 13); u32 imm8 = SB(12, 5);
        if ((grp == 1 || grp == 2) && sh) return 0;
        u64 imm = imm8; if (sh) { if (size == 0) return 0; imm <<= 8; }
        int zdn = (int)SB(4, 0);
        if (grp == 3 && o == 0) {                                                  // dup (mov z, #imm)
            u64 val = sve_sext(imm8, 1) ; if (sh) val = (u64)((sve_s64)(signed char)imm8 * 256);
            for (int i = 0; i < n; i++) sve_put(Z(zdn), i, es, (u64)(sve_s64)val & m);
            DONE("dupimm");
        }
        if (grp == 3) return 0;
        for (int i = 0; i < n; i++) {
            u64 a = sve_get(Z(zdn), i, es), o2;
            if (grp == 0) { static const signed char OP[8] = { SO_ADD, SO_SUB, -1, SO_SUBR, SO_SQADD, SO_UQADD, SO_SQSUB, SO_UQSUB }; int op = OP[o]; if (op < 0) return 0;
                u64 b = imm & m; o2 = sve_binop(op, a, b, es); }
            else if (grp == 1) { if (o > 3) return 0; u64 b = (o & 1) ? (imm8 & m) : (sve_sext(imm8, 1) & m); o2 = sve_binop(o == 0 ? SO_SMAX : o == 1 ? SO_UMAX : o == 2 ? SO_SMIN : SO_UMIN, a, b, es); }
            else { if (o != 0) return 0; o2 = (a * (sve_sext(imm8, 1) & m)) & m; }
            sve_put(Z(zdn), i, es, o2);
        }
        DONE("immarith");
    }
    not_imm:
    // bitmask-immediate: orr eor and (Zdn), dupm
    if ((w & 0xff000000u) == 0x05000000u && SB(21, 18) == 0 && SB(23, 22) <= 3 && (w & 0x00380000u) == 0 && (w & 0x00fc0000u) == (w & 0x00c00000u)) {
        u64 pat; if (!sve_bitmask(SB(17, 5), &pat)) return 0;
        u64 *d = (u64 *)Z(zd); int opc = (int)SB(23, 22);
        if (opc == 3) { d[0] = d[1] = pat; DONE("dupm"); }
        for (int i = 0; i < 2; i++) d[i] = opc == 0 ? d[i] | pat : opc == 1 ? d[i] ^ pat : d[i] & pat;
        DONE("immlogic");
    }
    // index
    if ((w & 0xff20f000u) == 0x04204000u) {
        int k = (int)SB(11, 10); u64 a, b;
        a = (k & 1) ? isa_rd(r, zn) : (u64)(sve_s64)((int)(SB(9, 5) ^ 16) - 16);
        b = (k & 2) ? isa_rd(r, zm) : (u64)(sve_s64)((int)(SB(20, 16) ^ 16) - 16);
        for (int i = 0; i < n; i++) sve_put(Z(zd), i, es, (a + (u64)i * b) & m);
        DONE("index");
    }
    // dup (scalar) / dup (indexed) / insr
    if ((w & 0xff3ffc00u) == 0x05203800u) { u64 x = zn == 31 ? r->sp : r->x[zn]; for (int i = 0; i < n; i++) sve_put(Z(zd), i, es, x & m); DONE("dup"); }
    if ((w & 0xff20fc00u) == 0x05202000u) {
        u32 imm = SB(23, 22) << 5 | SB(20, 16); int lg;
        if (!(imm & 31)) { if (!SB(23, 22)) return 0; lg = 2 + 2; (void)lg; }
        int sz2 = __builtin_ctz(imm | 0x80); if (sz2 > 4) return 0; int e = 1 << sz2; int idx = (int)(imm >> (sz2 + 1)); int nn = SVE_ELEMS(e);
        u64 x = idx < nn ? sve_get(Z(zn), idx, e) : 0;
        for (int i = 0; i < nn; i++) sve_put(Z(zd), i, e, x);
        DONE("dupidx");
    }
    if ((w & 0xff3ffc00u) == 0x05243800u || (w & 0xff3ffc00u) == 0x05343800u) {                                                // insr (scalar | simd&fp)
        u64 x = (w >> 20 & 1) ? sve_get(Z(zn), 0, es) : isa_rd(r, zn); u8 *d = Z(zd);
        for (int i = n - 1; i > 0; i--) sve_put(d, i, es, sve_get(d, i - 1, es));
        sve_put(d, 0, es, x & m); DONE("insr");
    }
    // unpack
    if ((w & 0xff3cfc00u) == 0x05303800u && size) {
        int hi = (int)SB(16, 16), sg = !(int)SB(17, 17); int half = es / 2, nn = n;
        u8 tmp[16]; for (int i = 0; i < nn; i++) { u64 x = sve_get(Z(zn), i + (hi ? nn : 0), half); sve_put(tmp, i, es, (sg ? sve_sext(x, half) : x) & m); }
        for (int i = 0; i < 16; i++) Z(zd)[i] = tmp[i]; DONE("unpk");
    }
    // zip / uzp / trn (vector), rev (vector)
    if ((w & 0xff20e000u) == 0x05206000u && SB(12, 10) <= 5) {
        int opc = (int)SB(12, 10); u8 tmp[16];
        for (int i = 0; i < n; i++) {
            u64 x;
            switch (opc) {
            case 0: x = i & 1 ? sve_get(Z(zm), i / 2, es) : sve_get(Z(zn), i / 2, es); break;
            case 1: x = i & 1 ? sve_get(Z(zm), n / 2 + i / 2, es) : sve_get(Z(zn), n / 2 + i / 2, es); break;
            case 2: x = i < n / 2 ? sve_get(Z(zn), 2 * i, es) : sve_get(Z(zm), 2 * (i - n / 2), es); break;
            case 3: x = i < n / 2 ? sve_get(Z(zn), 2 * i + 1, es) : sve_get(Z(zm), 2 * (i - n / 2) + 1, es); break;
            case 4: x = i & 1 ? sve_get(Z(zm), i - 1, es) : sve_get(Z(zn), i, es); break;
            default: x = i & 1 ? sve_get(Z(zm), i, es) : sve_get(Z(zn), i + 1, es); break;
            }
            sve_put(tmp, i, es, x);
        }
        for (int i = 0; i < 16; i++) Z(zd)[i] = tmp[i]; DONE("zuz");
    }
    if ((w & 0xff3ffc00u) == 0x05383800u) { u8 tmp[16]; for (int i = 0; i < n; i++) sve_put(tmp, i, es, sve_get(Z(zn), n - 1 - i, es)); for (int i = 0; i < 16; i++) Z(zd)[i] = tmp[i]; DONE("rev"); }
    // cpy: immediate (zeroing / merging), scalar and simd&fp register (merging)
    if ((w & 0xff308000u) == 0x05100000u) {
        u16 pg = P[SB(19, 16)]; int mrg = (int)SB(14, 14), sh = (int)SB(13, 13); u32 imm8 = SB(12, 5);
        if (sh && size == 0) return 0;
        u64 val = (u64)(sve_s64)((signed char)imm8) << (sh ? 8 : 0);
        for (int i = 0; i < n; i++) { if (sve_act(pg, i, es)) sve_put(Z(zd), i, es, val & m); else if (!mrg) sve_put(Z(zd), i, es, 0); }
        DONE("cpyimm");
    }
    if ((w & 0xff3fe000u) == 0x0528a000u || (w & 0xff3fe000u) == 0x05208000u) {
        u16 pg = P[SB(12, 10)]; u64 x = (w >> 13 & 1) ? (zn == 31 ? r->sp : isa_rd(r, zn)) : sve_get(Z(zn), 0, es);
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) sve_put(Z(zd), i, es, x & m);
        DONE("cpyreg");
    }
    // sel (vector), movprfx
    if ((w & 0xff20c000u) == 0x0520c000u) { u16 pg = P[SB(13, 10)]; for (int i = 0; i < n; i++) sve_put(Z(zd), i, es, sve_act(pg, i, es) ? sve_get(Z(zn), i, es) : sve_get(Z(zm), i, es)); DONE("sel"); }
    if ((w & 0xfffffc00u) == 0x0420bc00u) { for (int i = 0; i < 16; i++) Z(zd)[i] = Z(zn)[i]; DONE("movprfx"); }
    if ((w & 0xff3fe000u) == 0x04102000u || (w & 0xff3fe000u) == 0x04112000u) {                                                // movprfx (predicated)
        u16 pg = P[SB(12, 10)]; int merge = (int)SB(16, 16);
        for (int i = 0; i < n; i++) { if (sve_act(pg, i, es)) sve_put(Z(zd), i, es, sve_get(Z(zn), i, es)); else if (!merge) sve_put(Z(zd), i, es, 0); }
        DONE("movprfx.p");
    }
    // lasta / lastb (scalar and simd&fp)
    if ((w & 0xff3ee000u) == 0x0520a000u || (w & 0xff3ee000u) == 0x05228000u) {
        int simd = (w & 0xff3ee000u) == 0x05228000u; u16 pg = P[SB(12, 10)]; int lastb = (int)SB(16, 16), last = -1;
        
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) last = i;
        int idx = lastb ? (last < 0 ? n - 1 : last) : (last < 0 ? 0 : (last + 1 >= n ? 0 : last + 1));
        u64 x = sve_get(Z(zn), idx, es);
        if (simd) { u64 *d = (u64 *)Z(zd); d[0] = x; d[1] = 0; } else isa_wr(r, zd, x);
        DONE("last");
    }
    // compare (vectors): cmphs cmphi cmpge cmpgt cmpeq cmpne
    if ((w & 0xff200000u) == 0x24000000u) {
        int g = (int)SB(15, 13), ne = (int)SB(4, 4), cc;
        if (g == 1 || g == 2 || g == 3 || g == 6 || g == 7) {
            if (size == 3) return 0;                                                                  // wide elements: Zm.d[i * es / 8]
            cc = g == 1 ? (ne ? 1 : 0) : g == 2 ? (ne ? 3 : 2) : g == 3 ? (ne ? 5 : 4) : g == 6 ? (ne ? 7 : 6) : (ne ? 9 : 8);
            u16 pg = P[SB(12, 10)], res = 0;
            for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) {
                u64 a = sve_get(Z(zn), i, es); a = (g >= 6) ? a : sve_sext(a, es);
                if (sve_cmp(cc, a, sve_get(Z(zm), (i * es) / 8, 8), 8)) res |= (u16)(1u << (i * es));
            }
            P[SB(3, 0)] = res; sve_predtest(pstate, pg, res, es); DONE("cmpw");
        }
        if (g == 0) cc = ne ? 7 : 6; else if (g == 4) cc = ne ? 3 : 2; else if (g == 5) cc = ne ? 1 : 0; else return 0;
        u16 pg = P[SB(12, 10)], res = 0;
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es) && sve_cmp(cc, sve_get(Z(zn), i, es), sve_get(Z(zm), i, es), es)) res |= (u16)(1u << (i * es));
        P[SB(3, 0)] = res; sve_predtest(pstate, pg, res, es); DONE("cmpv");
    }
    // compare (signed immediate)
    if ((w & 0xff204000u) == 0x25000000u) {
        int op = (int)SB(15, 15), o2 = (int)SB(13, 13), ne = (int)SB(4, 4), cc;
        if (!op) cc = o2 ? (ne ? 5 : 4) : (ne ? 3 : 2); else { if (o2) return 0; cc = ne ? 1 : 0; }
        u64 imm = (u64)(sve_s64)((int)(SB(20, 16) ^ 16) - 16) & m; u16 pg = P[SB(12, 10)], res = 0;
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es) && sve_cmp(cc, sve_get(Z(zn), i, es), imm, es)) res |= (u16)(1u << (i * es));
        P[SB(3, 0)] = res; sve_predtest(pstate, pg, res, es); DONE("cmpi");
    }
    // compare (unsigned immediate)
    if ((w & 0xff200000u) == 0x24200000u) {
        int lt = (int)SB(13, 13), ne = (int)SB(4, 4); int cc = lt ? (ne ? 9 : 8) : (ne ? 7 : 6);
        u64 imm = SB(20, 14); u16 pg = P[SB(12, 10)], res = 0;
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es) && sve_cmp(cc, sve_get(Z(zn), i, es), imm, es)) res |= (u16)(1u << (i * es));
        P[SB(3, 0)] = res; sve_predtest(pstate, pg, res, es); DONE("cmpu");
    }
    // adr (vector): Zd = Zn + (Zm << sh), the offsets 32 bits wide (sxtw / uxtw) in the .d forms 0 and 1
    if ((w & 0xff20f000u) == 0x0420a000u) {
        int sh = (int)SB(11, 10), ae = size >= 2 ? es : 8; u8 tmp[16]; u64 am = sve_mask(ae);
        for (int i = 0; i < SVE_ELEMS(ae); i++) {
            u64 off = size >= 2 ? sve_get(Z(zm), i, ae) : size == 0 ? sve_sext(sve_get(Z(zm), i, 8) & 0xffffffffUL, 4) : sve_get(Z(zm), i, 8) & 0xffffffffUL;
            sve_put(tmp, i, ae, (sve_get(Z(zn), i, ae) + (off << sh)) & am);
        }
        for (int i = 0; i < 16; i++) Z(zd)[i] = tmp[i]; DONE("adr");
    }
    // cntp
    if ((w & 0xff3fc200u) == 0x25208000u) {
        u16 g = P[SB(13, 10)], a = P[SB(8, 5)]; u64 c = 0;
        for (int i = 0; i < n; i++) c += (u64)(sve_act(g, i, es) & sve_act(a, i, es));
        isa_wr(r, zd, c); DONE("cntp");
    }
    // saturating inc / dec by element count: scalar (sqinc uqinc sqdec uqdec, w / x) and vector
    if ((w & 0xff20f000u) == 0x0420f000u) {
        int sf = (int)SB(20, 20), dec = (int)SB(11, 11), un = (int)SB(10, 10);
        u64 cnt = (u64)sve_pat((int)SB(9, 5), n) * (SB(19, 16) + 1ULL), cur = isa_rd(r, zd), out;
        if (!sf && !un) { sve_s128 x = (sve_s64)(int)cur, y = dec ? x - (sve_s128)cnt : x + (sve_s128)cnt;
                          if (y > 0x7fffffffLL) y = 0x7fffffffLL; if (y < -0x80000000LL) y = -0x80000000LL; out = (u64)(sve_s64)y; }
        else if (!sf) { sve_s128 x = (u32)cur, y = dec ? x - (sve_s128)cnt : x + (sve_s128)cnt; if (y > 0xffffffffLL) y = 0xffffffffLL; if (y < 0) y = 0; out = (u64)y; }
        else if (!un) { sve_s128 x = (sve_s64)cur, y = dec ? x - (sve_s128)cnt : x + (sve_s128)cnt; if (y > (sve_s128)0x7fffffffffffffffLL) y = 0x7fffffffffffffffLL; if (y < -(sve_s128)0x7fffffffffffffffLL - 1) y = (sve_s128)(-0x7fffffffffffffffLL - 1); out = (u64)y; }
        else { sve_u128 y = dec ? (cur > cnt ? (sve_u128)(cur - cnt) : 0) : (sve_u128)cur + cnt; out = y > ~0UL ? ~0UL : (u64)y; }
        isa_wr(r, zd, out); DONE("sqinc");
    }
    if ((w & 0xff30f000u) == 0x0420c000u && size) {
        int dec = (int)SB(11, 11), un = (int)SB(10, 10); u64 cnt = (u64)sve_pat((int)SB(9, 5), n) * (SB(19, 16) + 1ULL);
        for (int i = 0; i < n; i++) {
            u64 x = sve_get(Z(zd), i, es), o;
            if (un) { sve_u128 y = dec ? (x > cnt ? x - cnt : 0) : (sve_u128)x + cnt; o = y > m ? m : (u64)y; }
            else { sve_s128 y = (sve_s64)sve_sext(x, es); y = dec ? y - (sve_s128)cnt : y + (sve_s128)cnt; sve_s128 hi = ((sve_s128)1 << (es * 8 - 1)) - 1; if (y > hi) y = hi; if (y < -hi - 1) y = -hi - 1; o = (u64)y & m; }
            sve_put(Z(zd), i, es, o);
        }
        DONE("sqinc.z");
    }
    // wide shifts: Zm.d[i * es / 8] (unpredicated, predicated)
    if ((w & 0xff20f000u) == 0x04208000u && SB(11, 10) != 2 && size < 3) {
        int op = SB(11, 10) == 0 ? SO_ASR : SB(11, 10) == 1 ? SO_LSR : SO_LSL;
        u8 tmp[16]; for (int i = 0; i < n; i++) sve_put(tmp, i, es, sve_binop(op, sve_get(Z(zn), i, es), sve_get(Z(zm), (i * es) / 8, 8), es));
        for (int i = 0; i < 16; i++) Z(zd)[i] = tmp[i]; DONE("shwide");
    }
    if ((w & 0xff38e000u) == 0x04188000u && (SB(18, 16) <= 1 || SB(18, 16) == 3) && size < 3) {
        int op = SB(18, 16) == 0 ? SO_ASR : SB(18, 16) == 1 ? SO_LSR : SO_LSL; u16 pg = P[SB(12, 10)]; int zdn = (int)SB(4, 0), zmm = (int)SB(9, 5);
        u8 tmp[16]; for (int i = 0; i < 16; i++) tmp[i] = Z(zdn)[i];
        for (int i = 0; i < n; i++) if (sve_act(pg, i, es)) sve_put(tmp, i, es, sve_binop(op, sve_get(Z(zdn), i, es), sve_get(Z(zmm), (i * es) / 8, 8), es));
        for (int i = 0; i < 16; i++) Z(zdn)[i] = tmp[i]; DONE("shwide.p");
    }
    // tbl (one register), ext
    if ((w & 0xff20fc00u) == 0x05203000u) {
        u8 tmp[16];
        for (int i = 0; i < n; i++) { u64 ix = sve_get(Z(zm), i, es); sve_put(tmp, i, es, ix < (u64)n ? sve_get(Z(zn), (int)ix, es) : 0); }
        for (int i = 0; i < 16; i++) Z(zd)[i] = tmp[i]; DONE("tbl");
    }
    if ((w & 0xffe0e000u) == 0x05200000u) {
        int pos = (int)(SB(20, 16) << 3 | SB(12, 10)); if (pos >= 16) pos = 0; u8 tmp[16];
        int zdn = (int)SB(4, 0), zmm = (int)SB(9, 5);
        for (int i = 0; i < 16; i++) tmp[i] = i + pos < 16 ? Z(zdn)[i + pos] : Z(zmm)[i + pos - 16];
        for (int i = 0; i < 16; i++) Z(zdn)[i] = tmp[i]; DONE("ext");
    }
    // first-fault register
    if (w == 0x252c9000u) { S->ffr = 0xffff; DONE("setffr"); }
    if ((w & 0xfffffe1fu) == 0x25289000u) { S->ffr = P[SB(8, 5)]; DONE("wrffr"); }
    if ((w & 0xfffffff0u) == 0x2519f000u) { P[SB(3, 0)] = S->ffr; DONE("rdffr"); }
    if ((w & 0xffbffe10u) == 0x2518f000u) { u16 g = P[SB(8, 5)], res = (u16)(S->ffr & g); P[SB(3, 0)] = res; if (SB(22, 22)) sve_predtest(pstate, g, res, 1); DONE("rdffr.p"); }
    return 0;
    #undef Z
    #undef DONE
}

#endif
