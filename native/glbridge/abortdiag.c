/* Diagnostic (2026-12-26): SurfaceFlinger aborts with std::bad_cast and no log names the caller. On SIGABRT this prints, to
 * stderr (run/surfaceflinger.log), pc, lr and every word on the stack that points into mapped code, as "address path+offset",
 * and every mapping of libc++. Raw system calls for signals and output: no new libc imports, no libc struct layouts.
 * Remove once the cause is known. */
#include <stdint.h>
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);
extern int close(int);
/* getprogname is in bionic from 5.0 only: never import it (4.x then refuses to load the whole driver). guest.c looks it up. */
extern const char *prog_name(void);
extern int __system_property_get(const char *, char *);
static long sys3(long nr, long a, long b, long c, long d) {
    register long r0 __asm__("r0") = a; register long r1 __asm__("r1") = b; register long r2 __asm__("r2") = c; register long r3 __asm__("r3") = d;
    __asm__ volatile("mov ip, r7\n\tmov r7, %4\n\tsvc #0\n\tmov r7, ip" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(nr) : "ip", "memory", "cc");
    return r0;
}
static struct { uint32_t lo, hi, off; char path[96]; } code[256];
static int ncode;
static uint32_t stack_end;
static void out(const char *s) { long n = 0; while (s[n]) n++; sys3(4 /* write */, 2, (long)s, n, 0); }
static void hex(uint32_t v) { char t[11] = "0x"; for (int i = 0; i < 8; i++) t[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; t[10] = 0; out(t); }
static uint32_t num(const char **p) {
    uint32_t v = 0;
    for (;; (*p)++) { char c = **p; if (c >= '0' && c <= '9') v = v * 16 + (uint32_t)(c - '0'); else if (c >= 'a' && c <= 'f') v = v * 16 + (uint32_t)(c - 'a' + 10); else return v; }
}
static int has(const char *s, const char *w) { for (; *s; s++) { int i = 0; while (w[i] && s[i] == w[i]) i++; if (!w[i]) return 1; } return 0; }
static void line(const char *l, uint32_t sp) {
    const char *p = l;
    uint32_t lo = num(&p); if (*p != '-') return; p++;
    uint32_t hi = num(&p); if (*p != ' ') return; p++;
    int x = p[0] && p[1] && p[2] == 'x'; while (*p && *p != ' ') p++; while (*p == ' ') p++;
    uint32_t off = num(&p);
    for (int f = 0; f < 2; f++) { while (*p == ' ') p++; while (*p && *p != ' ') p++; }     /* device, inode */
    while (*p == ' ') p++;
    if (sp >= lo && sp < hi) stack_end = hi;
    if (has(p, "libc++")) { out("aemu-abort: map "); out(l); out("\n"); }
    if (x && ncode < 256) {
        code[ncode].lo = lo; code[ncode].hi = hi; code[ncode].off = off;
        int i = 0; for (; p[i] && i < 95; i++) code[ncode].path[i] = p[i]; code[ncode].path[i] = 0; ncode++;
    }
}
static void maps(uint32_t sp) {
    static char buf[1024], l[256];
    int fd = open("/proc/self/maps", 0), n = 0; long k;
    if (fd < 0) { out("aemu-abort: cannot open maps\n"); return; }
    while ((k = read(fd, buf, sizeof buf)) > 0)
        for (long i = 0; i < k; i++) {
            if (buf[i] == '\n') { l[n] = 0; line(l, sp); n = 0; } else if (n < 255) l[n++] = buf[i];
        }
    close(fd);
}
static int frame(const char *what, uint32_t a) {
    for (int i = 0; i < ncode; i++) if (a >= code[i].lo && a < code[i].hi) {
        out("aemu-abort: "); out(what); out(" "); hex(a); out(" "); out(code[i].path); out("+"); hex(a - code[i].lo + code[i].off); out("\n");
        return 1;
    }
    return 0;
}
static void on_abort(int sig, void *info, void *uc) {
    (void)sig; (void)info;
    const uint32_t *w = uc;                     /* ARM ucontext: flags, link, stack[3], trap, error, oldmask, r0..r15 */
    uint32_t sp = w[21], lr = w[22], pc = w[23];
    ncode = 0; stack_end = 0;
    out("aemu-abort: begin\n");
    maps(sp);
    frame("pc", pc); frame("lr", lr);
    int shown = 0;
    for (uint32_t a = sp & ~3u; a + 4 <= stack_end && a - sp < 65536 && shown < 120; a += 4) shown += frame("stack", *(const uint32_t *)(uintptr_t)a);
    out("aemu-abort: end\n");
}
__attribute__((constructor)) static void abortdiag_init(void) {
    /* the diagnostic is for releases with libc++ (5.0 on); below that, do nothing while the library loads */
    char sdk[92] = "";
    __system_property_get("ro.build.version.sdk", sdk);
    int api = 0;
    for (const char *c = sdk; *c >= '0' && *c <= '9'; c++) api = api * 10 + (*c - '0');
    if (api < 21) return;
    const char *n = prog_name(), *w = "surfaceflinger";
    for (const char *c = n; *c; c++) if (*c == '/') n = c + 1;      /* 8.1 answers with the whole path */
    while (*w && *n == *w) { n++; w++; }
    if (*w || *n) return;
    struct { void (*fn)(int, void *, void *); unsigned long flags; void *restorer; unsigned long mask[2]; } sa = { on_abort, 4 /* SA_SIGINFO */, 0, { 0, 0 } };
    sys3(174 /* rt_sigaction */, 6 /* SIGABRT */, (long)&sa, 0, 8);
    out("aemu-abort: handler installed\n");
}
