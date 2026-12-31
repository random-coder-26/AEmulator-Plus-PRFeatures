#include <stdio.h>
#include <stdlib.h>
#include "../a64x.h"
/* prints "label hexword" lines; python/capstone checks them */
static uint32_t buf[64];
#define P(lbl, expr) do { Em e = { buf }; expr; for (uint32_t *q = buf; q < e.p; q++) printf("%s %08x\n", lbl, *q); } while (0)
int main(int argc, char **argv) {
    if (argc > 1) {                       /* bitmask immediates: print value + word for random values */
        srand(atoi(argv[1]));
        for (int i = 0; i < 6000; i++) {
            int sf = rand() & 1;
            uint64_t v = ((uint64_t)rand() << 40) ^ ((uint64_t)rand() << 20) ^ rand();
            switch (rand() % 5) {            /* bias to encodable shapes */
            case 0: { int n = 1 + rand() % 63, r = rand() % 64; uint64_t m = (n == 64 ? ~0ull : (1ull << n) - 1); v = (m << r) | (m >> (64 - r)); break; }
            case 1: { int sz = 1 << (1 + rand() % 5); int n = 1 + rand() % (sz - 1); uint64_t m = (1ull << n) - 1, el = m << (rand() % sz); el &= (sz == 64 ? ~0ull : (1ull << sz) - 1); v = 0; for (int k = 0; k < 64; k += sz) v |= el << k; break; }
            default: break;
            }
            if (!sf) v &= 0xffffffffu;
            uint32_t f;
            if (!a_bitmask(sf, v, &f)) { printf("NOENC %d %llx\n", sf, (unsigned long long)v); continue; }
            Em e = { buf }; a_and_i(&e, sf, 1, 2, f);
            printf("IMM %d %llx %08x\n", sf, (unsigned long long)v, buf[0]);
        }
        return 0;
    }
    P("movz64", a_movz(&e, 1, 3, 0x1234, 2));
    P("movk32", a_movk(&e, 0, 3, 0xbeef, 1));
    P("mov_imm64", a_mov_imm(&e, 1, 4, 0x0000123456789abcull));
    P("mov_imm_neg", a_mov_imm(&e, 1, 4, 0xffffffffffff1234ull));
    P("mov_imm32", a_mov_imm(&e, 0, 4, 0xdeadbeefu));
    P("mov", a_mov(&e, 1, 5, 6));
    P("add64", a_add(&e, 1, 1, 2, 3, SH_LSL, 0, 0));
    P("adds32lsl", a_add(&e, 0, 1, 2, 3, SH_LSL, 2, 1));
    P("sub64s", a_sub(&e, 1, 1, 2, 3, SH_LSR, 5, 1));
    P("addi", a_add_i(&e, 1, 7, 8, 0x123, 0, 0));
    P("subi_s", a_sub_i(&e, 0, 7, 8, 0x45, 1, 1));
    P("addext_uxtw", a_add_ext(&e, 1, 9, 10, 11, 2, 2));
    P("adcs", a_adc(&e, 1, 1, 2, 3, 1));
    P("sbc32", a_sbc(&e, 0, 1, 2, 3, 0));
    P("cmp", a_cmp(&e, 1, 12, 13));
    P("neg", a_neg(&e, 0, 1, 2, 1));
    P("and", a_and(&e, 1, 1, 2, 3, SH_ASR, 7));
    P("bic", a_bic(&e, 0, 1, 2, 3, 0, 0));
    P("orn", a_orn(&e, 1, 1, 2, 3, 0, 0));
    P("eon", a_eon(&e, 1, 1, 2, 3, 0, 0));
    P("ands", a_ands(&e, 0, 1, 2, 3, 0, 0));
    P("tst", a_tst(&e, 1, 2, 3));
    P("lslv", a_lslv(&e, 1, 1, 2, 3));
    P("lsrv32", a_lsrv(&e, 0, 1, 2, 3));
    P("asrv", a_asrv(&e, 1, 1, 2, 3));
    P("rorv", a_rorv(&e, 0, 1, 2, 3));
    P("lsl_i64", a_lsl_i(&e, 1, 1, 2, 5));
    P("lsl_i32", a_lsl_i(&e, 0, 1, 2, 24));
    P("lsr_i64", a_lsr_i(&e, 1, 1, 2, 60));
    P("asr_i32", a_asr_i(&e, 0, 1, 2, 3));
    P("ror_i64", a_ror_i(&e, 1, 1, 2, 9));
    P("ubfx64", a_ubfx(&e, 1, 1, 2, 8, 8));
    P("sbfx32", a_sbfx(&e, 0, 1, 2, 4, 12));
    P("bfi64", a_bfi(&e, 1, 1, 2, 8, 8));
    P("bfi32", a_bfi(&e, 0, 1, 2, 16, 16));
    P("bfxil", a_bfxil(&e, 1, 1, 2, 8, 8));
    P("uxtb", a_uxtb(&e, 1, 2));
    P("sxtb64", a_sxtb(&e, 1, 1, 2));
    P("sxth32", a_sxth(&e, 0, 1, 2));
    P("sxtw", a_sxtw(&e, 1, 2));
    P("csel", a_csel(&e, 1, 1, 2, 3, C_LT));
    P("cset", a_cset(&e, 0, 1, C_EQ));
    P("csinv", a_csinv(&e, 1, 1, 2, 3, C_NE));
    P("ccmp_i", a_ccmp_i(&e, 1, 2, 5, 4, C_NE));
    P("ccmp", a_ccmp(&e, 0, 2, 3, 0, C_EQ));
    P("madd", a_madd(&e, 1, 1, 2, 3, 4));
    P("msub32", a_msub(&e, 0, 1, 2, 3, 4));
    P("umulh", a_umulh(&e, 1, 2, 3));
    P("smulh", a_smulh(&e, 1, 2, 3));
    P("umull", a_umull(&e, 1, 2, 3));
    P("smull", a_smull(&e, 1, 2, 3));
    P("udiv64", a_udiv(&e, 1, 1, 2, 3));
    P("sdiv32", a_sdiv(&e, 0, 1, 2, 3));
    P("clz", a_clz(&e, 1, 1, 2));
    P("rbit32", a_rbit(&e, 0, 1, 2));
    P("rev64", a_rev(&e, 1, 1, 2));
    P("rev32", a_rev(&e, 0, 1, 2));
    P("rev16", a_rev16(&e, 0, 1, 2));
    P("mrs_nzcv", a_mrs_nzcv(&e, 5));
    P("msr_nzcv", a_msr_nzcv(&e, 5));
    P("mrs_cntvct", a_mrs_cntvct(&e, 5));
    P("dmb_ish", a_dmb_ish(&e));
    P("dmb_ishld", a_dmb_ishld(&e));
    P("tbz", a_tbz(&e, 3, 40, 4));
    P("tbnz", a_tbnz(&e, 3, 5, 4));
    P("cbz64", a_cbz(&e, 1, 3, 4));
    P("cbnz32", a_cbnz(&e, 0, 3, 4));
    P("bcond", a_bcond(&e, C_LT, 3));
    P("ldrb", a_ldr_u(&e, SZ_B, 1, 2, 5));
    P("ldrh", a_ldr_u(&e, SZ_H, 1, 2, 6));
    P("ldrw", a_ldr_u(&e, SZ_W, 1, 2, 8));
    P("ldrx", a_ldr_u(&e, SZ_X, 1, 2, 16));
    P("strx", a_str_u(&e, SZ_X, 1, 2, 24));
    P("ldrsb_x", a_ldrs_u(&e, SZ_B, 1, 1, 2, 3));
    P("ldrsb_w", a_ldrs_u(&e, SZ_B, 0, 1, 2, 3));
    P("ldrsh_x", a_ldrs_u(&e, SZ_H, 1, 1, 2, 4));
    P("ldrsw", a_ldrs_u(&e, SZ_W, 1, 1, 2, 8));
    P("ldur", a_ldur(&e, SZ_X, 1, 2, -8));
    P("stur", a_stur(&e, SZ_W, 1, 2, -4));
    P("ldursb", a_ldurs(&e, SZ_B, 1, 1, 2, -1));
    P("ldr_pre", a_ldr_pre(&e, SZ_X, 1, 2, -8));
    P("str_pre", a_str_pre(&e, SZ_W, 1, 2, -4));
    P("ldr_post", a_ldr_post(&e, SZ_X, 1, 2, 8));
    P("str_post", a_str_post(&e, SZ_H, 1, 2, 2));
    P("ldr_r_lsl", a_ldr_r(&e, SZ_W, 1, 2, 3, 3, 1));
    P("ldr_r_uxtw", a_ldr_r(&e, SZ_X, 1, 2, 3, 2, 0));
    P("str_r_x", a_str_r(&e, SZ_B, 1, 2, 3, 3, 0));
    P("stp_x", a_stp_x(&e, 1, 2, 3, 16));
    P("ldp_x", a_ldp_x(&e, 1, 2, 3, -16));
    P("stp_pre", a_stp_x_pre(&e, 29, 30, 31, -112));
    P("ldp_post", a_ldp_x_post(&e, 29, 30, 31, 112));
    P("ldxr", a_ldxr(&e, SZ_X, 1, 2));
    P("stxr", a_stxr(&e, SZ_W, 4, 1, 2));
    P("ldaxr_b", a_ldaxr(&e, SZ_B, 1, 2));
    P("stlxr_h", a_stlxr(&e, SZ_H, 4, 1, 2));
    P("ldar", a_ldar(&e, SZ_W, 1, 2));
    P("stlr", a_stlr(&e, SZ_X, 1, 2));
    P("ldr_q", a_ldr_q(&e, 17, 28, 32));
    P("str_q", a_str_q(&e, 17, 28, 48));
    P("ldr_d", a_ldr_fp(&e, 3, 17, 28, 8));
    P("str_s", a_str_fp(&e, 2, 17, 28, 4));
    P("ldur_q", a_ldur_fp(&e, 4, 17, 2, -16));
    P("stur_d", a_stur_fp(&e, 3, 17, 2, -8));
    P("ldp_q", a_ldp_q(&e, 16, 17, 28, 64));
    P("stp_q", a_stp_q(&e, 16, 17, 28, 64));
    P("mov_v", a_mov_v(&e, 16, 17));
    return 0;
}
