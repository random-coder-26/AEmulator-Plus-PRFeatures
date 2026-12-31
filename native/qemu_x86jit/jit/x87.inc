/* x87 FPU for the JIT: software IEEE extended arithmetic (bit exact for add/sub/mul/div/sqrt/compare/conversions, all rounding
 * modes and precision controls) plus the instruction semantics. Memory is accessed by the generated code (so faults stay precise);
 * the helper h_x87 only sees register values. All exceptions are assumed masked (status flags are still recorded).
 * Not translated (left to TCG): transcendental instructions, fprem/fprem1/fscale/fxtract, fbld/fbstp, fcmov, fldenv/fstenv/
 * fnsave/frstor. GPL-2.0-or-later. */
typedef unsigned __int128 u128;
typedef struct { uint64_t m; uint16_t se; } Fp;
enum { FC_ZERO, FC_NORM, FC_INF, FC_NAN, FC_BAD };           /* FC_BAD: unnormal / pseudo-NaN / pseudo-infinity (invalid operand) */
typedef struct { int cls, s, e; uint64_t m; } Un;       /* finite non-zero: value = m / 2^63 * 2^e, m normalised (bit 63 set) */
typedef struct { int rm, pc; unsigned exc; } Fx;        /* rounding mode (0 near 1 down 2 up 3 chop), precision (24/53/64), accumulated exceptions */
enum { XIE = 1, XDE = 2, XZE = 4, XOE = 8, XUE = 16, XPE = 32, XSF = 64 };
#define FP_INDEF_SE 0xFFFFu
#define FP_INDEF_M  0xC000000000000000ull

static Un fx_unpack(Fp x) {
    Un u; u.s = x.se >> 15; int ex = x.se & 0x7fff; u.m = x.m; u.e = 0;
    if (ex == 0x7fff) { u.cls = !(x.m >> 63) ? FC_BAD : ((x.m << 1) == 0) ? FC_INF : FC_NAN; return u; }
    if (ex == 0) {
        if (!x.m) { u.cls = FC_ZERO; return u; }
        int lz = __builtin_clzll(x.m); u.m = x.m << lz; u.e = -16382 - lz; u.cls = FC_NORM; return u;
    }
    if (!(x.m >> 63)) { u.cls = FC_BAD; return u; }
    u.cls = FC_NORM; u.e = ex - 16383; return u;
}
static int fx_issnan(Fp x) { return (x.se & 0x7fff) == 0x7fff && (x.m << 1) != 0 && !((x.m >> 62) & 1); }
static int fx_isnan(Fp x) { return (x.se & 0x7fff) == 0x7fff && (x.m << 1) != 0; }
static Fp fx_indef(Fx *f) { f->exc |= XIE; Fp r = { FP_INDEF_M, FP_INDEF_SE }; return r; }
static Fp fx_quiet(Fx *f, Fp a) { if (fx_issnan(a)) f->exc |= XIE; a.m |= 0x4000000000000000ull; return a; }
/* x87 NaN propagation (same choice as QEMU's softfloat for floatx80) */
static Fp fx_nan2(Fx *f, Fp a, Fp b) {
    int an = fx_isnan(a), bn = fx_isnan(b), as = fx_issnan(a), bs = fx_issnan(b);
    if (as | bs) f->exc |= XIE;
    Fp r;
    if (as) { if (bs) goto larger; r = bn ? b : a; }
    else if (an) { if (bs | !bn) r = a; else goto larger; }
    else r = b;
    goto out;
larger:
    if (a.m < b.m) r = b; else if (b.m < a.m) r = a; else r = (a.se < b.se) ? a : b;
out:
    r.m |= 0x4000000000000000ull;
    return r;
}
static Fp fx_pack80(int kind, int s, int e, uint64_t m) {
    Fp r; r.m = m;
    switch (kind) {
    case 0: r.se = (uint16_t)(s << 15); r.m = 0; break;
    case 1: r.se = (uint16_t)((s << 15) | (e + 16383)); break;
    case 2: r.se = (uint16_t)(s << 15); break;                 /* denormal */
    default: r.se = (uint16_t)((s << 15) | 0x7fff); r.m = 0x8000000000000000ull; break;
    }
    return r;
}
typedef struct { int kind; int e; uint64_t m; } Rr;           /* 0 zero, 1 normal (m has bit p-1), 2 denormal, 3 inf */
/* round sig (bit 127 set, sticky already folded into the low bit; value = sig / 2^127 * 2^e) to p bits in a format with the given exponent range */
static Rr fx_round(Fx *f, int s, int e, u128 sig, int p, int emin, int emax) {
    Rr r = { 1, e, 0 };
    int tiny = e < emin;
    int discard = 128 - p; if (tiny) discard += emin - e;
    u128 kept, low, half; int up;
    if (discard > 128) { kept = 0; low = 1; half = 2; }       /* below half an ulp, non-zero */
    else if (discard == 128) { kept = 0; low = sig; half = (u128)1 << 127; }
    else { kept = sig >> discard; low = sig & (((u128)1 << discard) - 1); half = (u128)1 << (discard - 1); }
    switch (f->rm) {
    case 0: up = low > half || (low == half && (kept & 1)); break;
    case 1: up = s && low; break;
    case 2: up = !s && low; break;
    default: up = 0;
    }
    if (low) { f->exc |= XPE; if (tiny) f->exc |= XUE; }
    kept += up;
    if (!tiny) {
        if (kept == ((u128)1 << p)) { kept >>= 1; e++; }
        if (e > emax) {
            f->exc |= XOE | XPE;
            if (f->rm == 0 || (f->rm == 1 && s) || (f->rm == 2 && !s)) { r.kind = 3; return r; }
            r.kind = 1; r.e = emax; r.m = p == 64 ? ~0ull : ((1ull << p) - 1); return r;
        }
        r.kind = 1; r.e = e; r.m = (uint64_t)kept; return r;
    }
    if (kept >= ((u128)1 << (p - 1))) { r.kind = 1; r.e = emin; r.m = (uint64_t)kept; return r; }
    if (kept == 0) { r.kind = 0; return r; }
    r.kind = 2; r.e = emin; r.m = (uint64_t)kept; return r;
}
static Fp fx_finish(Fx *f, int s, int e, u128 sig) {          /* round to the precision control and pack as extended */
    int p = f->pc;
    Rr r = fx_round(f, s, e, sig, p, -16382, 16383);
    if ((r.kind == 1 || r.kind == 2) && p < 64) r.m <<= (64 - p);
    return fx_pack80(r.kind, s, r.e, r.m);
}
static u128 fx_shr_sticky(u128 v, int d) {
    if (d <= 0) return v;
    if (d >= 128) return v != 0;
    u128 lost = v & (((u128)1 << d) - 1);
    return (v >> d) | (lost != 0);
}
static Fp fx_zero(int s) { Fp r = { 0, (uint16_t)(s << 15) }; return r; }
static Fp fx_inf(int s) { Fp r = { 0x8000000000000000ull, (uint16_t)((s << 15) | 0x7fff) }; return r; }
static Fp fx_addsub(Fx *f, Fp a, Fp b, int sub) {
    Un ua = fx_unpack(a), ub = fx_unpack(b);
    if (ua.cls == FC_BAD || ub.cls == FC_BAD) return fx_indef(f);
    if (ua.cls == FC_NAN || ub.cls == FC_NAN) {
        if (ua.cls == FC_NAN && ub.cls == FC_NAN) return fx_nan2(f, a, b);
        return fx_quiet(f, ua.cls == FC_NAN ? a : b);
    }
    ub.s ^= sub;
    if (ua.cls == FC_INF || ub.cls == FC_INF) {
        if (ua.cls == FC_INF && ub.cls == FC_INF) return ua.s == ub.s ? fx_inf(ua.s) : fx_indef(f);
        return ua.cls == FC_INF ? fx_inf(ua.s) : fx_inf(ub.s);
    }
    if (ua.cls == FC_ZERO && ub.cls == FC_ZERO) return fx_zero(ua.s == ub.s ? ua.s : f->rm == 1);
    u128 sa, sb; int ea, eb;
    if (ua.cls == FC_ZERO) { sa = 0; ea = -100000; } else { sa = (u128)ua.m << 64; ea = ua.e; }
    if (ub.cls == FC_ZERO) { sb = 0; eb = -100000; } else { sb = (u128)ub.m << 64; eb = ub.e; }
    int s = ua.s;
    if (ea < eb || (ea == eb && sa < sb)) { u128 t = sa; sa = sb; sb = t; int te = ea; ea = eb; eb = te; s = ub.s; }
    int sa_s = s, sb_s = (s == ua.s) ? ub.s : ua.s;          /* sign of the larger / smaller operand */
    u128 sig; int e = ea;
    sb = fx_shr_sticky(sb, ea - eb);
    if (sa_s == sb_s) {
        sig = sa + sb;
        if (sig < sa) { sig = (sig >> 1) | ((u128)1 << 127) | (sig & 1); e++; }
    } else {
        sig = sa - sb;
        if (sig == 0) return fx_zero(f->rm == 1);
        int lz = 0; { uint64_t hi = (uint64_t)(sig >> 64); lz = hi ? __builtin_clzll(hi) : 64 + __builtin_clzll((uint64_t)sig); }
        sig <<= lz; e -= lz;
    }
    return fx_finish(f, s, e, sig);
}
static Fp fx_mul(Fx *f, Fp a, Fp b) {
    Un ua = fx_unpack(a), ub = fx_unpack(b);
    if (ua.cls == FC_BAD || ub.cls == FC_BAD) return fx_indef(f);
    if (ua.cls == FC_NAN || ub.cls == FC_NAN) {
        if (ua.cls == FC_NAN && ub.cls == FC_NAN) return fx_nan2(f, a, b);
        return fx_quiet(f, ua.cls == FC_NAN ? a : b);
    }
    int s = ua.s ^ ub.s;
    if (ua.cls == FC_INF || ub.cls == FC_INF) return (ua.cls == FC_ZERO || ub.cls == FC_ZERO) ? fx_indef(f) : fx_inf(s);
    if (ua.cls == FC_ZERO || ub.cls == FC_ZERO) return fx_zero(s);
    u128 p = (u128)ua.m * ub.m; int e = ua.e + ub.e;
    if (p >> 127) e++; else p <<= 1;
    return fx_finish(f, s, e, p);
}
static Fp fx_div(Fx *f, Fp a, Fp b) {
    Un ua = fx_unpack(a), ub = fx_unpack(b);
    if (ua.cls == FC_BAD || ub.cls == FC_BAD) return fx_indef(f);
    if (ua.cls == FC_NAN || ub.cls == FC_NAN) {
        if (ua.cls == FC_NAN && ub.cls == FC_NAN) return fx_nan2(f, a, b);
        return fx_quiet(f, ua.cls == FC_NAN ? a : b);
    }
    int s = ua.s ^ ub.s;
    if (ua.cls == FC_INF) return ub.cls == FC_INF ? fx_indef(f) : fx_inf(s);
    if (ub.cls == FC_INF) return fx_zero(s);
    if (ub.cls == FC_ZERO) { if (ua.cls == FC_ZERO) return fx_indef(f); f->exc |= XZE; return fx_inf(s); }
    if (ua.cls == FC_ZERO) return fx_zero(s);
    int e = ua.e - ub.e;
    u128 num;                                                 /* the ratio ma/mb lies in (1/2, 2): scale so the quotient has exactly 64 bits */
    if (ua.m >= ub.m) num = (u128)ua.m << 63; else { num = (u128)ua.m << 64; e--; }
    uint64_t q1 = (uint64_t)(num / ub.m); uint64_t rem = (uint64_t)(num % ub.m);
    u128 n2 = (u128)rem << 64;
    uint64_t q2 = (uint64_t)(n2 / ub.m); uint64_t rem2 = (uint64_t)(n2 % ub.m);
    u128 q = ((u128)q1 << 64) | q2; if (rem2) q |= 1;
    return fx_finish(f, s, e, q);
}
static Fp fx_sqrt(Fx *f, Fp a) {
    Un u = fx_unpack(a);
    if (u.cls == FC_BAD) return fx_indef(f);
    if (u.cls == FC_NAN) return fx_quiet(f, a);
    if (u.cls == FC_ZERO) return a;
    if (u.s) return fx_indef(f);
    if (u.cls == FC_INF) return a;
    int s = u.e & 1;
    u128 Y = (u128)u.m << (63 + s);                            /* value = Y * 2^(e-126-s) */
    u128 root = 0, rem = 0;
    for (int i = 0; i < 67; i++) {
        unsigned bits = i < 64 ? (unsigned)((Y >> (126 - 2 * i)) & 3) : 0;
        rem = (rem << 2) | bits;
        u128 trial = (root << 2) | 1;
        if (rem >= trial) { rem -= trial; root = (root << 1) | 1; } else root <<= 1;
    }
    u128 sig = root << 61; if (rem) sig |= 1;
    int k = (u.e - 126 - s) / 2;                              /* exact: u.e - s is even */
    return fx_finish(f, 0, k + 63, sig);
}
/* ordering: -1 less, 0 equal, 1 greater, 2 unordered */
static int fx_cmp(Fx *f, Fp a, Fp b, int quiet_ok) {
    Un ua = fx_unpack(a), ub = fx_unpack(b);
    if (ua.cls == FC_BAD || ub.cls == FC_BAD) { f->exc |= XIE; return 2; }
    if (ua.cls == FC_NAN || ub.cls == FC_NAN) {
        if (!quiet_ok || fx_issnan(a) || fx_issnan(b)) f->exc |= XIE;
        return 2;
    }
    if (ua.cls == FC_ZERO && ub.cls == FC_ZERO) return 0;
    int sa = ua.cls == FC_ZERO ? 0 : ua.s, sb = ub.cls == FC_ZERO ? 0 : ub.s;
    if (ua.cls == FC_ZERO) { return ub.s ? 1 : -1; }
    if (ub.cls == FC_ZERO) { return ua.s ? -1 : 1; }
    if (sa != sb) return sa ? -1 : 1;
    int mag;                                                  /* magnitude comparison */
    if (ua.cls == FC_INF || ub.cls == FC_INF) mag = (ua.cls == FC_INF) - (ub.cls == FC_INF);
    else if (ua.e != ub.e) mag = ua.e < ub.e ? -1 : 1;
    else mag = ua.m < ub.m ? -1 : ua.m > ub.m ? 1 : 0;
    return sa ? -mag : mag;
}
static Fp fx_from_u64(int s, uint64_t mag) {
    if (!mag) return fx_zero(0);
    int lz = __builtin_clzll(mag);
    return fx_pack80(1, s, 63 - lz, mag << lz);
}
/* round to an integer magnitude: returns 0 on success (|value| = *ip, sign in *neg), 1 on overflow of 64 bits / non-finite */
static int fx_toint(Fx *f, Fp a, int rm, uint64_t *ip, int *neg) {
    Un u = fx_unpack(a); *neg = u.s;
    if (u.cls == FC_ZERO) { *ip = 0; return 0; }
    if (u.cls != FC_NORM) return 1;
    uint64_t ipv, fr;
    if (u.e >= 64) return 1;
    if (u.e >= 0) { ipv = u.m >> (63 - u.e); fr = u.e == 63 ? 0 : (u.m << (u.e + 1)); }
    else { int sh = -u.e - 1; ipv = 0; if (sh >= 64) fr = 1; else fr = (u.m >> sh) | ((u.m & ((1ull << sh) - 1)) != 0); }
    int up;
    switch (rm) {
    case 0: up = fr > 0x8000000000000000ull || (fr == 0x8000000000000000ull && (ipv & 1)); break;
    case 1: up = u.s && fr; break;
    case 2: up = !u.s && fr; break;
    default: up = 0;
    }
    if (fr) f->exc |= XPE;
    if (up && ipv == ~0ull) return 1;
    *ip = ipv + up; return 0;
}
/* fist / fistp / fisttp result of the given width (16/32/64) */
static uint64_t fx_fist(Fx *f, Fp a, int w, int rm) {
    uint64_t ip; int neg;
    uint64_t indef = 1ull << (w - 1);
    if (fx_toint(f, a, rm, &ip, &neg)) { f->exc |= XIE; return indef; }
    uint64_t lim = 1ull << (w - 1);
    if (neg ? ip > lim : ip >= lim) { f->exc |= XIE; return indef; }
    return neg ? (uint64_t)(0 - ip) : ip;
}
static Fp fx_rint(Fx *f, Fp a) {
    Un u = fx_unpack(a);
    if (u.cls == FC_NAN) return fx_quiet(f, a);
    if (u.cls != FC_NORM || u.e >= 63) return a;
    uint64_t ip; int neg;
    fx_toint(f, a, f->rm, &ip, &neg);
    if (ip == 0) return fx_zero(neg);
    return fx_from_u64(neg, ip);
}
/* IEEE single / double <-> extended */
static Fp fx_from_ieee(Fx *f, uint64_t v, int dbl) {
    int mb = dbl ? 52 : 23, eb = dbl ? 11 : 8;
    int s = (int)(v >> (mb + eb)) & 1; int ex = (int)(v >> mb) & ((1 << eb) - 1); uint64_t fr = v & ((1ull << mb) - 1);
    if (ex == (1 << eb) - 1) {
        if (!fr) return fx_inf(s);
        Fp r = { 0x8000000000000000ull | (fr << (63 - mb)), (uint16_t)((s << 15) | 0x7fff) };
        if (!((fr >> (mb - 1)) & 1)) f->exc |= XIE;
        r.m |= 0x4000000000000000ull; return r;
    }
    int bias = (1 << (eb - 1)) - 1;
    if (ex == 0) {
        if (!fr) return fx_zero(s);
        int lz = __builtin_clzll(fr);
        return fx_pack80(1, s, (1 - bias) - (lz - (63 - mb)) , fr << lz);
    }
    return fx_pack80(1, s, ex - bias, (1ull << 63) | (fr << (63 - mb)));
}
static uint64_t fx_to_ieee(Fx *f, Fp a, int dbl) {
    int mb = dbl ? 52 : 23, eb = dbl ? 11 : 8, p = mb + 1, bias = (1 << (eb - 1)) - 1;
    Un u = fx_unpack(a); uint64_t sbit = (uint64_t)u.s << (mb + eb);
    uint64_t emax = (1ull << eb) - 1;
    if (u.cls == FC_NAN) {
        if (fx_issnan(a)) f->exc |= XIE;
        return sbit | (emax << mb) | (1ull << (mb - 1)) | ((a.m >> (63 - mb)) & ((1ull << mb) - 1));
    }
    if (u.cls == FC_INF) return sbit | (emax << mb);
    if (u.cls == FC_ZERO) return sbit;
    Rr r = fx_round(f, u.s, u.e, (u128)u.m << 64, p, 1 - bias, bias);
    switch (r.kind) {
    case 0: return sbit;
    case 3: return sbit | (emax << mb);
    case 2: return sbit | r.m;
    default: return sbit | ((uint64_t)(r.e + bias) << mb) | (r.m & ((1ull << mb) - 1));
    }
}

/* ---- instruction semantics ---- */
#define X87_ST(s, i) ((s)->fpr[((s)->fptop + (i)) & 7])
static Fp x87_get(X86State *s, Fx *f, int i) {
    int p = (s->fptop + i) & 7;
    if (s->fptag[p]) { f->exc |= XIE | XSF; Fp r = { FP_INDEF_M, FP_INDEF_SE }; return r; }
    Fp r = { s->fpr[p].m, s->fpr[p].se }; return r;
}
static void x87_set(X86State *s, int i, Fp v) {
    int p = (s->fptop + i) & 7;
    s->fpr[p].m = v.m; s->fpr[p].se = v.se; s->fptag[p] = 0;
}
static void x87_push(X86State *s, Fx *f, Fp v) {
    s->fptop = (s->fptop - 1) & 7;
    if (!s->fptag[s->fptop]) { f->exc |= XIE | XSF; s->fpus |= 0x200; v.m = FP_INDEF_M; v.se = FP_INDEF_SE; }   /* overflow: C1 */
    x87_set(s, 0, v);
}
static void x87_pop(X86State *s) { s->fptag[s->fptop & 7] = 1; s->fptop = (s->fptop + 1) & 7; }
static void x87_cc(X86State *s, int c3, int c2, int c0) { s->fpus = (uint16_t)((s->fpus & ~0x4500) | (c0 << 8) | (c2 << 10) | (c3 << 14)); }
static void x87_cmp_cc(X86State *s, int o) {
    if (o == 2) x87_cc(s, 1, 1, 1); else if (o == 0) x87_cc(s, 1, 0, 0); else if (o < 0) x87_cc(s, 0, 0, 1); else x87_cc(s, 0, 0, 0);
}
static uint32_t x87_cmp_eflags(int o) { return o == 2 ? 0x45 : o == 0 ? 0x40 : o < 0 ? 0x1 : 0; }
static Fp x87_binop(Fx *f, int op, Fp x, Fp y) {              /* op = modrm reg field of the D8 group */
    switch (op) {
    case 0: return fx_addsub(f, x, y, 0);
    case 1: return fx_mul(f, x, y);
    case 4: return fx_addsub(f, x, y, 1);
    case 5: return fx_addsub(f, y, x, 1);
    case 6: return fx_div(f, x, y);
    default: return fx_div(f, y, x);
    }
}
static uint16_t x87_sw(X86State *s) { return (uint16_t)((s->fpus & ~0x3800) | ((s->fptop & 7) << 11)); }

/* key = (opcode byte << 8) | modrm.  lo/hi: the memory operand (loads); returns the value to store / fnstsw / eflags image. */
static uint64_t h_x87(X86State *s, uint64_t key, uint64_t lo, uint64_t hi, uint64_t cond) {
    (void)cond;
    unsigned b = (key >> 8) & 0xff, mr = key & 0xff; int mod = mr >> 6, reg = (mr >> 3) & 7, rm = mr & 7;
    Fx f; f.rm = (s->fpuc >> 10) & 3; { int pcb = (s->fpuc >> 8) & 3; f.pc = pcb == 0 ? 24 : pcb == 2 ? 53 : 64; } f.exc = 0;
    uint64_t ret = 0;
    s->scratch[0] = 0;
    /* C1 is cleared by the instructions that define it (not by the ones that merely read the status / control words) */
    int reads_sw = (b == 0xDF && mod == 3 && reg == 4) || (b == 0xDD && mod != 3 && reg == 7) || (b == 0xD9 && mod != 3 && (reg == 5 || reg == 7)) ||
                   (b == 0xDB && mod == 3 && reg == 4) || (b == 0xD9 && mod == 3 && reg == 4 && rm == 5) || (b == 0xDD && mod == 3 && reg == 0);
    if (!reads_sw) s->fpus &= ~0x200;
    if (mod != 3) {
        switch (b) {
        case 0xD8: case 0xDC: case 0xDA: case 0xDE: {
            Fp o;
            if (b == 0xD8) o = fx_from_ieee(&f, lo, 0);
            else if (b == 0xDC) o = fx_from_ieee(&f, lo, 1);
            else { int64_t v = b == 0xDA ? (int64_t)(int32_t)lo : (int64_t)(int16_t)lo; o = fx_from_u64(v < 0, v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v); }
            Fp a = x87_get(s, &f, 0);
            if (reg == 2 || reg == 3) { x87_cmp_cc(s, fx_cmp(&f, a, o, 0)); if (reg == 3) x87_pop(s); }
            else x87_set(s, 0, x87_binop(&f, reg, a, o));
            break;
        }
        case 0xD9:
            if (reg == 0) x87_push(s, &f, fx_from_ieee(&f, lo, 0));
            else if (reg == 2 || reg == 3) ret = fx_to_ieee(&f, x87_get(s, &f, 0), 0);
            else if (reg == 5) s->fpuc = (uint16_t)lo;
            else if (reg == 7) ret = s->fpuc;
            break;
        case 0xDB:
            if (reg == 0) { int64_t v = (int32_t)lo; x87_push(s, &f, fx_from_u64(v < 0, v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v)); }
            else if (reg == 1) ret = fx_fist(&f, x87_get(s, &f, 0), 32, 3);
            else if (reg == 2 || reg == 3) ret = fx_fist(&f, x87_get(s, &f, 0), 32, f.rm);
            else if (reg == 5) { Fp v = { lo, (uint16_t)hi }; x87_push(s, &f, v); }
            else if (reg == 7) { Fp v = x87_get(s, &f, 0); ret = v.m; s->scratch[0] = v.se; }
            break;
        case 0xDD:
            if (reg == 0) x87_push(s, &f, fx_from_ieee(&f, lo, 1));
            else if (reg == 1) ret = fx_fist(&f, x87_get(s, &f, 0), 64, 3);
            else if (reg == 2 || reg == 3) ret = fx_to_ieee(&f, x87_get(s, &f, 0), 1);
            else if (reg == 7) ret = x87_sw(s);
            break;
        case 0xDF:
            if (reg == 0) { int64_t v = (int16_t)lo; x87_push(s, &f, fx_from_u64(v < 0, v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v)); }
            else if (reg == 5) { int64_t v = (int64_t)lo; x87_push(s, &f, fx_from_u64(v < 0, v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v)); }
            else if (reg == 1) ret = fx_fist(&f, x87_get(s, &f, 0), 16, 3);
            else if (reg == 2 || reg == 3) ret = fx_fist(&f, x87_get(s, &f, 0), 16, f.rm);
            else if (reg == 7) ret = fx_fist(&f, x87_get(s, &f, 0), 64, f.rm);
            break;
        }
    } else {
        switch (b) {
        case 0xD8: {
            Fp a = x87_get(s, &f, 0), o = x87_get(s, &f, rm);
            if (reg == 2 || reg == 3) { x87_cmp_cc(s, fx_cmp(&f, a, o, 0)); if (reg == 3) x87_pop(s); }
            else x87_set(s, 0, x87_binop(&f, reg, a, o));
            break;
        }
        case 0xDC: case 0xDE: {
            Fp a = x87_get(s, &f, 0), o = x87_get(s, &f, rm);
            if (b == 0xDE && reg == 3) {                         /* fcompp (D9) */
                Fp c = x87_get(s, &f, 1);
                x87_cmp_cc(s, fx_cmp(&f, a, c, 0)); x87_pop(s); x87_pop(s);
                break;
            }
            Fp r = x87_binop(&f, reg, a, o);
            x87_set(s, rm, r);
            if (b == 0xDE) x87_pop(s);
            break;
        }
        case 0xD9:
            if (reg == 0) x87_push(s, &f, x87_get(s, &f, rm));
            else if (reg == 1) {                                 /* fxch */
                int pa = s->fptop & 7, pb = (s->fptop + rm) & 7;
                int ea = s->fptag[pa], eb = s->fptag[pb];
                if (ea | eb) f.exc |= XIE | XSF;
                uint64_t m = s->fpr[pa].m; uint16_t se = s->fpr[pa].se;
                s->fpr[pa].m = s->fpr[pb].m; s->fpr[pa].se = s->fpr[pb].se; s->fpr[pb].m = m; s->fpr[pb].se = se;
                s->fptag[pa] = 0; s->fptag[pb] = 0;
            }
            else if (reg == 2) { /* fnop */ }
            else if (reg == 4) {
                if (rm == 0) { Fp a = x87_get(s, &f, 0); a.se ^= 0x8000; x87_set(s, 0, a); }
                else if (rm == 1) { Fp a = x87_get(s, &f, 0); a.se &= 0x7fff; x87_set(s, 0, a); }
                else if (rm == 4) { Fp z = { 0, 0 }; x87_cmp_cc(s, fx_cmp(&f, x87_get(s, &f, 0), z, 0)); }
                else if (rm == 5) {                              /* fxam */
                    int p = s->fptop & 7; Fp a = { s->fpr[p].m, s->fpr[p].se };
                    int sg = a.se >> 15, c3, c2, c0;
                    if (s->fptag[p]) { c3 = 1; c2 = 0; c0 = 1; }
                    else { Un u = fx_unpack(a); int ex = a.se & 0x7fff;
                        if (u.cls == FC_NAN) { c3 = 0; c2 = 0; c0 = 1; }
                        else if (u.cls == FC_INF) { c3 = 0; c2 = 1; c0 = 1; }
                        else if (u.cls == FC_ZERO) { c3 = 1; c2 = 0; c0 = 0; }
                        else if (ex == 0) { c3 = 1; c2 = 1; c0 = 0; }
                        else { c3 = 0; c2 = 1; c0 = 0; } }
                    x87_cc(s, c3, c2, c0); s->fpus = (uint16_t)((s->fpus & ~0x200) | (sg << 9));
                }
            }
            else if (reg == 5) {
                static const Fp K[7] = { { 0x8000000000000000ull, 0x3fff }, { 0xd49a784bcd1b8afeull, 0x4000 }, { 0xb8aa3b295c17f0bcull, 0x3fff },
                                         { 0xc90fdaa22168c235ull, 0x4000 }, { 0x9a209a84fbcff799ull, 0x3ffd }, { 0xb17217f7d1cf79acull, 0x3ffe }, { 0, 0 } };
                x87_push(s, &f, K[rm]);
            }
            else if (reg == 6) s->fptop = (rm == 6) ? ((s->fptop - 1) & 7) : ((s->fptop + 1) & 7);
            else if (reg == 7) {
                if (rm == 2) { Fp a = x87_get(s, &f, 0); Fp r = fx_sqrt(&f, a); int sav = f.pc; (void)sav; x87_set(s, 0, r); }
                else if (rm == 4) x87_set(s, 0, fx_rint(&f, x87_get(s, &f, 0)));
            }
            break;
        case 0xDA:                                               /* fucompp */
            x87_cmp_cc(s, fx_cmp(&f, x87_get(s, &f, 0), x87_get(s, &f, 1), 1)); x87_pop(s); x87_pop(s);
            break;
        case 0xDB:
            if (reg == 4 && rm == 2) s->fpus &= ~0x80ff;        /* fnclex */
            else if (reg == 4 && rm == 3) { s->fpuc = 0x37f; s->fpus = 0; s->fptop = 0; for (int k = 0; k < 8; k++) s->fptag[k] = 1; }
            else if (reg == 5 || reg == 6) ret = x87_cmp_eflags(fx_cmp(&f, x87_get(s, &f, 0), x87_get(s, &f, rm), reg == 5));
            break;
        case 0xDD:
            if (reg == 0) s->fptag[(s->fptop + rm) & 7] = 1;      /* ffree */
            else if (reg == 2 || reg == 3) { x87_set(s, rm, x87_get(s, &f, 0)); if (reg == 3) x87_pop(s); }
            else if (reg == 4 || reg == 5) { x87_cmp_cc(s, fx_cmp(&f, x87_get(s, &f, 0), x87_get(s, &f, rm), 1)); if (reg == 5) x87_pop(s); }
            break;
        case 0xDF:
            if (reg == 4) ret = x87_sw(s);                      /* fnstsw ax */
            else if (reg == 5 || reg == 6) { ret = x87_cmp_eflags(fx_cmp(&f, x87_get(s, &f, 0), x87_get(s, &f, rm), reg == 5)); x87_pop(s); }
            break;
        }
    }
    s->fpus |= (uint16_t)(f.exc & 0x7f);
    return ret;
}

