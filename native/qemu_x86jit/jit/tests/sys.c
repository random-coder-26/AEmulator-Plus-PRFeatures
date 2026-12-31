#include <sys/time.h>
#include <fenv.h>
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <setjmp.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <stdatomic.h>
#include <math.h>
#include <ucontext.h>
#include <time.h>

static sigjmp_buf jb; static volatile int sigs;
static void on_segv(int s, siginfo_t *si, void *uc) { sigs++; siglongjmp(jb, 1); }
static void on_fpe(int s, siginfo_t *si, void *uc) { sigs += 10; siglongjmp(jb, 2); }
static volatile sig_atomic_t alarmed;
static void on_alrm(int s) { alarmed = 1; }

static atomic_long counter; static long plain_total; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static atomic_int flag, data_ready; static int payload;
static void *worker(void *a) {
    long id = (long)a;
    for (int i = 0; i < 20000; i++) { atomic_fetch_add(&counter, 1 + (id & 1)); if ((i & 63) == 0) { pthread_mutex_lock(&mu); plain_total += id + 1; pthread_mutex_unlock(&mu); } }
    return (void *)(id * 7);
}
static void *producer(void *a) { payload = 4242; atomic_store_explicit(&data_ready, 1, memory_order_release); return 0; }
static void *consumer(void *a) { while (!atomic_load_explicit(&data_ready, memory_order_acquire)) ; return (void *)(long)payload; }

typedef int (*fn)(void);
int main(void) {
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sa.sa_sigaction = on_segv; sigaction(SIGSEGV, &sa, 0);
    sa.sa_sigaction = on_fpe; sigaction(SIGFPE, &sa, 0);
    signal(SIGALRM, on_alrm);

    /* 1. SIGSEGV on load / store / execute, recovered */
    volatile int *bad = (int *)0x30; int r = 0;
    if (!sigsetjmp(jb, 1)) { r = *bad; } printf("segv load: sigs=%d\n", sigs);
    if (!sigsetjmp(jb, 1)) { *bad = 5; } printf("segv store: sigs=%d\n", sigs);
    if (!sigsetjmp(jb, 1)) { ((void (*)(void))0x1000)(); } printf("segv exec: sigs=%d\n", sigs);
    /* 2. integer divide by zero */
    volatile int z = 0, q = 0;
    if (!sigsetjmp(jb, 1)) { q = 100 / z; } printf("fpe: sigs=%d\n", sigs);
    /* 3. interrupt a tight loop with a timer */
    struct itimerval it = { {0, 0}, {0, 30000} }; setitimer(ITIMER_REAL, &it, 0);
    unsigned long spin = 0; while (!alarmed) spin++; printf("alarm broke the loop: %d\n", alarmed);
    /* 4. self-modifying code: no cache flush, x86 style */
    unsigned char *code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    unsigned char tmpl[] = { 0xb8, 0, 0, 0, 0, 0xc3 };
    int sum = 0;
    for (int k = 1; k <= 5; k++) { memcpy(code, tmpl, 6); *(int *)(code + 1) = k * 11; sum += ((fn)code)(); }
    printf("smc sum=%d\n", sum);
    for (int k = 1; k <= 3; k++) { code[1] = k; sum += ((fn)code)(); } printf("smc in place sum=%d\n", sum);
    munmap(code, 4096);
    if (!sigsetjmp(jb, 1)) { ((fn)code)(); } printf("after munmap: sigs=%d\n", sigs);
    /* 5. threads */
    pthread_t th[4]; long tot = 0; for (long i = 0; i < 4; i++) pthread_create(&th[i], 0, worker, (void *)i);
    for (int i = 0; i < 4; i++) { void *rv; pthread_join(th[i], &rv); tot += (long)rv; }
    printf("threads: counter=%ld plain=%ld ret=%ld\n", (long)atomic_load(&counter), plain_total, tot);
    pthread_t a, b; void *rv; pthread_create(&b, 0, consumer, 0); pthread_create(&a, 0, producer, 0); pthread_join(a, 0); pthread_join(b, &rv);
    printf("message passing: %ld\n", (long)rv);
    /* 6. fork */
    int pf[2]; pipe(pf); pid_t pid = fork();
    if (pid == 0) { double x = 0; for (int i = 1; i < 1000; i++) x += sqrt((double)i); char buf[64]; int n = snprintf(buf, 64, "child %.3f", x); write(pf[1], buf, n); _exit(7); }
    char buf[64] = { 0 }; read(pf[0], buf, 63); int st; waitpid(pid, &st, 0); printf("fork: %s exit=%d\n", buf, WEXITSTATUS(st));
    /* 7. x87 / cpuid fallbacks */
    long double ld = 1.0L; for (int i = 1; i < 20; i++) ld = ld * 1.5L + 0.25L; printf("x87: %.10Lf\n", ld);
    fesetround(FE_DOWNWARD); volatile double dd = 1.0 / 3.0; printf("round down: %.20f\n", dd); fesetround(FE_UPWARD); printf("round up: %.20f\n", (double)(1.0 / dd / 3.0)); fesetround(FE_TONEAREST);
    printf("nearest: %.20f\n", (double)(1.0 / 3.0 * dd));
    return 0;
}
