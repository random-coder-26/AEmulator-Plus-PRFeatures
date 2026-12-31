// Startup diagnostics of the native32 engine (hand-written; included by the generated run32.c just before aemu_main).
//
// early_fatal(): report a fault in the runner's own loader too. The handlers used to go in only after the program was loaded,
// so a segfault before that ended a service with "exited, code 139" and an empty log.
//
// seccomp_selftest(): with AEMU64_SELFTEST set, a throw-away child installs the same filter and makes two trapped calls from
// code outside this image, as the guest's libc does. It says in the service log how far the child got and what killed it,
// which a SIGSYS death (exit 159) otherwise never says. The service itself goes on as before whatever the result.

static void early_fatal(void) {
    struct { void *h; uw flags; void *restorer; ksig mask; } ca = { (void *)fatal_relay, 4 /*SA_SIGINFO*/ | 0x40000000 /*SA_NODEFER*/, 0, 0 };
    static const int fatal[] = { 11, 7, 4, 6, 8 };
    for (int i = 0; i < 5; i++) S4(NR_rt_sigaction, fatal[i], &ca, 0, 8);
}

static void say_num(const char *a, long v) {
    char t[24]; say(a);
    if (v < 0) { say("-"); v = -v; }
    say(utoa((uw)v, t + sizeof t));
}

// the "Seccomp:" line of /proc/self/status: 0 none, 1 strict, 2 a filter is already on this process; -1 cannot tell
static long seccomp_mode(void) {
    static char b[4096];
    long fd = S4(NR_openat, AT_FDCWD, "/proc/self/status", 0, 0);
    if (fd < 0) return -1;
    long n = S3(NR_read, fd, b, sizeof b - 1);
    S1(NR_close, fd);
    if (n <= 0) return -1;
    b[n] = 0;
    for (long i = 0; i + 10 < n; i++)
        if (pre(b + i, "Seccomp:")) { const char *p = b + i + 8; while (*p == ' ' || *p == '\t') p++; return (long)atou(p); }
    return -1;
}

static void seccomp_selftest(void) {
    // long f(long nr, long a, long b, long c): push {r7,lr}; r7 = nr; r0..r2 = a..c; svc 0; pop {r7,pc}
    static const u32 code[] = { 0xe92d4080, 0xe1a07000, 0xe1a00001, 0xe1a01002, 0xe1a02003, 0xef000000, 0xe8bd8080 };
    long before = seccomp_mode();
    long page = S6(NR_mmap, 0, 4096, 3, 0x22 /*PRIVATE|ANONYMOUS*/, -1, 0);
    if ((uw)page >= (uw)-4095) { say_num("aemu32: seccomp self-test not run: mmap failed, ", page); say("\n"); return; }
    memcpy((void *)page, code, sizeof code);
    long r = S3(NR_mprotect, page, 4096, 5 /*READ|EXEC*/);
    if (r < 0) { say_num("aemu32: seccomp self-test not run: mprotect failed, ", r); say("\n"); S2(NR_munmap, page, 4096); return; }
    S3(0x0f0002 /*__ARM_NR_cacheflush*/, page, page + sizeof code, 0);
    int fds[2];
    r = S2(359 /*pipe2*/, fds, 02000000 /*O_CLOEXEC*/);
    if (r < 0) { say_num("aemu32: seccomp self-test not run: pipe failed, ", r); say("\n"); S2(NR_munmap, page, 4096); return; }
    long pid = S5(NR_clone, 17 /*SIGCHLD*/, 0, 0, 0, 0);
    if (pid == 0) {
        long (*call)(long, long, long, long) = (long (*)(long, long, long, long))page;
        S1(NR_close, fds[0]);
        install_filter();                       // says why and exits 127 if the kernel refuses it
        S3(NR_write, fds[1], "f", 1);
        long u = call(NR_getuid, 0, 0, 0);
        S3(NR_write, fds[1], u == g_uid ? "u" : "U", 1);
        long o = call(NR_openat, AT_FDCWD, (long)"/dev/null", 0);
        S3(NR_write, fds[1], o >= 0 ? "o" : "O", 1);
        S1(NR_exit_group, 0);
    }
    S1(NR_close, fds[1]);
    char step[8]; long got = 0, n;
    while (pid > 0 && got < 3 && (n = S3(NR_read, fds[0], step + got, 3 - got)) > 0) got += n;
    S1(NR_close, fds[0]);
    int st = 0; long w = pid > 0 ? S4(114 /*wait4*/, pid, &st, 0, 0) : pid;
    S2(NR_munmap, page, 4096);
    say_num("aemu32: seccomp self-test (mode before the engine's filter: ", before); say("): ");
    if (pid <= 0) { say_num("not run, clone failed, ", pid); say("\n"); return; }
    if (got == 3 && step[1] == 'u' && step[2] == 'o') { say("passed\n"); return; }
    say("FAILED ");
    if (got == 0) say("while installing the filter");
    else if (got == 1) say("at the first trapped call (getuid)");
    else if (step[1] != 'u') say("getuid was not redirected");
    else if (got == 2) say("at a trapped openat");
    else say("a trapped openat returned an error");
    if (w == pid && (st & 0x7f)) say_num("; child killed by signal ", st & 0x7f);
    else if (w == pid) say_num("; child exit code ", (st >> 8) & 0xff);
    say("\n");
}
