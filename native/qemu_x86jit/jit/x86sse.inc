/* SSE / SSE2 / SSSE3 translation (included by x86tr.inc). xmm0..15 live in host v16..v31; v0..v3 are temporaries.
 * Anything not handled here exits as UNSUPPORTED and is executed by the embedder (TCG), so partial coverage is always correct. */

#define XV(n) (16 + (n))

static void mem_ld_v(T *t, const Insn *i, int szlog, int vt) {
    Em *e = EM; Ea a; ea_calc(t, i, 0, szlog, &a);
    int uimm = a.off >= 0 && (a.off & ((1 << szlog) - 1)) == 0 && (a.off >> szlog) < 4096;
    if (szlog == 4) { if (uimm) a_ldr_q(e, vt, a.rn, a.off); else a_ldur_fp(e, 4, vt, a.rn, a.off); }
    else { if (uimm) a_ldr_fp(e, szlog, vt, a.rn, a.off); else a_ldur_fp(e, szlog, vt, a.rn, a.off); }
    if (need_mo(t, a.local)) a_dmb_ishld(e);
}
static void mem_st_v(T *t, const Insn *i, int szlog, int vt) {
    Em *e = EM; Ea a; ea_calc(t, i, 0, szlog, &a);
    if (need_mo(t, a.local)) a_dmb_ish(e);
    int uimm = a.off >= 0 && (a.off & ((1 << szlog) - 1)) == 0 && (a.off >> szlog) < 4096;
    if (szlog == 4) { if (uimm) a_str_q(e, vt, a.rn, a.off); else a_stur_fp(e, 4, vt, a.rn, a.off); }
    else { if (uimm) a_str_fp(e, szlog, vt, a.rn, a.off); else a_stur_fp(e, szlog, vt, a.rn, a.off); }
}
static inline int rm_is_reg(const Insn *i) { return (i->modrm >> 6) == 3; }
/* the source operand (ModRM.rm) as a vector register; a memory source of 2^szlog bytes is loaded into v`tmp` */
static int src_v(T *t, const Insn *i, int szlog, int tmp) {
    if (rm_is_reg(i)) return XV(i->rm);
    mem_ld_v(t, i, szlog, tmp);
    return tmp;
}
static void const128(T *t, int vt, uint64_t lo, uint64_t hi) {
    Em *e = EM;
    a_literal_q(e, vt, 2); a_b(e, 5);
    em(e, (uint32_t)lo); em(e, (uint32_t)(lo >> 32)); em(e, (uint32_t)hi); em(e, (uint32_t)(hi >> 32));
}
/* d[lane] <- v0[lane] for the low element of size 4 (ss) or 8 (sd) */
static inline void ins_low(T *t, int ty, int d, int s) { n_ins_elem(EM, ty ? 3 : 2, d, 0, s, 0); }

/* shuffle mask for dword/word permutes */
static uint64_t perm_bytes(const int *sel, int unit, int n, int base) {
    uint64_t m = 0;
    for (int k = 0; k < n; k++)
        for (int b = 0; b < unit; b++) m |= (uint64_t)(uint8_t)(base + sel[k] * unit + b) << (8 * (k * unit + b));
    return m;
}

/* flag-preserving wrapper: the host flags hold the guest's; code that needs a compare saves and restores them */
#define SAVE_NZCV() a_mrs_nzcv(e, S0)
#define RESTORE_NZCV() a_msr_nzcv(e, S0)

/* integer result of a float -> int conversion with the x86 "integer indefinite" for NaN and out-of-range values */
static void cvt_to_int(T *t, int ty, int src, int dst, int sz, int round) {
    Em *e = EM;
    SAVE_NZCV();
    if (round) { f_frinti(e, ty, 1, src); src = 1; }
    f_fcvtzs(e, ty, 1, T0, src);                               /* x16: saturating 64-bit conversion */
    if (sz == 4) {
        a_sxtw(e, T1, T0); a_cmp(e, 1, T0, T1);                /* fits in 32 bits? */
        a_mov_imm(e, 0, T1, 0x80000000u);
        a_csel(e, 0, T0, T0, T1, C_EQ);
    } else {
        a_mov_imm(e, 1, T1, 0x7fffffffffffffffull); a_cmp(e, 1, T0, T1);        /* saturated high: only from overflow */
        a_mov_imm(e, 1, T1, 0x8000000000000000ull);
        a_csel(e, 1, T0, T1, T0, C_EQ);
    }
    f_cmp(e, ty, src, src);                                     /* NaN */
    a_csel(e, sz == 8, T0, T1, T0, C_VS);
    RESTORE_NZCV();
    a_mov(e, sz == 8, dst, T0);
}

/* ucomis / comis: ZF PF CF from the compare, OF SF AF cleared */
static void tr_comis(T *t, const Insn *i, uint8_t need) {
    Em *e = EM; int ty = i->ssel == 1;
    int s = src_v(t, i, ty ? 3 : 2, 0);
    if (!need) return;
    f_cmp(e, ty, XV(i->reg), s);
    a_cset(e, 0, T0, C_LT); a_lsl_i(e, 0, T0, T0, 29);
    a_cset(e, 0, T1, C_EQ); a_cset(e, 0, S0, C_VS); a_orr(e, 0, T1, T1, S0, 0, 0);
    a_orr(e, 0, T0, T0, T1, SH_LSL, 30);
    if (need & F_P) { a_cset(e, 0, S0, C_VC); a_str_u(e, SZ_W, S0, STATE, XOFF(pfres)); }
    if (need & F_A) a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
    a_msr_nzcv(e, T0); t->fk = X86_FK_ADD;
}


/* x86 produces the negative "real indefinite" QNaN (0xFFC00000 / 0xFFF8...) for invalid operations on non-NaN inputs (0/0, inf-inf,
 * 0*inf, sqrt(-x)); AArch64 produces the positive default NaN. Result r (v1) is fixed up in place: lanes that are NaN while neither
 * input lane is NaN get their sign bit set. NaN inputs propagate unchanged on both architectures. Uses v2/v3; a == b for unary ops.
 * For scalar ops only lane 0 of r is meaningful (the caller inserts it), the other lanes are never read. */
static void nan_fix(Em *e, int dbl, int r, int a, int b) {
    n_fcmeq(e, dbl, 2, a, a);
    if (b != a) { n_fcmeq(e, dbl, 3, b, b); n_and(e, 2, 2, 3); }
    n_fcmeq(e, dbl, 3, r, r);
    n_bic(e, 2, 2, 3);                                   /* inputs ordered and result unordered */
    n_shl_i(e, dbl ? 3 : 2, 2, 2, dbl ? 63 : 31);
    n_eor(e, r, r, 2);
}

static void tr_sse_fparith(T *t, const Insn *i) {
    Em *e = EM; int p = i->ssel, b = i->b2, d = XV(i->reg);
    int scalar = p >= 2, ty = p == 3, dbl = p == 1;
    int s = src_v(t, i, scalar ? (ty ? 3 : 2) : 4, 0);
    if (!scalar) {
        switch (b) {
        case 0x58: n_fadd(e, dbl, 1, d, s); nan_fix(e, dbl, 1, d, s); n_orr(e, d, 1, 1); break;
        case 0x5C: n_fsub(e, dbl, 1, d, s); nan_fix(e, dbl, 1, d, s); n_orr(e, d, 1, 1); break;
        case 0x59: n_fmul(e, dbl, 1, d, s); nan_fix(e, dbl, 1, d, s); n_orr(e, d, 1, 1); break;
        case 0x5E: n_fdiv(e, dbl, 1, d, s); nan_fix(e, dbl, 1, d, s); n_orr(e, d, 1, 1); break;
        case 0x51: n_fsqrt(e, dbl, 1, s); nan_fix(e, dbl, 1, s, s); n_orr(e, d, 1, 1); break;
        case 0x5D: n_fcmgt(e, dbl, 1, s, d); n_bsl(e, 1, d, s); n_orr(e, d, 1, 1); break;       /* min: a < b ? a : b */
        case 0x5F: n_fcmgt(e, dbl, 1, d, s); n_bsl(e, 1, d, s); n_orr(e, d, 1, 1); break;       /* max: a > b ? a : b */
        }
        return;
    }
    switch (b) {
    case 0x58: f_add(e, ty, 1, d, s); nan_fix(e, ty, 1, d, s); break;
    case 0x5C: f_sub(e, ty, 1, d, s); nan_fix(e, ty, 1, d, s); break;
    case 0x59: f_mul(e, ty, 1, d, s); nan_fix(e, ty, 1, d, s); break;
    case 0x5E: f_div(e, ty, 1, d, s); nan_fix(e, ty, 1, d, s); break;
    case 0x51: f_sqrt(e, ty, 1, s); nan_fix(e, ty, 1, s, s); break;
    case 0x5D: n_fcmgt(e, ty, 1, s, d); n_bsl(e, 1, d, s); break;          /* vector compare: no host flags involved */
    case 0x5F: n_fcmgt(e, ty, 1, d, s); n_bsl(e, 1, d, s); break;
    }
    ins_low(t, ty, d, 1);
}

static void tr_sse_cmp(T *t, const Insn *i) {                              /* cmpps / cmppd / cmpss / cmpsd */
    Em *e = EM; int p = i->ssel, d = XV(i->reg), scalar = p >= 2, ty = p == 3, dbl = p == 1 || p == 3;
    int s = src_v(t, i, scalar ? (ty ? 3 : 2) : 4, 0), pred = (int)(i->imm & 7);
    int neg = 0;
    switch (pred) {
    case 0: n_fcmeq(e, dbl, 1, d, s); break;
    case 1: n_fcmgt(e, dbl, 1, s, d); break;
    case 2: n_fcmge(e, dbl, 1, s, d); break;
    case 3: case 7: n_fcmeq(e, dbl, 2, d, d); n_fcmeq(e, dbl, 3, s, s); n_and(e, 1, 2, 3); neg = pred == 3; break;
    case 4: n_fcmeq(e, dbl, 1, d, s); neg = 1; break;
    case 5: n_fcmgt(e, dbl, 1, s, d); neg = 1; break;
    case 6: n_fcmge(e, dbl, 1, s, d); neg = 1; break;
    }
    if (neg) n_not(e, 1, 1);
    if (scalar) ins_low(t, ty, d, 1); else n_orr(e, d, 1, 1);
}

static void tr_sse_cvt(T *t, const Insn *i) {
    Em *e = EM; int p = i->ssel, b = i->b2, d = XV(i->reg);
    switch (b) {
    case 0x2A: {                                                           /* cvtsi2ss / cvtsi2sd */
        int ty = p == 3, sz = i->osz, g;
        if (rm_is_reg(i)) g = i->rm; else { mem_ld(t, i, szlog_of(sz), RA, -1); g = RA; }
        f_scvtf(e, ty, sz == 8, 1, g);
        ins_low(t, ty, d, 1); return;
    }
    case 0x2C: case 0x2D: {                                                /* cvtt / cvt  ss/sd -> general register */
        int ty = p == 3;
        int s = src_v(t, i, ty ? 3 : 2, 0);
        cvt_to_int(t, ty, s, i->reg, i->osz, b == 0x2D);
        return;
    }
    case 0x5A:
        if (p == 0) { int s = src_v(t, i, 3, 0); n_fcvtl(e, d, s); }                                   /* cvtps2pd */
        else if (p == 1) { int s = src_v(t, i, 4, 0); n_fcvtn(e, d, s); }                              /* cvtpd2ps */
        else if (p == 2) { int s = src_v(t, i, 2, 0); f_cvt_s2d(e, 1, s); ins_low(t, 1, d, 1); }        /* cvtss2sd */
        else { int s = src_v(t, i, 3, 0); f_cvt_d2s(e, 1, s); ins_low(t, 0, d, 1); }                    /* cvtsd2ss */
        return;
    case 0x5B:
        if (p == 0) { int s = src_v(t, i, 4, 0); n_scvtf(e, 0, d, s); return; }                          /* cvtdq2ps */
        {
            int s = src_v(t, i, 4, 0);
            if (p == 1) { n_frinti(e, 0, 1, s); n_fcvtzs(e, 0, 1, 1); } else n_fcvtzs(e, 0, 1, s);
            n_movi_80000000(e, 2); n_not(e, 3, 2); n_3same(e, 1, 1, 2, N_CMEQ, 3, 1, 3);               /* mask: lane == 0x7fffffff */
            n_bsl(e, 3, 2, 1);                                                                          /* -> 0x80000000 */
            { int src = s; n_fcmeq(e, 0, 1, src, src); n_not(e, 1, 1); n_and(e, 1, 1, 2); n_orr(e, d, 3, 1); }  /* NaN lanes */
        }
        return;
    case 0xE6:
        if (p == 2) { int s = src_v(t, i, 3, 0); n_sshll(e, 2, 1, s); n_scvtf(e, 1, d, 1); return; }    /* cvtdq2pd */
        unsup_here(t); return;
    }
    unsup_here(t);
}

/* integer SIMD two-operand ops: d = op(d, s) */
static int simd_int(T *t, const Insn *i, int d, int s) {
    Em *e = EM; int b = i->b2;
    switch (b) {
    case 0xFC: n_add(e, 0, d, d, s); return 1; case 0xFD: n_add(e, 1, d, d, s); return 1; case 0xFE: n_add(e, 2, d, d, s); return 1; case 0xD4: n_add(e, 3, d, d, s); return 1;
    case 0xF8: n_sub(e, 0, d, d, s); return 1; case 0xF9: n_sub(e, 1, d, d, s); return 1; case 0xFA: n_sub(e, 2, d, d, s); return 1; case 0xFB: n_sub(e, 3, d, d, s); return 1;
    case 0xDC: n_uqadd(e, 0, d, d, s); return 1; case 0xDD: n_uqadd(e, 1, d, d, s); return 1;
    case 0xD8: n_uqsub(e, 0, d, d, s); return 1; case 0xD9: n_uqsub(e, 1, d, d, s); return 1;
    case 0xEC: n_sqadd(e, 0, d, d, s); return 1; case 0xED: n_sqadd(e, 1, d, d, s); return 1;
    case 0xE8: n_sqsub(e, 0, d, d, s); return 1; case 0xE9: n_sqsub(e, 1, d, d, s); return 1;
    case 0x74: n_cmeq(e, 0, d, d, s); return 1; case 0x75: n_cmeq(e, 1, d, d, s); return 1; case 0x76: n_cmeq(e, 2, d, d, s); return 1;
    case 0x64: n_cmgt(e, 0, d, d, s); return 1; case 0x65: n_cmgt(e, 1, d, d, s); return 1; case 0x66: n_cmgt(e, 2, d, d, s); return 1;
    case 0xD5: n_mul(e, 1, d, d, s); return 1;
    case 0xDA: n_umin(e, 0, d, d, s); return 1; case 0xDE: n_umax(e, 0, d, d, s); return 1;
    case 0xEA: n_smin(e, 1, d, d, s); return 1; case 0xEE: n_smax(e, 1, d, d, s); return 1;
    case 0xE0: n_urhadd(e, 0, d, d, s); return 1; case 0xE3: n_urhadd(e, 1, d, d, s); return 1;
    case 0xDB: n_and(e, d, d, s); return 1; case 0xDF: n_bic(e, d, s, d); return 1; case 0xEB: n_orr(e, d, d, s); return 1; case 0xEF: n_eor(e, d, d, s); return 1;
    case 0x60: n_zip1(e, 0, d, d, s); return 1; case 0x61: n_zip1(e, 1, d, d, s); return 1; case 0x62: n_zip1(e, 2, d, d, s); return 1; case 0x6C: n_zip1(e, 3, d, d, s); return 1;
    case 0x68: n_zip2(e, 0, d, d, s); return 1; case 0x69: n_zip2(e, 1, d, d, s); return 1; case 0x6A: n_zip2(e, 2, d, d, s); return 1; case 0x6D: n_zip2(e, 3, d, d, s); return 1;
    case 0x63: n_sqxtn(e, 0, 1, d); n_sqxtn2(e, 0, 1, s); n_orr(e, d, 1, 1); return 1;       /* packsswb */
    case 0x67: n_sqxtun(e, 0, 1, d); n_sqxtun2(e, 0, 1, s); n_orr(e, d, 1, 1); return 1;     /* packuswb */
    case 0x6B: n_sqxtn(e, 1, 1, d); n_sqxtn2(e, 1, 1, s); n_orr(e, d, 1, 1); return 1;       /* packssdw */
    case 0xE4: n_umull(e, 1, 2, d, s); n_umull2(e, 1, 3, d, s); n_uzp2(e, 1, d, 2, 3); return 1;   /* pmulhuw */
    case 0xE5: n_smull(e, 1, 2, d, s); n_smull2(e, 1, 3, d, s); n_uzp2(e, 1, d, 2, 3); return 1;   /* pmulhw */
    case 0xF4: n_xtn(e, 2, 2, d); n_xtn(e, 2, 3, s); n_umull(e, 2, d, 2, 3); return 1;             /* pmuludq */
    case 0xF5: n_smull(e, 1, 2, d, s); n_smull2(e, 1, 3, d, s); n_addp(e, 2, d, 2, 3); return 1;   /* pmaddwd */
    case 0xF6: n_uabd(e, 0, 2, d, s); n_uaddlp(e, 0, 2, 2); n_uaddlp(e, 1, 2, 2); n_uaddlp(e, 2, d, 2); return 1;   /* psadbw */
    }
    return 0;
}

static void tr_sse_shift_reg(T *t, const Insn *i, int d, int s) {          /* psll/psrl/psra by the count in xmm/m128 */
    Em *e = EM; int b = i->b2, sz, right, arith = 0;
    switch (b) {
    case 0xF1: sz = 1; right = 0; break; case 0xF2: sz = 2; right = 0; break; case 0xF3: sz = 3; right = 0; break;
    case 0xD1: sz = 1; right = 1; break; case 0xD2: sz = 2; right = 1; break; case 0xD3: sz = 3; right = 1; break;
    case 0xE1: sz = 1; right = 1; arith = 1; break; default: sz = 2; right = 1; arith = 1; break;
    }
    int cap = (8 << sz) - arith;
    SAVE_NZCV();
    n_umov(e, 3, T0, s, 0);
    a_mov_imm(e, 1, T1, cap); a_cmp(e, 1, T0, T1); a_csel(e, 1, T0, T0, T1, C_LS);
    RESTORE_NZCV();
    if (right) a_neg(e, 0, T0, T0, 0);
    n_dup_gen(e, 0, 1, T0);
    if (arith) n_sshl(e, sz, d, d, 1); else n_ushl(e, sz, d, d, 1);
}

#include "x86sse4.inc"

static void tr_sse(T *t, const Insn *i) {
    Em *e = EM; int p = i->ssel, b = i->b2, d = XV(i->reg), r = XV(i->rm);
    int m3 = rm_is_reg(i);
    if (i->map == 1) { tr_sse_map1(t, i); return; }
    if (i->map == 2) { tr_sse_map2(t, i); return; }
    if (tr_sse3(t, i)) return;
    switch (b) {
    /* ---- moves ---- */
    case 0x10: case 0x28: case 0x6F: case 0xF0:
        if (b == 0x10 && p >= 2) {
            int ty = p == 3;
            if (m3) ins_low(t, ty, d, r); else mem_ld_v(t, i, ty ? 3 : 2, d);        /* the load form zeroes the rest */
        } else if (m3) n_orr(e, d, r, r); else mem_ld_v(t, i, 4, d);
        return;
    case 0x11: case 0x29: case 0x7F: case 0x2B: case 0xE7:
        if (b == 0x11 && p >= 2) {
            int ty = p == 3;
            if (m3) ins_low(t, ty, r, d); else mem_st_v(t, i, ty ? 3 : 2, d);
        } else if (m3) n_orr(e, r, d, d); else mem_st_v(t, i, 4, d);
        return;
    case 0x12:
        if (m3) n_ins_elem(e, 3, d, 0, r, 1);                                   /* movhlps */
        else { mem_ld_v(t, i, 3, 0); n_ins_elem(e, 3, d, 0, 0, 0); }            /* movlps / movlpd */
        return;
    case 0x13: mem_st_v(t, i, 3, d); return;
    case 0x16:
        if (m3) n_ins_elem(e, 3, d, 1, r, 0);                                   /* movlhps */
        else { mem_ld_v(t, i, 3, 0); n_ins_elem(e, 3, d, 1, 0, 0); }            /* movhps / movhpd */
        return;
    case 0x17: n_ins_elem(e, 3, 0, 0, d, 1); mem_st_v(t, i, 3, 0); return;
    case 0x14: { int s = src_v(t, i, 4, 0); n_zip1(e, p ? 3 : 2, d, d, s); return; }
    case 0x15: { int s = src_v(t, i, 4, 0); n_zip2(e, p ? 3 : 2, d, d, s); return; }
    case 0x6E: {
        int q = i->osz == 8;
        if (m3) f_fmov_from_gp(e, q, d, i->rm); else mem_ld_v(t, i, q ? 3 : 2, d);
        return;
    }
    case 0x7E:
        if (p == 2) { if (m3) f_fmov(e, 1, d, r); else mem_ld_v(t, i, 3, d); return; }                         /* movq xmm, xmm/m64 */
        {
            int q = i->osz == 8;
            if (m3) f_fmov_to_gp(e, q, i->rm, d); else mem_st_v(t, i, q ? 3 : 2, d);                           /* movd/movq r/m, xmm */
        }
        return;
    case 0xD6: if (m3) f_fmov(e, 1, r, d); else mem_st_v(t, i, 3, d); return;
    case 0xD7: {                                                                                               /* pmovmskb */
        n_cmlt0(e, 0, 1, r); const128(t, 2, 0x8040201008040201ull, 0x8040201008040201ull);
        n_and(e, 1, 1, 2); n_ext(e, 2, 1, 1, 8); n_zip1(e, 0, 1, 1, 2); n_addv_h(e, 1, 1); n_umov(e, 1, i->reg, 1, 0);
        return;
    }
    case 0x50: {                                                                                               /* movmskps / movmskpd */
        if (p == 0) {
            n_ushr_i(e, 2, 1, r, 31); n_usra_i(e, 3, 1, 1, 31);
            n_umov(e, 3, T0, 1, 0); n_ins_elem(e, 3, 1, 0, 1, 1); n_umov(e, 3, T1, 1, 0);
            { uint32_t f = 0; a_bitmask(0, 3, &f); a_and_i(e, 0, T0, T0, f); a_and_i(e, 0, T1, T1, f); }
            a_orr(e, 0, i->reg, T0, T1, SH_LSL, 2);
        } else {
            n_ushr_i(e, 3, 1, r, 63); n_umov(e, 3, T0, 1, 0); n_umov(e, 3, T1, 1, 1);
            a_orr(e, 0, i->reg, T0, T1, SH_LSL, 1);
        }
        return;
    }
    /* ---- float ---- */
    case 0x54: case 0x55: case 0x56: case 0x57: {
        int s = src_v(t, i, 4, 0);
        if (b == 0x54) n_and(e, d, d, s); else if (b == 0x55) n_bic(e, d, s, d); else if (b == 0x56) n_orr(e, d, d, s); else n_eor(e, d, d, s);
        return;
    }
    case 0x51: case 0x58: case 0x59: case 0x5C: case 0x5D: case 0x5E: case 0x5F: tr_sse_fparith(t, i); return;
    case 0x5A: case 0x5B: case 0x2A: case 0x2C: case 0x2D: case 0xE6: tr_sse_cvt(t, i); return;
    case 0x2E: case 0x2F: tr_comis(t, i, (uint8_t)((i->fw | i->fund) & t->live & F_ARITH)); return;
    case 0xC2: tr_sse_cmp(t, i); return;
    /* ---- shuffles ---- */
    case 0x70: {
        int s = src_v(t, i, 4, 0), imm = (int)(i->imm & 0xff), sel[4] = { imm & 3, (imm >> 2) & 3, (imm >> 4) & 3, (imm >> 6) & 3 };
        if (p == 1) {
            if (imm == 0xE4) { if (s != d) n_orr(e, d, s, s); }
            else if (imm == 0x00 || imm == 0x55 || imm == 0xAA || imm == 0xFF) n_dup_elem(e, 2, d, s, imm & 3);
            else { const128(t, 1, perm_bytes(sel, 4, 2, 0), perm_bytes(sel + 2, 4, 2, 0)); n_tbl1(e, d, s, 1); }
        } else {
            int id[4] = { 0, 1, 2, 3 };
            if (p == 3) const128(t, 1, perm_bytes(sel, 2, 4, 0), perm_bytes(id, 2, 4, 8));                 /* pshuflw */
            else const128(t, 1, perm_bytes(id, 2, 4, 0), perm_bytes(sel, 2, 4, 8));                        /* pshufhw */
            n_tbl1(e, d, s, 1);
        }
        return;
    }
    case 0xC6: {
        int s = src_v(t, i, 4, 0), imm = (int)(i->imm & 0xff);
        if (p == 0) {
            int sel[4] = { imm & 3, (imm >> 2) & 3, (imm >> 4) & 3, (imm >> 6) & 3 };
            n_orr(e, 1, d, d); n_orr(e, 2, s, s);                                                           /* v1, v2: consecutive table */
            const128(t, 3, perm_bytes(sel, 4, 2, 0), perm_bytes(sel + 2, 4, 2, 16));
            n_tbl2(e, d, 1, 3);
        } else {
            n_orr(e, 2, s, s);
            n_ins_elem(e, 3, d, 0, d, imm & 1); n_ins_elem(e, 3, d, 1, 2, (imm >> 1) & 1);
        }
        return;
    }
    case 0xC5: n_umov(e, 1, i->reg, r, (int)(i->imm & 7)); return;
    case 0xC4: {
        int g;
        if (m3) g = i->rm; else { mem_ld(t, i, 1, RA, -1); g = RA; }
        n_ins_gen(e, 1, d, (int)(i->imm & 7), g); return;
    }
    case 0x71: case 0x72: case 0x73: {
        int sub = (i->modrm >> 3) & 7, sz = b - 0x70, bits = 8 << sz, sh = (int)(i->imm & 0xff);
        int kind;                                       /* 0 srl, 1 sra, 2 sll, 3 psrldq, 4 pslldq */
        if (sub == 2) kind = 0; else if (sub == 4 && b != 0x73) kind = 1; else if (sub == 6) kind = 2;
        else if (b == 0x73 && sub == 3) kind = 3; else if (b == 0x73 && sub == 7) kind = 4; else { unsup_here(t); return; }
        if (kind >= 3) {
            if (sh == 0) return;
            if (sh > 15) { n_movi_zero(e, r); return; }
            n_movi_zero(e, 1);
            if (kind == 3) n_ext(e, r, r, 1, sh); else n_ext(e, r, 1, r, 16 - sh);
            return;
        }
        if (sh == 0) return;
        if (sh >= bits) { if (kind == 1) sh = bits - 1; else { n_movi_zero(e, r); return; } }
        if (kind == 0) n_ushr_i(e, sz, r, r, sh); else if (kind == 1) n_sshr_i(e, sz, r, r, sh); else n_shl_i(e, sz, r, r, sh);
        return;
    }
    case 0xD1: case 0xD2: case 0xD3: case 0xE1: case 0xE2: case 0xF1: case 0xF2: case 0xF3: {
        int s = src_v(t, i, 4, 0); tr_sse_shift_reg(t, i, d, s); return;
    }
    default: {
        int s = src_v(t, i, 4, 0);
        if (!simd_int(t, i, d, s)) unsup_here(t);
        return;
    }
    }
}

static void tr_mxcsr(T *t, const Insn *i) {
    Em *e = EM;
    if (i->op == X_STMXCSR) { a_ldr_u(e, SZ_W, RA, STATE, XOFF(mxcsr)); mem_st(t, i, 2, RA); return; }
    uint32_t f = 0;
    mem_ld(t, i, 2, RA, -1);
    a_str_u(e, SZ_W, RA, STATE, XOFF(mxcsr));
    a_ubfx(e, 0, T1, RA, 13, 2);                                    /* RC: 0 nearest, 1 down, 2 up, 3 zero -> A64: 0, 2, 1, 3 */
    a_eor(e, 0, T0, T1, T1, SH_LSR, 1); a_bitmask(0, 1, &f); a_and_i(e, 0, T0, T0, f); a_orr(e, 0, T0, T0, T0, SH_LSL, 1);
    a_eor(e, 0, T1, T1, T0, 0, 0); a_lsl_i(e, 0, T1, T1, 22);
    a_ubfx(e, 0, T0, RA, 15, 1); a_orr(e, 0, T1, T1, T0, SH_LSL, 24);          /* FTZ -> FZ */
    a_msr_fpcr(e, T1);
}
