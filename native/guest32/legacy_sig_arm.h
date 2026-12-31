// The legacy signal calls of the 32-bit ARM ABI (hand-written; included by the generated run32.c just before sigsys_work).
//
// Bionic up to Android 8.1 (API 27, tags 21 ... 27) has a 32-bit sigset_t on 32-bit ARM, so it does not use rt_sigaction and
// rt_sigprocmask: sigaction() is the OLD sigaction call (67, struct old_sigaction, a 32-bit mask) and sigprocmask() /
// pthread_sigmask() is sigprocmask (126, a 32-bit set). Only the rt_ forms were trapped. Everything the guest installed or masked
// through the old ones went to the kernel as it was:
//   * debuggerd_init() in the guest's linker installs its fatal-signal handlers with sigfillset() as sa_mask. The kernel blocked
//     SIGSYS while they ran, so the first trapped call in them (socket(), to reach tombstoned) found SIGSYS blocked, and the kernel
//     then resets its handler and kills the process with it: exit code 159, whatever the original fault was (and with no report,
//     because these handlers never went through fatal_relay either).
//   * pthread_create() and fork() block every signal around clone(); the new thread's first trapped call died the same way.
// Here the two calls become what trap() does for their rt_ forms, so SIGSYS is never blocked and the fatal signals reach fatal_relay.
// (Android 9+ bionic uses the rt_ calls.)

struct old_sa { void *h; u32 mask; uw flags; void *restorer; };               // the kernel's struct old_sigaction (ARM)
struct rt_sa { void *h; uw flags; void *restorer; ksig mask; };               // and struct sigaction

static long arm_legacy_sig(long nr, long *a, void *uc) {
    if (nr == NR_sigaction_) {                                                // (sig, const old_sigaction *act, old_sigaction *oact)
        struct old_sa *np = (struct old_sa *)a[1], *op = (struct old_sa *)a[2];
        struct rt_sa n, o;
        long b[6] = { a[0], 0, 0, 8 /*sizeof the kernel's sigset_t*/, 0, 0 };
        if (np) { n.h = np->h; n.flags = np->flags; n.restorer = np->restorer; n.mask = (ksig)np->mask; b[1] = (long)&n; }
        if (op) { memset(&o, 0, sizeof o); b[2] = (long)&o; }
        long r = trap(NR_rt_sigaction, b, uc);
        if (r == 0 && op) { op->h = o.h; op->mask = (u32)o.mask; op->flags = o.flags; op->restorer = o.restorer; }
        return r;
    }
    // sigprocmask (how, const old_sigset_t *set, old_sigset_t *oset): only signals 1-32 are touched, 33-64 stay as they are.
    // Like the rt_ case: we are inside a signal handler, the mask that counts is the one the kernel restores on return.
    ksig *mask = (ksig *)((char *)uc + 104), old = *mask;
    if (a[1]) {
        u32 set = *(const u32 *)a[1], low = (u32)old, nl;
        if (a[0] == 0) nl = low | set; else if (a[0] == 1) nl = low & ~set; else if (a[0] == 2) nl = set; else return -EINVAL;
        *mask = (old & ~0xffffffffULL) | nl;
        *mask &= ~(SYSBIT | (1ULL << 8) | (1ULL << 18));       // SIGSYS stays deliverable, and never SIGKILL, SIGSTOP
        if (!g_is32) *mask &= ~(1ULL << 3);                    // (SIGILL, as in the rt_ case)
        if (g_crash) *mask &= ~((1ULL << 10) | (1ULL << 6) | (1ULL << 3) | (1ULL << 5) | (1ULL << 7));
    }
    if (a[2]) *(u32 *)a[2] = (u32)old;
    return 0;
}
