/* Translator for x86jit.c (included there). See the header comment of x86jit.c for the register and flag conventions. */

/* ------------------------------------------------------------------ C helpers called from generated code */
static uint64_t h_shift(X86State *s, uint64_t v, uint64_t cnt, uint64_t packed, uint64_t unused) {
    (void)unused;
    int op = packed & 0xff, sz = (packed >> 8) & 0xff, bits = sz * 8;
    uint64_t y = s->scratch[0];
    uint64_t mask = bits == 64 ? ~0ull : ((1ull << bits) - 1), msb = 1ull << (bits - 1);
    int c = (int)(cnt & (sz == 8 ? 63 : 31));
    uint32_t n = s->nzcv;
    int cf = (n >> 29) & 1, of = (n >> 28) & 1, sf = n >> 31, zf = (n >> 30) & 1;
    uint64_t r = v & mask;
    int rot = 0;
    if (!c) return r;
    v &= mask; y &= mask;
    switch (op) {
    case X_SHL: r = c >= bits ? 0 : (v << c) & mask; cf = c > bits ? 0 : (int)((v >> (bits - c)) & 1); of = !!(r & msb) ^ cf; break;
    case X_SHR: r = c >= bits ? 0 : v >> c; cf = c > bits ? 0 : (int)((v >> (c - 1)) & 1); of = !!(v & msb); break;
    case X_SAR: {
        int64_t sv = bits == 64 ? (int64_t)v : ((int64_t)(v << (64 - bits))) >> (64 - bits);
        r = (uint64_t)(sv >> (c > 63 ? 63 : c)) & mask; cf = (int)(((uint64_t)(sv >> (c - 1 > 63 ? 63 : c - 1))) & 1); of = 0; break;
    }
    case X_SHLD: r = c >= bits ? v : ((v << c) | (y >> (bits - c))) & mask; cf = (int)((v >> (bits - c)) & 1); of = !!(r & msb) ^ !!(v & msb); break;
    case X_SHRD: r = c >= bits ? v : ((v >> c) | (y << (bits - c))) & mask; cf = (int)((v >> (c - 1)) & 1); of = !!(r & msb) ^ !!(v & msb); break;
    case X_ROL: rot = c % bits; r = rot ? ((v << rot) | (v >> (bits - rot))) & mask : v; cf = (int)(r & 1); of = !!(r & msb) ^ cf; break;
    case X_ROR: rot = c % bits; r = rot ? ((v >> rot) | (v << (bits - rot))) & mask : v; cf = !!(r & msb); of = cf ^ !!(r & (msb >> 1)); break;
    case X_RCL: for (int k = c % (bits + 1); k > 0; k--) { int nc = !!(v & msb); v = ((v << 1) | cf) & mask; cf = nc; } r = v; of = !!(r & msb) ^ cf; break;
    case X_RCR: for (int k = c % (bits + 1); k > 0; k--) { int nc = v & 1; v = (v >> 1) | ((uint64_t)cf << (bits - 1)); cf = nc; } r = v; of = !!(r & msb) ^ !!(r & (msb >> 1)); break;
    }
    if (op == X_SHL || op == X_SHR || op == X_SAR || op == X_SHLD || op == X_SHRD) {
        sf = !!(r & msb); zf = r == 0; s->pfres = (uint32_t)r; s->afv = 0;
    }
    s->nzcv = ((uint32_t)sf << 31) | ((uint32_t)zf << 30) | ((uint32_t)cf << 29) | ((uint32_t)of << 28);
    return r;
}
static uint64_t h_div64(X86State *s, uint64_t hi, uint64_t lo, uint64_t dv, uint64_t sgn) {
    s->scratch[1] = 1;
    if (!dv) return 0;
    if (!sgn) {
        unsigned __int128 n = ((unsigned __int128)hi << 64) | lo, q = n / dv;
        if (q >> 64) return 0;
        s->scratch[0] = (uint64_t)(n % dv); s->scratch[1] = 0; return (uint64_t)q;
    } else {
        __int128 n = (__int128)(((unsigned __int128)hi << 64) | lo), d = (int64_t)dv, q = n / d;
        if (q > INT64_MAX || q < INT64_MIN) return 0;
        s->scratch[0] = (uint64_t)(n % d); s->scratch[1] = 0; return (uint64_t)q;
    }
}
static uint64_t h_getflags(X86State *s, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a; (void)b; (void)c; (void)d; return x86_get_eflags(s); }
static uint64_t h_setflags(X86State *s, uint64_t v, uint64_t b, uint64_t c, uint64_t d) {
    (void)b; (void)c; (void)d;
    uint32_t old = s->eflags_misc;
    x86_set_eflags(s, (uint32_t)v);
    s->eflags_misc = ((uint32_t)v & (0x40000u | 0x200000u)) | (old & ~(0x40000u | 0x200000u));
    return 0;
}

/* ------------------------------------------------------------------ translator context */
typedef struct { uint32_t *site; int ptype; int reason; uint64_t rip; int flip; } Cold;   /* ptype 0: imm19, 1: imm14, 2: imm26 */
typedef struct { uint32_t *site, *irq; uint64_t key; } SExit;

typedef struct {
    XJit *j; Em e; Block *blk;
    int m64;
    const Insn *ins; uint64_t pc;
    int fk;                         /* polarity of host C right now: X86_FK_ADD (C == CF) or X86_FK_SUB (C == !CF) */
    uint8_t live, live_end;         /* flags that can still be read after this instruction / after the block */
    int ended;
    SExit ex[8]; int nex;
    Cold cold[64]; int ncold;
    uint32_t insns;
    int unsup;                      /* the current instruction cannot be translated: exit before it */
} T;

static inline uint32_t *here(T *t) { return t->e.p; }
static inline int32_t rel(T *t, uint32_t *target) { return (int32_t)(target - t->e.p); }
static inline int SFZ(T *t) { return t->m64; }

static void mark_insn(T *t, uint64_t pc) {
    Block *b = t->blk;
    if (b->nmap == b->capmap) { b->capmap = b->capmap ? b->capmap * 2 : 32; b->map = realloc(b->map, b->capmap * sizeof(MapEnt)); }
    b->map[b->nmap].off = t->e.p - b->code;
    b->map[b->nmap].gdelta = (uint16_t)(pc - b->gstart);
    b->map[b->nmap].fk = t->fk;
    b->nmap++;
}

/* ---- flag polarity ---- */
static void flip_c(T *t) {
    Em *e = &t->e; uint32_t f = 0;
    a_bitmask(0, 0x20000000u, &f);
    a_mrs_nzcv(e, T0); a_eor_i(e, 0, T0, T0, f); a_msr_nzcv(e, T0);
    t->fk ^= 1;
    mark_insn(t, t->pc);                       /* a fault after this point must see the new polarity */
}
/* same, but with a caller-chosen scratch register (T0 may hold a branch key) */
static void flip_c_r(T *t, int r) {
    Em *e = &t->e; uint32_t f = 0;
    a_bitmask(0, 0x20000000u, &f);
    a_mrs_nzcv(e, r); a_eor_i(e, 0, r, r, f); a_msr_nzcv(e, r);
    t->fk ^= 1;
    mark_insn(t, t->pc);
}
static void need_pol(T *t, int pol) { if (t->fk != pol) flip_c(t); }
/* leave the host flags in x86 polarity (for exits). Does not change t->fk of the fall-through code: caller saves/restores. */
static void norm_flags(T *t) { if (t->fk == X86_FK_SUB) flip_c(t); }

/* ---- exits ---- */
static void cold_add(T *t, uint32_t *site, int ptype, int reason, uint64_t rip) {
    if (t->ncold >= 64) abort();
    t->cold[t->ncold++] = (Cold){ site, ptype, reason, rip, t->fk == X86_FK_SUB };
}
/* a branch (already emitted at `site`) to a cold stub that leaves with `reason` and rip */
static void cold_exit_here(T *t, int reason, uint64_t rip) { cold_add(t, here(t), 2, reason, rip); a_b(&t->e, 0); }

/* leave the block towards a statically known key (flags already normalised by the caller) */
static void exit_static(T *t, uint64_t key) {
    uint32_t *irq = NULL;
    if (key <= t->blk->key) {                       /* backward or self: a loop can start here */
        a_ldr_u(&t->e, SZ_W, T1, STATE, XOFF(irq));
        irq = here(t);
        a_cbnz(&t->e, 0, T1, 0);
    }
    if (t->nex >= 8) abort();
    t->ex[t->nex].irq = irq; t->ex[t->nex].site = here(t); t->ex[t->nex].key = key; t->nex++;
    a_b(&t->e, 0);
}
/* key in x16 */
static void exit_dispatch(T *t) { a_b(&t->e, rel(t, t->j->dispatch)); }

/* exit with a reason at an instruction boundary; flags normalised first (all flags are live for an embedder) */
static void exit_reason_now(T *t, int reason, uint64_t rip, uint32_t info) {
    Em *e = &t->e;
    norm_flags(t);
    a_mov_imm(e, 1, T0, rip); a_str_u(e, SZ_X, T0, STATE, XOFF(rip));
    a_movz(e, 0, T0, reason, 0); a_str_u(e, SZ_W, T0, STATE, XOFF(exit_reason));
    a_mov_imm(e, 0, T0, info); a_str_u(e, SZ_W, T0, STATE, XOFF(exit_info));
    a_b(e, rel(t, t->j->exit_common));
    t->ended = 1;
}

/* ---- condition mapping ---- */
/* Returns the A64 condition that is true when x86 condition cc holds. May emit a carry flip. cc 10/11 (parity) is not handled here. */
static int cond_host(T *t, int cc) {
    int base = cc >> 1, neg = cc & 1, c;
    switch (base) {
    case 0: c = C_VS; break;
    case 1: c = t->fk == X86_FK_ADD ? C_CS : C_CC; break;
    case 2: c = C_EQ; break;
    case 3: need_pol(t, X86_FK_SUB); c = C_LS; break;
    case 4: c = C_MI; break;
    case 6: c = C_LT; break;
    case 7: c = C_LE; break;
    default: c = C_EQ; break;
    }
    return neg ? c ^ 1 : c;
}
/* x16 = 1 if PF is set. Does not touch the host flags. */
static void parity_to_x16(T *t) {
    Em *e = &t->e; uint32_t f = 0;
    a_ldr_u(e, SZ_W, T0, STATE, XOFF(pfres));
    a_bitmask(0, 0xff, &f); a_and_i(e, 0, T0, T0, f);
    a_eor(e, 0, T0, T0, T0, SH_LSR, 4);
    a_eor(e, 0, T0, T0, T0, SH_LSR, 2);
    a_eor(e, 0, T0, T0, T0, SH_LSR, 1);
    a_bitmask(0, 1, &f); a_eor_i(e, 0, T0, T0, f);          /* bit0 = 1 when the parity is even = PF */
}

/* ---- guest register helpers ---- */
static inline int R_(int n) { return n; }

/* ---- barrier policy ---- */
static inline int need_mo(T *t, int local) {
    XJit *j = t->j;
    return j->parallel && j->mo && (j->mo == 2 || !local);
}

/* x86 LOCK and XCHG are full barriers. LDAXR/STLXR is not: a later plain load may pass the STLXR, so a "store, lock op,
 * load" sequence (ART's volatile store, a futex waiter's re-check) reads stale data and a wakeup is lost. */
static inline void locked_mo(T *t) {
    if (t->j->parallel && t->j->mo) a_dmb_ish(&t->e);
}

/* ---- effective addresses ---- */
typedef struct { int rn; int32_t off; int local; } Ea;

static int off_ok(int64_t d, int sz) {
    return (d >= -256 && d <= 255) || (d >= 0 && (d & ((1 << sz) - 1)) == 0 && (d >> sz) < 4096);
}
/* sz: log2 of the access size (to know which displacements encode directly) */
static void ea_calc(T *t, const Insn *i, int noseg, int szlog, Ea *out) {
    Em *e = &t->e;
    const Mem *m = &i->m;
    int seg = noseg ? 0 : i->seg;
    int w32 = (i->asz == 4);                         /* address arithmetic wraps at 32 bits */
    int sf = !w32;
    out->local = 0;
    if (m->abs) {
        uint64_t v = (uint64_t)m->disp;
        if (w32) v &= 0xffffffffu;
        a_mov_imm(e, 1, T0, v);
        if (seg) {
            a_ldr_u(e, SZ_X, T1, STATE, seg == 1 ? XOFF(fs_base) : XOFF(gs_base));
            a_add(e, t->m64 ? 1 : sf, T0, T0, T1, 0, 0, 0);   /* 0x67 in 64-bit mode: the EA is 32-bit, the segment base is added in 64 bits */
        }
        out->rn = T0; out->off = 0;
        return;
    }
    int rn = -1;
    int64_t disp = m->disp;
    if (m->index >= 0) {
        if (m->base >= 0) a_add(e, sf, T0, m->base, m->index, SH_LSL, m->scale, 0);
        else a_lsl_i(e, sf, T0, m->index, m->scale);
        rn = T0;
    } else {
        rn = m->base;
        out->local = !seg && rn == 4;
        if (w32 && t->m64) { a_mov(e, 0, T0, rn); rn = T0; }    /* 0x67 in 64-bit mode: truncate */
    }
    if (seg || !off_ok(disp, szlog)) {
        int d = rn == T0 ? T0 : T0;
        if (disp) {
            uint64_t ad = disp < 0 ? (uint64_t)-disp : (uint64_t)disp;
            if (ad < 4096) { if (disp < 0) a_sub_i(e, sf, d, rn, (uint32_t)ad, 0, 0); else a_add_i(e, sf, d, rn, (uint32_t)ad, 0, 0); }
            else {
                a_mov_imm(e, sf, T1, (uint64_t)disp);
                a_add(e, sf, d, rn, T1, 0, 0, 0);
            }
        } else if (rn != T0) a_mov(e, sf, T0, rn);
        rn = d; disp = 0;
        if (seg) {
            a_ldr_u(e, SZ_X, T1, STATE, seg == 1 ? XOFF(fs_base) : XOFF(gs_base));
            a_add(e, t->m64 ? 1 : sf, T0, T0, T1, 0, 0, 0);   /* 0x67 in 64-bit mode: the EA is 32-bit, the segment base is added in 64 bits */
        }
    }
    out->rn = rn; out->off = (int32_t)disp;
    if (rn == T0) out->local = 0;
}

/* load: sext < 0 zero-extends; sext 0/1 sign-extends into W/X (B/H/W sizes). szlog 0..3. */
static void mem_ld(T *t, const Insn *i, int szlog, int rt, int sext) {
    Em *e = &t->e; Ea a; ea_calc(t, i, 0, szlog, &a);
    int uimm = a.off >= 0 && (a.off & ((1 << szlog) - 1)) == 0 && (a.off >> szlog) < 4096;
    if (sext < 0) { if (uimm) a_ldr_u(e, szlog, rt, a.rn, a.off); else a_ldur(e, szlog, rt, a.rn, a.off); }
    else { if (uimm) a_ldrs_u(e, szlog, sext, rt, a.rn, a.off); else a_ldurs(e, szlog, sext, rt, a.rn, a.off); }
    if (need_mo(t, a.local)) a_dmb_ishld(e);
}
static void mem_st(T *t, const Insn *i, int szlog, int rt) {
    Em *e = &t->e; Ea a; ea_calc(t, i, 0, szlog, &a);
    if (need_mo(t, a.local)) a_dmb_ish(e);
    int uimm = a.off >= 0 && (a.off & ((1 << szlog) - 1)) == 0 && (a.off >> szlog) < 4096;
    if (uimm) a_str_u(e, szlog, rt, a.rn, a.off); else a_stur(e, szlog, rt, a.rn, a.off);
}
/* address (no segment base, as LEA) into rd */
static void ea_value(T *t, const Insn *i, int rd, int sf) {
    Em *e = &t->e; Ea a; ea_calc(t, i, 1, 0, &a);
    if (a.off == 0) { if (a.rn != rd) a_mov(e, sf, rd, a.rn); else if (!sf) a_mov(e, 0, rd, rd); return; }
    int64_t d = a.off; uint64_t ad = d < 0 ? -d : d;
    if (ad < 4096) { if (d < 0) a_sub_i(e, sf, rd, a.rn, (uint32_t)ad, 0, 0); else a_add_i(e, sf, rd, a.rn, (uint32_t)ad, 0, 0); }
    else { a_mov_imm(e, sf, T1, (uint64_t)d); a_add(e, sf, rd, a.rn, T1, 0, 0, 0); }
}
/* the address of the memory operand into x16 as one register (for atomics and string-like uses) */
static void ea_reg16(T *t, const Insn *i) {
    Em *e = &t->e; Ea a; ea_calc(t, i, 0, 0, &a);
    if (a.rn == T0 && a.off == 0) return;
    int64_t d = a.off; uint64_t ad = d < 0 ? -d : d;
    int sf = !(i->asz == 4);
    if (!d) a_mov(e, 1, T0, a.rn);
    else if (ad < 4096) { if (d < 0) a_sub_i(e, sf, T0, a.rn, (uint32_t)ad, 0, 0); else a_add_i(e, sf, T0, a.rn, (uint32_t)ad, 0, 0); }
    else { a_mov_imm(e, sf, T1, (uint64_t)d); a_add(e, sf, T0, a.rn, T1, 0, 0, 0); }
}

/* ---- operand access ---- */
static inline int szlog_of(int sz) { return sz == 1 ? 0 : sz == 2 ? 1 : sz == 4 ? 2 : 3; }
static inline uint64_t szmask(int sz) { return sz == 8 ? ~0ull : ((1ull << (8 * sz)) - 1); }

/* host register holding the zero-extended value of operand o (size sz). Reads only. */
static int get_val(T *t, const Insn *i, const Op *o, int sz, int tmp) {
    Em *e = &t->e;
    switch (o->k) {
    case K_REG:
        if (o->hi8) { a_ubfx(e, 0, tmp, o->r, 8, 8); return tmp; }
        if (sz == 1) { a_uxtb(e, tmp, o->r); return tmp; }
        if (sz == 2) { a_uxth(e, tmp, o->r); return tmp; }
        return o->r;
    case K_MEM: mem_ld(t, i, szlog_of(sz), tmp, -1); return tmp;
    case K_IMM: {
        uint64_t v = (uint64_t)i->imm & szmask(sz);
        if (v == 0) return ZR;
        a_mov_imm(e, sz == 8, tmp, v); return tmp;
    }
    }
    return ZR;
}
static void put_val(T *t, const Insn *i, const Op *o, int sz, int reg) {
    Em *e = &t->e;
    switch (o->k) {
    case K_REG:
        if (sz == 8) { if (o->r != reg) a_mov(e, 1, o->r, reg); }
        else if (sz == 4) { if (o->r != reg || 1) a_mov(e, 0, o->r, reg); }
        else if (sz == 2) a_bfi(e, 1, o->r, reg, 0, 16);
        else if (o->hi8) a_bfi(e, 1, o->r, reg, 8, 8);
        else a_bfi(e, 1, o->r, reg, 0, 8);
        break;
    case K_MEM: mem_st(t, i, szlog_of(sz), reg); break;
    }
}

/* ---- PF / AF ----
 * AF = bit 4 of (a ^ b ^ result). a ^ b is computed into x17 BEFORE the operation (the destination may alias an operand),
 * the result is folded in afterwards. PF is the parity of the low byte of the result. */
static void af_pre(T *t, int ra, int rb, int use_imm, uint64_t imm) {
    Em *e = &t->e;
    if (use_imm) { a_mov_imm(e, 0, T1, imm); a_eor(e, 0, T1, ra, T1, 0, 0); }
    else a_eor(e, 0, T1, ra, rb, 0, 0);
}
static void pfaf_post(T *t, int is_logic, uint8_t need, int res) {
    Em *e = &t->e;
    if (need & F_P) a_str_u(e, SZ_W, res, STATE, XOFF(pfres));
    if (need & F_A) {
        if (is_logic) a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
        else { a_eor(e, 0, T1, T1, res, 0, 0); a_str_u(e, SZ_W, T1, STATE, XOFF(afv)); }
    }
}

/* ---- ALU emitter ----
 * rd = ra OP rb (or imm). ra / rb hold zero-extended values of size sz. rd < 0: result not needed (CMP / TEST).
 * need: flags to produce (F_* bits). Narrow results (sz 1/2) are left in the low bits of rd with unspecified upper bits.
 * Returns 0, or -1 (nothing emitted) for the one unsupported combination: narrow ADC / SBB with live flags. */
static int alu_emit(T *t, int op, int sz, int rd, int ra, int rb, int use_imm, uint64_t imm, uint8_t need) {
    Em *e = &t->e;
    int sf = sz == 8;
    uint8_t nz = need & (F_C | F_Z | F_S | F_O);
    int pfaf = need & (F_P | F_A);
    int is_logic = op == X_AND || op == X_OR || op == X_XOR || op == X_TEST;
    uint64_t v = use_imm ? imm & szmask(sz) : 0;
    if ((op == X_ADC || op == X_SBB) && sz < 4 && (nz || pfaf)) return -1;
    if ((need & F_A) && !is_logic) af_pre(t, ra, rb, use_imm, v);

    int res = rd;                                     /* register that will hold the result */
    if (res < 0) res = (pfaf || (sz < 4 && is_logic && nz)) ? S2 : ZR;
    else if (pfaf && sz < 4) res = rd;

    if (sz >= 4) {
        int b = rb;
        int s = nz ? 1 : 0;
        switch (op) {
        case X_ADD: case X_SUB: case X_CMP: {
            int sub = op != X_ADD;
            if (use_imm && v < 4096) { if (sub) a_sub_i(e, sf, res, ra, (uint32_t)v, 0, s); else a_add_i(e, sf, res, ra, (uint32_t)v, 0, s); }
            else if (use_imm && !(v & ~0xfff000ull) && v) { if (sub) a_sub_i(e, sf, res, ra, (uint32_t)(v >> 12), 1, s); else a_add_i(e, sf, res, ra, (uint32_t)(v >> 12), 1, s); }
            else {
                if (use_imm) { a_mov_imm(e, sf, S1, v); b = S1; }
                if (sub) a_sub(e, sf, res, ra, b, 0, 0, s); else a_add(e, sf, res, ra, b, 0, 0, s);
            }
            if (nz) t->fk = sub ? X86_FK_SUB : X86_FK_ADD;
            break;
        }
        case X_AND: case X_TEST: case X_OR: case X_XOR: {
            uint32_t f = 0;
            int imm_ok = use_imm && a_bitmask(sf, v, &f);
            if (use_imm && !imm_ok) { if (v == 0) b = ZR; else { a_mov_imm(e, sf, S1, v); b = S1; } }
            if (op == X_AND || op == X_TEST) {
                if (imm_ok) { if (nz) a_ands_i(e, sf, res, ra, f); else a_and_i(e, sf, res, ra, f); }
                else { if (nz) a_ands(e, sf, res, ra, b, 0, 0); else a_and(e, sf, res, ra, b, 0, 0); }
            } else {
                if (op == X_OR) { if (imm_ok) a_orr_i(e, sf, res, ra, f); else a_orr(e, sf, res, ra, b, 0, 0); }
                else { if (imm_ok) a_eor_i(e, sf, res, ra, f); else a_eor(e, sf, res, ra, b, 0, 0); }
                if (nz) a_tst(e, sf, res, res);
            }
            if (nz) t->fk = X86_FK_ADD;
            break;
        }
        case X_ADC: case X_SBB: {
            if (use_imm) { if (v == 0) b = ZR; else { a_mov_imm(e, sf, S1, v); b = S1; } }
            if (op == X_ADC) { need_pol(t, X86_FK_ADD); a_adc(e, sf, res, ra, b, s); if (nz) t->fk = X86_FK_ADD; else t->fk = X86_FK_ADD; }
            else { need_pol(t, X86_FK_SUB); a_sbc(e, sf, res, ra, b, s); t->fk = X86_FK_SUB; }
            break;
        }
        }
        if (pfaf) pfaf_post(t, is_logic, need, res);
        return 0;
    }

    /* 8 / 16 bit */
    int sh = 32 - 8 * sz;
    if (!nz) {
        int b = rb;
        if (use_imm) { if (v == 0) b = ZR; else { a_mov_imm(e, 0, S1, v); b = S1; } }
        int d = res == ZR ? S2 : res;
        switch (op) {
        case X_ADD: a_add(e, 0, d, ra, b, 0, 0, 0); break;
        case X_SUB: case X_CMP: a_sub(e, 0, d, ra, b, 0, 0, 0); break;
        case X_AND: case X_TEST: a_and(e, 0, d, ra, b, 0, 0); break;
        case X_OR: a_orr(e, 0, d, ra, b, 0, 0); break;
        case X_XOR: a_eor(e, 0, d, ra, b, 0, 0); break;
        case X_ADC: need_pol(t, X86_FK_ADD); a_adc(e, 0, d, ra, b, 0); break;
        case X_SBB: need_pol(t, X86_FK_SUB); a_sbc(e, 0, d, ra, b, 0); break;
        }
        if (pfaf) {
            if (sz == 1) a_uxtb(e, S2, d); else a_uxth(e, S2, d);
            pfaf_post(t, is_logic, need, S2);
        }
        return 0;
    }
    if (is_logic) {
        int b = rb;
        if (use_imm) { if (v == 0) b = ZR; else { a_mov_imm(e, 0, S1, v); b = S1; } }
        int d = res == ZR ? S2 : res;
        if (op == X_AND || op == X_TEST) a_and(e, 0, d, ra, b, 0, 0);
        else if (op == X_OR) a_orr(e, 0, d, ra, b, 0, 0);
        else a_eor(e, 0, d, ra, b, 0, 0);
        a_lsl_i(e, 0, S0, d, sh); a_tst(e, 0, S0, S0);
        t->fk = X86_FK_ADD;
        if (pfaf) pfaf_post(t, 1, need, d);
        return 0;
    }
    /* add / sub / cmp with flags: align the operands at the top of a 32-bit register */
    a_lsl_i(e, 0, S0, ra, sh);
    if (use_imm) { a_mov_imm(e, 0, S1, (v << sh) & 0xffffffffu); }
    else a_lsl_i(e, 0, S1, rb, sh);
    if (op == X_ADD) { a_add(e, 0, S0, S0, S1, 0, 0, 1); t->fk = X86_FK_ADD; }
    else { a_sub(e, 0, S0, S0, S1, 0, 0, 1); t->fk = X86_FK_SUB; }
    if (rd >= 0 || pfaf) {
        int d = rd >= 0 ? rd : S2;
        a_lsr_i(e, 0, d, S0, sh);
        if (pfaf) pfaf_post(t, 0, need, d);
    }
    return 0;
}

/* ---- helper calls (rare operations written in C) ---- */
static void spill_all(T *t) {
    Em *e = &t->e;
    for (int k = 0; k < 16; k += 2) a_stp_x(e, k, k + 1, STATE, k * 8);
    for (int k = 0; k < 16; k += 2) a_stp_q(e, 16 + k, 17 + k, STATE, XOFF(xmm) + k * 16);
}
static void reload_all(T *t) {
    Em *e = &t->e;
    for (int k = 0; k < 16; k += 2) a_ldp_x(e, k, k + 1, STATE, k * 8);
    for (int k = 0; k < 16; k += 2) a_ldp_q(e, 16 + k, 17 + k, STATE, XOFF(xmm) + k * 16);
}
/* host flags (any polarity) -> state.nzcv in x86 polarity. Leaves the host flags alone. */
static void flags_to_state(T *t) {
    Em *e = &t->e;
    a_mrs_nzcv(e, T0);
    if (t->fk == X86_FK_SUB) { uint32_t f = 0; a_bitmask(0, 0x20000000u, &f); a_eor_i(e, 0, T0, T0, f); }
    a_str_u(e, SZ_W, T0, STATE, XOFF(nzcv));
}
static void flags_from_state(T *t) {
    Em *e = &t->e;
    a_ldr_u(e, SZ_W, T0, STATE, XOFF(nzcv)); a_msr_nzcv(e, T0);
    t->fk = X86_FK_ADD;
    mark_insn(t, t->pc);
}
/* call fn(state, a1, a2, a3, a4). Arguments are host temporaries (not x0..x15). Result in x19 (RA). */
#include "x87.inc"
#include "mmx.inc"
static void call_helper(T *t, void *fn, int a1, int a2, int a3, int a4) {
    Em *e = &t->e;
    spill_all(t);
    a_mov(e, 1, 1, a1); a_mov(e, 1, 2, a2); a_mov(e, 1, 3, a3); a_mov(e, 1, 4, a4);
    a_mov(e, 1, 0, STATE);
    a_mov_imm(e, 1, T0, (uint64_t)(uintptr_t)fn);
    a_blr(e, T0);
    a_mov(e, 1, RA, 0);
    reload_all(t);
}

static uint64_t h_sahf(X86State *s, uint64_t ah, uint64_t b, uint64_t c, uint64_t d) {
    (void)b; (void)c; (void)d;
    uint32_t n = s->nzcv & (1u << 28);                   /* OF stays */
    n |= ((uint32_t)(ah & 1) << 29) | ((uint32_t)((ah >> 6) & 1) << 30) | ((uint32_t)((ah >> 7) & 1) << 31);
    s->nzcv = n; s->pfres = (ah & 4) ? 0 : 1; s->afv = (uint32_t)ah & 0x10;
    return 0;
}

/* ================================================================== instruction translation */
#define EM (&t->e)
static void unsup_here(T *t) { exit_reason_now(t, X86_EXIT_UNSUPPORTED, t->pc, 0); }
static inline uint64_t wrapk(T *t, uint64_t v) { return t->m64 ? v : (v & 0xffffffffu); }
/* can executing this instruction raise a guest fault (memory access, implicit stack/string access, #DE)? Used by precise-flags mode:
 * such an instruction observes the architectural flags, so the producers before it may not skip them. */
static int may_fault(const Insn *i) {
    switch (i->op) {
    case X_LEA: case X_NOP: case X_PAUSE: case X_PREFETCH: case X_FENCE: return 0;
    case X_PUSH: case X_POP: case X_CALL: case X_CALLI: case X_RET: case X_LEAVE: case X_PUSHF: case X_POPF:
    case X_MOVS: case X_STOS: case X_LODS: case X_SCAS: case X_CMPS: case X_XLAT: case X_DIV: case X_IDIV:
    case X_LDMXCSR: case X_STMXCSR: return 1;
    case X_X87: return i->has_mem;
    case X_MMX: return i->has_mem;
    default: return i->has_mem;
    }
}
static void flip_if_live(T *t) { if (t->fk == X86_FK_SUB && (t->live_end & F_C)) flip_c(t); }
static void flip_if_live_r(T *t, int r) { if (t->fk == X86_FK_SUB && (t->live_end & F_C)) flip_c_r(t, r); }
static void cold_branch(T *t, int ptype, int reason) { cold_add(t, here(t), ptype, reason, t->pc); }
/* After a compare whose NE means "overflow": CF = OF = that, SF / ZF from the low result `res` of size sz (as QEMU does). */
static void ne_to_cfof(T *t, int res, int sz) {
    Em *e = EM;
    a_cset(e, 0, T0, C_NE);
    if (sz >= 4) a_tst(e, sz == 8, res, res);
    else { a_lsl_i(e, 0, T1, res, 32 - 8 * sz); a_tst(e, 0, T1, T1); }
    a_mrs_nzcv(e, T1); a_bfi(e, 1, T1, T0, 29, 1); a_bfi(e, 1, T1, T0, 28, 1); a_msr_nzcv(e, T1);
    t->fk = X86_FK_ADD;
}
/* QEMU: PF = parity(low result), AF = 0 after MUL / IMUL */
static void mul_pfaf(T *t, uint8_t nd, int res) {
    Em *e = EM;
    if (nd & F_P) a_str_u(e, SZ_W, res, STATE, XOFF(pfres));
    if (nd & F_A) a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
}
static inline uint8_t need_of(const Insn *i, T *t) { return (uint8_t)((i->fw | i->fund) & t->live & F_ARITH); }
static inline int dst_direct(const Insn *i, int sz) { return i->d.k == K_REG && sz >= 4 && !i->d.hi8; }

/* LL/SC needs naturally aligned addresses; x86 does not. Misaligned atomics are left to the embedder. x16 holds the address. */
static void atomic_guard(T *t, int sz) {
    if (sz == 1) return;
    uint32_t f = 0; a_bitmask(0, sz - 1, &f);
    a_and_i(&t->e, 0, T1, T0, f);
    cold_add(t, here(t), 0, X86_EXIT_UNSUPPORTED, t->pc); a_cbnz(&t->e, 0, T1, 0);
}

static void tr_alu(T *t, const Insn *i) {
    Em *e = EM; int op = i->op, sz = i->osz;
    int is_cmp = op == X_CMP || op == X_TEST;
    uint8_t need = need_of(i, t);
    int use_imm = i->s.k == K_IMM;
    if (i->lock) goto atomic;
    if (is_cmp && !need) {                               /* dead compare: only the memory accesses (faults) remain */
        if (i->d.k == K_MEM) get_val(t, i, &i->d, sz, RA);
        if (i->s.k == K_MEM) get_val(t, i, &i->s, sz, RB);
        return;
    }
    {
        int a = get_val(t, i, &i->d, sz, RA);
        int b = use_imm ? 0 : get_val(t, i, &i->s, sz, RB);
        int rd = is_cmp ? -1 : dst_direct(i, sz) ? i->d.r : RC;
        if (alu_emit(t, op, sz, rd, a, b, use_imm, (uint64_t)i->imm, need) < 0) { unsup_here(t); return; }
        if (!is_cmp && !dst_direct(i, sz)) put_val(t, i, &i->d, sz, RC);
    }
    return;
atomic: {
        int szl = szlog_of(sz);
        int b = use_imm ? 0 : get_val(t, i, &i->s, sz, RB);
        if (use_imm && (uint64_t)i->imm) { a_mov_imm(e, sz == 8, RB, (uint64_t)i->imm & szmask(sz)); b = RB; use_imm = 0; }
        else if (use_imm) { b = ZR; use_imm = 0; }
        if (op == X_ADC) need_pol(t, X86_FK_ADD); else if (op == X_SBB) need_pol(t, X86_FK_SUB);   /* x16 holds the address below */
        ea_reg16(t, i); atomic_guard(t, sz);
        uint32_t *L = here(t);
        a_ldaxr(e, szl, RA, T0);
        if (alu_emit(t, op, sz, RC, RA, b, 0, 0, need) < 0) { /* narrow adc/sbb with live flags */
            e->p = L; unsup_here(t); return;
        }
        a_stlxr(e, szl, RD, RC, T0);
        a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
        locked_mo(t);
    }
}

static void tr_incdec(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz, inc = i->op == X_INC;
    uint8_t need = need_of(i, t);
    uint8_t nzn = need & (F_Z | F_S | F_O), pfaf = need & (F_P | F_A);
    int cl = (t->live & F_C) != 0;
    if (i->lock) {
        if (cl) { unsup_here(t); return; }
        int szl = szlog_of(sz);
        ea_reg16(t, i); atomic_guard(t, sz);
        uint32_t *L = here(t);
        a_ldaxr(e, szl, RA, T0);
        alu_emit(t, inc ? X_ADD : X_SUB, sz, RC, RA, 0, 1, 1, need);
        a_stlxr(e, szl, RD, RC, T0);
        a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
        locked_mo(t);
        return;
    }
    int a = get_val(t, i, &i->d, sz, RA);
    int rd = dst_direct(i, sz) ? i->d.r : RC;
    if (!nzn) {
        if (pfaf & F_A) af_pre(t, a, 0, 1, 1);
        if (sz >= 4) { if (inc) a_add_i(e, sz == 8, rd, a, 1, 0, 0); else a_sub_i(e, sz == 8, rd, a, 1, 0, 0); }
        else { if (inc) a_add_i(e, 0, rd, a, 1, 0, 0); else a_sub_i(e, 0, rd, a, 1, 0, 0); }
        if (pfaf) {
            int r = RC == rd ? rd : S2;
            if (sz == 1) a_uxtb(e, S2, rd); else if (sz == 2) a_uxth(e, S2, rd); else r = rd;
            pfaf_post(t, 0, pfaf, sz < 4 ? S2 : r);
        }
    } else {
        int saved_fk = t->fk;
        if (cl) a_mrs_nzcv(e, RD);                        /* old C (raw, in the polarity of saved_fk) */
        alu_emit(t, inc ? X_ADD : X_SUB, sz, rd, a, 0, 1, 1, need | F_Z);
        if (cl) {
            uint32_t f = 0;
            a_mrs_nzcv(e, T0);
            a_bitmask(0, 0xDFFFFFFFu, &f); a_and_i(e, 0, T0, T0, f);
            a_bitmask(0, 0x20000000u, &f); a_and_i(e, 0, RD, RD, f);
            a_orr(e, 0, T0, T0, RD, 0, 0);
            a_msr_nzcv(e, T0);
            t->fk = saved_fk;
        }
    }
    if (!dst_direct(i, sz)) put_val(t, i, &i->d, sz, RC);
}

static void tr_negnot(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz;
    uint8_t need = i->op == X_NEG ? need_of(i, t) : 0;
    if (i->lock) {
        int szl = szlog_of(sz);
        ea_reg16(t, i); atomic_guard(t, sz);
        uint32_t *L = here(t);
        a_ldaxr(e, szl, RA, T0);
        if (i->op == X_NOT) a_mvn(e, sz == 8, RC, RA); else alu_emit(t, X_SUB, sz, RC, ZR, RA, 0, 0, need);
        a_stlxr(e, szl, RD, RC, T0);
        a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
        locked_mo(t);
        return;
    }
    int a = get_val(t, i, &i->d, sz, RA);
    int rd = dst_direct(i, sz) ? i->d.r : RC;
    if (i->op == X_NOT) a_mvn(e, sz == 8, rd, a);
    else alu_emit(t, X_SUB, sz, rd, ZR, a, 0, 0, need);
    if (!dst_direct(i, sz)) put_val(t, i, &i->d, sz, RC);
}

static void tr_mov(T *t, const Insn *i) {
    int sz = i->osz;
    if (i->d.k == K_REG && i->s.k == K_MEM && sz >= 4 && !i->d.hi8) { mem_ld(t, i, szlog_of(sz), i->d.r, -1); return; }
    int v = get_val(t, i, &i->s, sz, RA);
    put_val(t, i, &i->d, sz, v);
}

static void tr_movx(T *t, const Insn *i) {
    Em *e = EM; int osz = i->osz, ssz = i->ssz, sx = i->op == X_MOVSX;
    int rd = (osz >= 4) ? i->d.r : RA;
    int sfd = osz == 8;
    if (i->s.k == K_MEM) {
        mem_ld(t, i, szlog_of(ssz), rd, sx ? sfd : -1);
    } else {
        int r = i->s.r;
        if (i->s.hi8) { if (sx) a_sbfx(e, sfd, rd, r, 8, 8); else a_ubfx(e, 0, rd, r, 8, 8); }
        else if (ssz == 1) { if (sx) a_sxtb(e, sfd, rd, r); else a_uxtb(e, rd, r); }
        else if (ssz == 2) { if (sx) a_sxth(e, sfd, rd, r); else a_uxth(e, rd, r); }
        else { if (sx) a_sxtw(e, rd, r); else a_mov(e, 0, rd, r); }
    }
    if (osz < 4) put_val(t, i, &i->d, osz, RA);
}

static void tr_lea(T *t, const Insn *i) {
    int sz = i->osz;
    ea_value(t, i, RA, i->asz == 8);
    put_val(t, i, &i->d, sz, RA);
}

static void tr_xchg(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz;
    if (i->d.k == K_REG && i->s.k == K_REG) {
        if (sz >= 4 && !i->d.hi8 && !i->s.hi8) {
            int sf = sz == 8;
            if (i->d.r == i->s.r) { if (!sf) a_mov(e, 0, i->d.r, i->d.r); return; }
            a_mov(e, sf, RA, i->d.r); a_mov(e, sf, i->d.r, i->s.r); a_mov(e, sf, i->s.r, RA);
        } else {
            int a = get_val(t, i, &i->d, sz, RA), b = get_val(t, i, &i->s, sz, RB);
            if (a != RA) a_mov(e, 1, RA, a);
            if (b != RB) a_mov(e, 1, RB, b);
            put_val(t, i, &i->d, sz, RB); put_val(t, i, &i->s, sz, RA);
        }
        return;
    }
    /* register <-> memory: always atomic */
    const Op *r = i->d.k == K_REG ? &i->d : &i->s;
    int szl = szlog_of(sz);
    int v = get_val(t, i, r, sz, RB);
    if (v != RB) a_mov(e, 1, RB, v);
    ea_reg16(t, i); atomic_guard(t, sz);
    uint32_t *L = here(t);
    a_ldaxr(e, szl, RA, T0);
    a_stlxr(e, szl, RD, RB, T0);
    a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
    locked_mo(t);
    put_val(t, i, r, sz, RA);
}

static void tr_xadd(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz;
    uint8_t need = need_of(i, t);
    int b = get_val(t, i, &i->s, sz, RB);
    if (b != RB) a_mov(e, 1, RB, b);
    if (i->d.k == K_REG) {
        int a = get_val(t, i, &i->d, sz, RA);
        if (a != RA) a_mov(e, 1, RA, a);
        if (alu_emit(t, X_ADD, sz, RC, RA, RB, 0, 0, need) < 0) { unsup_here(t); return; }
        put_val(t, i, &i->s, sz, RA);                      /* source gets the old destination ... */
        put_val(t, i, &i->d, sz, RC);                      /* ... destination the sum */
        return;
    }
    int szl = szlog_of(sz);
    if (!i->lock) {
        mem_ld(t, i, szl, RA, -1);
        if (alu_emit(t, X_ADD, sz, RC, RA, RB, 0, 0, need) < 0) { unsup_here(t); return; }
        mem_st(t, i, szl, RC);
        put_val(t, i, &i->s, sz, RA);
        return;
    }
    ea_reg16(t, i); atomic_guard(t, sz);
    uint32_t *L = here(t);
    a_ldaxr(e, szl, RA, T0);
    if (alu_emit(t, X_ADD, sz, RC, RA, RB, 0, 0, need) < 0) { e->p = L; unsup_here(t); return; }
    a_stlxr(e, szl, RD, RC, T0);
    a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
    locked_mo(t);
    put_val(t, i, &i->s, sz, RA);
}

static void tr_cmpxchg(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz, sf = sz == 8, szl = szlog_of(sz);
    uint8_t need = (uint8_t)(F_ARITH);                     /* ZF decides, the rest follow a CMP */
    Op acc = { K_REG, 0, 0 };
    int src = get_val(t, i, &i->s, sz, RB);
    if (src != RB) a_mov(e, 1, RB, src);
    int accv = get_val(t, i, &acc, sz, RD);
    if (accv != RD) a_mov(e, 1, RD, accv);
    if (i->d.k == K_REG) {
        int a = get_val(t, i, &i->d, sz, RA);
        if (a != RA) a_mov(e, 1, RA, a);
        if (alu_emit(t, X_CMP, sz, -1, RD, RA, 0, 0, need & (t->live | F_Z)) < 0) { unsup_here(t); return; }
        /* equal: dest = src ; else acc = dest */
        uint32_t *br = here(t); a_bcond(e, C_NE, 0);
        put_val(t, i, &i->d, sz, RB);
        uint32_t *br2 = here(t); a_b(e, 0);
        a_patch_imm19(br, here(t));
        put_val(t, i, &acc, sz, RA);
        a_patch_b(br2, here(t));
        (void)sf; (void)szl;
        return;
    }
    if (!i->lock) {                                       /* plain read-modify-write: the destination is always written */
        mem_ld(t, i, szl, RA, -1);
        if (alu_emit(t, X_CMP, sz, -1, RD, RA, 0, 0, need & (t->live | F_Z)) < 0) { unsup_here(t); return; }
        a_csel(e, 1, RC, RB, RA, C_EQ);
        mem_st(t, i, szl, RC);
        uint32_t *eq = here(t); a_bcond(e, C_EQ, 0);
        put_val(t, i, &acc, sz, RA);
        a_patch_imm19(eq, here(t));
        (void)sf;
        return;
    }
    ea_reg16(t, i); atomic_guard(t, sz);
    uint32_t *L = here(t);
    a_ldaxr(e, szl, RA, T0);
    if (alu_emit(t, X_CMP, sz, -1, RD, RA, 0, 0, need & (t->live | F_Z)) < 0) { e->p = L; unsup_here(t); return; }
    uint32_t *fail = here(t); a_bcond(e, C_NE, 0);
    a_stlxr(e, szl, RC, RB, T0);
    a_cbnz(e, 0, RC, (int32_t)(L - here(t)));
    uint32_t *done = here(t); a_b(e, 0);
    a_patch_imm19(fail, here(t));
    a_clrex(e);
    put_val(t, i, &acc, sz, RA);
    a_patch_b(done, here(t));
    locked_mo(t);
}

/* edx:eax / rdx:rax against memory, store ecx:ebx / rcx:rbx if equal. Only ZF changes, so nothing here sets NZCV except
 * the final msr. x0 = rax, x1 = rcx, x2 = rdx, x3 = rbx. A misaligned operand goes to TCG. */
static void tr_cmpxchg8b(T *t, const Insn *i) {
    Em *e = EM; int wide = i->osz == 16;
    ea_reg16(t, i); atomic_guard(t, wide ? 16 : 8);
    if (!wide) {
        a_mov(e, 0, RD, 0); a_orr(e, 1, RD, RD, 2, SH_LSL, 32);      /* expected */
        a_mov(e, 0, RB, 3); a_orr(e, 1, RB, RB, 1, SH_LSL, 32);      /* new */
        uint32_t *L = here(t);
        a_ldaxr(e, SZ_X, RA, T0);
        a_eor(e, 1, RC, RA, RD, 0, 0);
        uint32_t *fail = here(t); a_cbnz(e, 1, RC, 0);
        a_stlxr(e, SZ_X, RC, RB, T0);
        a_cbnz(e, 0, RC, (int32_t)(L - here(t)));
        a_mov_imm(e, 0, RC, 1);
        uint32_t *done = here(t); a_b(e, 0);
        a_patch_imm19(fail, here(t));
        a_clrex(e);
        a_mov(e, 0, 0, RA); a_lsr_i(e, 1, 2, RA, 32);
        a_mov_imm(e, 0, RC, 0);
        a_patch_b(done, here(t));
        locked_mo(t);
    } else {
        uint32_t *L = here(t);
        em(e, 0xC87F8000u | (RC << 10) | (T0 << 5) | RA);            /* ldaxp RA, RC */
        a_eor(e, 1, RD, RA, 0, 0, 0); a_eor(e, 1, RB, RC, 2, 0, 0); a_orr(e, 1, RD, RD, RB, 0, 0);
        uint32_t *fail = here(t); a_cbnz(e, 1, RD, 0);
        em(e, 0xC8208000u | (RD << 16) | (1 << 10) | (T0 << 5) | 3);  /* stlxp w, x3, x1 */
        a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
        a_mov_imm(e, 0, RC, 1);
        uint32_t *done = here(t); a_b(e, 0);
        a_patch_imm19(fail, here(t));
        /* the pair read is only known to be atomic if writing it back succeeds */
        em(e, 0xC8208000u | (RD << 16) | (RC << 10) | (T0 << 5) | RA);
        a_cbnz(e, 0, RD, (int32_t)(L - here(t)));
        a_mov(e, 1, 0, RA); a_mov(e, 1, 2, RC);
        a_mov_imm(e, 0, RC, 0);
        a_patch_b(done, here(t));
        locked_mo(t);
    }
    if (t->live & F_Z) {
        uint32_t f = 0;
        a_mrs_nzcv(e, T0);
        a_bitmask(0, 0xBFFFFFFFu, &f); a_and_i(e, 0, T0, T0, f);
        a_orr(e, 0, T0, T0, RC, SH_LSL, 30);
        a_msr_nzcv(e, T0);
    }
}

static void tr_jrcxz(T *t, const Insn *i) {
    Em *e = EM;
    uint64_t next = wrapk(t, i->pc + i->len), target = wrapk(t, next + (uint64_t)i->imm);
    uint32_t *skip = here(t); a_cbnz(e, i->asz == 8, 1, 0);        /* flags untouched */
    int fk = t->fk;
    flip_if_live(t); exit_static(t, target);
    a_patch_imm19(skip, here(t));
    t->fk = fk;
    flip_if_live(t); exit_static(t, next);
    t->ended = 1;
}

/* ---- stack and control flow ---- */
static void push_reg_val(T *t, int r) {                /* push the value of host register r (not x4) */
    Em *e = EM;
    if (t->m64) a_str_pre(e, SZ_X, r, 4, -8); else a_str_pre(e, SZ_W, r, 4, -4);
}
static void tr_push(T *t, const Insn *i) {
    Em *e = EM;
    if (i->d.k == K_REG) { int r = i->d.r; if (r == 4) { a_mov(e, t->m64, RA, 4); r = RA; } push_reg_val(t, r); return; }
    int v;
    if (i->d.k == K_MEM) { mem_ld(t, i, t->m64 ? 3 : 2, RA, -1); v = RA; }
    else { v = get_val(t, i, &i->s, t->m64 ? 8 : 4, RA); if (v == ZR) { a_mov_imm(e, 1, RA, 0); v = RA; } }
    push_reg_val(t, v);
}
static void tr_pop(T *t, const Insn *i) {
    Em *e = EM; int szl = t->m64 ? SZ_X : SZ_W, st = t->m64 ? 8 : 4;
    if (i->d.k == K_REG) {
        if (i->d.r == 4) { a_ldr_u(e, szl, RA, 4, 0); a_mov(e, t->m64, 4, RA); }
        else a_ldr_post(e, szl, i->d.r, 4, st);
        return;
    }
    a_ldr_u(e, szl, RA, 4, 0);
    if (i->m.base != 4 && i->m.index != 4) mem_st(t, i, szl, RA);                                              /* restartable */
    else { Insn c = *i; c.m.disp += st; mem_st(t, &c, szl, RA); }                                             /* EA uses the incremented rsp: fold it into the displacement so a faulting store leaves rsp alone */
    a_add_i(e, t->m64, 4, 4, st, 0, 0);
}
static void tr_leave(T *t, const Insn *i) {
    Em *e = EM; (void)i; int szl = t->m64 ? SZ_X : SZ_W, st = t->m64 ? 8 : 4;
    a_mov(e, 1, T0, 5);
    a_ldr_u(e, szl, RA, T0, 0);
    a_add_i(e, t->m64, 4, T0, st, 0, 0);
    a_mov(e, t->m64, 5, RA);
}
static void tr_jcc(T *t, const Insn *i) {
    Em *e = EM;
    uint64_t next = wrapk(t, i->pc + i->len), target = wrapk(t, next + (uint64_t)i->imm);
    uint32_t *skip;
    if ((i->cc >> 1) == 5) {                              /* parity: branch on the register, flags untouched */
        parity_to_x16(t);
        skip = here(t);
        if (i->cc & 1) a_tbnz(e, T0, 0, 0); else a_tbz(e, T0, 0, 0);       /* skip when the condition is false */
    } else {
        int c = cond_host(t, i->cc);
        skip = here(t); a_bcond(e, c ^ 1, 0);
    }
    int fk = t->fk;
    flip_if_live(t); exit_static(t, target);
    if ((i->cc >> 1) == 5) a_patch_imm14(skip, here(t)); else a_patch_imm19(skip, here(t));
    t->fk = fk;
    flip_if_live(t); exit_static(t, next);
    t->ended = 1;
}
static void tr_jmp(T *t, const Insn *i) {
    uint64_t target = wrapk(t, i->pc + i->len + (uint64_t)i->imm);
    flip_if_live(t); exit_static(t, target); t->ended = 1;
}
static void tr_call(T *t, const Insn *i) {
    Em *e = EM;
    uint64_t next = wrapk(t, i->pc + i->len), target = wrapk(t, next + (uint64_t)i->imm);
    a_mov_imm(e, 1, T1, next); push_reg_val(t, T1);
    flip_if_live(t);                                      /* no-op unless flags are live across the call (precise mode) */
    exit_static(t, target); t->ended = 1;
}
static void tr_ret(T *t, const Insn *i) {
    Em *e = EM;
    if (t->m64) a_ldr_post(e, SZ_X, T0, 4, 8); else a_ldr_post(e, SZ_W, T0, 4, 4);
    if (i->imm) {
        if (i->imm < 4096) a_add_i(e, t->m64, 4, 4, (uint32_t)i->imm, 0, 0);
        else { a_mov_imm(e, 0, T1, (uint64_t)i->imm); a_add(e, t->m64, 4, 4, T1, 0, 0, 0); }
    }
    flip_if_live_r(t, T1);                                /* T0 holds the key */
    exit_dispatch(t); t->ended = 1;
}
static void tr_indirect(T *t, const Insn *i) {
    Em *e = EM;
    int v = get_val(t, i, &i->d, t->m64 ? 8 : 4, RA);
    a_mov(e, t->m64, RA, v);
    if (i->op == X_CALLI) { a_mov_imm(e, 1, T1, wrapk(t, i->pc + i->len)); push_reg_val(t, T1); }
    a_mov(e, 1, T0, RA);
    flip_if_live_r(t, T1);
    exit_dispatch(t); t->ended = 1;
}

/* ---- condition-dependent ---- */
static void tr_setcc(T *t, const Insn *i) {
    Em *e = EM;
    if ((i->cc >> 1) == 5) {
        parity_to_x16(t);
        if (i->cc & 1) { uint32_t f = 0; a_bitmask(0, 1, &f); a_eor_i(e, 0, T0, T0, f); }
        { uint32_t f = 0; a_bitmask(0, 1, &f); a_and_i(e, 0, RA, T0, f); }
    } else a_cset(e, 0, RA, cond_host(t, i->cc));
    put_val(t, i, &i->d, 1, RA);
}
static void tr_cmov(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz, sf = sz == 8;
    int s = get_val(t, i, &i->s, sz, RB);
    if (sz == 2) {
        int a = get_val(t, i, &i->d, 2, RA);
        if ((i->cc >> 1) == 5) {
            parity_to_x16(t);
            a_mov(e, 0, RC, a);
            uint32_t *sk = here(t); if (i->cc & 1) a_tbnz(e, T0, 0, 0); else a_tbz(e, T0, 0, 0);
            a_mov(e, 0, RC, s);
            a_patch_imm14(sk, here(t));
        } else a_csel(e, 0, RC, s, a, cond_host(t, i->cc));
        put_val(t, i, &i->d, 2, RC);
        return;
    }
    int d = i->d.r;
    if ((i->cc >> 1) == 5) {
        parity_to_x16(t);
        a_mov(e, sf, RC, d);                                 /* sz 4: the destination is zero-extended either way */
        uint32_t *sk = here(t); if (i->cc & 1) a_tbnz(e, T0, 0, 0); else a_tbz(e, T0, 0, 0);
        a_mov(e, sf, RC, s);
        a_patch_imm14(sk, here(t));
        a_mov(e, sf, d, RC);
    } else a_csel(e, sf, d, s, d, cond_host(t, i->cc));
}

/* ---- multiply / divide ---- */
static void tr_mul1(T *t, const Insn *i) {                 /* MUL / IMUL r/m (one operand) */
    Em *e = EM; int sz = i->osz, sg = i->op == X_IMUL1;
    uint8_t nd = need_of(i, t), need = nd & (F_C | F_O | F_S | F_Z);
    int src = get_val(t, i, &i->d, sz, RB);
    if (sz == 1 || sz == 2) {
        int w = sz == 1 ? SZ_B : SZ_H;
        if (sg) { if (sz == 1) { a_sxtb(e, 0, RA, 0); a_sxtb(e, 0, RC, src); } else { a_sxth(e, 0, RA, 0); a_sxth(e, 0, RC, src); } src = RC; }
        else { if (sz == 1) a_uxtb(e, RA, 0); else a_uxth(e, RA, 0); }
        a_mul(e, 0, RD, RA, src);
        a_bfi(e, 1, 0, RD, 0, 16);
        if (sz == 2) { a_lsr_i(e, 0, S0, RD, 16); a_bfi(e, 1, 2, S0, 0, 16); }
        (void)w;
        if (need) {
            if (sg) { if (sz == 1) a_sxtb(e, 0, S1, RD); else a_sxth(e, 0, S1, RD); a_cmp(e, 0, S1, RD); }
            else { a_lsr_i(e, 0, S1, RD, sz == 1 ? 8 : 16); a_cmp_i(e, 0, S1, 0); }
            ne_to_cfof(t, RD, sz);
        }
    } else if (sz == 4) {
        if (sg) a_smull(e, RD, 0, src); else a_umull(e, RD, 0, src);
        a_mov(e, 0, 0, RD); a_lsr_i(e, 1, 2, RD, 32);
        if (need) {
            if (sg) { a_sxtw(e, S1, RD); a_cmp(e, 1, RD, S1); } else a_cmp_i(e, 1, 2, 0);
            ne_to_cfof(t, RD, 4);
        }
    } else {
        a_mul(e, 1, RD, 0, src);
        if (sg) a_smulh(e, S0, 0, src); else a_umulh(e, S0, 0, src);
        a_mov(e, 1, 0, RD); a_mov(e, 1, 2, S0);
        if (need) {
            if (sg) { a_asr_i(e, 1, S1, RD, 63); a_cmp(e, 1, S0, S1); } else a_cmp_i(e, 1, S0, 0);
            ne_to_cfof(t, RD, 8);
        }
    }
    mul_pfaf(t, nd, RD);
}
static void tr_imul23(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz;
    uint8_t nd = need_of(i, t), need = nd & (F_C | F_O | F_S | F_Z);
    int a, b;
    if (i->op == X_IMUL3) { a = get_val(t, i, &i->s, sz, RA); a_mov_imm(e, sz == 8, RB, (uint64_t)i->imm & szmask(sz)); b = RB; }
    else { a = get_val(t, i, &i->d, sz, RA); b = get_val(t, i, &i->s, sz, RB); }
    if (sz == 2) {
        a_sxth(e, 0, RC, a); a_sxth(e, 0, RD, b);
        a_mul(e, 0, RA, RC, RD);
        if (need) { a_sxth(e, 0, S1, RA); a_cmp(e, 0, S1, RA); ne_to_cfof(t, RA, 2); }
        mul_pfaf(t, nd, RA);
        put_val(t, i, &i->d, 2, RA);
    } else if (sz == 4) {
        if (need) { a_smull(e, RC, a, b); a_sxtw(e, S1, RC); a_cmp(e, 1, RC, S1); a_mov(e, 0, i->d.r, RC); ne_to_cfof(t, RC, 4); }
        else a_mul(e, 0, i->d.r, a, b);
        mul_pfaf(t, nd, i->d.r);
    } else {
        if (need) {
            a_smulh(e, S0, a, b); a_mul(e, 1, RC, a, b);
            a_asr_i(e, 1, S1, RC, 63); a_cmp(e, 1, S0, S1); a_mov(e, 1, i->d.r, RC); ne_to_cfof(t, RC, 8);
        } else a_mul(e, 1, i->d.r, a, b);
        mul_pfaf(t, nd, i->d.r);
    }
}
static void tr_div(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz, sg = i->op == X_IDIV;
    int src = get_val(t, i, &i->d, sz, RB);
    if (sz == 1 || sz == 2) {
        if (sz == 1) { if (sg) a_sxtb(e, 0, RB, src); else a_uxtb(e, RB, src); }
        else { if (sg) a_sxth(e, 0, RB, src); else a_uxth(e, RB, src); }
        cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_cbz(e, 0, RB, 0);
        if (sz == 1) { if (sg) a_sxth(e, 0, RA, 0); else a_uxth(e, RA, 0); }
        else { a_uxth(e, RC, 0); a_uxth(e, RD, 2); a_orr(e, 0, RA, RC, RD, SH_LSL, 16); }
        if (sg) a_sdiv(e, 0, RC, RA, RB); else a_udiv(e, 0, RC, RA, RB);
        if (sg) { if (sz == 1) a_sxtb(e, 0, RD, RC); else a_sxth(e, 0, RD, RC); a_cmp(e, 0, RD, RC); cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_bcond(e, C_NE, 0); }
        else { a_lsr_i(e, 0, RD, RC, sz == 1 ? 8 : 16); cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_cbnz(e, 0, RD, 0); }
        a_msub(e, 0, RD, RC, RB, RA);
        if (sz == 1) { a_bfi(e, 1, 0, RC, 0, 8); a_bfi(e, 1, 0, RD, 8, 8); }
        else { a_bfi(e, 1, 0, RC, 0, 16); a_bfi(e, 1, 2, RD, 0, 16); }
        return;
    }
    if (sz == 4) {
        if (sg) a_sxtw(e, RB, src); else a_mov(e, 0, RB, src);
        cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_cbz(e, 1, RB, 0);
        a_lsl_i(e, 1, RC, 2, 32); a_mov(e, 0, RD, 0); a_orr(e, 1, RA, RC, RD, 0, 0);
        if (sg) a_sdiv(e, 1, RC, RA, RB); else a_udiv(e, 1, RC, RA, RB);
        if (sg) { a_sxtw(e, RD, RC); a_cmp(e, 1, RC, RD); cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_bcond(e, C_NE, 0); }
        else { a_lsr_i(e, 1, RD, RC, 32); cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_cbnz(e, 1, RD, 0); }
        a_msub(e, 1, RD, RC, RB, RA);
        a_mov(e, 0, 0, RC); a_mov(e, 0, 2, RD);
        return;
    }
    /* 64-bit: fast path when the dividend fits in rax (and no overflow is possible), otherwise a 128-bit helper */
    a_mov(e, 1, RB, src);
    cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_cbz(e, 1, RB, 0);
    uint32_t *slow1, *slow2 = NULL;
    if (!sg) { slow1 = here(t); a_cbnz(e, 1, 2, 0); }
    else {
        a_asr_i(e, 1, T0, 0, 63); a_cmp(e, 1, 2, T0);
        slow1 = here(t); a_bcond(e, C_NE, 0);               /* rdx is not the sign extension of rax */
        a_add_i(e, 1, ZR, RB, 1, 0, 1);                      /* cmn rb, #1 */
        slow2 = here(t); a_bcond(e, C_EQ, 0);               /* divisor -1: possible overflow, let the helper decide */
    }
    if (sg) a_sdiv(e, 1, RC, 0, RB); else a_udiv(e, 1, RC, 0, RB);
    a_msub(e, 1, RD, RC, RB, 0);
    a_mov(e, 1, 0, RC); a_mov(e, 1, 2, RD);
    uint32_t *done = here(t); a_b(e, 0);
    a_patch_imm19(slow1, here(t)); if (slow2) a_patch_imm19(slow2, here(t));
    a_mov(e, 1, S0, 2); a_mov(e, 1, S1, 0); a_mov(e, 1, S2, RB); a_mov_imm(e, 1, RC, sg);
    call_helper(t, h_div64, S0, S1, S2, RC);
    a_ldr_u(e, SZ_X, T0, STATE, XOFF(scratch[1]));
    cold_add(t, here(t), 0, X86_EXIT_DIVIDE, t->pc); a_cbnz(e, 1, T0, 0);
    a_ldr_u(e, SZ_X, RD, STATE, XOFF(scratch[0]));
    a_mov(e, 1, 0, RA); a_mov(e, 1, 2, RD);
    a_patch_b(done, here(t));
}

/* ---- shifts and rotates ---- */
static void tr_shift(T *t, const Insn *i) {
    Em *e = EM; int op = i->op, sz = i->osz, sf = sz == 8, bits = 8 * sz;
    int shd = op == X_SHLD || op == X_SHRD;
    int cl = shd ? i->imm2 == -1 : i->s.k == K_REG;
    int cmask = sz == 8 ? 63 : 31;
    int c = cl ? -1 : (int)(i->imm & cmask);
    if (!cl && c == 0) return;
    uint8_t wmask = (op == X_ROL || op == X_ROR || op == X_RCL || op == X_RCR) ? (F_C | F_O) : F_ARITH;
    uint8_t fl = wmask & t->live;
    int fast = !fl && op != X_RCL && op != X_RCR;
    if (shd && (cl || sz < 4 || c >= bits)) fast = 0;
    int dd = dst_direct(i, sz);
    /* register destination, immediate count, 32/64-bit: flags are produced inline (the C helper spills every register) */
    int inl = !fast && !cl && !shd && sz >= 4 && dd && fl && (op == X_SHL || op == X_SHR || op == X_SAR || op == X_ROL || op == X_ROR);
    int isrot = op == X_ROL || op == X_ROR;
    if (fast || inl) {
        int a = get_val(t, i, &i->d, sz, RA);
        int rd = dd ? i->d.r : RC;
        if (inl && !isrot) {                              /* CF (and OF for a count of 1) come from the operand: read them before it is overwritten */
            if ((fl & F_C) || (op == X_SHL && c == 1 && (fl & F_O))) a_ubfx(e, sf, T0, a, op == X_SHL ? bits - c : c - 1, 1);
            if (op == X_SHR && c == 1 && (fl & F_O)) a_ubfx(e, sf, T1, a, bits - 1, 1);
        }
        if (shd) {
            int b = get_val(t, i, &i->s, sz, RB);
            if (op == X_SHLD) a_extr(e, sf, rd, a, b, bits - c); else a_extr(e, sf, rd, b, a, c);
        } else if (sz >= 4) {
            switch (op) {
            case X_SHL: if (cl) a_lslv(e, sf, rd, a, 1); else a_lsl_i(e, sf, rd, a, c); break;
            case X_SHR: if (cl) a_lsrv(e, sf, rd, a, 1); else a_lsr_i(e, sf, rd, a, c); break;
            case X_SAR: if (cl) a_asrv(e, sf, rd, a, 1); else a_asr_i(e, sf, rd, a, c); break;
            case X_ROR: if (cl) a_rorv(e, sf, rd, a, 1); else a_ror_i(e, sf, rd, a, c); break;
            case X_ROL: if (cl) { a_neg(e, 0, T0, 1, 0); a_rorv(e, sf, rd, a, T0); } else a_ror_i(e, sf, rd, a, (bits - c) & (bits - 1)); break;
            }
        } else {
            switch (op) {
            case X_SHL: if (cl) a_lslv(e, 0, rd, a, 1); else a_lsl_i(e, 0, rd, a, c); break;
            case X_SHR: if (cl) a_lsrv(e, 0, rd, a, 1); else a_lsr_i(e, 0, rd, a, c); break;
            case X_SAR:
                if (sz == 1) a_sxtb(e, 0, S0, a); else a_sxth(e, 0, S0, a);
                if (cl) a_asrv(e, 0, rd, S0, 1); else a_asr_i(e, 0, rd, S0, c);
                break;
            default:
                if (sz == 2) a_orr(e, 0, S0, a, a, SH_LSL, 16);
                else { a_mov_imm(e, 0, S1, 0x01010101u); a_mul(e, 0, S0, a, S1); }
                if (op == X_ROR) { if (cl) a_rorv(e, 0, rd, S0, 1); else a_ror_i(e, 0, rd, S0, c); }
                else { if (cl) { a_neg(e, 0, T0, 1, 0); a_rorv(e, 0, rd, S0, T0); } else a_ror_i(e, 0, rd, S0, (32 - c) & 31); }
                break;
            }
        }
        if (inl) {
            int ofl = (fl & F_O) && c == 1;               /* OF is undefined for other counts */
            if (isrot) {
                if ((fl & F_C) || ofl) a_ubfx(e, sf, T0, rd, op == X_ROL ? 0 : bits - 1, 1);
                if (ofl) { a_ubfx(e, sf, T1, rd, op == X_ROL ? bits - 1 : bits - 2, 1); a_eor(e, 0, T1, T1, T0, 0, 0); }
            } else {
                if (fl & (F_S | F_Z)) a_tst(e, sf, rd, rd);
                if ((fl & F_O) && c == 1) {
                    if (op == X_SHL) { a_ubfx(e, sf, T1, rd, bits - 1, 1); a_eor(e, 0, T1, T1, T0, 0, 0); }
                    else if (op == X_SAR) a_mov_imm(e, 0, T1, 0);
                }
                if (fl & F_P) a_str_u(e, SZ_W, rd, STATE, XOFF(pfres));
            }
            if ((fl & F_C) || ofl) {
                a_mrs_nzcv(e, S0);
                if (fl & F_C) a_bfi(e, 1, S0, T0, 29, 1);
                if (ofl) a_bfi(e, 1, S0, T1, 28, 1);
                a_msr_nzcv(e, S0);
                if (fl & F_C) t->fk = X86_FK_ADD;
            }
        }
        if (!dd) put_val(t, i, &i->d, sz, RC);
        return;
    }
    /* general path: C helper updates value and flags */
    int a = get_val(t, i, &i->d, sz, RA);
    if (a != RA) a_mov(e, 1, RA, a);
    if (shd) { int b = get_val(t, i, &i->s, sz, RB); a_str_u(e, SZ_X, b, STATE, XOFF(scratch[0])); }
    if (cl) a_uxtb(e, RB, 1); else a_mov_imm(e, 0, RB, c);
    flags_to_state(t);
    a_mov_imm(e, 0, RC, (uint64_t)op | ((uint64_t)sz << 8));
    call_helper(t, h_shift, RA, RB, RC, RD);
    flags_from_state(t);
    put_val(t, i, &i->d, sz, RA);
}

/* ---- bit instructions ---- */
static void set_cf_from_bit(T *t, int bitreg) {          /* bit 0 of bitreg -> CF; other flags kept */
    Em *e = EM;
    a_mrs_nzcv(e, T1); a_bfi(e, 1, T1, bitreg, 29, 1); a_msr_nzcv(e, T1);
    t->fk = X86_FK_ADD;
}
static void tr_bt(T *t, const Insn *i) {
    Em *e = EM; int op = i->op, sz = i->osz, sf = sz == 8, bits = 8 * sz;
    int a = get_val(t, i, &i->d, sz, RA);
    int imm = i->s.k == K_IMM;
    int cf_live = (t->live & F_C) != 0;
    uint32_t f = 0;
    int c = 0;
    if (imm) c = (int)(i->imm & (bits - 1));
    else {
        int b = get_val(t, i, &i->s, sz, RB);
        a_bitmask(0, bits - 1, &f); a_and_i(e, 0, RC, b, f);
    }
    if (cf_live) {
        if (imm) a_ubfx(e, sf, T0, a, c, 1); else a_lsrv(e, sf, T0, a, RC);
        set_cf_from_bit(t, T0);
    }
    if (op == X_BT) return;
    int rd = dst_direct(i, sz) ? i->d.r : RD;
    if (imm) {
        uint64_t m = 1ull << c;
        if (op == X_BTS) { a_bitmask(sf, m, &f); a_orr_i(e, sf, rd, a, f); }
        else if (op == X_BTC) { a_bitmask(sf, m, &f); a_eor_i(e, sf, rd, a, f); }
        else { a_bitmask(sf, ~m & szmask(sz == 8 ? 8 : 4), &f); a_and_i(e, sf, rd, a, f); }
    } else {
        a_mov_imm(e, 0, T0, 1); a_lslv(e, sf, T0, T0, RC);
        if (op == X_BTS) a_orr(e, sf, rd, a, T0, 0, 0);
        else if (op == X_BTC) a_eor(e, sf, rd, a, T0, 0, 0);
        else a_bic(e, sf, rd, a, T0, 0, 0);
    }
    if (!dst_direct(i, sz)) put_val(t, i, &i->d, sz, RD);
}
static void tr_bitscan(T *t, const Insn *i) {
    Em *e = EM; int op = i->op, sz = i->osz, sf = sz == 8;
    int v = get_val(t, i, &i->s, sz, RB);
    uint8_t need = (uint8_t)((i->fw | i->fund) & t->live & F_ARITH);
    if (op == X_BSF || op == X_BSR) {
        if (op == X_BSF) { a_rbit(e, sf, RA, v); a_clz(e, sf, RA, RA); }
        else { a_clz(e, sf, RA, v); uint32_t f = 0; a_bitmask(sf, sf ? 63 : 31, &f); a_eor_i(e, sf, RA, RA, f); }
        a_cmp_i(e, sf, v, 0); t->fk = X86_FK_SUB;
        if (sz >= 4) a_csel(e, sf, i->d.r, RA, i->d.r, C_NE);
        else { int d = get_val(t, i, &i->d, 2, RC); a_csel(e, 0, RC, RA, d, C_NE); put_val(t, i, &i->d, 2, RC); }
        return;
    }
    if (op == X_POPCNT) {
        if (sz == 2) { a_uxth(e, RA, v); v = RA; }
        else if (sz == 4) { a_mov(e, 0, RA, v); v = RA; }
        em(e, 0x9E670000u | (v << 5) | 0);                          /* fmov d0, xv */
        em(e, 0x0E205800u);                                         /* cnt v0.8b, v0.8b */
        em(e, 0x0E31B800u);                                         /* addv b0, v0.8b */
        em(e, 0x0E013C00u | RA);                                    /* umov w19, v0.b[0] */
        a_cmp_i(e, sf, v, 0); a_mov_imm(e, 0, T0, 0x40000000u); a_csel(e, 0, T0, T0, ZR, C_EQ); a_msr_nzcv(e, T0); t->fk = X86_FK_ADD;
        if (need & F_P) { a_movz(e, 0, T0, 1, 0); a_str_u(e, SZ_W, T0, STATE, XOFF(pfres)); }
        if (need & F_A) a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
        if (sz >= 4) a_mov(e, sf, i->d.r, RA); else put_val(t, i, &i->d, 2, RA);
        return;
    }
    /* TZCNT / LZCNT */
    int src = v;
    if (op == X_TZCNT) {
        if (sz == 2) { a_mov_imm(e, 0, T0, 0x10000); a_orr(e, 0, RC, v, T0, 0, 0); src = RC; }
        a_rbit(e, sf, RA, src); a_clz(e, sf, RA, RA);
    } else {
        a_clz(e, sf, RA, v);
        if (sz == 2) a_sub_i(e, 0, RA, RA, 16, 0, 0);
    }
    if (need & (F_C | F_Z)) {
        a_cmp_i(e, sf, v, 0); a_cset(e, 0, T0, C_EQ); a_lsl_i(e, 0, T0, T0, 29);
        a_cmp_i(e, 0, RA, 0); a_cset(e, 0, T1, C_EQ); a_orr(e, 0, T0, T0, T1, SH_LSL, 30);
        a_msr_nzcv(e, T0); t->fk = X86_FK_ADD;
    }
    if (need & F_P) { a_movz(e, 0, T0, 1, 0); a_str_u(e, SZ_W, T0, STATE, XOFF(pfres)); }
    if (need & F_A) a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
    if (sz >= 4) a_mov(e, sf, i->d.r, RA); else put_val(t, i, &i->d, 2, RA);
}

/* ---- string instructions ---- */
static void str_step(T *t, int szl) { Em *e = EM; a_ldrs_u(e, SZ_W, 1, T0, STATE, XOFF(df)); if (szl) a_lsl_i(e, 1, T0, T0, szl); }
static void tr_string(T *t, const Insn *i) {
    Em *e = EM; int op = i->op, sz = i->osz, szl = szlog_of(sz), rep = i->rep;
    int natural = t->m64 ? 8 : 4;
    if (i->asz != natural) { unsup_here(t); return; }
    int sfp = t->m64;                                     /* pointer / count width */
    int fc = (op == X_SCAS || op == X_CMPS);
    uint8_t need = (uint8_t)(fc ? ((i->fw | i->fund) & t->live & F_ARITH) : 0);
    uint8_t plive = t->live;
    if (rep && fc && t->j->precise) { plive = F_ARITH; need = (uint8_t)((i->fw | i->fund) & F_ARITH); }    /* a fault between iterations exposes the flags */
    if (rep && fc) need = (uint8_t)((plive & F_ARITH) | F_Z | need);
    if (rep && fc && (plive & F_C)) need_pol(t, X86_FK_SUB);
    uint32_t *top = NULL, *skip = NULL;
    str_step(t, szl);
    if (rep) { skip = here(t); a_cbz(e, sfp, 1, 0); }
    uint32_t *L = here(t);
    int mo = need_mo(t, 0);
    switch (op) {
    case X_MOVS:
        a_ldr_u(e, szl, RA, 6, 0); if (mo) a_dmb_ishld(e);
        if (mo) a_dmb_ish(e);
        a_str_u(e, szl, RA, 7, 0);
        a_add(e, sfp, 6, 6, T0, 0, 0, 0); a_add(e, sfp, 7, 7, T0, 0, 0, 0);
        break;
    case X_STOS:
        if (mo) a_dmb_ish(e);
        a_str_u(e, szl, 0, 7, 0);
        a_add(e, sfp, 7, 7, T0, 0, 0, 0);
        break;
    case X_LODS:
        if (sz >= 4) a_ldr_u(e, szl, 0, 6, 0);
        else { a_ldr_u(e, szl, RA, 6, 0); a_bfi(e, 1, 0, RA, 0, sz * 8); }
        if (mo) a_dmb_ishld(e);
        a_add(e, sfp, 6, 6, T0, 0, 0, 0);
        break;
    case X_SCAS: case X_CMPS: {
        int a, b;
        if (op == X_SCAS) {
            a_ldr_u(e, szl, RB, 7, 0); if (mo) a_dmb_ishld(e);
            if (sz >= 4) a = 0; else { if (sz == 1) a_uxtb(e, RA, 0); else a_uxth(e, RA, 0); a = RA; }
            b = RB;
            alu_emit(t, X_CMP, sz, -1, a, b, 0, 0, need);          /* acc - mem */
            a_add(e, sfp, 7, 7, T0, 0, 0, 0);
        } else {
            a_ldr_u(e, szl, RA, 6, 0); a_ldr_u(e, szl, RB, 7, 0); if (mo) a_dmb_ishld(e);
            alu_emit(t, X_CMP, sz, -1, RA, RB, 0, 0, need);        /* [rsi] - [rdi] */
            a_add(e, sfp, 6, 6, T0, 0, 0, 0); a_add(e, sfp, 7, 7, T0, 0, 0, 0);
        }
        break;
    }
    }
    if (rep) {
        a_sub_i(e, sfp, 1, 1, 1, 0, 0);
        if (fc) { uint32_t *x = here(t); a_bcond(e, rep == 0xF3 ? C_NE : C_EQ, 0); top = x; }
        a_cbnz(e, sfp, 1, (int32_t)(L - here(t)));
        if (top) a_patch_imm19(top, here(t));
        a_patch_imm19(skip, here(t));
    }
    if (fc && need) t->fk = X86_FK_SUB;
}

/* ---- misc ---- */
static void tr_flagops(T *t, const Insn *i) {
    Em *e = EM; uint32_t f = 0;
    switch (i->op) {
    case X_CLC: case X_STC: {
        if (!(t->live & F_C)) return;
        int one = i->op == X_STC;
        int rawset = (t->fk == X86_FK_ADD) ? one : !one;
        a_mrs_nzcv(e, T0); a_bitmask(0, 0x20000000u, &f);
        if (rawset) a_orr_i(e, 0, T0, T0, f); else { a_bitmask(0, 0xDFFFFFFFu, &f); a_and_i(e, 0, T0, T0, f); }
        a_msr_nzcv(e, T0); break;
    }
    case X_CMC:
        if (!(t->live & F_C)) return;
        a_mrs_nzcv(e, T0); a_bitmask(0, 0x20000000u, &f); a_eor_i(e, 0, T0, T0, f); a_msr_nzcv(e, T0); break;
    case X_CLD: a_movz(e, 0, T0, 1, 0); a_str_u(e, SZ_W, T0, STATE, XOFF(df)); break;
    case X_STD: a_movn(e, 0, T0, 0, 0); a_str_u(e, SZ_W, T0, STATE, XOFF(df)); break;
    case X_LAHF:
        flags_to_state(t); a_mov(e, 1, RB, ZR); call_helper(t, h_getflags, RB, RB, RB, RB); flags_from_state(t);
        a_bfi(e, 1, 0, RA, 8, 8); break;
    case X_SAHF:
        a_ubfx(e, 0, RB, 0, 8, 8);
        flags_to_state(t); call_helper(t, h_sahf, RB, RB, RB, RB); flags_from_state(t); break;
    case X_PUSHF:
        flags_to_state(t); a_mov(e, 1, RB, ZR); call_helper(t, h_getflags, RB, RB, RB, RB); flags_from_state(t);
        push_reg_val(t, RA); break;
    case X_POPF: {
        int szl = t->m64 ? SZ_X : SZ_W;
        a_ldr_post(e, szl, RB, 4, t->m64 ? 8 : 4);
        flags_to_state(t); call_helper(t, h_setflags, RB, RB, RB, RB); flags_from_state(t); break;
    }
    }
}
static void tr_cbw(T *t, const Insn *i) {
    Em *e = EM; int sz = i->osz;
    if (i->op == X_CBW) {
        if (sz == 2) { a_sxtb(e, 0, T0, 0); a_bfi(e, 1, 0, T0, 0, 16); }
        else if (sz == 4) a_sxth(e, 0, 0, 0);
        else a_sxtw(e, 0, 0);
    } else {
        if (sz == 2) { a_sxth(e, 0, T0, 0); a_asr_i(e, 0, T0, T0, 15); a_bfi(e, 1, 2, T0, 0, 16); }
        else if (sz == 4) a_asr_i(e, 0, 2, 0, 31);
        else a_asr_i(e, 1, 2, 0, 63);
    }
}
static void tr_bswap(T *t, const Insn *i) { a_rev(EM, i->osz == 8, i->d.r, i->d.r); }
static void tr_xlat(T *t, const Insn *i) {
    Em *e = EM; (void)i;
    a_uxtb(e, T0, 0); a_add(e, t->m64, T0, 3, T0, 0, 0, 0);
    if (i->seg) { a_ldr_u(e, SZ_X, T1, STATE, i->seg == 1 ? XOFF(fs_base) : XOFF(gs_base)); a_add(e, t->m64, T0, T0, T1, 0, 0, 0); }
    a_ldr_u(e, SZ_B, T0, T0, 0); a_bfi(e, 1, 0, T0, 0, 8);
}

#include "x86sse.inc"


/* ---- x87: memory is accessed here (precise faults), the arithmetic happens in h_x87 ---- */
static int x87_msize(unsigned b, int reg) {
    switch (b) {
    case 0xD8: case 0xDA: return 4;
    case 0xDC: return 8;
    case 0xDE: return 2;
    case 0xD9: return (reg == 5 || reg == 7) ? 2 : 4;
    case 0xDB: return (reg == 5 || reg == 7) ? 10 : 4;
    case 0xDD: return reg == 7 ? 2 : 8;
    default: return (reg == 5 || reg == 7) ? 8 : 2;          /* DF */
    }
}
static void x87_pop_inline(T *t) {
    Em *e = &t->e; uint32_t f = 0;
    a_ldr_u(e, SZ_W, T0, STATE, XOFF(fptop));
    a_add(e, 1, T1, STATE, T0, 0, 0, 0);
    a_mov_imm(e, 0, S0, 1);
    a_str_u(e, SZ_B, S0, T1, XOFF(fptag));
    a_add_i(e, 0, T0, T0, 1, 0, 0);
    a_bitmask(0, 7, &f); a_and_i(e, 0, T0, T0, f);
    a_str_u(e, SZ_W, T0, STATE, XOFF(fptop));
}
static void tr_x87(T *t, const Insn *i) {
    Em *e = &t->e;
    unsigned b = i->b2, mr = i->modrm; int mod = mr >> 6, reg = (mr >> 3) & 7;
    int at = x87_attr(b, mr);
    int sz = mod != 3 ? x87_msize(b, reg) : 0;
    int keep = !(at & 16) && (t->live & F_ARITH);             /* the helper clobbers the host flags */
    if (mod != 3 && (at & 8)) {                              /* load the memory operand */
        int sl = sz == 2 ? 1 : sz == 4 ? 2 : 3;
        mem_ld(t, i, sl, RA, -1);
        if (sz == 10) { Insn c = *i; c.m.disp += 8; mem_ld(t, &c, 1, RB, -1); }
    }
    a_mov_imm(e, 1, RC, ((uint64_t)b << 8) | mr);
    if (keep) flags_to_state(t);
    call_helper(t, (void *)h_x87, RC, RA, RB, RD);
    if (keep) flags_from_state(t);
    if (mod != 3 && (at & 2)) {                              /* store the result, then pop */
        int sl = sz == 2 ? 1 : sz == 4 ? 2 : 3;
        mem_st(t, i, sl, RA);
        if (sz == 10) { a_ldr_u(e, SZ_X, RB, STATE, XOFF(scratch)); Insn c = *i; c.m.disp += 8; mem_st(t, &c, 1, RB); }
        if (at & 4) x87_pop_inline(t);
    }
    if (at & 32) a_bfi(e, 1, 0, RA, 0, 16);                  /* fnstsw ax */
    if (at & 16) {                                           /* fcomi: ZF = bit 6, PF = bit 2, CF = bit 0 of the result */
        uint32_t f = 0;
        a_ubfx(e, 0, T0, RA, 6, 1); a_lsl_i(e, 0, T0, T0, 30); a_bfi(e, 0, T0, RA, 29, 1); a_msr_nzcv(e, T0);
        a_ubfx(e, 0, T1, RA, 2, 1); a_bitmask(0, 1, &f); a_eor_i(e, 0, T1, T1, f);
        a_str_u(e, SZ_W, T1, STATE, XOFF(pfres));
        a_str_u(e, SZ_W, ZR, STATE, XOFF(afv));
        t->fk = X86_FK_ADD;
    }
}

/* ---- MMX: memory is accessed here (precise faults), the lane arithmetic happens in h_mmx ---- */
static void tr_mmx(T *t, const Insn *i) {
    Em *e = &t->e;
    unsigned b = i->b2, mr = i->modrm; int m3 = (mr >> 6) == 3, d = (mr >> 3) & 7, r = mr & 7;
    int q = i->osz == 8;
    int keep = (t->live & F_ARITH);                          /* the helper clobbers the host flags */
    uint64_t desc = (uint64_t)b | ((uint64_t)d << 8) | ((uint64_t)r << 11) | ((uint64_t)m3 << 14) | ((uint64_t)q << 15);
    if (b == 0x77 || b == 0x7E || b == 0x7F) {
        /* nothing to load */
    } else if (b == 0x6E) {
        if (m3) a_mov(e, q ? 1 : 0, RA, i->rm); else mem_ld(t, i, q ? 3 : 2, RA, -1);
    } else if (b >= 0x71 && b <= 0x73) {
        a_mov_imm(e, 1, RA, (uint64_t)(i->imm & 0xff));
    } else if (!m3) {
        mem_ld(t, i, 3, RA, -1);
    }
    a_mov_imm(e, 1, RC, desc);
    if (keep) flags_to_state(t);
    call_helper(t, (void *)h_mmx, RC, RA, RB, RD);
    if (keep) flags_from_state(t);
    if (b == 0x7E) { if (m3) a_mov(e, q ? 1 : 0, i->rm, RA); else mem_st(t, i, q ? 3 : 2, RA); }
    else if (b == 0x7F && !m3) mem_st(t, i, 3, RA);
}

static void tr_insn(T *t, const Insn *i) {
    Em *e = EM;
    t->ins = i; t->pc = i->pc;
    switch (i->op) {
    case X_ADD: case X_OR: case X_ADC: case X_SBB: case X_AND: case X_SUB: case X_XOR: case X_CMP: case X_TEST: tr_alu(t, i); break;
    case X_MOV: tr_mov(t, i); break;
    case X_MOVZX: case X_MOVSX: tr_movx(t, i); break;
    case X_LEA: tr_lea(t, i); break;
    case X_XCHG: tr_xchg(t, i); break;
    case X_XADD: tr_xadd(t, i); break;
    case X_CMPXCHG: tr_cmpxchg(t, i); break;
    case X_PUSH: tr_push(t, i); break;
    case X_POP: tr_pop(t, i); break;
    case X_LEAVE: tr_leave(t, i); break;
    case X_INC: case X_DEC: tr_incdec(t, i); break;
    case X_NOT: case X_NEG: tr_negnot(t, i); break;
    case X_MUL: case X_IMUL1: tr_mul1(t, i); break;
    case X_IMUL2: case X_IMUL3: tr_imul23(t, i); break;
    case X_DIV: case X_IDIV: tr_div(t, i); break;
    case X_ROL: case X_ROR: case X_RCL: case X_RCR: case X_SHL: case X_SHR: case X_SAR: case X_SHLD: case X_SHRD: tr_shift(t, i); break;
    case X_BT: case X_BTS: case X_BTR: case X_BTC: tr_bt(t, i); break;
    case X_BSF: case X_BSR: case X_TZCNT: case X_LZCNT: case X_POPCNT: tr_bitscan(t, i); break;
    case X_BSWAP: tr_bswap(t, i); break;
    case X_CMOV: tr_cmov(t, i); break;
    case X_SETCC: tr_setcc(t, i); break;
    case X_JCC: tr_jcc(t, i); break;
    case X_CMPXCHG8B: tr_cmpxchg8b(t, i); break;
    case X_JRCXZ: tr_jrcxz(t, i); break;
    case X_JMP: tr_jmp(t, i); break;
    case X_JMPI: case X_CALLI: tr_indirect(t, i); break;
    case X_CALL: tr_call(t, i); break;
    case X_RET: tr_ret(t, i); break;
    case X_CBW: case X_CWD: tr_cbw(t, i); break;
    case X_CLC: case X_STC: case X_CMC: case X_CLD: case X_STD: case X_LAHF: case X_SAHF: case X_PUSHF: case X_POPF: tr_flagops(t, i); break;
    case X_MOVS: case X_STOS: case X_LODS: case X_SCAS: case X_CMPS: tr_string(t, i); break;
    case X_XLAT: tr_xlat(t, i); break;
    case X_SSE: tr_sse(t, i); break;
    case X_LDMXCSR: case X_STMXCSR: tr_mxcsr(t, i); break;
    case X_X87: tr_x87(t, i); break;
    case X_MMX: tr_mmx(t, i); break;
    case X_NOP: case X_PAUSE: case X_PREFETCH: break;
    case X_FENCE: if (t->j->parallel) a_dmb_ish(e); break;
    case X_RDTSC: a_mrs_cntvct(e, T0); a_mov(e, 0, 0, T0); a_lsr_i(e, 1, 2, T0, 32); break;
    case X_SYSCALL: exit_reason_now(t, X86_EXIT_SYSCALL, wrapk(t, i->pc + i->len), 0); break;
    case X_INT80: exit_reason_now(t, X86_EXIT_INT80, wrapk(t, i->pc + i->len), 0); break;
    case X_INT3: exit_reason_now(t, X86_EXIT_BKPT, i->pc, 0); break;
    default: unsup_here(t); break;
    }
}

/* ================================================================== block translation */
static uint8_t peek_live(XJit *j, uint64_t pc, int m64, int depth) {
    uint8_t live = 0, killed = 0;
    uint64_t chk = ~0ull;
    for (int n = 0; n < depth; n++) {
        uint64_t pn = pc >> 12;
        if (pn != chk) { if (fetch_check(j, pc)) return live | (F_ARITH & ~killed); chk = pn; }
        int avail = 15, inpg = (int)(((pc | 0xfff) + 1) - pc);
        if (inpg < 15 && fetch_check(j, (pc | 0xfff) + 1)) avail = inpg;
        Insn x;
        int len = x86_decode(&x, (const uint8_t *)(uintptr_t)pc, avail, pc, m64);
        if (len <= 0) return live | (F_ARITH & ~killed);
        if (j->precise && may_fault(&x)) live |= F_ARITH & ~killed;     /* a fault here exposes the flags */
        live |= x.fr & F_ARITH & ~killed;
        killed |= (x.fw | x.fund) & F_ARITH;
        if ((killed & F_ARITH) == F_ARITH) return live;
        uint64_t next = m64 ? pc + len : ((pc + len) & 0xffffffffu);
        switch (x.op) {
        case X_JMP: pc = m64 ? next + x.imm : ((next + x.imm) & 0xffffffffu); continue;
        case X_JCC: case X_JRCXZ: return live | (F_ARITH & ~killed);
        case X_CALL: case X_CALLI: case X_RET: case X_JMPI: return j->precise ? live | (F_ARITH & ~killed) : live;
        case X_SYSCALL: case X_INT80: case X_INT3: return live | (F_ARITH & ~killed);
        default: pc = next; break;
        }
    }
    return live | (F_ARITH & ~killed);
}

static Block *translate(XJit *j, uint64_t key, int *why, uint64_t *waddr) {
    Insn ins[MAX_INSNS];
    int n = 0, stop = 0, m64 = j->m64;
    uint64_t pc = key, dlo = key, dhi = key, chk = key >> 12;
    for (; n < MAX_INSNS; ) {
        if ((pc >> 12) != chk) { int r = fetch_check(j, pc); if (r) { stop = 2; break; } chk = pc >> 12; }
        int avail = 15, inpg = (int)(((pc | 0xfff) + 1) - pc);
        if (inpg < 15 && fetch_check(j, (pc | 0xfff) + 1)) avail = inpg;
        int len = x86_decode(&ins[n], (const uint8_t *)(uintptr_t)pc, avail, pc, m64);
        if (len < 0) {
            if (n == 0) { *why = X86_EXIT_PREFETCH; *waddr = (pc | 0xfff) + 1; return NULL; }
            stop = 2; break;
        }
        if (len == 0) { stop = 3; break; }
        pc = m64 ? pc + len : ((pc + len) & 0xffffffffu);
        dhi = pc > dhi ? pc : dhi;
        n++;
        if (ins[n - 1].ends) { stop = 1; break; }
    }
    if (n == 0 && stop == 2) { *why = X86_EXIT_PREFETCH; *waddr = pc; return NULL; }
    uint64_t endpc = pc;

    /* flags that are live when the block is left */
    uint8_t live_end = 0;
    if (stop == 3) live_end = F_ARITH;
    else if (stop == 1) {
        const Insn *l = &ins[n - 1];
        uint64_t nxt = m64 ? l->pc + l->len : ((l->pc + l->len) & 0xffffffffu);
        switch (l->op) {
        case X_JCC: case X_JRCXZ: live_end = peek_live(j, nxt, m64, 16) | peek_live(j, m64 ? nxt + l->imm : ((nxt + l->imm) & 0xffffffffu), m64, 16); break;
        case X_JMP: live_end = peek_live(j, m64 ? nxt + l->imm : ((nxt + l->imm) & 0xffffffffu), m64, 16); break;
        case X_SYSCALL: case X_INT80: case X_INT3: live_end = F_ARITH; break;
        default: live_end = j->precise ? F_ARITH : 0; break;   /* call / ret / indirect: dead across them (ABI) unless precise */
        }
    } else live_end = peek_live(j, endpc, m64, 16);

    uint8_t la[MAX_INSNS];
    uint8_t cur = live_end;
    for (int k = n - 1; k >= 0; k--) {
        la[k] = cur;
        cur = (uint8_t)(((cur & ~(ins[k].fw | ins[k].fund)) | ins[k].fr) & F_ARITH);
        if (j->precise && may_fault(&ins[k])) cur = F_ARITH;            /* faulting here must show the true flags */
    }

    Block *b = calloc(1, sizeof *b);
    b->key = key; b->gstart = key; b->gend = endpc > key ? endpc : key + 1; b->dlo = dlo; b->dhi = dhi;
    b->code = j->cache + j->pos;
    T t; memset(&t, 0, sizeof t);
    t.j = j; t.blk = b; t.m64 = m64; t.e.p = b->code; t.fk = X86_FK_ADD; t.live_end = live_end;
    a_nop(&t.e);                                         /* patched to a branch when the block is killed */
    for (int k = 0; k < n && !t.ended; k++) {
        t.live = la[k]; t.pc = ins[k].pc;
        mark_insn(&t, ins[k].pc);
        tr_insn(&t, &ins[k]);
        t.insns++;
    }
    if (!t.ended) {
        if (stop == 3) { t.pc = pc; mark_insn(&t, pc); t.live = F_ARITH; exit_reason_now(&t, X86_EXIT_UNSUPPORTED, pc, 0); }
        else { t.live = live_end; flip_if_live(&t); exit_static(&t, endpc); }
    }
    /* cold exits */
    for (int k = 0; k < t.ncold; k++) {
        Cold *c = &t.cold[k];
        uint32_t *s = t.e.p;
        if (c->flip) { uint32_t f = 0; a_bitmask(0, 0x20000000u, &f); a_mrs_nzcv(&t.e, T0); a_eor_i(&t.e, 0, T0, T0, f); a_msr_nzcv(&t.e, T0); }
        a_mov_imm(&t.e, 1, T0, c->rip); a_str_u(&t.e, SZ_X, T0, STATE, XOFF(rip));
        a_movz(&t.e, 0, T0, c->reason, 0); a_str_u(&t.e, SZ_W, T0, STATE, XOFF(exit_reason));
        a_str_u(&t.e, SZ_W, ZR, STATE, XOFF(exit_info));
        a_b(&t.e, (int32_t)(j->exit_common - t.e.p));
        if (c->ptype == 0) a_patch_imm19(c->site, s); else if (c->ptype == 1) a_patch_imm14(c->site, s); else a_patch_b(c->site, s);
    }
    /* static exits: an unlinked exit jumps to a stub that asks for the key */
    for (int k = 0; k < t.nex; k++) {
        SExit *x = &t.ex[k];
        uint32_t *s = t.e.p;
        a_mov_imm(&t.e, 1, T0, x->key);
        a_b(&t.e, (int32_t)(j->lookup_exit - t.e.p));
        a_patch_b(x->site, s);
        if (x->irq) {
            uint32_t *q = t.e.p;
            a_mov_imm(&t.e, 1, T0, x->key);
            a_b(&t.e, (int32_t)(j->irq_exit - t.e.p));
            a_patch_imm19(x->irq, q);
        }
    }
    b->ncode = t.e.p - b->code;
    j->pos += b->ncode;
    __builtin___clear_cache((char *)b->code, (char *)t.e.p);
    b->map = realloc(b->map, (b->nmap ? b->nmap : 1) * sizeof(MapEnt)); b->capmap = b->nmap;
    all_add(j, b);
    map_add(j, b);
    page_add(j, b, b->gstart < b->dlo ? b->gstart : b->dlo, b->gend > b->dhi ? b->gend : b->dhi);
    pend_resolve(j, b);
    for (int k = 0; k < t.nex; k++) {
        SExit *x = &t.ex[k];
        Block *to = map_find(j, x->key);
        if (to) link_to(to, x->site, b); else pend_add(j, x->site, b, x->key);
    }
    j->st.blocks++; j->st.insns += n;
    return b;
}
