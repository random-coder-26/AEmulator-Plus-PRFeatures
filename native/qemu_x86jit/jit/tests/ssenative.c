/* x86-64 host oracle for ssetest.py: same vector and result format as harness.c, executed on the real CPU. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/mman.h>
static uint64_t regs[16], rip, out[16], orip, faddr; static uint32_t efl, oefl, reason; static uint8_t xmm[16][16], oxmm[16][16];
static greg_t save[NGREG]; static struct _libc_fpstate fsave;
static const int G[16] = { REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI, REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15 };
static void h(int sig, siginfo_t *si, void *c) {
    ucontext_t *u = c; greg_t *g = u->uc_mcontext.gregs; struct _libc_fpstate *f = u->uc_mcontext.fpregs;
    if (sig == SIGUSR1) {
        memcpy(save, g, sizeof save); fsave = *f;
        for (int i = 0; i < 16; i++) g[G[i]] = regs[i];
        g[REG_RIP] = rip; g[REG_EFL] = (g[REG_EFL] & ~0xcd5ll) | (efl & 0xcd5);
        memcpy(f->_xmm, xmm, 256); f->mxcsr = 0x1f80;
        return;
    }
    for (int i = 0; i < 16; i++) out[i] = g[G[i]];
    orip = sig == SIGTRAP ? g[REG_RIP] - 1 : g[REG_RIP]; oefl = g[REG_EFL]; memcpy(oxmm, f->_xmm, 256);
    reason = sig == SIGTRAP ? 8 : 101; faddr = sig == SIGTRAP ? 0 : (uint64_t)si->si_addr;
    if (sig != SIGTRAP) memset(oxmm, 0, 256);
    memcpy(g, save, sizeof save); *f = fsave;
}
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
    uint8_t *code = mmap((void *)0x10000000, 0x10000, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    uint8_t *data = mmap((void *)0x20000000, 0x10000, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    static uint8_t alt[1 << 16]; stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt }; sigaltstack(&ss, 0);
    struct sigaction sa = { 0 }; sa.sa_sigaction = h; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGUSR1, &sa, 0); sigaction(SIGTRAP, &sa, 0); sigaction(SIGSEGV, &sa, 0); sigaction(SIGILL, &sa, 0);
    uint32_t hdr[4], pad;
    while (fread(hdr, 4, 4, f) == 4) {
        if (fread(regs, 8, 16, f) != 16 || !fread(&rip, 8, 1, f) || !fread(&efl, 4, 1, f) || !fread(&pad, 4, 1, f) || fread(xmm, 16, 16, f) != 16) return 2;
        memset(code, 0xcc, 256); memset(data, 0, 0x10000);
        if (fread(code, 1, hdr[1], f) != hdr[1] || fread(data + 0x6000, 1, hdr[2], f) != hdr[2]) return 2;
        raise(SIGUSR1);
        uint32_t fl = (oefl & 0xcd5);
        fwrite(out, 8, 16, o); fwrite(&orip, 8, 1, o); fwrite(&fl, 4, 1, o); fwrite(&reason, 4, 1, o); fwrite(&faddr, 8, 1, o);
        fwrite(oxmm, 16, 16, o); fwrite(data + 0x6000, 1, hdr[2], o);
    }
    fclose(o); return 0;
}
