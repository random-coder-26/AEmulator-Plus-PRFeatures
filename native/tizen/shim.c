/*
 * Added for AEmulator Plus, 2026-12-26. GPL-3.0.
 *
 * libaemu_tizen.so, preloaded into every Tizen program (/etc/ld.so.preload). The guest is one unprivileged process per program on the
 * host: it has no SMACK and cannot become another user. Tizen's daemons treat a refusal of either as fatal (amd and launchpad will not
 * create their sockets without a SMACK label), so the calls that only ask for those succeed here without doing anything.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>

#define SECURITY(n) (strncmp(n, "security.", 9) == 0)

#define REAL(ret, name, args) static ret (*real) args; if (!real) real = (ret (*) args)dlsym(RTLD_NEXT, #name)

int setxattr(const char *p, const char *n, const void *v, size_t s, int f) {
    if (SECURITY(n)) return 0;
    REAL(int, setxattr, (const char *, const char *, const void *, size_t, int));
    return real(p, n, v, s, f);
}
int lsetxattr(const char *p, const char *n, const void *v, size_t s, int f) {
    if (SECURITY(n)) return 0;
    REAL(int, lsetxattr, (const char *, const char *, const void *, size_t, int));
    return real(p, n, v, s, f);
}
int fsetxattr(int fd, const char *n, const void *v, size_t s, int f) {
    if (SECURITY(n)) return 0;
    REAL(int, fsetxattr, (int, const char *, const void *, size_t, int));
    return real(fd, n, v, s, f);
}
/*
 * Reading a label: libsmack takes "no such attribute" as "no label" and anything else as a failure. Android refuses an app
 * the security.SMACK64* names, and launchpad then does not start the program (black screen). Added 2026-12-30.
 */
ssize_t getxattr(const char *p, const char *n, void *v, size_t s) {
    if (SECURITY(n)) { errno = ENODATA; return -1; }
    REAL(ssize_t, getxattr, (const char *, const char *, void *, size_t));
    return real(p, n, v, s);
}
ssize_t lgetxattr(const char *p, const char *n, void *v, size_t s) {
    if (SECURITY(n)) { errno = ENODATA; return -1; }
    REAL(ssize_t, lgetxattr, (const char *, const char *, void *, size_t));
    return real(p, n, v, s);
}
ssize_t fgetxattr(int fd, const char *n, void *v, size_t s) {
    if (SECURITY(n)) { errno = ENODATA; return -1; }
    REAL(ssize_t, fgetxattr, (int, const char *, void *, size_t));
    return real(fd, n, v, s);
}
int setuid(uid_t u) { (void)u; return 0; }
int setgid(gid_t g) { (void)g; return 0; }
int setreuid(uid_t r, uid_t e) { (void)r; (void)e; return 0; }
int setregid(gid_t r, gid_t e) { (void)r; (void)e; return 0; }
int setresuid(uid_t r, uid_t e, uid_t s) { (void)r; (void)e; (void)s; return 0; }
int setresgid(gid_t r, gid_t e, gid_t s) { (void)r; (void)e; (void)s; return 0; }
int setgroups(size_t n, const gid_t *l) { (void)n; (void)l; return 0; }
int initgroups(const char *u, gid_t g) { (void)u; (void)g; return 0; }

/* libsharedrule-client asks the SMACK rule daemon to open a path between two apps; amd refuses to start the app when that fails */
int sharedrule_manager_load_sharedrule(void *m, const char *a, const char *b) { (void)m; (void)a; (void)b; return 0; }

/*
 * Android refuses hard links in an app's files (SELinux), and the X server will not start without one: it writes its lock file and
 * link()s it into place ("Can't read lock file /tmp/.X0-lock"). A refused link becomes a copy that fails, like link(), when the new
 * name exists. Added 2026-12-27.
 */
static int link_copy(int olddir, const char *from, int newdir, const char *to) {
    char buf[4096];
    ssize_t n = 0;
    int in = openat(olddir, from, O_RDONLY | O_NOFOLLOW), out, e;
    if (in < 0) return -1;
    struct stat st;
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) { close(in); errno = EPERM; return -1; }
    out = openat(newdir, to, O_WRONLY | O_CREAT | O_EXCL, st.st_mode & 0777);
    if (out < 0) { e = errno; close(in); errno = e; return -1; }
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, n) != n) { n = -1; break; }
    e = errno;
    close(in);
    close(out);
    if (n < 0) { unlinkat(newdir, to, 0); errno = e; return -1; }
    return 0;
}
static int refused(int e) { return e == EACCES || e == EPERM || e == ENOSYS || e == EOPNOTSUPP; }

int linkat(int olddir, const char *from, int newdir, const char *to, int flags) {
    REAL(int, linkat, (int, const char *, int, const char *, int));
    int r = real(olddir, from, newdir, to, flags);
    if (r == 0 || !refused(errno)) return r;
    return link_copy(olddir, from, newdir, to);
}
int link(const char *from, const char *to) {
    REAL(int, link, (const char *, const char *));
    int r = real(from, to);
    if (r == 0 || !refused(errno)) return r;
    return link_copy(AT_FDCWD, from, AT_FDCWD, to);
}

/*
 * dlog, Tizen's log. Kept in /tmp/dlog.txt (no more is added once it reaches 256 KiB): errors and worse from every
 * program, every priority from amd. Rebuilt from the compiled libaemu_tizen.so.
 */
#include <stdarg.h>
#include <stdio.h>
#define DLOG_FILE "/tmp/dlog.txt"
#define DLOG_MAX (256 * 1024)
static int dlog_keep(int prio, const char *tag, const char *fmt, va_list ap) {
    int saved = errno, n, m, fd;
    char line[768];
    struct stat st;
    if (prio <= 5 && strcmp(program_invocation_short_name, "amd") != 0) return 0;
    n = snprintf(line, 160, "%d %s %s: ", (int)getpid(), program_invocation_short_name, tag ? tag : "?");
    if (n >= 160) n = 159;
    m = vsnprintf(line + n, sizeof line - 1 - n, fmt ? fmt : "", ap);
    if (m > 0) n += m;
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    fd = open(DLOG_FILE, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        if (fstat(fd, &st) == 0 && st.st_size < DLOG_MAX && write(fd, line, n) != n) n = 0;
        close(fd);
    }
    errno = saved;
    return n;
}
#define DLOG_BODY va_list ap; va_start(ap, fmt); int r = dlog_keep(prio, tag, fmt, ap); va_end(ap); return r
int __dlog_print(int id, int prio, const char *tag, const char *fmt, ...) { (void)id; DLOG_BODY; }
int dlog_print(int prio, const char *tag, const char *fmt, ...) { DLOG_BODY; }
int __dlog_vprint(int id, int prio, const char *tag, const char *fmt, va_list ap) { (void)id; return dlog_keep(prio, tag, fmt, ap); }
int dlog_vprint(int prio, const char *tag, const char *fmt, va_list ap) { return dlog_keep(prio, tag, fmt, ap); }

/*
 * Android does not let an app read /proc/cmdline, and amd (Tizen's application manager) takes a failed open of it as fatal
 * ("__init: Assertion `ret == 0'"). It is answered from a file of the guest's own. Added 2026-12-27.
 */
#include <stdarg.h>
#include <stdio.h>
#define CMDLINE_FILE "/opt/aemu/cmdline"
static const char *cmdline_path(const char *p) { return p && strcmp(p, "/proc/cmdline") == 0 ? CMDLINE_FILE : p; }

FILE *fopen64(const char *p, const char *m) {
    REAL(FILE *, fopen64, (const char *, const char *));
    return real(cmdline_path(p), m);
}
FILE *fopen(const char *p, const char *m) {
    REAL(FILE *, fopen, (const char *, const char *));
    return real(cmdline_path(p), m);
}
int open64(const char *p, int flags, ...) {
    REAL(int, open64, (const char *, int, ...));
    mode_t mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, mode_t); va_end(ap); }
    return real(cmdline_path(p), flags, mode);
}
int open(const char *p, int flags, ...) {
    REAL(int, open, (const char *, int, ...));
    mode_t mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, mode_t); va_end(ap); }
    return real(cmdline_path(p), flags, mode);
}

#ifdef AEMU_NO_EGL
/*
 * Tizen 2.2 watches: whoever asks for EGL directly is told there is no display, so the Mali driver behind it is never started
 * (it aborts without its kernel device). Added 2026-12-30.
 */
void *eglGetDisplay(void *native) { return 0; }
unsigned int eglInitialize(void *display, int *major, int *minor) { return 0; }
#endif
