// Differential test of svemu.h under qemu-user: one SVE word at a time, from a random machine state, executed
//   native  (qemu -cpu max,sve128=on): by the CPU model itself, and
//   emu     (qemu -cpu neoverse-n1, no SVE): SIGILL -> svemu.h
// and the whole state afterwards (x0-x29, sp, nzcv, Z0-31, P0-15, FFR, a window of memory) is printed as hashes. Equal lines = equal.
//   zig cc --target=aarch64-linux-musl -O1 -static -o svemu_diff svemu_diff.c
//   printf '04bf5029 1\n' | qemu-aarch64 -cpu max,sve128=on ./svemu_diff native
//   printf '04bf5029 1\n' | qemu-aarch64 -cpu neoverse-n1  ./svemu_diff emu
// Words that name x30 are not testable (it holds the state pointer of the stub).
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <setjmp.h>
#include <stddef.h>
typedef unsigned long u64; typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
#include "../isaemu.h"
#include "../svemu.h"

struct ST {
    u64 x[31]; u64 sp; u64 nzcv; u8 z[32][16]; u16 p[16]; u16 ffr; u16 pad[3];
    u64 saved_sp, sp_out, nzcv_out; u64 x_out[31]; u8 z_out[32][16]; u16 p_out[16]; u16 ffr_out; u16 pad2[3];
};
#define XS_(x) #x
#define XS(x) XS_(x)
#define O_SP 248
#define O_NZCV 256
#define O_Z 264
#define O_P 776
#define O_SAVED 816
#define O_SPOUT 824
#define O_NZCVOUT 832
#define O_XOUT 840
#define O_ZOUT 1088
#define O_POUT 1600
_Static_assert(offsetof(struct ST, sp) == O_SP && offsetof(struct ST, nzcv) == O_NZCV && offsetof(struct ST, z) == O_Z && offsetof(struct ST, p) == O_P, "in");
_Static_assert(offsetof(struct ST, saved_sp) == O_SAVED && offsetof(struct ST, sp_out) == O_SPOUT && offsetof(struct ST, nzcv_out) == O_NZCVOUT, "mid");
_Static_assert(offsetof(struct ST, x_out) == O_XOUT && offsetof(struct ST, z_out) == O_ZOUT && offsetof(struct ST, p_out) == O_POUT, "out");

#define PRE \
    "stp x29, x30, [sp, #-96]!\n stp x19, x20, [sp, #16]\n stp x21, x22, [sp, #32]\n stp x23, x24, [sp, #48]\n stp x25, x26, [sp, #64]\n stp x27, x28, [sp, #80]\n" \
    "mov x30, x0\n mov x1, sp\n str x1, [x30, #" XS(O_SAVED) "]\n ldr x1, [x30, #" XS(O_NZCV) "]\n msr nzcv, x1\n" \
    "add x1, x30, #" XS(O_Z) "\n" \
    "ldp q0, q1, [x1, #0]\n ldp q2, q3, [x1, #32]\n ldp q4, q5, [x1, #64]\n ldp q6, q7, [x1, #96]\n ldp q8, q9, [x1, #128]\n ldp q10, q11, [x1, #160]\n" \
    "ldp q12, q13, [x1, #192]\n ldp q14, q15, [x1, #224]\n ldp q16, q17, [x1, #256]\n ldp q18, q19, [x1, #288]\n ldp q20, q21, [x1, #320]\n ldp q22, q23, [x1, #352]\n" \
    "ldp q24, q25, [x1, #384]\n ldp q26, q27, [x1, #416]\n ldp q28, q29, [x1, #448]\n ldp q30, q31, [x1, #480]\n"
#define PLOAD \
    ".arch_extension sve\n add x1, x30, #" XS(O_P) "\n ldr p0, [x1, #16, mul vl]\n wrffr p0.b\n" \
    "ldr p0, [x1, #0, mul vl]\n ldr p1, [x1, #1, mul vl]\n ldr p2, [x1, #2, mul vl]\n ldr p3, [x1, #3, mul vl]\n ldr p4, [x1, #4, mul vl]\n ldr p5, [x1, #5, mul vl]\n" \
    "ldr p6, [x1, #6, mul vl]\n ldr p7, [x1, #7, mul vl]\n ldr p8, [x1, #8, mul vl]\n ldr p9, [x1, #9, mul vl]\n ldr p10, [x1, #10, mul vl]\n ldr p11, [x1, #11, mul vl]\n" \
    "ldr p12, [x1, #12, mul vl]\n ldr p13, [x1, #13, mul vl]\n ldr p14, [x1, #14, mul vl]\n ldr p15, [x1, #15, mul vl]\n"
#define XLOAD \
    "ldp x2, x3, [x30, #16]\n ldp x4, x5, [x30, #32]\n ldp x6, x7, [x30, #48]\n ldp x8, x9, [x30, #64]\n ldp x10, x11, [x30, #80]\n ldp x12, x13, [x30, #96]\n" \
    "ldp x14, x15, [x30, #112]\n ldp x16, x17, [x30, #128]\n ldp x18, x19, [x30, #144]\n ldp x20, x21, [x30, #160]\n ldp x22, x23, [x30, #176]\n ldp x24, x25, [x30, #192]\n" \
    "ldp x26, x27, [x30, #208]\n ldr x28, [x30, #224]\n ldr x29, [x30, #232]\n ldr x1, [x30, #" XS(O_SP) "]\n mov sp, x1\n ldp x0, x1, [x30, #0]\n"
#define XSAVE \
    "add x30, x30, #" XS(O_XOUT) "\n stp x0, x1, [x30, #0]\n stp x2, x3, [x30, #16]\n stp x4, x5, [x30, #32]\n stp x6, x7, [x30, #48]\n stp x8, x9, [x30, #64]\n stp x10, x11, [x30, #80]\n" \
    "stp x12, x13, [x30, #96]\n stp x14, x15, [x30, #112]\n stp x16, x17, [x30, #128]\n stp x18, x19, [x30, #144]\n stp x20, x21, [x30, #160]\n stp x22, x23, [x30, #176]\n" \
    "stp x24, x25, [x30, #192]\n stp x26, x27, [x30, #208]\n stp x28, x29, [x30, #224]\n sub x30, x30, #" XS(O_XOUT) "\n" \
    "mov x1, sp\n str x1, [x30, #" XS(O_SPOUT) "]\n mrs x1, nzcv\n str x1, [x30, #" XS(O_NZCVOUT) "]\n ldr x1, [x30, #" XS(O_SAVED) "]\n mov sp, x1\n" \
    "add x1, x30, #" XS(O_ZOUT) "\n" \
    "stp q0, q1, [x1, #0]\n stp q2, q3, [x1, #32]\n stp q4, q5, [x1, #64]\n stp q6, q7, [x1, #96]\n stp q8, q9, [x1, #128]\n stp q10, q11, [x1, #160]\n" \
    "stp q12, q13, [x1, #192]\n stp q14, q15, [x1, #224]\n stp q16, q17, [x1, #256]\n stp q18, q19, [x1, #288]\n stp q20, q21, [x1, #320]\n stp q22, q23, [x1, #352]\n" \
    "stp q24, q25, [x1, #384]\n stp q26, q27, [x1, #416]\n stp q28, q29, [x1, #448]\n stp q30, q31, [x1, #480]\n"
#define PSAVE \
    ".arch_extension sve\n add x1, x30, #" XS(O_POUT) "\n str p0, [x1, #0, mul vl]\n str p1, [x1, #1, mul vl]\n str p2, [x1, #2, mul vl]\n str p3, [x1, #3, mul vl]\n" \
    "str p4, [x1, #4, mul vl]\n str p5, [x1, #5, mul vl]\n str p6, [x1, #6, mul vl]\n str p7, [x1, #7, mul vl]\n str p8, [x1, #8, mul vl]\n str p9, [x1, #9, mul vl]\n" \
    "str p10, [x1, #10, mul vl]\n str p11, [x1, #11, mul vl]\n str p12, [x1, #12, mul vl]\n str p13, [x1, #13, mul vl]\n str p14, [x1, #14, mul vl]\n str p15, [x1, #15, mul vl]\n" \
    "rdffr p0.b\n str p0, [x1, #16, mul vl]\n"
#define POST \
    "ldp x19, x20, [sp, #16]\n ldp x21, x22, [sp, #32]\n ldp x23, x24, [sp, #48]\n ldp x25, x26, [sp, #64]\n ldp x27, x28, [sp, #80]\n ldp x29, x30, [sp], #96\n ret\n"

__asm__(".section .stubtext,\"awx\",@progbits\n.balign 16\n"
    ".global stub_native\n stub_native:\n" PRE PLOAD XLOAD ".global word_native\n word_native:\n nop\n" XSAVE PSAVE POST
    ".balign 16\n.global stub_emu\n stub_emu:\n" PRE XLOAD ".global word_emu\n word_emu:\n nop\n" XSAVE POST
    ".text\n");
extern void stub_native(struct ST *), stub_emu(struct ST *);
extern u32 word_native, word_emu;

static struct ST st;
static u8 mem[65536] __attribute__((aligned(4096)));
#define MID 32768
static int mode_native;
static sigjmp_buf jb;
static volatile int sig_seen;

static void on_ill(int sig, siginfo_t *info, void *uc) {
    (void)sig; (void)info;
    if (mode_native) { sig_seen = 4; siglongjmp(jb, 1); }
    struct { u64 fault; struct isa_regs r; u64 pstate; } *c = (void *)((char *)uc + 176);
    u32 w = *(volatile u32 *)c->r.pc;
    u8 *vr = isa_vregs(uc);
    int k = vr ? sve_emulate(&c->r, &c->pstate, vr, w) : 0;
    if (!k) { sig_seen = 4; siglongjmp(jb, 1); }
    c->r.pc += 4;
}
static void on_segv(int sig, siginfo_t *info, void *uc) { (void)sig; (void)info; (void)uc; sig_seen = 11; siglongjmp(jb, 1); }

static u64 rs;
static u64 rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static u64 fnv(const void *p, int n, u64 h) { const u8 *b = p; for (int i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211UL; } return h; }

static void setup(u32 seed) {
    rs = 0x9e3779b97f4a7c15UL ^ ((u64)seed * 0x100000001b3UL); for (int i = 0; i < 8; i++) rnd();
    for (int i = 0; i < 65536; i += 8) *(u64 *)(mem + i) = rnd();
    memset(&st, 0, sizeof st);
    for (int i = 0; i < 30; i++) {
        u64 t = rnd() % 10;
        if (t < 4) st.x[i] = (u64)(mem + MID + (long)(rnd() % 1024) - 512) & (rnd() & 1 ? ~15UL : ~0UL);
        else if (t < 8) st.x[i] = rnd() % 40;
        else if (t == 8) st.x[i] = (u64[]){ 0, 1, ~0UL, 0x7fffffffUL, 0x80000000UL, 0xffffffffUL, 0x7fffffffffffffffUL, 0x8000000000000000UL }[rnd() & 7];
        else st.x[i] = rnd();
    }
    st.sp = (u64)(mem + MID);
    st.nzcv = (rnd() & 15) << 28;
    for (int r = 0; r < 32; r++) {
        u64 t = rnd() % 6; u64 *z = (u64 *)st.z[r];
        if (t == 0) { z[0] = z[1] = 0; }
        else if (t == 1) { for (int i = 0; i < 16; i++) st.z[r][i] = (u8)(rnd() % 8); }
        else if (t == 2) { for (int i = 0; i < 4; i++) ((u32 *)st.z[r])[i] = (u32)(rnd() % 200) - 100; }
        else { z[0] = rnd(); z[1] = rnd(); }
    }
    for (int i = 0; i < 16; i++) {
        u64 t = rnd() % 6;
        st.p[i] = t == 0 ? 0xffff : t == 1 ? 0 : t == 2 ? 0x5555 : t == 3 ? 0x1111 : (u16)rnd();
    }
    st.ffr = (u16)rnd();
}

int main(int argc, char **argv) {
    mode_native = argc > 1 && !strcmp(argv[1], "native");
    static char stack[65536];
    stack_t ss = { stack, 0, sizeof stack }; sigaltstack(&ss, 0);
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_ill; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER; sigaction(SIGILL, &sa, 0);
    sa.sa_sigaction = on_segv; sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        u32 w, seed; int prn = -1, pidx = -1; if (sscanf(line, "%x %u %d %d", &w, &seed, &prn, &pidx) < 2) continue;
        setup(seed);
        if (prn >= 0 && prn < 31) st.x[prn] = (u64)(mem + MID + (long)(rnd() % 512) - 256) & (rnd() % 3 ? ~15UL : ~0UL);
        if (pidx >= 0 && pidx < 31 && pidx != prn) st.x[pidx] = rnd() % 9;
        struct sve_state *S = sve_state();
        if (!mode_native) { memcpy(S->p, st.p, 32); S->ffr = st.ffr; }
        u32 *slot = mode_native ? &word_native : &word_emu; *slot = w; __builtin___clear_cache((char *)slot, (char *)(slot + 1));
        g_sve_name = "?";
        sig_seen = 0;
        if (!sigsetjmp(jb, 1)) { if (mode_native) stub_native(&st); else stub_emu(&st); }
        if (sig_seen) { printf("%08x %u %s\n", w, seed, sig_seen == 4 ? "ILL" : "SEGV"); fflush(stdout); continue; }
        if (!mode_native) { memcpy(st.p_out, S->p, 32); st.ffr_out = S->ffr; }
        u64 hx = fnv(st.x_out, 29 * 8, 14695981039346656037UL), hz = fnv(st.z_out, 512, 14695981039346656037UL), hp = fnv(st.p_out, 32, 14695981039346656037UL);
        u64 hm = fnv(mem + MID - 8192, 16384, 14695981039346656037UL);
        printf("%08x %u OK x=%016lx z=%016lx p=%04x%016lx m=%016lx sp=%lx nz=%lx %s\n", w, seed, hx, hz, st.ffr_out, hp, hm, st.sp_out - (u64)mem, st.nzcv_out >> 28, mode_native ? "-" : g_sve_name);
        if (getenv("DUMP")) {
            printf("  x:"); for (int i = 0; i < 30; i++) printf(" %lx", st.x_out[i] >= (u64)mem && st.x_out[i] < (u64)mem + 65536 ? st.x_out[i] - (u64)mem : st.x_out[i]); printf("\n  z:");
            for (int i = 0; i < 32; i++) { printf(" "); for (int k = 15; k >= 0; k--) printf("%02x", st.z_out[i][k]); } printf("\n  p:"); for (int i = 0; i < 16; i++) printf(" %04x", st.p_out[i]); printf(" ffr %04x\n", st.ffr_out);
        }
        fflush(stdout);
    }
    return 0;
}
