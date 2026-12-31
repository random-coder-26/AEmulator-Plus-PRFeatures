/* Differential-test runner (AArch64). Reads vectors, runs each through x86jit, writes the final state.
 * vector: u32 mode, u32 codelen, u32 datalen, u32 flags, u64 regs[16], u64 rip, u32 eflags, u32 pad, u8 xmm[16][16], code[], data[]
 * result: u64 regs[16], u64 rip, u32 eflags, u32 reason, u64 faultaddr, u8 xmm[16][16], data[] */
#define _GNU_SOURCE
#include "../x86jit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <ucontext.h>
#include <sys/mman.h>

#define CODE 0x10000000ull
#define DATA 0x20000000ull
#define DSIZE 0x10000

static XJit *cur;
static sigjmp_buf jb;
static X86State st;
static int faulted; static uint64_t fpc, faddr; static int ffk; static uint32_t fnzcv; static uint64_t fregs[31];

static void segv(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    X86FaultInfo fi;
    faulted = 1; faddr = (uint64_t)si->si_addr;
    uint64_t hostpc = uc->uc_mcontext.pc;
    if (!x86jit_fault_info(cur, (void *)hostpc, &fi)) { faulted = 2; fpc = hostpc; }
    else { fpc = fi.pc; ffk = fi.fk; }
    for (int i = 0; i < 31; i++) fregs[i] = uc->uc_mcontext.regs[i];
    fnzcv = (uint32_t)uc->uc_mcontext.pstate & 0xf0000000u;
    siglongjmp(jb, 1);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
    int hold_parallel = argc > 3 && atoi(argv[3]);
    if (!f || !o) return 2;
    uint8_t *code = mmap((void *)CODE, 0x10000, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    uint8_t *data = mmap((void *)DATA, DSIZE, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (code == MAP_FAILED || data == MAP_FAILED) { perror("mmap"); return 3; }
    XJit *j32 = x86jit_new(16 << 20, 0), *j64 = x86jit_new(16 << 20, 1);
    if (getenv("FAST_FLAGS")) { x86jit_set_precise_flags(j32, 0); x86jit_set_precise_flags(j64, 0); }
    x86jit_set_parallel(j32, hold_parallel); x86jit_set_parallel(j64, hold_parallel);
    struct sigaction sa = { 0 }; sa.sa_sigaction = segv; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    uint32_t hdr[4];
    while (fread(hdr, 4, 4, f) == 4) {
        uint32_t mode = hdr[0], clen = hdr[1], dlen = hdr[2];
        uint64_t regs[16], rip; uint32_t efl, pad; uint8_t xmm[16][16];
        fread(regs, 8, 16, f); fread(&rip, 8, 1, f); fread(&efl, 4, 1, f); fread(&pad, 4, 1, f); fread(xmm, 16, 16, f);
        uint8_t *cb = malloc(clen), *db = malloc(dlen);
        fread(cb, 1, clen, f); fread(db, 1, dlen, f);
        memset(code, 0, 0x10000); memcpy(code, cb, clen);
        memset(data, 0, DSIZE); memcpy(data + 0x6000, db, dlen);
        XJit *j = mode == 64 ? j64 : j32; cur = j;
        x86jit_flush(j);
        memset(&st, 0, sizeof st);
        memcpy(st.r, regs, sizeof regs); st.rip = rip; x86_set_eflags(&st, efl);
        memcpy(st.xmm, xmm, sizeof xmm); st.mxcsr = 0x1f80;
        faulted = 0;
        int reason = 0;
        if (!sigsetjmp(jb, 1)) { reason = x86jit_run(j, &st); }
        else reason = 100 + faulted;
        uint64_t out_regs[16], orip, faddr_out = 0; uint32_t oefl;
        if (faulted) {
            memcpy(out_regs, fregs, 16 * 8);                  /* x0..x15 are the guest registers */
            orip = fpc; faddr_out = faddr;
            st.nzcv = x86_fault_nzcv(fnzcv, ffk);
            oefl = x86_get_eflags(&st);
        } else { memcpy(out_regs, st.r, sizeof out_regs); orip = st.rip; oefl = x86_get_eflags(&st); }
        uint32_t rs = reason; uint8_t zero[16][16] = { 0 };
        fwrite(out_regs, 8, 16, o); fwrite(&orip, 8, 1, o); fwrite(&oefl, 4, 1, o); fwrite(&rs, 4, 1, o);
        fwrite(&faddr_out, 8, 1, o); fwrite(faulted ? zero : st.xmm, 16, 16, o); fwrite(data + 0x6000, 1, dlen, o);
        free(cb); free(db);
    }
    fclose(o);
    return 0;
}
