// Regression test for the binder buffer allocator (bclient.c: binder_mmap / balloc / bfree) with an area ABOVE 2 GB.
//
// On 32-bit ARM `long` is 32 bits, so (u64)S6(NR_mmap, ...) sign-extended the address of a mapping at 0x80000000 or higher.
// g_breg[].base and the end of the area were then above 4 GB, balloc()'s walk never stopped at the end of the area, and the
// next header it read was the thread-stack guard page behind it: SIGSEGV at libaemu32 +0x207d8 (surfaceflinger, hwcomposer,
// netd, zygote, storaged, ...).
//
// The code under test is cut out of the GENERATED bclient.c (so what ships is what is tested) and built as a 32-bit x86
// program, which has the same word size, the same mmap2 call and the same address layout.  Run:  sh binder_area_high.sh
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef unsigned long uw;
typedef unsigned long long u64;
typedef unsigned int u32;
#define NR_mmap SYS_mmap2
#define NR_munmap SYS_munmap
#define NR_mincore SYS_mincore
#define NR_sched_yield SYS_sched_yield
#define S0(n) syscall(n)
#define S2(n, a, b) syscall(n, (long)(a), (long)(b))
#define S3(n, a, b, c) syscall(n, (long)(a), (long)(b), (long)(c))
#define S6(n, a, b, c, d, e, f) syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

#include "bclient_cut.h"      // made by binder_area_high.sh from <tag>/bclient.c

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static void one_area(u64 where, const char *what) {
    memset(g_breg, 0, sizeof g_breg);
    long m = binder_mmap(where, 0xfe000, 0x10 /*MAP_FIXED*/);
    CHECK((uw)m == (uw)where, "%s: binder_mmap returned %lx", what, m);
    // like the crash dumps: the next mapping up is a thread stack's PROT_NONE guard page
    void *g = (void *)S6(NR_mmap, where + 0xfe000, 4096, 0, 0x22 | 0x10, -1, 0);
    CHECK(g == (void *)(uw)(where + 0xfe000), "%s: guard page not placed", what);
    CHECK(g_breg[0].base == (u64)(uw)where, "%s: g_breg base is %llx, want %llx", what, g_breg[0].base, (u64)(uw)where);
    // allocate more than the area holds: first from the area, then the big-mmap fallback
    void *p[40]; int n = 0;
    for (; n < 40; n++) { p[n] = balloc(64 << 10, n + 1); if (!p[n]) break; }
    CHECK(n == 40, "%s: balloc failed at %d", what, n);
    int inarea = 0;
    for (int i = 0; i < n; i++) if ((uw)p[i] >= (uw)where && (uw)p[i] < (uw)where + 0xfe000) inarea++;
    CHECK(inarea >= 15, "%s: only %d blocks came from the area", what, inarea);
    for (int i = 0; i < n; i++) CHECK(bfree((u64)(uw)p[i]) == (u64)(i + 1), "%s: bfree of block %d", what, i);
    // after everything was freed the whole area must merge back and serve a big request again
    void *w = balloc(0xfd000, 99);
    CHECK((uw)w == (uw)where + 0x20, "%s: area did not merge back (got %p)", what, w);
    bfree((u64)(uw)w);
    printf("%s: ok (%d of 40 blocks from the area)\n", what, inarea);
    S2(NR_munmap, where, 0xfe000 + 4096);
}

int main(void) {
    one_area(0x40000000UL, "area below 2 GB (0x40000000)");
    one_area(0xac668000UL, "area above 2 GB (0xac668000, as in the crash dumps)");
    one_area(0xa6e10000UL, "area above 2 GB (0xa6e10000, netd)");
    printf(fails ? "FAILED (%d)\n" : "PASSED\n", fails);
    return fails != 0;
}
