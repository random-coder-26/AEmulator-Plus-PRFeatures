/* SSSE3 remainder, SSE3, SSE4.1, SSE4.2 (included by x86sse.inc). NEON inline; the string compares, mpsadbw and
 * phminposuw run in C (h_sse4) on the spilled state. v0 holds a memory source, v1..v7 are temporaries. */

/* ---- helper: desc = opcode | reg << 8 | imm << 16 | REX.W << 24; the second operand is passed as two 64-bit halves ---- */
static uint64_t h_sse4(X86State *s, uint64_t desc, uint64_t lo, uint64_t hi, uint64_t unused) {
    (void)unused;
    int op = desc & 0xff, reg = (desc >> 8) & 15, imm = (desc >> 16) & 0xff, w = (desc >> 24) & 1;
    uint8_t a[16], b[16];
    memcpy(a, s->xmm[reg], 16); memcpy(b, &lo, 8); memcpy(b + 8, &hi, 8);
    if (op == 0x41) {                                                   /* phminposuw */
        unsigned min = 0x10000, at = 0;
        for (int k = 0; k < 8; k++) { unsigned v = b[2 * k] | (b[2 * k + 1] << 8); if (v < min) { min = v; at = k; } }
        memset(s->xmm[reg], 0, 16);
        s->xmm[reg][0] = min; s->xmm[reg][1] = min >> 8; s->xmm[reg][2] = at;
        return 0;
    }
    if (op == 0x42) {                                                   /* mpsadbw */
        const uint8_t *pa = a + ((imm >> 2) & 1) * 4, *pb = b + (imm & 3) * 4;
        for (int k = 0; k < 8; k++) {
            unsigned sum = 0;
            for (int m = 0; m < 4; m++) sum += abs((int)pa[k + m] - (int)pb[m]);
            s->xmm[reg][2 * k] = sum; s->xmm[reg][2 * k + 1] = sum >> 8;
        }
        return 0;
    }
    /* pcmpestrm 60, pcmpestri 61, pcmpistrm 62, pcmpistri 63 */
    int words = imm & 1, sgn = imm & 2, n = words ? 8 : 16, x[16], y[16], la = 0, lb = 0;
    for (int k = 0; k < n; k++) {
        if (words) {
            uint16_t u, v; memcpy(&u, a + 2 * k, 2); memcpy(&v, b + 2 * k, 2);
            x[k] = sgn ? (int16_t)u : u; y[k] = sgn ? (int16_t)v : v;
        } else { x[k] = sgn ? (int8_t)a[k] : a[k]; y[k] = sgn ? (int8_t)b[k] : b[k]; }
    }
    if (op >= 0x62) {
        while (la < n && x[la]) la++;
        while (lb < n && y[lb]) lb++;
    } else {
        int64_t ra = w ? (int64_t)s->r[0] : (int32_t)s->r[0], rd = w ? (int64_t)s->r[2] : (int32_t)s->r[2];
        la = ra > n || ra < -n ? n : (int)(ra < 0 ? -ra : ra);
        lb = rd > n || rd < -n ? n : (int)(rd < 0 ? -rd : rd);
    }
    unsigned res = 0, all = (1u << n) - 1;
    switch ((imm >> 2) & 3) {
    case 0:                                                             /* equal any */
        for (int j = 0; j < lb; j++)
            for (int i = 0; i < la; i++) if (x[i] == y[j]) { res |= 1u << j; break; }
        break;
    case 1:                                                             /* ranges */
        for (int j = 0; j < lb; j++)
            for (int i = 0; i + 1 < la; i += 2) if (y[j] >= x[i] && y[j] <= x[i + 1]) { res |= 1u << j; break; }
        break;
    case 2:                                                             /* equal each */
        for (int j = 0; j < n; j++)
            if ((j < la && j < lb) ? x[j] == y[j] : (j >= la && j >= lb)) res |= 1u << j;
        break;
    default:                                                            /* equal ordered */
        for (int j = 0; j < n; j++) {
            int ok = 1;
            for (int i = 0; ok && i < n - j && i < la; i++) ok = j + i < lb && x[i] == y[j + i];
            if (ok) res |= 1u << j;
        }
    }
    if (imm & 0x10) res ^= (imm & 0x20) ? (1u << lb) - 1 : all;
    s->nzcv = ((uint32_t)(la < n) << 31) | ((uint32_t)(lb < n) << 30) | ((uint32_t)(res != 0) << 29) | ((uint32_t)(res & 1) << 28);
    s->pfres = 1; s->afv = 0;
    if (op & 1) {                                                       /* index -> ecx */
        int idx = n;
        if (res) idx = (imm & 0x40) ? 31 - __builtin_clz(res) : __builtin_ctz(res);
        s->r[1] = idx;
    } else {                                                            /* mask -> xmm0 */
        memset(s->xmm[0], 0, 16);
        if (imm & 0x40) { for (int k = 0; k < n; k++) if (res & (1u << k)) memset(s->xmm[0] + k * (words + 1), 0xff, words + 1); }
        else { s->xmm[0][0] = res; s->xmm[0][1] = res >> 8; }
    }
    return 0;
}

static void tr_sse4_helper(T *t, const Insn *i, int s) {
    Em *e = EM; int b = i->b2;
    n_umov(e, 3, RB, s, 0); n_umov(e, 3, RC, s, 1);
    a_mov_imm(e, 1, RA, (uint64_t)b | ((uint64_t)i->reg << 8) | ((uint64_t)(i->imm & 0xff) << 16) | ((uint64_t)(i->osz == 8) << 24));
    int str = b >= 0x60, keep = !str && (t->live & F_ARITH);
    if (keep) flags_to_state(t);
    call_helper(t, (void *)h_sse4, RA, RB, RC, RD);
    if (str || keep) flags_from_state(t);                  /* the string compares define all flags: take the helper's */
}

/* ---- inline NEON ---- */
static inline void n_xtl(Em *e, int u, int sz, int vd, int vn) { em(e, (u ? 0x2F00A400u : 0x0F00A400u) | ((8 << sz) << 16) | (vn << 5) | vd); }
static inline void n_faddp(Em *e, int dbl, int vd, int vn, int vm) { n_f3(e, 0x2E20D400u, dbl, vd, vn, vm); }
/* round a whole vector: mode 0 nearest, 1 down, 2 up, 3 zero, 4 current (FPCR) */
static void n_frint(Em *e, int dbl, int mode, int vd, int vn) {
    static const uint32_t op[5] = { 0x4E218800u, 0x4E219800u, 0x4EA18800u, 0x4EA19800u, 0x6EA19800u };
    n_2misc(e, op[mode] | ((uint32_t)dbl << 22), vd, vn);
}
/* v1 = a op b lane by lane, with x86's default NaN; op: 0 add, 1 sub. Uses v2..v5 */
static void v1_addsub(Em *e, int dbl, int sub, int a, int b) {
    n_orr(e, 4, a, a); n_orr(e, 5, b, b);
    if (sub) n_fsub(e, dbl, 1, 4, 5); else n_fadd(e, dbl, 1, 4, 5);
    nan_fix(e, dbl, 1, 4, 5);
}

static void tr_sse_map1(T *t, const Insn *i) {
    Em *e = EM; int b = i->b2, d = XV(i->reg);
    if (b == 0xF0 || b == 0xF1) {                                                  /* crc32 r, r/m: imm = source bytes */
        int bytes = (int)i->imm, lg = szlog_of(bytes), src = i->rm;
        if (!rm_is_reg(i)) { mem_ld(t, i, lg, RA, -1); src = RA; }
        em(e, (lg == 3 ? 0x9AC05C00u : 0x1AC05000u | ((uint32_t)lg << 10)) | (src << 16) | (i->reg << 5) | i->reg);
        return;
    }
    if (b >= 0x20 && b <= 0x35 && (b & 0xf) <= 5) {                                /* pmovsx / pmovzx */
        static const uint8_t from[6] = { 0, 0, 0, 1, 1, 2 }, to[6] = { 1, 2, 3, 2, 3, 3 };
        static const uint8_t len[6] = { 3, 2, 1, 3, 2, 3 };                        /* log2 of the memory operand */
        int k = b & 0xf, s = src_v(t, i, len[k], 0), u = b >= 0x30;
        for (int sz = from[k]; sz < to[k]; sz++) { n_xtl(e, u, sz, d, s); s = d; }
        return;
    }
    int s = src_v(t, i, 4, 0);
    switch (b) {
    case 0x00: n_movi_16b(e, 2, 0x8f); n_and(e, 1, s, 2); n_tbl1(e, d, d, 1); return;              /* pshufb */
    case 0x01: n_addp(e, 1, d, d, s); return;                                                       /* phaddw */
    case 0x02: n_addp(e, 2, d, d, s); return;                                                       /* phaddd */
    case 0x03: case 0x05: case 0x06: case 0x07: {                                                   /* phaddsw, phsubw/d/sw */
        int sz = b == 0x06 ? 2 : 1;
        n_uzp1(e, sz, 1, d, s); n_uzp2(e, sz, 2, d, s);
        if (b == 0x03) n_sqadd(e, sz, d, 1, 2); else if (b == 0x07) n_sqsub(e, sz, d, 1, 2); else n_sub(e, sz, d, 1, 2);
        return;
    }
    case 0x04:                                                                                      /* pmaddubsw: d unsigned, s signed */
        n_xtl(e, 1, 0, 1, d); n_xtl(e, 0, 0, 2, s); n_mul(e, 1, 1, 1, 2);
        n_ext(e, 3, d, d, 8); n_ext(e, 4, s, s, 8); n_xtl(e, 1, 0, 3, 3); n_xtl(e, 0, 0, 4, 4); n_mul(e, 1, 3, 3, 4);
        n_uzp1(e, 1, 2, 1, 3); n_uzp2(e, 1, 4, 1, 3); n_sqadd(e, 1, d, 2, 4);
        return;
    case 0x08: case 0x09: case 0x0A: {                                                              /* psignb/w/d */
        int sz = b - 0x08;
        n_movi_zero(e, 1); n_sub(e, sz, 1, 1, d);                       /* v1 = -d */
        n_movi_zero(e, 3); n_cmeq(e, sz, 3, s, 3);                      /* v3 = s == 0 */
        n_movi_zero(e, 2); n_cmgt(e, sz, 2, 2, s);                      /* v2 = s < 0 */
        n_bsl(e, 2, 1, d); n_bic(e, d, 2, 3);
        return;
    }
    case 0x0B:                                                                                      /* pmulhrsw */
        n_smull(e, 1, 1, d, s); n_smull2(e, 1, 2, d, s);
        em(e, 0x0F118C00u | (1 << 5) | 3); em(e, 0x4F118C00u | (2 << 5) | 3);     /* rshrn(2) v3, #15 */
        n_orr(e, d, 3, 3);
        return;
    case 0x10: case 0x14: case 0x15: {                                                              /* (p)blendv: mask = xmm0 */
        int sz = b == 0x10 ? 0 : b == 0x14 ? 2 : 3;
        n_sshr_i(e, sz, 1, XV(0), (8 << sz) - 1); n_bsl(e, 1, s, d); n_orr(e, d, 1, 1);
        return;
    }
    case 0x17: {                                                                                    /* ptest */
        if (!((i->fw | i->fund) & t->live & F_ARITH)) return;
        n_and(e, 1, d, s); n_bic(e, 2, s, d);
        n_umov(e, 3, T0, 1, 0); n_umov(e, 3, T1, 1, 1); a_orr(e, 1, T0, T0, T1, 0, 0); a_cmp(e, 1, T0, ZR); a_cset(e, 0, S0, C_EQ);
        n_umov(e, 3, T0, 2, 0); n_umov(e, 3, T1, 2, 1); a_orr(e, 1, T0, T0, T1, 0, 0); a_cmp(e, 1, T0, ZR); a_cset(e, 0, T1, C_EQ);
        a_lsl_i(e, 0, T0, S0, 30); a_orr(e, 0, T0, T0, T1, SH_LSL, 29);
        a_mov_imm(e, 0, T1, 1); a_str_u(e, SZ_W, T1, STATE, XOFF(pfres)); a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
        a_msr_nzcv(e, T0); t->fk = X86_FK_ADD;
        return;
    }
    case 0x1C: case 0x1D: case 0x1E: n_abs(e, b - 0x1C, d, s); return;                              /* pabsb/w/d */
    case 0x28: n_xtn(e, 2, 1, d); n_xtn(e, 2, 2, s); n_smull(e, 2, d, 1, 2); return;                /* pmuldq */
    case 0x29: n_cmeq(e, 3, d, d, s); return;                                                       /* pcmpeqq */
    case 0x2A: n_orr(e, d, s, s); return;                                                           /* movntdqa */
    case 0x2B: n_sqxtun(e, 1, 1, d); n_sqxtun2(e, 1, 1, s); n_orr(e, d, 1, 1); return;              /* packusdw */
    case 0x37: n_cmgt(e, 3, d, d, s); return;                                                       /* pcmpgtq */
    case 0x38: n_smin(e, 0, d, d, s); return; case 0x39: n_smin(e, 2, d, d, s); return;
    case 0x3A: n_umin(e, 1, d, d, s); return; case 0x3B: n_umin(e, 2, d, d, s); return;
    case 0x3C: n_smax(e, 0, d, d, s); return; case 0x3D: n_smax(e, 2, d, d, s); return;
    case 0x3E: n_umax(e, 1, d, d, s); return; case 0x3F: n_umax(e, 2, d, d, s); return;
    case 0x40: n_mul(e, 2, d, d, s); return;                                                        /* pmulld */
    case 0x41: tr_sse4_helper(t, i, s); return;                                                     /* phminposuw */
    }
    unsup_here(t);
}

static void tr_sse_map2(T *t, const Insn *i) {
    Em *e = EM; int b = i->b2, d = XV(i->reg), r = XV(i->rm), imm = (int)(i->imm & 0xff), m3 = rm_is_reg(i);
    switch (b) {
    case 0x08: case 0x09: case 0x0A: case 0x0B: {                                                   /* roundps/pd/ss/sd */
        int dbl = b & 1, scalar = b >= 0x0A, s = src_v(t, i, scalar ? (dbl ? 3 : 2) : 4, 0);
        n_frint(e, dbl, (imm & 4) ? 4 : (imm & 3), scalar ? 1 : d, s);
        if (scalar) ins_low(t, dbl, d, 1);
        return;
    }
    case 0x0C: case 0x0D: case 0x0E: {                                                              /* blendps / blendpd / pblendw */
        int sz = b == 0x0C ? 2 : b == 0x0D ? 3 : 1, s = src_v(t, i, 4, 0);
        for (int k = 0; k < (16 >> sz); k++) if (imm & (1 << k)) n_ins_elem(e, sz, d, k, s, k);
        return;
    }
    case 0x0F: {                                                                                    /* palignr */
        int s = src_v(t, i, 4, 0);
        if (imm == 0) n_orr(e, d, s, s);
        else if (imm < 16) n_ext(e, d, s, d, imm);
        else if (imm < 32) { n_movi_zero(e, 1); n_ext(e, d, d, 1, imm - 16); }
        else n_movi_zero(e, d);
        return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17: {                                                   /* pextrb/w/d/q, extractps */
        int sz = b == 0x14 ? 0 : b == 0x15 ? 1 : b == 0x16 && i->osz == 8 ? 3 : 2;
        int idx = imm & ((16 >> sz) - 1);
        if (m3) n_umov(e, sz, i->rm, d, idx);
        else { n_umov(e, sz, RA, d, idx); mem_st(t, i, sz, RA); }
        return;
    }
    case 0x20: case 0x22: {                                                                         /* pinsrb / pinsrd / pinsrq */
        int sz = b == 0x20 ? 0 : i->osz == 8 ? 3 : 2, g = i->rm;
        if (!m3) { mem_ld(t, i, sz, RA, -1); g = RA; }
        n_ins_gen(e, sz, d, imm & ((16 >> sz) - 1), g);
        return;
    }
    case 0x21: {                                                                                    /* insertps */
        if (m3) n_ins_elem(e, 2, 1, 0, r, imm >> 6); else mem_ld_v(t, i, 2, 1);
        n_ins_elem(e, 2, d, (imm >> 4) & 3, 1, 0);
        for (int k = 0; k < 4; k++) if (imm & (1 << k)) n_ins_gen(e, 2, d, k, ZR);
        return;
    }
    case 0x40: case 0x41: {                                                                         /* dpps / dppd */
        int dbl = b == 0x41, sz = dbl ? 3 : 2, n = dbl ? 2 : 4, s = src_v(t, i, 4, 0);
        n_fmul(e, dbl, 1, d, s); nan_fix(e, dbl, 1, d, s);
        for (int k = 0; k < n; k++) if (!(imm & (16 << k))) n_ins_gen(e, sz, 1, k, ZR);
        for (int pass = dbl; pass < 2; pass++) {                          /* (t0+t1) + (t2+t3) */
            n_uzp1(e, sz, 6, 1, 1); n_uzp2(e, sz, 7, 1, 1); v1_addsub(e, dbl, 0, 6, 7);
        }
        n_dup_elem(e, sz, d, 1, 0);
        for (int k = 0; k < n; k++) if (!(imm & (1 << k))) n_ins_gen(e, sz, d, k, ZR);
        return;
    }
    case 0x42: case 0x60: case 0x61: case 0x62: case 0x63: tr_sse4_helper(t, i, src_v(t, i, 4, 0)); return;
    }
    unsup_here(t);
}

/* SSE3 and the reciprocal estimates (map 0). Returns 0 if the opcode is not one of them. */
static int tr_sse3(T *t, const Insn *i) {
    Em *e = EM; int p = i->ssel, b = i->b2, d = XV(i->reg);
    if (b == 0x12 && p == 3) { int s = src_v(t, i, 3, 0); n_dup_elem(e, 3, d, s, 0); return 1; }              /* movddup */
    if ((b == 0x12 || b == 0x16) && p == 2) {                                                                  /* movsldup / movshdup */
        int s = src_v(t, i, 4, 0); n_perm(e, b == 0x12 ? 0x0E002800u : 0x0E006800u, 2, d, s, s); return 1;
    }
    if (b == 0x7C || b == 0x7D) {                                                                              /* haddps/pd, hsubps/pd */
        int dbl = p == 1, s = src_v(t, i, 4, 0);
        n_uzp1(e, dbl ? 3 : 2, 6, d, s); n_uzp2(e, dbl ? 3 : 2, 7, d, s);
        v1_addsub(e, dbl, b == 0x7D, 6, 7); n_orr(e, d, 1, 1); return 1;
    }
    if (b == 0xD0) {                                                                                           /* addsubps/pd */
        int dbl = p == 1, s = src_v(t, i, 4, 0);
        v1_addsub(e, dbl, 1, d, s); n_orr(e, 6, 1, 1);
        v1_addsub(e, dbl, 0, d, s);
        n_ins_elem(e, dbl ? 3 : 2, 1, 0, 6, 0); if (!dbl) n_ins_elem(e, 2, 1, 2, 6, 2);
        n_orr(e, d, 1, 1); return 1;
    }
    if (b == 0x52 || b == 0x53) {                                  /* rsqrt / rcp: exact 1/x, as QEMU computes them */
        int scalar = p == 2, s = src_v(t, i, scalar ? 2 : 4, 0);
        if (b == 0x52) { n_fsqrt(e, 0, 2, s); s = 2; }
        em(e, 0x4F03F600u | 3);                                                  /* fmov v3.4s, #1.0 */
        n_fdiv(e, 0, 1, 3, s);
        if (scalar) ins_low(t, 0, d, 1); else n_orr(e, d, 1, 1);
        return 1;
    }
    return 0;
}
