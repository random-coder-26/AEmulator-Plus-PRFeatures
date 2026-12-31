/* native fuzz of the software x87 core against the host's real x87 (x86-64 only) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fenv.h>
#include "../x86jit.h"
#include "../x87.inc"
static uint64_t rs = 88172645463325252ull;
static uint64_t rnd64(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static Fp rfp(void) {
    Fp r; uint64_t k = rnd64() % 16; r.m = rnd64() | (1ull << 63); r.se = (uint16_t)rnd64() & 0x8000;
    int ex;
    switch (k) {
    case 0: ex = 0x3fff; break; case 1: ex = 0; r.m = rnd64() >> (rnd64() % 64); break; case 2: ex = 0x7fff; r.m = rnd64() % 3 ? 0x8000000000000000ull : (rnd64() | 0x8000000000000000ull); break;
    case 3: ex = 1; break; case 4: ex = 0x7ffe; break; case 5: ex = 0; r.m = 0; break;
    case 6: ex = 0x3fff + (int)(rnd64() % 130) - 65; break; case 7: r.m = 0x8000000000000000ull | (rnd64() % 4); ex = 0x3fff + (int)(rnd64() % 8) - 4; break;
    default: ex = 0x3fff + (int)(rnd64() % 400) - 200; if (k > 12) ex = rnd64() % 0x8000;
    }
    r.se |= ex; return r;
}
static long double tol(Fp a) { long double x; memcpy(&x, &a.m, 8); memcpy((char *)&x + 8, &a.se, 2); return x; }
static Fp fromld(long double x) { Fp r; memcpy(&r.m, &x, 8); memcpy(&r.se, (char *)&x + 8, 2); return r; }
static int same(Fp a, Fp b) {
    int an = fx_isnan(a), bn = fx_isnan(b);
    if (an || bn) return an && bn && a.m == b.m && a.se == b.se;
    return a.m == b.m && a.se == b.se;
}
static void setcw(int rm, int pc) { uint16_t cw = 0x37f | (rm << 10) | (pc << 8); __asm__ volatile("fldcw %0" :: "m"(cw)); }
int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000; long bad = 0;
    const int rms[4] = { FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO };
    for (long it = 0; it < n; it++) {
        int rm = rnd64() % 4, pcb = 3;   /* the sandbox's x87 ignores precision control: PC 24/53 are checked below against SSE */
        Fp a = rfp(), b = rfp(); if (rnd64() % 4 == 0) a.se = (a.se & 0x8000) | (b.se & 0x7fff);
        Fx f = { rm, pcb == 0 ? 24 : pcb == 2 ? 53 : 64, 0 };
        long double x = tol(a), y = tol(b), r;
        for (int op = 0; op < 5; op++) {
            Fp got; Fx g = f; g.exc = 0;
            setcw(rm, pcb);
            volatile long double vx = x, vy = y;
            switch (op) {
            case 0: got = fx_addsub(&g, a, b, 0); __asm__ volatile("fadd %2, %0" : "=t"(r) : "0"(vx), "f"(vy)); break;
            case 1: got = fx_addsub(&g, a, b, 1); __asm__ volatile("fsub %2, %0" : "=t"(r) : "0"(vx), "f"(vy)); break;
            case 2: got = fx_mul(&g, a, b); __asm__ volatile("fmul %2, %0" : "=t"(r) : "0"(vx), "f"(vy)); break;
            case 3: got = fx_div(&g, a, b); __asm__ volatile("fdiv %2, %0" : "=t"(r) : "0"(vx), "f"(vy)); break;
            default: { __asm__ volatile("fsqrt" : "=t"(r) : "0"(vx)); got = fx_sqrt(&g, a); }
            }
            setcw(0, 3);
            Fp want = fromld(r);
            int wn = fx_isnan(want), gn = fx_isnan(got);
            if (wn && gn) { if (fx_isnan(a) || fx_isnan(b)) { if (!same(got, want)) { if (bad++ < 12) printf("NANPROP op%d rm%d pc%d a=%04x:%016llx b=%04x:%016llx want %04x:%016llx got %04x:%016llx\n", op, rm, pcb, a.se, (unsigned long long)a.m, b.se, (unsigned long long)b.m, want.se, (unsigned long long)want.m, got.se, (unsigned long long)got.m); } continue; } }
            if (!same(got, want)) { if (bad++ < 12) printf("op%d rm%d pc%d a=%04x:%016llx b=%04x:%016llx want %04x:%016llx got %04x:%016llx\n", op, rm, pcb, a.se, (unsigned long long)a.m, b.se, (unsigned long long)b.m, want.se, (unsigned long long)want.m, got.se, (unsigned long long)got.m); }
        }
    }
    /* precision control 53 / 24 on exactly representable double / float operands == IEEE double / float arithmetic (normal range) */
    long bad2 = 0;
    for (long it = 0; it < n; it++) {
        int dbl = rnd64() & 1, rm = 0;                     /* SSE rounding is nearest here */
        double x, y; float fx_, fy_;
        uint64_t rx = rnd64(), ry = rnd64();
        int ex = 1023 + (int)(rnd64() % 60) - 30, ey = 1023 + (int)(rnd64() % 60) - 30;
        rx = (rx & 0x800fffffffffffffull) | ((uint64_t)ex << 52); ry = (ry & 0x800fffffffffffffull) | ((uint64_t)ey << 52);
        memcpy(&x, &rx, 8); memcpy(&y, &ry, 8);
        if (!dbl) { x = (float)x; y = (float)y; }
        fx_ = (float)x; fy_ = (float)y;
        Fp a = fromld((long double)x), b = fromld((long double)y);
        Fx f = { rm, dbl ? 53 : 24, 0 };
        for (int op = 0; op < 5; op++) {
            Fp got; double want_d; float want_f; Fx g = f;
            switch (op) {
            case 0: got = fx_addsub(&g, a, b, 0); want_d = x + y; want_f = fx_ + fy_; break;
            case 1: got = fx_addsub(&g, a, b, 1); want_d = x - y; want_f = fx_ - fy_; break;
            case 2: got = fx_mul(&g, a, b); want_d = x * y; want_f = fx_ * fy_; break;
            case 3: got = fx_div(&g, a, b); want_d = x / y; want_f = fx_ / fy_; break;
            default: { Fp pa = a; pa.se &= 0x7fff; got = fx_sqrt(&g, pa); want_d = __builtin_sqrt(x < 0 ? -x : x); want_f = __builtin_sqrtf(fx_ < 0 ? -fx_ : fx_); }
            }
            Fp want = fromld(dbl ? (long double)want_d : (long double)want_f);
            if (!same(got, want)) { if (bad2++ < 8) printf("PC%d op%d a=%g b=%g want %04x:%016llx got %04x:%016llx\n", f.pc, op, x, y, want.se, (unsigned long long)want.m, got.se, (unsigned long long)got.m); }
        }
    }
    bad += bad2;
    /* conversions and compares against the hardware */
    long bad3 = 0;
    for (long it = 0; it < n; it++) {
        int rm = rnd64() % 4; Fp a = rfp(), b = rfp();
        if (rnd64() % 3 == 0) { a.se = (a.se & 0x8000) | (0x3fff + (rnd64() % 80) - 8); }       /* many values near the integer range */
        if (!(a.m >> 63) && (a.se & 0x7fff)) continue; if (!(b.m >> 63) && (b.se & 0x7fff)) continue;   /* skip unnormals */
        Fx f = { rm, 64, 0 };
        long double x = tol(a);
        setcw(rm, 3);
        int16_t h; int32_t w; int64_t q; float sf; double sd; long double rr;
        volatile long double vx = x;
        __asm__ volatile("fistps %0" : "=m"(h) : "t"(vx) : "st");
        __asm__ volatile("fistpl %0" : "=m"(w) : "t"(vx) : "st");
        __asm__ volatile("fistpll %0" : "=m"(q) : "t"(vx) : "st");
        __asm__ volatile("fsts %0" : "=m"(sf) : "t"(vx));
        __asm__ volatile("fstl %0" : "=m"(sd) : "t"(vx));
        __asm__ volatile("frndint" : "=t"(rr) : "0"(vx));
        setcw(0, 3);
        Fx g = f; uint64_t h2 = fx_fist(&g, a, 16, rm) & 0xffff, w2 = fx_fist(&g, a, 32, rm) & 0xffffffffu, q2 = fx_fist(&g, a, 64, rm);
        uint32_t sfb; memcpy(&sfb, &sf, 4); uint64_t sdb; memcpy(&sdb, &sd, 8);
        uint64_t sf2 = fx_to_ieee(&g, a, 0), sd2 = fx_to_ieee(&g, a, 1);
        Fp rr2 = fx_rint(&g, a);
        int nan = fx_isnan(a);
        int ok = (uint16_t)h == h2 && (uint32_t)w == w2 && (uint64_t)q == q2 && (nan ? ((sf2 & 0x7fc00000) == 0x7fc00000 && (sd2 >> 51 & 0xfff) == 0xfff || (sd2 >> 51 & 0xfff) == 0x7ff) : (sfb == (uint32_t)sf2 && sdb == sd2)) && (nan ? fx_isnan(rr2) : same(rr2, fromld(rr)));
        if (!ok && bad3++ < 10) printf("CONV rm%d a=%04x:%016llx  h %x/%llx w %x/%llx q %llx/%llx sf %x/%llx sd %llx/%llx rint %04x:%llx/%04x:%llx\n", rm, a.se, (unsigned long long)a.m, (uint16_t)h, (unsigned long long)h2, (uint32_t)w, (unsigned long long)w2, (unsigned long long)q, (unsigned long long)q2, sfb, (unsigned long long)sf2, (unsigned long long)sdb, (unsigned long long)sd2, fromld(rr).se, (unsigned long long)fromld(rr).m, rr2.se, (unsigned long long)rr2.m);
        /* fild round trip and the loads */
        int64_t iv = (int64_t)rnd64() >> (rnd64() % 64);
        Fp fi = fx_from_u64(iv < 0, iv < 0 ? (uint64_t)0 - (uint64_t)iv : (uint64_t)iv);
        long double hi; __asm__ volatile("fildll %1" : "=t"(hi) : "m"(iv));
        if (!same(fi, fromld(hi)) && bad3++ < 10) printf("FILD %lld\n", (long long)iv);
        uint64_t dv = rnd64(); if (rnd64() & 1) dv &= ~(0x7ffull << 52) | ((rnd64() % 2047) << 52);
        double dd; memcpy(&dd, &dv, 8); long double dl = dd;
        Fp d1 = fx_from_ieee(&g, dv, 1); if (!(fx_isnan(d1) ? fx_isnan(fromld(dl)) : same(d1, fromld(dl))) && bad3++ < 10) printf("FLD64 %016llx\n", (unsigned long long)dv);
        uint32_t fv = (uint32_t)rnd64(); float ff; memcpy(&ff, &fv, 4); long double fl = ff;
        Fp f1 = fx_from_ieee(&g, fv, 0); if (!(fx_isnan(f1) ? fx_isnan(fromld(fl)) : same(f1, fromld(fl))) && bad3++ < 10) printf("FLD32 %08x\n", fv);
        /* fucomi */
        { unsigned fl_; long double vb = tol(b); volatile long double va = x;
          unsigned char zf, pf, cf;
          __asm__ volatile("fucomi %%st(1), %%st\n\tsetz %0\n\tsetp %1\n\tsetc %2" : "=r"(zf), "=r"(pf), "=r"(cf) : "t"(va), "u"(vb) : "cc");
          fl_ = (zf ? 0x40 : 0) | (pf ? 4 : 0) | (cf ? 1 : 0);
          Fx g2 = { 0, 64, 0 }; unsigned mine = x87_cmp_eflags(fx_cmp(&g2, a, b, 1));
          if ((fl_ & 0x45) != mine && bad3++ < 10) printf("CMP a=%04x:%llx b=%04x:%llx hw %x mine %x\n", a.se, (unsigned long long)a.m, b.se, (unsigned long long)b.m, fl_ & 0x45, mine); }
    }
    bad += bad3;
    printf("arith fuzz done, bad=%ld of %ld\n", bad, n * 5);
    return bad != 0;
}
