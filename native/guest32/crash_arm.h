// Fatal-signal report and relay of the native32 engine (the ARM32 counterpart of where()/on_crash()/fatal_relay() in
// native/guest64/<tag>/run64.c). ARM ucontext: uc_mcontext at 20 (trap_no, error_code, oldmask, r0..r15, cpsr,
// fault_address), uc_sigmask at 104. No instruction emulation here: isaemu/svemu cover arm64 CPU features only.
static void where(uw addr) {
    static char buf[1 << 15];
    long fd = S4(NR_openat, AT_FDCWD, "/proc/self/maps", 0, 0);
    if (fd < 0) return;
    uw keep = 0; long n;
    while ((n = S3(NR_read, fd, buf + keep, sizeof buf - 1 - keep)) > 0) {
        uw len = keep + (uw)n; buf[len] = 0;
        char *l = buf;
        for (;;) {
            char *e = l; while (*e && *e != '\n') e++;
            if (!*e) break;
            *e = 0;
            uw lo = 0, hi = 0; char *q = l;
            for (; *q && *q != '-'; q++) lo = lo * 16 + (uw)(*q <= '9' ? *q - '0' : *q - 'a' + 10);
            if (*q) for (q++; *q && *q != ' '; q++) hi = hi * 16 + (uw)(*q <= '9' ? *q - '0' : *q - 'a' + 10);
            if (addr >= lo && addr < hi) { say("    "); say(l); say("  +"); hex(addr - lo); say("\n"); S1(NR_close, fd); return; }
            l = e + 1;
        }
        keep = slen(l); memmove(buf, l, keep);
    }
    S1(NR_close, fd);
}

static void on_crash(int sig, void *info, void *uc) {
    const u32 *r = (const u32 *)((char *)uc + 32);          // r0..r15
    char t[24];
    static volatile int busy;
    while (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) S0(NR_sched_yield);
    {
        static char lp[600];
        memcpy(lp, g_root, g_rootlen); memcpy(lp + g_rootlen, "/dev/aemu_crash.log", 20);
        g_sayfd = (int)S4(NR_openat, AT_FDCWD, lp, 02101 /*O_WRONLY|O_CREAT|O_APPEND*/, 0600);
    }
    say("aemu32: fatal signal "); say(utoa((uw)sig, t + sizeof t)); say(" in "); say(g_exe);
    { char nm[20]; memset(nm, 0, sizeof nm); S5(NR_prctl, 16 /*PR_GET_NAME*/, nm, 0, 0, 0); say(" ["); say(nm); say("]"); }
    say("\n  pc "); hex(r[15]); say("  lr "); hex(r[14]); say("  sp "); hex(r[13]); say("  addr "); hex(*(u32 *)((char *)info + 12)); say("\n");
    where(r[15]); where(r[14]);
    for (int i = 0; i < 13; i++) { say("  r"); say(utoa((uw)i, t + sizeof t)); say(" "); hex(r[i]); if (i % 4 == 3) say("\n"); }
    say("\n  stack words:\n");
    for (int i = 0; i < 48; i++) {
        u32 w = 0;
        struct { void *b; uw n; } l = { &w, sizeof w }, rem = { (void *)(r[13] + i * 4), sizeof w };
        if (S6(NR_process_vm_readv, S0(NR_getpid), &l, 1, &rem, 1, 0) != sizeof w) break;
        if (w > 0x10000) where(w);
    }
    S1(NR_exit_group, 128 + sig);
}

static void fatal_relay(int sig, void *info, void *uc) {
    if (g_crash) { on_crash(sig, info, uc); return; }
    void (*h)(int, void *, void *) = g_fatal[sig & 31];
    if ((uw)h > 1) h(sig, info, uc); else on_crash(sig, info, uc);
}

