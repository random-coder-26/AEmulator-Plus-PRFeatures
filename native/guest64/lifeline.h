/*
 * A guest process must not outlive the app process of its machine (the 64-bit side of
 * native/qemu_kk_new_aemuplus/src/guest_lifeline.c, same mechanism). Freestanding: raw syscalls, arm64 numbers.
 *
 * The app process holds an exclusive fcntl (POSIX record) lock on a private lock file while it lives; the kernel drops it however the process
 * ends. The runner tries a read lock without blocking: granted = the owner is gone. No /proc, no pid, no start time.
 *
 * The runner shares the process with the guest, so it cannot keep a thread of its own (the zygote must be
 * single-threaded when it forks, and a fork would lose the thread). The test runs from the SIGSYS handler instead,
 * at most once a second: it survives fork and exec without any set-up.
 * LIMIT: a process that makes no trapped call (a pure CPU loop, writes to an already open file) is not caught here;
 * the app's watchdog and launch sweep remain for those. Any error (no path, cannot open, descriptor closed by the
 * guest) means no check: only a lock that was granted ends the process.
 *
 * AEMU64_VM_OWNER / GUEST_VM_OWNER = <pid>-<starttime>;<lock file path>
 * Include after sc() is declared and u64 is defined.
 */
#ifndef AEMU_LIFELINE_H
#define AEMU_LIFELINE_H

#define LL_ENVMAX 400

static long ll_checked, ll_lockfd = -1;
/* identity (st_dev, st_ino) of the lock file: the guest can close our descriptor (nothing stops a close() or a close_range()),
 * and the next file it opens then gets the same number. A read lock on THAT file is always granted, which looked like "the owner is
 * gone" and ended the process with SIGKILL (Android 13: system_server, ~2 s after its fork, no log line, zygote follows with 137). */
static unsigned long long ll_dev, ll_ino;
/* struct flock of arm64 Linux */
struct ll_flock { short type, whence; long start, len; int pid; };
/* for the next exec of the runner, and for the translator of a 32-bit program */
static char ll_env64[LL_ENVMAX], ll_env32[LL_ENVMAX];

static int ll_is(const char *e, const char *k) {
    while (*k) if (*e++ != *k++) return 0;
    return 1;
}

static void ll_copy(char *to, const char *key, const char *value) {
    int n = 0;
    while (*key) to[n++] = *key++;
    while (*value && n < LL_ENVMAX - 1) to[n++] = *value++;
    to[n] = 0;
}

static void ll_init(char **envp) {
    const char *v = 0;
    for (; *envp; envp++) {
        if (ll_is(*envp, "AEMU64_VM_OWNER=")) v = *envp + 16;
        else if (!v && ll_is(*envp, "GUEST_VM_OWNER=")) v = *envp + 15;
    }
    if (!v) return;
    const char *path = v;
    while (*path && *path != ';') path++;
    if (*path != ';' || !path[1]) return;
    path++;
    long fd = sc(56 /*openat*/, -100, (long)path, 02000000 /*O_RDONLY|O_CLOEXEC*/, 0, 0, 0);
    if (fd < 0) return;
    /* the guest shares the descriptor table: keep ours far above the numbers a guest hands out or sweeps */
    long hi = sc(25 /*fcntl*/, fd, 1030 /*F_DUPFD_CLOEXEC*/, 900, 0, 0, 0);
    if (hi >= 0) { sc(57 /*close*/, fd, 0, 0, 0, 0, 0); fd = hi; }
    {   /* struct stat of arm64 Linux: st_dev at 0, st_ino at 8 */
        unsigned long long st[16];
        if (sc(80 /*fstat*/, fd, (long)st, 0, 0, 0, 0) != 0) { sc(57 /*close*/, fd, 0, 0, 0, 0, 0); return; }
        ll_dev = st[0]; ll_ino = st[1];
    }
    ll_lockfd = fd;
    ll_copy(ll_env64, "AEMU64_VM_OWNER=", v);
    ll_copy(ll_env32, "GUEST_VM_OWNER=", v);
}

static void ll_check(void) {
    if (ll_lockfd < 0) return;
    struct { long sec, nsec; } now = { 0, 0 };
    sc(113 /*clock_gettime*/, 6 /*CLOCK_MONOTONIC_COARSE*/, (long)&now, 0, 0, 0, 0);
    if (now.sec == ll_checked) return;
    ll_checked = now.sec;
    {   /* the descriptor must still be the lock file; if the guest closed it, there is nothing to test any more */
        unsigned long long st[16];
        if (sc(80 /*fstat*/, ll_lockfd, (long)st, 0, 0, 0, 0) != 0 || st[0] != ll_dev || st[1] != ll_ino) { ll_lockfd = -1; return; }
    }
    /* fcntl(F_SETLK, F_RDLCK): 0 = the owner's lock is gone; -EAGAIN / -EACCES = the owner lives; anything else = unknown */
    struct ll_flock fl = { 0 /*F_RDLCK*/, 0 /*SEEK_SET*/, 0, 0, 0 };
    if (sc(25 /*fcntl*/, ll_lockfd, 6 /*F_SETLK*/, (long)&fl, 0, 0, 0) == 0)
        sc(129 /*kill*/, sc(172 /*getpid*/, 0, 0, 0, 0, 0, 0), 9, 0, 0, 0, 0);
}
#endif
