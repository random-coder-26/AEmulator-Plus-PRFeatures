// Checks the AEmulator Plus behaviours of the patched x86 translators. Prints "ok name" / "FAIL name: why".
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/prctl.h>
#include <sys/ioctl.h>
#include <linux/netlink.h>

static int fails;
#define OK(n) printf("ok %s\n", n)
#define FAIL(n, ...) do { printf("FAIL %s: ", n); printf(__VA_ARGS__); printf("\n"); fails++; } while (0)

static volatile uintptr_t seen_fp;
static volatile int handled;
static void __attribute__((noinline)) handler(int sig)
{
    // with -fno-omit-frame-pointer rbp = rsp_at_entry - 8 (after push rbp), so rbp % 16 == 0 when rsp_at_entry % 16 == 8
    seen_fp = (uintptr_t)__builtin_frame_address(0);
    handled = 1;
}
static volatile uintptr_t seen_fp2;
static void __attribute__((noinline)) handler_sse(int sig, siginfo_t *si, void *uc)
{
    // an aligned 16-byte store into a local, as Android's bionic does; faults if the stack is misaligned
    volatile __attribute__((aligned(16))) char buf[64];
    __asm__ volatile("movaps %%xmm0, %0" : "=m"(*(char (*)[16])buf));
    seen_fp2 = (uintptr_t)__builtin_frame_address(0);
    handled = 1;
}

static void *thr(void *a) { sleep(1); return 0; }

int main(void)
{
    int is64 = sizeof(void *) == 8;
    // 1. signal handler alignment (plain and SA_SIGINFO + aligned SSE store), also on the next signals
    for (int k = 0; k < 3; k++) {
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        sa.sa_handler = handler; sigaction(SIGUSR1, &sa, 0);
        handled = 0; raise(SIGUSR1);
        if (!handled) FAIL("sigalign", "handler not run");
        else if (seen_fp % 16 != (is64 ? 0 : 8)) FAIL("sigalign", "frame %p %% 16 = %d", (void *)seen_fp, (int)(seen_fp % 16));
        else if (k == 2) OK("sigalign");
        memset(&sa, 0, sizeof sa); sa.sa_sigaction = handler_sse; sa.sa_flags = SA_SIGINFO; sigaction(SIGUSR2, &sa, 0);
        handled = 0; raise(SIGUSR2);
        if (!handled) FAIL("sigalign-sse", "handler not run");
        else if (k == 2) OK("sigalign-sse");
    }
    // FP state survives a signal (xmm0 and x87)
    {
        double r; struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = handler; sigaction(SIGUSR1, &sa, 0);
        volatile double a = 1.25, b = 2.5;
        handled = 0; raise(SIGUSR1);
        double c = a * b; if (c == 3.125) OK("sigfp"); else FAIL("sigfp", "%g", c);
    }
    // 2. prctl
    errno = 0; int r = prctl(0x53564d41, 0, (unsigned long)&r, 4096, "name"); if (r == 0) OK("prctl-set-vma"); else FAIL("prctl-set-vma", "%d errno %d", r, errno);
    r = prctl(PR_SET_SECCOMP, 2, 0, 0, 0);
    // the host kernel would refuse a NULL filter with EFAULT; translators answer 0
    if (r == 0) OK("prctl-set-seccomp"); else FAIL("prctl-set-seccomp", "%d errno %d", r, errno);
    // 3. MAP_32BIT
    if (is64) {
        int bad = 0;
        for (int i = 0; i < 40; i++) {
            void *p = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | 0x40, -1, 0);
            if (p == MAP_FAILED) { bad = 1; FAIL("map32", "failed errno %d", errno); break; }
            if ((uintptr_t)p + (1 << 20) > 0xffffffffull || (uintptr_t)p < 0x40000000) { bad = 1; FAIL("map32", "%p", p); break; }
            *(int *)p = 7;
        }
        if (!bad) OK("map32");
        void *q = mmap(0, 1 << 20, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | 0x40, -1, 0); // another mapping of the same kind: distinct
        void *q2 = mmap(0, 1 << 20, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | 0x40, -1, 0);
        if (q != q2 && q != MAP_FAILED && q2 != MAP_FAILED) OK("map32-distinct"); else FAIL("map32-distinct", "%p %p", q, q2);
        void *h = mmap((void *)0x30000000, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | 0x40, -1, 0);
        if (h != MAP_FAILED) OK("map32-hint"); else FAIL("map32-hint", "errno %d", errno);
    }
    // 4. bpf forwarded (x86-64 only): an invalid command is rejected by the HOST kernel with EINVAL (stock QEMU: ENOSYS)
    if (is64) {
        long b = syscall(321, 0x7fffffff, 0, 0);
        printf("info bpf %ld errno %d\n", b, errno);
    }
    // 5. netlink families go to the host (stock QEMU: EPROTONOSUPPORT)
    {
        int s = socket(AF_NETLINK, SOCK_RAW, 12 /* NETFILTER */);
        printf("info netlink %d errno %d\n", s, errno);
        if (s >= 0) close(s);
    }
    // 6. SO_MARK accepted
    {
        int s = socket(AF_INET, SOCK_DGRAM, 0); int m = 5;
        if (setsockopt(s, SOL_SOCKET, 36, &m, sizeof m) == 0) OK("so-mark"); else FAIL("so-mark", "errno %d", errno);
        close(s);
    }
    // 7. process_vm_readv on ourselves
    {
        char src[64] = "process_vm_readv works", dst[64] = { 0 };
#ifndef NR_PVR
#define NR_PVR (sizeof(void *) == 8 ? 310 : 347)
#endif
        struct iovec l = { dst, 64 }, rm = { src, 64 };
        long n = syscall(NR_PVR, getpid(), &l, 1, &rm, 1, 0);
        printf("info process_vm_readv %ld errno %d\n", n, errno);
    }
    // 8. /proc/self/stat num_threads, /proc/self/maps
    {
        pthread_t t[2]; pthread_create(&t[0], 0, thr, 0); pthread_create(&t[1], 0, thr, 0);
        FILE *f = fopen("/proc/self/stat", "r"); char buf[1024] = { 0 }; if (f) { fread(buf, 1, 1023, f); fclose(f); }
        char *rp = strrchr(buf, ')'); int th = -1;
        if (rp) { int fld = 3; char *p = rp + 2; while (fld < 20 && *p) { if (*p == ' ') fld++; p++; } th = atoi(p); }
        if (th == 3) OK("stat-threads"); else FAIL("stat-threads", "%d", th);
        f = fopen("/proc/self/maps", "r"); int lines = 0; if (f) { char l[512]; while (fgets(l, sizeof l, f)) lines++; fclose(f); }
        if (lines > 3) OK("maps"); else FAIL("maps", "%d lines", lines);
    }
    // 10. flags survive an instruction that the JIT leaves to TCG (MMX here): sub ... <TCG insn> ... jne
    {
        for (uint32_t n = 1; n <= 4; n++) {
            uint32_t c = n, iters = 0;
            __asm__ volatile("1: incl %1\n sub $1,%0\n pxor %%mm0,%%mm0\n jne 1b\n emms\n"
                             : "+r"(c), "+m"(iters) :: "cc", "memory");   // no mm0 clobber: -mmmx is not on, and the compiler never uses MMX
            if (iters != n) { FAIL("flags-over-tcg-fallback", "n=%u ran %u iterations", n, iters); goto fl_done; }
        }
        OK("flags-over-tcg-fallback");
    fl_done:;
    }
#ifdef __x86_64__
    // 11. 0x67 address-size prefix with a segment base above 4 GB: the EA is 32-bit, base + EA is a 64-bit sum (ART's Thread::InitCpu)
    {
        char *obj = mmap((void *)0x72ef10b000ull, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (obj == MAP_FAILED || (uintptr_t)obj != 0x72ef10b000ull) {
            printf("skip gs-base-above-4g (cannot map the high page)\n");
        } else {
            char *th = obj + 0x7b0;
            *(uint64_t *)(th + 0xe8) = (uint64_t)th;
            syscall(SYS_arch_prctl, 0x1001 /* ARCH_SET_GS */, th);
            uint64_t r = 0; int off = 0xe8;
            __asm__ volatile("movq %%gs:(%1), %0" : "=r"(r) : "r"(off));          /* compiles to gs:(%eax) with the 0x67 prefix */
            if (r == (uint64_t)th) OK("gs-base-above-4g"); else FAIL("gs-base-above-4g", "read %llx", (unsigned long long)r);
            syscall(SYS_arch_prctl, 0x1001, 0);
            munmap(obj, 0x1000);
        }
    }
#endif
    // 9. a fatal signal leaves a line on stderr (checked by the driver script)
    fflush(stdout);
    if (getenv("CRASH")) { volatile int *z = 0; *z = 1; }
    printf(fails ? "FAILURES %d\n" : "ALL OK\n", fails);
    return fails != 0;
}
