#include <stdio.h>
#include "../a64x.h"
static uint32_t buf[16];
#define P(lbl, expr) do { Em e = { buf }; expr; for (uint32_t *q = buf; q < e.p; q++) printf("%s %08x\n", lbl, *q); } while (0)
int main(void) {
    P("add_4s", n_add(&e, 2, 17, 18, 19)); P("sub_8h", n_sub(&e, 1, 17, 18, 19)); P("cmeq_16b", n_cmeq(&e, 0, 17, 18, 19)); P("cmgt_2d", n_cmgt(&e, 3, 17, 18, 19));
    P("mul_8h", n_mul(&e, 1, 17, 18, 19)); P("uqadd_16b", n_uqadd(&e, 0, 17, 18, 19)); P("sqsub_8h", n_sqsub(&e, 1, 17, 18, 19)); P("umax_16b", n_umax(&e, 0, 17, 18, 19));
    P("smin_8h", n_smin(&e, 1, 17, 18, 19)); P("urhadd", n_urhadd(&e, 0, 17, 18, 19)); P("ushl_4s", n_ushl(&e, 2, 17, 18, 19)); P("sshl_8h", n_sshl(&e, 1, 17, 18, 19)); P("addp_4s", n_addp(&e, 2, 17, 18, 19));
    P("and", n_and(&e, 17, 18, 19)); P("bic", n_bic(&e, 17, 18, 19)); P("orr", n_orr(&e, 17, 18, 19)); P("eor", n_eor(&e, 17, 18, 19)); P("bsl", n_bsl(&e, 17, 18, 19));
    P("uzp1_8h", n_uzp1(&e, 1, 17, 18, 19)); P("uzp2_8h", n_uzp2(&e, 1, 17, 18, 19)); P("zip1_16b", n_zip1(&e, 0, 17, 18, 19)); P("zip2_2d", n_zip2(&e, 3, 17, 18, 19));
    P("fadd_4s", n_fadd(&e, 0, 17, 18, 19)); P("fadd_2d", n_fadd(&e, 1, 17, 18, 19)); P("fsub_4s", n_fsub(&e, 0, 17, 18, 19)); P("fmul_2d", n_fmul(&e, 1, 17, 18, 19)); P("fdiv_4s", n_fdiv(&e, 0, 17, 18, 19));
    P("fcmeq_4s", n_fcmeq(&e, 0, 17, 18, 19)); P("fcmge_2d", n_fcmge(&e, 1, 17, 18, 19)); P("fcmgt_4s", n_fcmgt(&e, 0, 17, 18, 19));
    P("not", n_not(&e, 17, 18)); P("fsqrt_4s", n_fsqrt(&e, 0, 17, 18)); P("fsqrt_2d", n_fsqrt(&e, 1, 17, 18)); P("scvtf_4s", n_scvtf(&e, 0, 17, 18)); P("scvtf_2d", n_scvtf(&e, 1, 17, 18));
    P("fcvtzs_4s", n_fcvtzs(&e, 0, 17, 18)); P("fcvtzs_2d", n_fcvtzs(&e, 1, 17, 18)); P("frinti_4s", n_frinti(&e, 0, 17, 18)); P("fcvtl", n_fcvtl(&e, 17, 18)); P("fcvtn", n_fcvtn(&e, 17, 18));
    P("xtn_2s", n_xtn(&e, 2, 17, 18)); P("xtn2_8h", n_xtn2(&e, 1, 17, 18)); P("sqxtn_8b", n_sqxtn(&e, 0, 17, 18)); P("sqxtn2_8h", n_sqxtn2(&e, 1, 17, 18)); P("sqxtun_8b", n_sqxtun(&e, 0, 17, 18)); P("sqxtun2_4s", n_sqxtun2(&e, 2, 17, 18));
    P("uaddlp_8h", n_uaddlp(&e, 0, 17, 18)); P("uabd", n_uabd(&e, 0, 17, 18, 19)); P("cmlt0_16b", n_cmlt0(&e, 0, 17, 18));
    P("umull_2d", n_umull(&e, 2, 17, 18, 19)); P("smull_4s", n_smull(&e, 1, 17, 18, 19)); P("smull2_4s", n_smull2(&e, 1, 17, 18, 19)); P("umull2_8h", n_umull2(&e, 0, 17, 18, 19));
    P("shl_4s_5", n_shl_i(&e, 2, 17, 18, 5)); P("shl_2d_9", n_shl_i(&e, 3, 17, 18, 9)); P("ushr_8h_3", n_ushr_i(&e, 1, 17, 18, 3)); P("ushr_4s_31", n_ushr_i(&e, 2, 17, 18, 31)); P("sshr_16b_2", n_sshr_i(&e, 0, 17, 18, 2)); P("usra_2d_28", n_usra_i(&e, 3, 17, 18, 28));
    P("sshll", n_sshll(&e, 2, 17, 18));
    P("dup_s1", n_dup_elem(&e, 2, 17, 18, 1)); P("dup_d1", n_dup_elem(&e, 3, 17, 18, 1)); P("dup_gen_b", n_dup_gen(&e, 0, 17, 5)); P("ins_d", n_ins_elem(&e, 3, 17, 1, 18, 0)); P("ins_s", n_ins_elem(&e, 2, 17, 0, 18, 2)); P("ins_gen_h", n_ins_gen(&e, 1, 17, 3, 5));
    P("umov_h", n_umov(&e, 1, 5, 17, 2)); P("umov_d", n_umov(&e, 3, 5, 17, 1)); P("umov_s", n_umov(&e, 2, 5, 17, 3)); P("umov_b", n_umov(&e, 0, 5, 17, 15));
    P("ext_5", n_ext(&e, 17, 18, 19, 5)); P("tbl1", n_tbl1(&e, 17, 18, 19)); P("tbl2", n_tbl2(&e, 17, 0, 19)); P("movi_16b_8f", n_movi_16b(&e, 17, 0x8f)); P("movi_zero", n_movi_zero(&e, 17));
    P("fadd_s", f_add(&e, 0, 17, 18, 19)); P("fsub_d", f_sub(&e, 1, 17, 18, 19)); P("fmul_s", f_mul(&e, 0, 17, 18, 19)); P("fdiv_d", f_div(&e, 1, 17, 18, 19)); P("fsqrt_d", f_sqrt(&e, 1, 17, 18));
    P("fcmp_s", f_cmp(&e, 0, 17, 18)); P("fcmp_d", f_cmp(&e, 1, 17, 18)); P("fcsel_d", f_csel(&e, 1, 0, 17, 18, C_MI)); P("fcvt_s2d", f_cvt_s2d(&e, 0, 17)); P("fcvt_d2s", f_cvt_d2s(&e, 0, 17)); P("frinti_d", f_frinti(&e, 1, 0, 17));
    P("scvtf_s_w", f_scvtf(&e, 0, 0, 0, 5)); P("scvtf_d_x", f_scvtf(&e, 1, 1, 0, 5)); P("scvtf_d_w", f_scvtf(&e, 1, 0, 0, 5)); P("scvtf_s_x", f_scvtf(&e, 0, 1, 0, 5));
    P("fcvtzs_w_s", f_fcvtzs(&e, 0, 0, 16, 17)); P("fcvtzs_x_d", f_fcvtzs(&e, 1, 1, 16, 17)); P("fcvtzs_w_d", f_fcvtzs(&e, 1, 0, 16, 17)); P("fcvtzs_x_s", f_fcvtzs(&e, 0, 1, 16, 17));
    P("fmov_w_s", f_fmov_to_gp(&e, 0, 5, 17)); P("fmov_x_d", f_fmov_to_gp(&e, 1, 5, 17)); P("fmov_s_w", f_fmov_from_gp(&e, 0, 17, 5)); P("fmov_d_x", f_fmov_from_gp(&e, 1, 17, 5));
    P("fmov_d_d", f_fmov(&e, 1, 17, 18)); P("fmov_s_s", f_fmov(&e, 0, 17, 18)); P("lit_q", a_literal_q(&e, 0, 2));
    return 0;
}
