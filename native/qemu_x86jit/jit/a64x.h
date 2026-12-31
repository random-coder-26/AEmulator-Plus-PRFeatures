/* AArch64 instruction encoder for the x86/x86_64 -> A64 JIT.
 * Unlike a64.h (A32 JIT, 32-bit forms only) every integer encoder takes `sf` (1 = 64-bit X registers, 0 = 32-bit W).
 * Only what the translator needs. Branch offsets are in instructions, relative to the branch itself.
 * GPL-2.0-or-later (AEmulator Plus). */
#ifndef A64X_H
#define A64X_H
#include <stdint.h>
#include <stddef.h>

#define ZR 31
#define SPR 31

enum { C_EQ, C_NE, C_CS, C_CC, C_MI, C_PL, C_VS, C_VC, C_HI, C_LS, C_GE, C_LT, C_GT, C_LE, C_AL, C_NV };
enum { SH_LSL, SH_LSR, SH_ASR, SH_ROR };
enum { SZ_B = 0, SZ_H = 1, SZ_W = 2, SZ_X = 3 };

typedef struct { uint32_t *p; } Em;
static inline void em(Em *e, uint32_t i) { *e->p++ = i; }
#define SFB(sf) ((uint32_t)(sf) << 31)

/* ---- moves / constants ---- */
static inline void a_movz(Em *e, int sf, int rd, uint32_t imm16, int hw) { em(e, SFB(sf) | 0x52800000u | (hw << 21) | (imm16 << 5) | rd); }
static inline void a_movn(Em *e, int sf, int rd, uint32_t imm16, int hw) { em(e, SFB(sf) | 0x12800000u | (hw << 21) | (imm16 << 5) | rd); }
static inline void a_movk(Em *e, int sf, int rd, uint32_t imm16, int hw) { em(e, SFB(sf) | 0x72800000u | (hw << 21) | (imm16 << 5) | rd); }
/* load a 64-bit constant (sf=1) or 32-bit (sf=0) with the fewest instructions */
static inline void a_mov_imm(Em *e, int sf, int rd, uint64_t v) {
    if (!sf) v &= 0xffffffffu;
    int nh = sf ? 4 : 2, z = 0, o = 0;
    for (int i = 0; i < nh; i++) { uint16_t h = (v >> (16 * i)) & 0xffff; z += h == 0; o += h == 0xffff; }
    if (z == nh) { a_movz(e, sf, rd, 0, 0); return; }
    if (o > z && o != nh) {                        /* mostly ones: MOVN */
        int first = 1;
        for (int i = 0; i < nh; i++) {
            uint16_t h = (v >> (16 * i)) & 0xffff;
            if (h == 0xffff) continue;
            if (first) { a_movn(e, sf, rd, (~h) & 0xffff, i); first = 0; } else a_movk(e, sf, rd, h, i);
        }
        return;
    }
    if (o == nh) { a_movn(e, sf, rd, 0, 0); return; }
    int first = 1;
    for (int i = 0; i < nh; i++) {
        uint16_t h = (v >> (16 * i)) & 0xffff;
        if (h == 0) continue;
        if (first) { a_movz(e, sf, rd, h, i); first = 0; } else a_movk(e, sf, rd, h, i);
    }
}
static inline void a_mov(Em *e, int sf, int rd, int rm) { em(e, SFB(sf) | 0x2A0003E0u | (rm << 16) | rd); }   /* orr rd, zr, rm */
static inline void a_mov_sp(Em *e, int sf, int rd, int rn) { em(e, SFB(sf) | 0x11000000u | (rn << 5) | rd); } /* add rd, rn, #0 (SP aware) */

/* ---- add / sub ---- */
static inline void a_add_i(Em *e, int sf, int rd, int rn, uint32_t imm12, int sh12, int s) { em(e, SFB(sf) | (s ? 0x31000000u : 0x11000000u) | (sh12 << 22) | (imm12 << 10) | (rn << 5) | rd); }
static inline void a_sub_i(Em *e, int sf, int rd, int rn, uint32_t imm12, int sh12, int s) { em(e, SFB(sf) | (s ? 0x71000000u : 0x51000000u) | (sh12 << 22) | (imm12 << 10) | (rn << 5) | rd); }
static inline void a_add(Em *e, int sf, int rd, int rn, int rm, int sh, int amt, int s) { em(e, SFB(sf) | (s ? 0x2B000000u : 0x0B000000u) | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_sub(Em *e, int sf, int rd, int rn, int rm, int sh, int amt, int s) { em(e, SFB(sf) | (s ? 0x6B000000u : 0x4B000000u) | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
/* extended register: option 2 = UXTW, 6 = SXTW, 3 = LSL/UXTX */
static inline void a_add_ext(Em *e, int sf, int rd, int rn, int rm, int opt, int amt) { em(e, SFB(sf) | 0x0B200000u | (rm << 16) | (opt << 13) | (amt << 10) | (rn << 5) | rd); }
static inline void a_adc(Em *e, int sf, int rd, int rn, int rm, int s) { em(e, SFB(sf) | (s ? 0x3A000000u : 0x1A000000u) | (rm << 16) | (rn << 5) | rd); }
static inline void a_sbc(Em *e, int sf, int rd, int rn, int rm, int s) { em(e, SFB(sf) | (s ? 0x7A000000u : 0x5A000000u) | (rm << 16) | (rn << 5) | rd); }
static inline void a_cmp(Em *e, int sf, int rn, int rm) { a_sub(e, sf, ZR, rn, rm, 0, 0, 1); }
static inline void a_cmp_i(Em *e, int sf, int rn, uint32_t imm12) { a_sub_i(e, sf, ZR, rn, imm12, 0, 1); }
static inline void a_cmn(Em *e, int sf, int rn, int rm) { a_add(e, sf, ZR, rn, rm, 0, 0, 1); }
static inline void a_neg(Em *e, int sf, int rd, int rm, int s) { a_sub(e, sf, rd, ZR, rm, 0, 0, s); }

/* ---- logical ---- */
static inline void a_and(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x0A000000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_bic(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x0A200000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_orr(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x2A000000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_orn(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x2A200000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_eor(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x4A000000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_eon(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x4A200000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_ands(Em *e, int sf, int rd, int rn, int rm, int sh, int amt) { em(e, SFB(sf) | 0x6A000000u | (sh << 22) | (rm << 16) | (amt << 10) | (rn << 5) | rd); }
static inline void a_tst(Em *e, int sf, int rn, int rm) { a_ands(e, sf, ZR, rn, rm, 0, 0); }
static inline void a_mvn(Em *e, int sf, int rd, int rm) { a_orn(e, sf, rd, ZR, rm, 0, 0); }

/* Logical immediate: encodes v as N:immr:imms for the given width. Returns 1 if encodable (v not 0 / all ones). */
static inline int a_bitmask(int sf, uint64_t v, uint32_t *field) {
    if (!sf) { v &= 0xffffffffu; v |= v << 32; }
    if (v == 0 || v == ~0ull) return 0;
    int size = 64;
    while (size > 2) {                                  /* find the smallest repeating element */
        int half = size / 2;
        uint64_t mask = (1ull << half) - 1;
        if (((v >> half) & mask) != (v & mask)) break;
        size = half;
    }
    uint64_t mask = size == 64 ? ~0ull : ((1ull << size) - 1);
    uint64_t el = v & mask;
    /* rotate so the element starts with a run of ones at bit 0 */
    int ones, rot = 0;
    uint64_t t = el;
    for (rot = 0; rot < size; rot++) {
        if ((t & 1) && !((t >> (size - 1)) & 1)) break;
        t = ((t >> 1) | (t << (size - 1))) & mask;
    }
    if (rot == size) return 0;
    ones = __builtin_popcountll(t);
    if (t != ((1ull << ones) - 1)) return 0;
    int immr = (size - rot) & (size - 1);
    uint32_t imms = ((~(size * 2 - 1)) & 0x3f) | (ones - 1);   /* N = 1 only for size 64 */
    uint32_t N = size == 64;
    if (!sf && N) return 0;
    *field = (N << 12) | (immr << 6) | (imms & 0x3f);
    return 1;
}
static inline void a_logi(Em *e, uint32_t base, int sf, int rd, int rn, uint32_t f) { em(e, SFB(sf) | base | ((f >> 12) << 22) | (((f >> 6) & 0x3f) << 16) | ((f & 0x3f) << 10) | (rn << 5) | rd); }
static inline void a_and_i(Em *e, int sf, int rd, int rn, uint32_t f) { a_logi(e, 0x12000000u, sf, rd, rn, f); }
static inline void a_orr_i(Em *e, int sf, int rd, int rn, uint32_t f) { a_logi(e, 0x32000000u, sf, rd, rn, f); }
static inline void a_eor_i(Em *e, int sf, int rd, int rn, uint32_t f) { a_logi(e, 0x52000000u, sf, rd, rn, f); }
static inline void a_ands_i(Em *e, int sf, int rd, int rn, uint32_t f) { a_logi(e, 0x72000000u, sf, rd, rn, f); }

/* ---- shifts / bitfields ---- */
static inline void a_lslv(Em *e, int sf, int rd, int rn, int rm) { em(e, SFB(sf) | 0x1AC02000u | (rm << 16) | (rn << 5) | rd); }
static inline void a_lsrv(Em *e, int sf, int rd, int rn, int rm) { em(e, SFB(sf) | 0x1AC02400u | (rm << 16) | (rn << 5) | rd); }
static inline void a_asrv(Em *e, int sf, int rd, int rn, int rm) { em(e, SFB(sf) | 0x1AC02800u | (rm << 16) | (rn << 5) | rd); }
static inline void a_rorv(Em *e, int sf, int rd, int rn, int rm) { em(e, SFB(sf) | 0x1AC02C00u | (rm << 16) | (rn << 5) | rd); }
static inline void a_ubfm(Em *e, int sf, int rd, int rn, int immr, int imms) { em(e, SFB(sf) | 0x53000000u | ((uint32_t)sf << 22) | (immr << 16) | (imms << 10) | (rn << 5) | rd); }
static inline void a_sbfm(Em *e, int sf, int rd, int rn, int immr, int imms) { em(e, SFB(sf) | 0x13000000u | ((uint32_t)sf << 22) | (immr << 16) | (imms << 10) | (rn << 5) | rd); }
static inline void a_bfm(Em *e, int sf, int rd, int rn, int immr, int imms) { em(e, SFB(sf) | 0x33000000u | ((uint32_t)sf << 22) | (immr << 16) | (imms << 10) | (rn << 5) | rd); }
static inline void a_extr(Em *e, int sf, int rd, int rn, int rm, int lsb) { em(e, SFB(sf) | 0x13800000u | ((uint32_t)sf << 22) | (rm << 16) | (lsb << 10) | (rn << 5) | rd); }
static inline void a_lsl_i(Em *e, int sf, int rd, int rn, int n) { int w = sf ? 64 : 32; a_ubfm(e, sf, rd, rn, (w - n) & (w - 1), w - 1 - n); }
static inline void a_lsr_i(Em *e, int sf, int rd, int rn, int n) { a_ubfm(e, sf, rd, rn, n, sf ? 63 : 31); }
static inline void a_asr_i(Em *e, int sf, int rd, int rn, int n) { a_sbfm(e, sf, rd, rn, n, sf ? 63 : 31); }
static inline void a_ror_i(Em *e, int sf, int rd, int rn, int n) { a_extr(e, sf, rd, rn, rn, n); }
static inline void a_ubfx(Em *e, int sf, int rd, int rn, int lsb, int w) { a_ubfm(e, sf, rd, rn, lsb, lsb + w - 1); }
static inline void a_sbfx(Em *e, int sf, int rd, int rn, int lsb, int w) { a_sbfm(e, sf, rd, rn, lsb, lsb + w - 1); }
static inline void a_bfi(Em *e, int sf, int rd, int rn, int lsb, int w) { int ws = sf ? 64 : 32; a_bfm(e, sf, rd, rn, (ws - lsb) & (ws - 1), w - 1); }
static inline void a_bfxil(Em *e, int sf, int rd, int rn, int lsb, int w) { a_bfm(e, sf, rd, rn, lsb, lsb + w - 1); }
static inline void a_uxtb(Em *e, int rd, int rn) { a_ubfm(e, 0, rd, rn, 0, 7); }
static inline void a_uxth(Em *e, int rd, int rn) { a_ubfm(e, 0, rd, rn, 0, 15); }
static inline void a_sxtb(Em *e, int sf, int rd, int rn) { a_sbfm(e, sf, rd, rn, 0, 7); }
static inline void a_sxth(Em *e, int sf, int rd, int rn) { a_sbfm(e, sf, rd, rn, 0, 15); }
static inline void a_sxtw(Em *e, int rd, int rn) { a_sbfm(e, 1, rd, rn, 0, 31); }
static inline void a_uxtw(Em *e, int rd, int rn) { a_mov(e, 0, rd, rn); }

/* ---- conditional ---- */
static inline void a_csel(Em *e, int sf, int rd, int rn, int rm, int c) { em(e, SFB(sf) | 0x1A800000u | (rm << 16) | (c << 12) | (rn << 5) | rd); }
static inline void a_csinc(Em *e, int sf, int rd, int rn, int rm, int c) { em(e, SFB(sf) | 0x1A800400u | (rm << 16) | (c << 12) | (rn << 5) | rd); }
static inline void a_csinv(Em *e, int sf, int rd, int rn, int rm, int c) { em(e, SFB(sf) | 0x5A800000u | (rm << 16) | (c << 12) | (rn << 5) | rd); }
static inline void a_cset(Em *e, int sf, int rd, int c) { a_csinc(e, sf, rd, ZR, ZR, c ^ 1); }
static inline void a_ccmp_i(Em *e, int sf, int rn, uint32_t imm5, int nzcv, int c) { em(e, SFB(sf) | 0x7A400800u | (imm5 << 16) | (c << 12) | (rn << 5) | nzcv); }
static inline void a_ccmp(Em *e, int sf, int rn, int rm, int nzcv, int c) { em(e, SFB(sf) | 0x7A400000u | (rm << 16) | (c << 12) | (rn << 5) | nzcv); }

/* ---- multiply / divide / misc ---- */
static inline void a_madd(Em *e, int sf, int rd, int rn, int rm, int ra) { em(e, SFB(sf) | 0x1B000000u | (rm << 16) | (ra << 10) | (rn << 5) | rd); }
static inline void a_msub(Em *e, int sf, int rd, int rn, int rm, int ra) { em(e, SFB(sf) | 0x1B008000u | (rm << 16) | (ra << 10) | (rn << 5) | rd); }
static inline void a_mul(Em *e, int sf, int rd, int rn, int rm) { a_madd(e, sf, rd, rn, rm, ZR); }
static inline void a_umulh(Em *e, int rd, int rn, int rm) { em(e, 0x9BC07C00u | (rm << 16) | (rn << 5) | rd); }
static inline void a_smulh(Em *e, int rd, int rn, int rm) { em(e, 0x9B407C00u | (rm << 16) | (rn << 5) | rd); }
static inline void a_umull(Em *e, int rd, int rn, int rm) { em(e, 0x9BA07C00u | (rm << 16) | (rn << 5) | rd); }
static inline void a_smull(Em *e, int rd, int rn, int rm) { em(e, 0x9B207C00u | (rm << 16) | (rn << 5) | rd); }
static inline void a_udiv(Em *e, int sf, int rd, int rn, int rm) { em(e, SFB(sf) | 0x1AC00800u | (rm << 16) | (rn << 5) | rd); }
static inline void a_sdiv(Em *e, int sf, int rd, int rn, int rm) { em(e, SFB(sf) | 0x1AC00C00u | (rm << 16) | (rn << 5) | rd); }
static inline void a_clz(Em *e, int sf, int rd, int rn) { em(e, SFB(sf) | 0x5AC01000u | (rn << 5) | rd); }
static inline void a_rbit(Em *e, int sf, int rd, int rn) { em(e, SFB(sf) | 0x5AC00000u | (rn << 5) | rd); }
static inline void a_rev(Em *e, int sf, int rd, int rn) { em(e, SFB(sf) | (sf ? 0x5AC00C00u : 0x5AC00800u) | (rn << 5) | rd); }
static inline void a_rev16(Em *e, int sf, int rd, int rn) { em(e, SFB(sf) | 0x5AC00400u | (rn << 5) | rd); }

/* ---- system ---- */
static inline void a_mrs_nzcv(Em *e, int rt) { em(e, 0xD53B4200u | rt); }
static inline void a_msr_nzcv(Em *e, int rt) { em(e, 0xD51B4200u | rt); }
static inline void a_mrs_fpcr(Em *e, int rt) { em(e, 0xD53B4400u | rt); }
static inline void a_msr_fpcr(Em *e, int rt) { em(e, 0xD51B4400u | rt); }
static inline void a_mrs_fpsr(Em *e, int rt) { em(e, 0xD53B4420u | rt); }
static inline void a_msr_fpsr(Em *e, int rt) { em(e, 0xD51B4420u | rt); }
static inline void a_mrs_cntvct(Em *e, int rt) { em(e, 0xD53BE040u | rt); }
static inline void a_nop(Em *e) { em(e, 0xD503201Fu); }
static inline void a_dmb_ish(Em *e) { em(e, 0xD5033BBFu); }
static inline void a_dmb_ishld(Em *e) { em(e, 0xD50339BFu); }
static inline void a_dmb_ishst(Em *e) { em(e, 0xD5033ABFu); }
static inline void a_isb(Em *e) { em(e, 0xD5033FDFu); }
static inline void a_clrex(Em *e) { em(e, 0xD5033F5Fu); }
static inline void a_brk(Em *e, int imm) { em(e, 0xD4200000u | (imm << 5)); }

/* ---- branches ---- */
static inline void a_b(Em *e, int32_t off) { em(e, 0x14000000u | ((uint32_t)off & 0x03ffffffu)); }
static inline void a_bl(Em *e, int32_t off) { em(e, 0x94000000u | ((uint32_t)off & 0x03ffffffu)); }
static inline void a_bcond(Em *e, int c, int32_t off) { em(e, 0x54000000u | (((uint32_t)off & 0x7ffffu) << 5) | c); }
static inline void a_br(Em *e, int rn) { em(e, 0xD61F0000u | (rn << 5)); }
static inline void a_blr(Em *e, int rn) { em(e, 0xD63F0000u | (rn << 5)); }
static inline void a_ret(Em *e) { em(e, 0xD65F03C0u); }
static inline void a_cbz(Em *e, int sf, int rt, int32_t off) { em(e, SFB(sf) | 0x34000000u | (((uint32_t)off & 0x7ffffu) << 5) | rt); }
static inline void a_cbnz(Em *e, int sf, int rt, int32_t off) { em(e, SFB(sf) | 0x35000000u | (((uint32_t)off & 0x7ffffu) << 5) | rt); }
static inline void a_tbz(Em *e, int rt, int bit, int32_t off) { em(e, ((bit & 32) ? 0x80000000u : 0) | 0x36000000u | ((bit & 31) << 19) | (((uint32_t)off & 0x3fffu) << 5) | rt); }
static inline void a_tbnz(Em *e, int rt, int bit, int32_t off) { em(e, ((bit & 32) ? 0x80000000u : 0) | 0x37000000u | ((bit & 31) << 19) | (((uint32_t)off & 0x3fffu) << 5) | rt); }
static inline void a_patch_b(uint32_t *site, uint32_t *target) { *site = 0x14000000u | (((uint32_t)(target - site)) & 0x03ffffffu); }
static inline void a_patch_imm19(uint32_t *site, uint32_t *target) { *site = (*site & ~(0x7ffffu << 5)) | ((((uint32_t)(target - site)) & 0x7ffffu) << 5); }
static inline void a_patch_imm14(uint32_t *site, uint32_t *target) { *site = (*site & ~(0x3fffu << 5)) | ((((uint32_t)(target - site)) & 0x3fffu) << 5); }

/* ---- loads / stores. sz: SZ_B..SZ_X. Rn holds a full 64-bit address ---- */
static inline void a_ldr_u(Em *e, int sz, int rt, int rn, uint32_t off) { em(e, (sz << 30) | 0x39400000u | ((off >> sz) << 10) | (rn << 5) | rt); }
static inline void a_str_u(Em *e, int sz, int rt, int rn, uint32_t off) { em(e, (sz << 30) | 0x39000000u | ((off >> sz) << 10) | (rn << 5) | rt); }
/* sign-extending load into a W (sf=0) or X (sf=1) register; sz B/H/W(only sf=1) */
static inline void a_ldrs_u(Em *e, int sz, int sf, int rt, int rn, uint32_t off) { em(e, (sz << 30) | (sf ? 0x39800000u : 0x39C00000u) | ((off >> sz) << 10) | (rn << 5) | rt); }
static inline void a_ldur(Em *e, int sz, int rt, int rn, int off) { em(e, (sz << 30) | 0x38400000u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
static inline void a_stur(Em *e, int sz, int rt, int rn, int off) { em(e, (sz << 30) | 0x38000000u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
static inline void a_ldurs(Em *e, int sz, int sf, int rt, int rn, int off) { em(e, (sz << 30) | (sf ? 0x38800000u : 0x38C00000u) | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
/* pre / post indexed, signed imm9 */
static inline void a_ldr_pre(Em *e, int sz, int rt, int rn, int off) { em(e, (sz << 30) | 0x38400C00u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
static inline void a_str_pre(Em *e, int sz, int rt, int rn, int off) { em(e, (sz << 30) | 0x38000C00u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
static inline void a_ldr_post(Em *e, int sz, int rt, int rn, int off) { em(e, (sz << 30) | 0x38400400u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
static inline void a_str_post(Em *e, int sz, int rt, int rn, int off) { em(e, (sz << 30) | 0x38000400u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | rt); }
/* register offset: opt 3 = LSL (X index), 2 = UXTW, 6 = SXTW; shift = 1 means scaled by the access size */
static inline void a_ldr_r(Em *e, int sz, int rt, int rn, int rm, int opt, int shift) { em(e, (sz << 30) | 0x38600800u | (rm << 16) | (opt << 13) | (shift << 12) | (rn << 5) | rt); }
static inline void a_str_r(Em *e, int sz, int rt, int rn, int rm, int opt, int shift) { em(e, (sz << 30) | 0x38200800u | (rm << 16) | (opt << 13) | (shift << 12) | (rn << 5) | rt); }
/* pairs of X registers (offset scaled by 8) */
static inline void a_stp_x(Em *e, int rt, int rt2, int rn, int off) { em(e, 0xA9000000u | ((((uint32_t)(off >> 3)) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt); }
static inline void a_ldp_x(Em *e, int rt, int rt2, int rn, int off) { em(e, 0xA9400000u | ((((uint32_t)(off >> 3)) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt); }
static inline void a_stp_x_pre(Em *e, int rt, int rt2, int rn, int off) { em(e, 0xA9800000u | ((((uint32_t)(off >> 3)) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt); }
static inline void a_ldp_x_post(Em *e, int rt, int rt2, int rn, int off) { em(e, 0xA8C00000u | ((((uint32_t)(off >> 3)) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt); }

/* exclusives / acquire-release. sz = SZ_B..SZ_X */
static inline void a_ldxr(Em *e, int sz, int rt, int rn) { em(e, (sz << 30) | 0x085F7C00u | (rn << 5) | rt); }
static inline void a_stxr(Em *e, int sz, int rs, int rt, int rn) { em(e, (sz << 30) | 0x08007C00u | (rs << 16) | (rn << 5) | rt); }
static inline void a_ldaxr(Em *e, int sz, int rt, int rn) { em(e, (sz << 30) | 0x085FFC00u | (rn << 5) | rt); }
static inline void a_stlxr(Em *e, int sz, int rs, int rt, int rn) { em(e, (sz << 30) | 0x0800FC00u | (rs << 16) | (rn << 5) | rt); }
static inline void a_ldar(Em *e, int sz, int rt, int rn) { em(e, (sz << 30) | 0x08DFFC00u | (rn << 5) | rt); }
static inline void a_stlr(Em *e, int sz, int rt, int rn) { em(e, (sz << 30) | 0x089FFC00u | (rn << 5) | rt); }

/* ---- SIMD & FP (xmm registers live in v16..v31) ---- */
static inline void a_ldr_q(Em *e, int vt, int rn, uint32_t off) { em(e, 0x3DC00000u | ((off >> 4) << 10) | (rn << 5) | vt); }
static inline void a_str_q(Em *e, int vt, int rn, uint32_t off) { em(e, 0x3D800000u | ((off >> 4) << 10) | (rn << 5) | vt); }
static inline void a_ldr_fp(Em *e, int sz /*2=S 3=D*/, int vt, int rn, uint32_t off) { em(e, (sz << 30) | 0x3D400000u | ((off >> sz) << 10) | (rn << 5) | vt); }
static inline void a_str_fp(Em *e, int sz, int vt, int rn, uint32_t off) { em(e, (sz << 30) | 0x3D000000u | ((off >> sz) << 10) | (rn << 5) | vt); }
static inline void a_ldur_fp(Em *e, int szlog /*0 B,1 H,2 S,3 D,4 Q*/, int vt, int rn, int off) {
    if (szlog == 4) em(e, 0x3CC00000u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | vt);
    else em(e, (szlog << 30) | 0x3C400000u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | vt);
}
static inline void a_stur_fp(Em *e, int szlog, int vt, int rn, int off) {
    if (szlog == 4) em(e, 0x3C800000u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | vt);
    else em(e, (szlog << 30) | 0x3C000000u | (((uint32_t)off & 0x1ffu) << 12) | (rn << 5) | vt);
}
static inline void a_ldp_q(Em *e, int vt, int vt2, int rn, int off) { em(e, 0xAD400000u | ((((uint32_t)(off >> 4)) & 0x7f) << 15) | (vt2 << 10) | (rn << 5) | vt); }
static inline void a_stp_q(Em *e, int vt, int vt2, int rn, int off) { em(e, 0xAD000000u | ((((uint32_t)(off >> 4)) & 0x7f) << 15) | (vt2 << 10) | (rn << 5) | vt); }
static inline void a_mov_v(Em *e, int vd, int vn) { em(e, 0x4EA01C00u | (vn << 16) | (vn << 5) | vd); }   /* orr vd.16b, vn.16b, vn.16b */

/* ---- NEON / scalar FP (v = vector register number) ----
 * Arrangement size codes for the integer vector ops: 0 = 8b/16b, 1 = 4h/8h, 2 = 2s/4s, 3 = 2d. Q = 1 for the 128-bit forms. */
#define VQ(q) ((uint32_t)(q) << 30)
static inline void n_3same(Em *e, int q, int u, int size, int opc, int vd, int vn, int vm) { em(e, 0x0E200400u | VQ(q) | ((uint32_t)u << 29) | (size << 22) | (opc << 11) | (vm << 16) | (vn << 5) | vd); }
enum { N_ADD = 0x10, N_CMEQ = 0x11, N_CMGT = 0x06, N_CMGE = 0x07, N_MUL = 0x13, N_SQADD = 0x01, N_SQSUB = 0x05, N_SMAX = 0x0C, N_SMIN = 0x0D,
       N_URHADD = 0x02, N_USHL = 0x08, N_ADDP = 0x17 };
static inline void n_add(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_ADD, vd, vn, vm); }
static inline void n_sub(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_ADD, vd, vn, vm); }
static inline void n_cmeq(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_CMEQ, vd, vn, vm); }
static inline void n_cmgt(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_CMGT, vd, vn, vm); }
static inline void n_mul(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_MUL, vd, vn, vm); }
static inline void n_sqadd(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_SQADD, vd, vn, vm); }
static inline void n_uqadd(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_SQADD, vd, vn, vm); }
static inline void n_sqsub(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_SQSUB, vd, vn, vm); }
static inline void n_uqsub(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_SQSUB, vd, vn, vm); }
static inline void n_smax(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_SMAX, vd, vn, vm); }
static inline void n_smin(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_SMIN, vd, vn, vm); }
static inline void n_umax(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_SMAX, vd, vn, vm); }
static inline void n_umin(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_SMIN, vd, vn, vm); }
static inline void n_urhadd(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_URHADD, vd, vn, vm); }
static inline void n_ushl(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, N_USHL, vd, vn, vm); }
static inline void n_sshl(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_USHL, vd, vn, vm); }
static inline void n_addp(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 0, sz, N_ADDP, vd, vn, vm); }
static inline void n_and(Em *e, int vd, int vn, int vm) { n_3same(e, 1, 0, 0, 0x03, vd, vn, vm); }
static inline void n_bic(Em *e, int vd, int vn, int vm) { n_3same(e, 1, 0, 1, 0x03, vd, vn, vm); }
static inline void n_orr(Em *e, int vd, int vn, int vm) { n_3same(e, 1, 0, 2, 0x03, vd, vn, vm); }
static inline void n_eor(Em *e, int vd, int vn, int vm) { n_3same(e, 1, 1, 0, 0x03, vd, vn, vm); }
static inline void n_bsl(Em *e, int vd, int vn, int vm) { n_3same(e, 1, 1, 1, 0x03, vd, vn, vm); }
/* permutes */
static inline void n_perm(Em *e, uint32_t base, int sz, int vd, int vn, int vm) { em(e, base | VQ(1) | (sz << 22) | (vm << 16) | (vn << 5) | vd); }
static inline void n_uzp1(Em *e, int sz, int vd, int vn, int vm) { n_perm(e, 0x0E001800u, sz, vd, vn, vm); }
static inline void n_uzp2(Em *e, int sz, int vd, int vn, int vm) { n_perm(e, 0x0E005800u, sz, vd, vn, vm); }
static inline void n_zip1(Em *e, int sz, int vd, int vn, int vm) { n_perm(e, 0x0E003800u, sz, vd, vn, vm); }
static inline void n_zip2(Em *e, int sz, int vd, int vn, int vm) { n_perm(e, 0x0E007800u, sz, vd, vn, vm); }
/* FP vector three-same: dbl = 0 (4s) / 1 (2d) */
static inline void n_f3(Em *e, uint32_t base, int dbl, int vd, int vn, int vm) { em(e, base | VQ(1) | ((uint32_t)dbl << 22) | (vm << 16) | (vn << 5) | vd); }
static inline void n_fadd(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x0E20D400u, d, vd, vn, vm); }
static inline void n_fsub(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x0EA0D400u, d, vd, vn, vm); }
static inline void n_fmul(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x2E20DC00u, d, vd, vn, vm); }
static inline void n_fdiv(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x2E20FC00u, d, vd, vn, vm); }
static inline void n_fcmeq(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x0E20E400u, d, vd, vn, vm); }
static inline void n_fcmge(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x2E20E400u, d, vd, vn, vm); }
static inline void n_fcmgt(Em *e, int d, int vd, int vn, int vm) { n_f3(e, 0x2EA0E400u, d, vd, vn, vm); }
/* two-register misc */
static inline void n_2misc(Em *e, uint32_t base, int vd, int vn) { em(e, base | (vn << 5) | vd); }
static inline void n_not(Em *e, int vd, int vn) { n_2misc(e, 0x6E205800u, vd, vn); }
static inline void n_fsqrt(Em *e, int d, int vd, int vn) { n_2misc(e, 0x6EA1F800u | ((uint32_t)d << 22), vd, vn); }
static inline void n_scvtf(Em *e, int d, int vd, int vn) { n_2misc(e, 0x4E21D800u | ((uint32_t)d << 22), vd, vn); }
static inline void n_fcvtzs(Em *e, int d, int vd, int vn) { n_2misc(e, 0x4EA1B800u | ((uint32_t)d << 22), vd, vn); }
static inline void n_frinti(Em *e, int d, int vd, int vn) { n_2misc(e, 0x6EA19800u | ((uint32_t)d << 22), vd, vn); }
static inline void n_fcvtl(Em *e, int vd, int vn) { n_2misc(e, 0x0E617800u, vd, vn); }          /* 2d <- 2s */
static inline void n_fcvtn(Em *e, int vd, int vn) { n_2misc(e, 0x0E616800u, vd, vn); }          /* 2s <- 2d, upper half cleared */
static inline void n_xtn(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x0E212800u | (sz << 22), vd, vn); }
static inline void n_xtn2(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x4E212800u | (sz << 22), vd, vn); }
static inline void n_sqxtn(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x0E214800u | (sz << 22), vd, vn); }
static inline void n_sqxtn2(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x4E214800u | (sz << 22), vd, vn); }
static inline void n_sqxtun(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x2E212800u | (sz << 22), vd, vn); }
static inline void n_sqxtun2(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x6E212800u | (sz << 22), vd, vn); }
static inline void n_uaddlp(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x6E202800u | (sz << 22), vd, vn); }
static inline void n_uabd(Em *e, int sz, int vd, int vn, int vm) { n_3same(e, 1, 1, sz, 0x0E, vd, vn, vm); }
static inline void n_cmlt0(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x4E20A800u | (sz << 22), vd, vn); }
static inline void n_abs(Em *e, int sz, int vd, int vn) { n_2misc(e, 0x4E20B800u | (sz << 22), vd, vn); }
static inline void n_movi_80000000(Em *e, int vd) { em(e, 0x4F046400u | vd); }                                    /* movi vd.4s, #0x80, lsl #24 */
static inline void n_addv_h(Em *e, int vd, int vn) { em(e, 0x4E71B800u | (vn << 5) | vd); }                      /* addv hd, vn.8h */
/* multiplies, long */
static inline void n_umull(Em *e, int sz, int vd, int vn, int vm) { em(e, 0x2E20C000u | (sz << 22) | (vm << 16) | (vn << 5) | vd); }
static inline void n_smull(Em *e, int sz, int vd, int vn, int vm) { em(e, 0x0E20C000u | (sz << 22) | (vm << 16) | (vn << 5) | vd); }
static inline void n_smull2(Em *e, int sz, int vd, int vn, int vm) { em(e, 0x4E20C000u | (sz << 22) | (vm << 16) | (vn << 5) | vd); }
static inline void n_umull2(Em *e, int sz, int vd, int vn, int vm) { em(e, 0x6E20C000u | (sz << 22) | (vm << 16) | (vn << 5) | vd); }
/* shifts by immediate. esize bits: 8/16/32/64 -> sz 0..3 */
static inline void n_shl_i(Em *e, int sz, int vd, int vn, int sh) { em(e, 0x4F005400u | ((((8 << sz) + sh) & 0x7f) << 16) | (vn << 5) | vd); }
static inline void n_ushr_i(Em *e, int sz, int vd, int vn, int sh) { em(e, 0x6F000400u | ((((16 << sz) - sh) & 0x7f) << 16) | (vn << 5) | vd); }
static inline void n_sshr_i(Em *e, int sz, int vd, int vn, int sh) { em(e, 0x4F000400u | ((((16 << sz) - sh) & 0x7f) << 16) | (vn << 5) | vd); }
static inline void n_usra_i(Em *e, int sz, int vd, int vn, int sh) { em(e, 0x6F001400u | ((((16 << sz) - sh) & 0x7f) << 16) | (vn << 5) | vd); }
static inline void n_sshll(Em *e, int sz, int vd, int vn) { em(e, 0x0F00A400u | ((8 << sz) << 16) | (vn << 5) | vd); }   /* sshll vd.2d, vn.2s, #0 for sz=2 */
/* element moves. sz 0..3 = b h s d, idx = lane */
static inline int n_imm5(int sz, int idx) { return (idx << (sz + 1)) | (1 << sz); }
static inline void n_dup_elem(Em *e, int sz, int vd, int vn, int idx) { em(e, 0x4E000400u | (n_imm5(sz, idx) << 16) | (vn << 5) | vd); }
static inline void n_dup_gen(Em *e, int sz, int vd, int rn) { em(e, 0x4E000C00u | (n_imm5(sz, 0) << 16) | (rn << 5) | vd); }
static inline void n_ins_elem(Em *e, int sz, int vd, int didx, int vn, int sidx) { em(e, 0x6E000400u | (n_imm5(sz, didx) << 16) | ((sidx << sz) << 11) | (vn << 5) | vd); }
static inline void n_ins_gen(Em *e, int sz, int vd, int idx, int rn) { em(e, 0x4E001C00u | (n_imm5(sz, idx) << 16) | (rn << 5) | vd); }
static inline void n_umov(Em *e, int sz, int rd, int vn, int idx) { em(e, 0x0E003C00u | (sz == 3 ? VQ(1) : 0) | (n_imm5(sz, idx) << 16) | (vn << 5) | rd); }
static inline void n_ext(Em *e, int vd, int vn, int vm, int imm) { em(e, 0x6E000000u | (vm << 16) | (imm << 11) | (vn << 5) | vd); }
static inline void n_tbl1(Em *e, int vd, int vn, int vm) { em(e, 0x4E000000u | (vm << 16) | (vn << 5) | vd); }
static inline void n_tbl2(Em *e, int vd, int vn, int vm) { em(e, 0x4E002000u | (vm << 16) | (vn << 5) | vd); }       /* table = vn, vn+1 */
static inline void n_movi_16b(Em *e, int vd, int imm8) { em(e, 0x4F00E400u | ((imm8 >> 5) << 16) | ((imm8 & 31) << 5) | vd); }
static inline void n_movi_zero(Em *e, int vd) { em(e, 0x6F00E400u | vd); }                                           /* movi vd.2d, #0 */
/* scalar FP, type 0 = single, 1 = double */
static inline void f_arith(Em *e, uint32_t base, int ty, int fd, int fn, int fm) { em(e, base | ((uint32_t)ty << 22) | (fm << 16) | (fn << 5) | fd); }
static inline void f_add(Em *e, int ty, int fd, int fn, int fm) { f_arith(e, 0x1E202800u, ty, fd, fn, fm); }
static inline void f_sub(Em *e, int ty, int fd, int fn, int fm) { f_arith(e, 0x1E203800u, ty, fd, fn, fm); }
static inline void f_mul(Em *e, int ty, int fd, int fn, int fm) { f_arith(e, 0x1E200800u, ty, fd, fn, fm); }
static inline void f_div(Em *e, int ty, int fd, int fn, int fm) { f_arith(e, 0x1E201800u, ty, fd, fn, fm); }
static inline void f_sqrt(Em *e, int ty, int fd, int fn) { f_arith(e, 0x1E21C000u, ty, fd, fn, 0); }
static inline void f_cmp(Em *e, int ty, int fn, int fm) { em(e, 0x1E202000u | ((uint32_t)ty << 22) | (fm << 16) | (fn << 5)); }
static inline void f_csel(Em *e, int ty, int fd, int fn, int fm, int cond) { em(e, 0x1E200C00u | ((uint32_t)ty << 22) | (fm << 16) | (cond << 12) | (fn << 5) | fd); }
static inline void f_cvt_s2d(Em *e, int fd, int fn) { em(e, 0x1E22C000u | (fn << 5) | fd); }
static inline void f_cvt_d2s(Em *e, int fd, int fn) { em(e, 0x1E624000u | (fn << 5) | fd); }
static inline void f_frinti(Em *e, int ty, int fd, int fn) { em(e, 0x1E27C000u | ((uint32_t)ty << 22) | (fn << 5) | fd); }
static inline void f_scvtf(Em *e, int ty, int sf, int fd, int rn) { em(e, 0x1E220000u | ((uint32_t)sf << 31) | ((uint32_t)ty << 22) | (rn << 5) | fd); }
static inline void f_fcvtzs(Em *e, int ty, int sf, int rd, int fn) { em(e, 0x1E380000u | ((uint32_t)sf << 31) | ((uint32_t)ty << 22) | (fn << 5) | rd); }
static inline void f_fmov_to_gp(Em *e, int ty, int rd, int fn) { em(e, ty ? 0x9E660000u | (fn << 5) | rd : 0x1E260000u | (fn << 5) | rd); }
static inline void f_fmov_from_gp(Em *e, int ty, int fd, int rn) { em(e, ty ? 0x9E670000u | (rn << 5) | fd : 0x1E270000u | (rn << 5) | fd); }
static inline void f_fmov(Em *e, int ty, int fd, int fn) { em(e, 0x1E204000u | ((uint32_t)ty << 22) | (fn << 5) | fd); }   /* zeroes the rest of the vector */
static inline void a_literal_q(Em *e, int vt, int words) { em(e, 0x9C000000u | ((uint32_t)words << 5) | vt); }               /* ldr qvt, pc + words*4 */

#endif
