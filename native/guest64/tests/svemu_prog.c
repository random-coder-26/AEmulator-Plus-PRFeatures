// Real compiler-generated SVE (auto-vectorised loops) run through svemu.h under qemu-user on a CPU without SVE, compared with the same
// binary on a CPU with it:
//   zig cc --target=aarch64-linux-musl -O3 -static -fno-builtin -o svemu_prog svemu_prog.c      (only the kernels below are compiled for SVE)
//   qemu-aarch64 -cpu max,sve128=on ./svemu_prog native      qemu-aarch64 -cpu neoverse-n1 ./svemu_prog emu
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>
typedef unsigned long u64; typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
#include "../isaemu.h"
#include "../svemu.h"
static long traps, unhandled;
static void on_ill(int sig, siginfo_t *info, void *uc) {
    (void)sig; (void)info;
    struct { u64 fault; struct isa_regs r; u64 pstate; } *c = (void *)((char *)uc + 176);
    u32 w = *(volatile u32 *)c->r.pc; u8 *vr = isa_vregs(uc);
    if (!vr || !sve_emulate(&c->r, &c->pstate, vr, w)) { fprintf(stderr, "UNHANDLED %08x at %lx\n", w, c->r.pc); _exit(77); }
    c->r.pc += 4; traps++;
}
#define K __attribute__((noinline, target("sve")))
#define N 1003
static int a[N], b[N], c[N]; static u8 u[N], v[N]; static long long d[N]; static float f[N]; static char s[4096];
K static long sum(const int *x, int n) { long t = 0; for (int i = 0; i < n; i++) t += x[i]; return t; }
K static void axpy(int *y, const int *x, int k, int n) { for (int i = 0; i < n; i++) y[i] += k * x[i]; }
K static void widen(long long *o, const int *x, int n) { for (int i = 0; i < n; i++) o[i] = (long long)x[i] * 3 - 7; }
K static void bytes(u8 *o, const u8 *x, const u8 *y, int n) { for (int i = 0; i < n; i++) o[i] = (u8)((x[i] ^ y[i]) + (x[i] >> 2)); }
K static int maxv(const int *x, int n) { int m = x[0]; for (int i = 1; i < n; i++) if (x[i] > m) m = x[i]; return m; }
K static long cnt(const int *x, int n, int t) { long k = 0; for (int i = 0; i < n; i++) k += x[i] > t; return k; }
K static void sel(int *o, const int *x, const int *y, int n) { for (int i = 0; i < n; i++) o[i] = x[i] < y[i] ? x[i] * 2 : y[i] - 1; }
K static void divs(int *o, const int *x, int n) { for (int i = 0; i < n; i++) o[i] = x[i] / 7 + x[i] % 5; }
K static void shifts(u32 *o, const u32 *x, int n) { for (int i = 0; i < n; i++) o[i] = (x[i] << (i & 7)) | (x[i] >> 3); }
K static void deint(int *e, int *o, const int *x, int n) { for (int i = 0; i < n; i++) { e[i] = x[2 * i]; o[i] = x[2 * i + 1]; } }
K static void fill(char *p, int ch, int n) { for (int i = 0; i < n; i++) p[i] = (char)ch; }
K static int cmpint(const void *x, const void *y) { return *(const int *)x - *(const int *)y; }
static u64 h(const void *p, int n, u64 x) { const u8 *q = p; for (int i = 0; i < n; i++) { x ^= q[i]; x *= 1099511628211UL; } return x; }
static int g_emu;
__attribute__((constructor(101), noinline)) static void install(void) {   // (before main: its own frame may use SVE)
    FILE *f = fopen("/proc/self/cmdline", "r"); char b[256] = { 0 }; if (f) { fread(b, 1, 255, f); fclose(f); }
    for (int i = 0; i < 250; i++) if (b[i] == 0 && !strncmp(b + i + 1, "emu", 3)) g_emu = 1;
    if (g_emu) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_ill; sa.sa_flags = SA_SIGINFO; sigaction(SIGILL, &sa, 0); }
}
int main(int argc, char **argv) {
    u64 x = 7; for (int i = 0; i < N; i++) { x = x * 6364136223846793005UL + 1442695040888963407UL; a[i] = (int)(x >> 33) - (1 << 30); b[i] = (int)(x >> 40); u[i] = (u8)(x >> 20); v[i] = (u8)(x >> 11); f[i] = (float)a[i] / 1000.f; }
    u64 r = 14695981039346656037UL;
    for (int n = 1; n < N; n += (n < 40 ? 1 : 97)) {          // every length, tails included
        long t = sum(a, n); r = h(&t, 8, r);
        memcpy(c, b, sizeof c); axpy(c, a, 3, n); r = h(c, 4 * n, r);
        widen(d, a, n); r = h(d, 8 * n, r);
        bytes(u, u, v, n); r = h(u, n, r);
        int m = maxv(a, n); r = h(&m, 4, r);
        long k = cnt(a, n, 100); r = h(&k, 8, r);
        sel(c, a, b, n); r = h(c, 4 * n, r);
        divs(c, a, n); r = h(c, 4 * n, r);
        shifts((u32 *)c, (u32 *)a, n); r = h(c, 4 * n, r);
        if (2 * n <= N) { static int e[N], o[N]; deint(e, o, a, n); r = h(e, 4 * n, r); r = h(o, 4 * n, r); }
        fill(s, n & 0xff, n); r = h(s, n, r);
    }
    memcpy(c, a, sizeof c); qsort(c, N, 4, cmpint); r = h(c, 4 * N, r);
    printf("hash %016lx traps %s\n", r, argc > 1 && !strcmp(argv[1], "emu") ? (traps > 1000 ? ">1000" : "few") : "-");
    fprintf(stderr, "traps=%ld\n", traps);
    return 0;
}
