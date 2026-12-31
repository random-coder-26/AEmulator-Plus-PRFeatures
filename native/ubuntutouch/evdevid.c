/* Added for AEmulator Plus, 2026-12-21. GPL-3.0.
 * Ubuntu Touch only, preloaded into the guest (glibc armhf). The translator already answers open() and the EVIOC* questions of
 * /dev/input/event0, but the descriptor it hands out is a socket and the node in the tree is an empty file. The socket is also made non-blocking when asked (see mark). libinput stat()s the node and
 * fstat()s the descriptor, and looks the device up in udev by that number (UbuntuTouch.prepareTouchInput: /sys/dev/char/13:64), so both
 * must say "character device 13:64". */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))
#define NODE "/dev/input/event0"
#define NEXT(name) do { if (!real) real = dlsym(RTLD_NEXT, name); } while (0)
/* open() and friends are looked up once, before the program starts: a first call that looks its real function up can come while another
 * thread holds the loader's lock and waits for this one (Unity8 hung before Mir started, 2026-12-23) */
static int (*real_open)(const char *, int, ...), (*real_open64)(const char *, int, ...);
static int (*real_open_2)(const char *, int), (*real_open64_2)(const char *, int);
static int (*real_close)(int);
static ssize_t (*real_write)(int, const void *, size_t);
static int (*real_openat)(int, const char *, int, ...), (*real_openat64)(int, const char *, int, ...);
static int (*real_rename)(const char *, const char *), (*real_renameat)(int, const char *, int, const char *);
static int (*real_unlink)(const char *), (*real_unlinkat)(int, const char *, int);
static void say(const char *what, int err);
/* Trace (2026-12-26): what touches the first-run marker and Qt's temporary files, to see how wizard-has-run comes out empty. At most
 * TRACE_MAX lines per process. */
#define TRACE_MAX 300
static volatile char traced[1024];        /* descriptors of a traced file */
static volatile int trace_lines;
static int hot(const char *p) { return p && (strstr(p, "wizard-has-run") || strstr(p, "qt_temp.")); }
static void trace(const char *what, const char *a, const char *b, long v) {
    if (trace_lines >= TRACE_MAX) return;
    trace_lines++;
    char m[320];
    snprintf(m, sizeof m, "trace %s %s%s%s (%ld)", what, a ? a : "", b ? " -> " : "", b ? b : "", v);
    say(m, 0);
}
static void find_real(void) {
    if (!real_open) real_open = dlsym(RTLD_NEXT, "open");
    if (!real_open64) real_open64 = dlsym(RTLD_NEXT, "open64");
    if (!real_open_2) real_open_2 = dlsym(RTLD_NEXT, "__open_2");
    if (!real_open64_2) real_open64_2 = dlsym(RTLD_NEXT, "__open64_2");
    if (!real_close) real_close = dlsym(RTLD_NEXT, "close");
    if (!real_write) real_write = dlsym(RTLD_NEXT, "write");
    if (!real_openat) real_openat = dlsym(RTLD_NEXT, "openat");
    if (!real_openat64) real_openat64 = dlsym(RTLD_NEXT, "openat64");
    if (!real_rename) real_rename = dlsym(RTLD_NEXT, "rename");
    if (!real_renameat) real_renameat = dlsym(RTLD_NEXT, "renameat");
    if (!real_unlink) real_unlink = dlsym(RTLD_NEXT, "unlink");
    if (!real_unlinkat) real_unlinkat = dlsym(RTLD_NEXT, "unlinkat");
}

static volatile char ours[1024];          /* descriptors that are the touch device */
static int is_node(const char *p) { return p && !strcmp(p, NODE); }
static int is_ours(int fd) { return fd >= 0 && fd < (int)sizeof ours && ours[fd]; }
/* The translator's socket is a blocking one whatever open() asked for (Android's EventHub polls first and does not care). libevdev reads
 * until EAGAIN, so Mir's input thread would hang in read(): the caller's O_NONBLOCK is applied here. */
static int mark(const char *p, int flags, int fd) {
    if (hot(p)) {
        trace(fd >= 0 ? "open" : "open failed", p, 0, fd >= 0 ? flags : errno);
        if (fd >= 0 && fd < (int)sizeof traced) traced[fd] = 1;
    }
    if (fd < 0 || fd >= (int)sizeof ours) return fd;
    ours[fd] = is_node(p);
    if (ours[fd] && (flags & O_NONBLOCK)) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

#define OPEN(name, real)                                                                    \
    EXPORT int name(const char *p, int flags, ...) {                                        \
        mode_t m = 0;                                                                       \
        if (flags & O_CREAT) { va_list a; va_start(a, flags); m = va_arg(a, mode_t); va_end(a); } \
        if (!real) find_real();                                                             \
        return mark(p, flags, real(p, flags, m));                                           \
    }
OPEN(open, real_open)
OPEN(open64, real_open64)
/* what _FORTIFY_SOURCE builds (Ubuntu's) call for open(path, flags) */
#define OPEN2(name, real)                                                                   \
    EXPORT int name(const char *p, int flags) {                                             \
        if (!real) find_real();                                                             \
        return mark(p, flags, real(p, flags));                                              \
    }
OPEN2(__open_2, real_open_2)
OPEN2(__open64_2, real_open64_2)

EXPORT int close(int fd) {
    if (!real_close) find_real();
    if (is_ours(fd)) ours[fd] = 0;
    if (fd >= 0 && fd < (int)sizeof traced && traced[fd]) {
        struct stat64 st;
        long size = fstat64(fd, &st) == 0 ? (long)st.st_size : -1;
        trace("close, size", 0, 0, size);
        traced[fd] = 0;
    }
    return real_close(fd);
}

#define AS_EVENT0(b) do { (b)->st_mode = S_IFCHR | 0660; (b)->st_rdev = makedev(13, 64); } while (0)
/* glibc before 2.33 (xenial's is 2.23): stat() and fstat() are these */
#define XSTAT(name, type, argtype, test)                                                    \
    EXPORT int name(int v, argtype a, struct type *b) {                                     \
        static int (*real)(int, argtype, struct type *);                                    \
        NEXT(#name);                                                                        \
        int rc = real(v, a, b);                                                             \
        if (rc == 0 && test(a)) AS_EVENT0(b);                                               \
        return rc;                                                                          \
    }
XSTAT(__xstat, stat, const char *, is_node)
XSTAT(__xstat64, stat64, const char *, is_node)
XSTAT(__fxstat, stat, int, is_ours)
XSTAT(__fxstat64, stat64, int, is_ours)

/* Not touch, but the same preload (added 2026-12-23): GLib's D-Bus clients (accounts-daemon, the accounts library in Unity8, dconf) open a
 * connection by sending their credentials as SCM_CREDENTIALS. The translator says the guest is root while the phone knows an app's user, so
 * the kernel refuses the claim ("Error sending credentials: Operation not permitted"). The message is always sent without it: the bus reads
 * who is there from the socket (SO_PEERCRED). Other ancillary data (file descriptors) stays. One line per process says what happened. */
static void say(const char *what, int err) {
    char b[160];
    int n = snprintf(b, sizeof b, "aemu-preload[%d %s]: %s%s%s\n", (int)getpid(), program_invocation_short_name, what,
                     err ? ": " : "", err ? strerror(err) : "");
    if (!real_write) find_real();
    if (n > 0 && real_write(2, b, (size_t)n < sizeof b ? (size_t)n : sizeof b) < 0) { /* nothing to tell it to */ }
}
__attribute__((constructor)) static void loaded(void) { find_real(); say("loaded", 0); }

EXPORT ssize_t sendmsg(int fd, const struct msghdr *msg, int flags) {
    static ssize_t (*real)(int, const struct msghdr *, int);
    static int told;
    NEXT("sendmsg");
    if (!msg || !msg->msg_controllen) return real(fd, msg, flags);
    struct msghdr m = *msg;
    int creds = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS) creds = 1;
    if (!creds) return real(fd, msg, flags);
    char *keep = malloc(msg->msg_controllen);
    if (!keep) return real(fd, msg, flags);
    size_t len = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS) continue;
        memcpy(keep + len, c, c->cmsg_len);
        len += CMSG_ALIGN(c->cmsg_len);
    }
    m.msg_control = len ? keep : 0;
    m.msg_controllen = len;
    ssize_t n = real(fd, &m, flags);
    int e = errno;
    if (!told) { told = 1; say("login sent without credentials", n < 0 ? e : 0); }
    free(keep);
    errno = e;
    return n;
}

/* Android refuses hard links to an app. Qt finishes QFile::copy() by link()ing its temporary file into place; refused, it fell back to a
 * second copy that left the file empty and reported failure. The first-run wizard records that it is done that way, so Unity8 went on
 * counting it as running: wallpaper and panel, no launcher (2026-12-24). A refused link is made as a copy: created exclusively, as link()
 * would, so it still fails when the name is taken (lock files rely on that). */
/* A hard link shares the inode, and Qt writes the rest of its temporary file (its buffer is flushed on close) AFTER it has linked it into
 * place: a copy made at link() time was empty (wizard-has-run, 0 bytes, 2026-12-26 16:49 even though the copy fallback ran). Qt's own
 * temporary file (qt_temp.XXXXXX) is therefore moved, not copied: Qt's open descriptor follows the inode to its new name, and the old name
 * it removes afterwards is already gone. The name is still taken exclusively first, as link() would. Anything else is copied. */
static int is_qt_temp(const char *p) {
    const char *b = strrchr(p, '/');
    return !strncmp(b ? b + 1 : p, "qt_temp.", 8);
}
static int move_for_link(int olddir, const char *old, int newdir, const char *new) {
    struct stat64 st;
    if (fstatat64(olddir, old, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) return -2;
    int hold = openat(newdir, new, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 07777);
    if (hold < 0) return -1;                       /* taken (EEXIST) or not allowed: link()'s answer */
    close(hold);
    if (renameat(olddir, old, newdir, new) != 0) {
        int e = errno;
        unlinkat(newdir, new, 0);
        errno = e;
        return e == EXDEV ? -2 : -1;
    }
    return 0;
}
static int copy_for_link(int olddir, const char *old, int newdir, const char *new, int follow) {
    if (is_qt_temp(old)) {
        int r = move_for_link(olddir, old, newdir, new);
        if (r != -2) return r;
    }
    int in = openat(olddir, old, O_RDONLY | O_CLOEXEC | (follow ? 0 : O_NOFOLLOW));
    if (in < 0) return -1;
    struct stat64 st;
    int out = -1, e = EPERM;
    if (fstat64(in, &st) == 0 && S_ISREG(st.st_mode)) {
        out = openat(newdir, new, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 07777);
        e = errno;
    }
    if (out >= 0) {
        char buf[8192];
        ssize_t n;
        e = 0;
        while ((n = read(in, buf, sizeof buf)) != 0) {
            if (n < 0 || write(out, buf, (size_t)n) != n) { e = n < 0 || errno ? errno : EIO; break; }
        }
        if (!e && fchmod(out, st.st_mode & 07777) != 0) e = 0;        /* the mode is a nicety */
        close(out);
        if (e) unlinkat(newdir, new, 0);
    }
    close(in);
    errno = e;
    return e ? -1 : 0;
}
static int refused(int err) {
    static int told;
    if (err != EPERM && err != EACCES && err != ENOSYS) return 0;
    if (!told) { told = 1; say("hard link refused, copying instead", err); }
    return 1;
}

EXPORT int link(const char *old, const char *new) {
    static int (*real)(const char *, const char *);
    NEXT("link");
    int rc = real(old, new);
    if (hot(old) || hot(new)) trace(rc ? "link failed" : "link", old, new, rc ? errno : 0);
    if (rc != 0 && (hot(old) || hot(new)) && refused(errno)) {
        int r = copy_for_link(AT_FDCWD, old, AT_FDCWD, new, 0);
        trace("link emulated", old, new, r ? errno : 0);
        return r;
    }
    return rc == 0 || !refused(errno) ? rc : copy_for_link(AT_FDCWD, old, AT_FDCWD, new, 0);
}
EXPORT int linkat(int olddir, const char *old, int newdir, const char *new, int flags) {
    static int (*real)(int, const char *, int, const char *, int);
    NEXT("linkat");
    int rc = real(olddir, old, newdir, new, flags);
    return rc == 0 || !refused(errno) || (flags & ~AT_SYMLINK_FOLLOW) ? rc : copy_for_link(olddir, old, newdir, new, flags & AT_SYMLINK_FOLLOW);
}

/* The same refusal through the raw system call. glibc 2.23 (Ubuntu 16.04) has no renameat2() or a wrapper for it, so Qt 5.12 reaches
 * renameat2(RENAME_NOREPLACE), which QFile::copy and QTemporaryFile::rename use to put a file in place without overwriting, with syscall(),
 * and some paths use syscall(link/linkat) too. link() above never saw those (no "hard link refused" line in the 2026-12-26 log, and the
 * wizard's wizard-has-run stayed empty). They are handled here: the real call first; refused or not implemented, a NOREPLACE rename is
 * made as an exclusive copy of the file and the removal of the old name, a link as the copy alone. Every failure of these calls is logged
 * once with its number and errno, so that the next log says what Qt really does. */
#ifndef __NR_link
#define __NR_link 9
#endif
#ifndef __NR_linkat
#define __NR_linkat 330
#endif
#ifndef __NR_renameat2
#define __NR_renameat2 382
#endif
#define AEMU_NOREPLACE 1
static void note_failure(long nr, int err) {
    static int told[4];
    int i = nr == __NR_link ? 0 : nr == __NR_linkat ? 1 : 2;
    if (told[i]++) return;
    char b[96];
    snprintf(b, sizeof b, "syscall %ld failed", nr);
    say(b, err);
}
EXPORT long syscall(long nr, ...) {
    static long (*real)(long, ...);
    NEXT("syscall");
    va_list ap;
    va_start(ap, nr);
    long a[6];
    for (int i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);
    long rc = real(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    {   /* every number seen once: the calls Qt makes that no wrapper above knows */
        static unsigned char seen[1024];
        if (nr >= 0 && nr < (long)sizeof seen && !seen[nr]) { seen[nr] = 1; char m[48]; snprintf(m, sizeof m, "syscall() first use of %ld, rc %ld", nr, rc); say(m, rc < 0 ? errno : 0); }
    }
    if (rc >= 0 || (nr != __NR_link && nr != __NR_linkat && nr != __NR_renameat2)) return rc;
    int e = errno;
    note_failure(nr, e);
    if (e != EPERM && e != EACCES && e != ENOSYS && e != EINVAL) { errno = e; return rc; }
    if (nr == __NR_link) {
        say("link (syscall) refused, copying instead", e);
        return copy_for_link(AT_FDCWD, (const char *)a[0], AT_FDCWD, (const char *)a[1], 0);
    }
    if (nr == __NR_linkat) {
        if ((a[4] & ~AT_SYMLINK_FOLLOW) != 0) { errno = e; return rc; }
        say("linkat (syscall) refused, copying instead", e);
        return copy_for_link((int)a[0], (const char *)a[1], (int)a[2], (const char *)a[3], (int)(a[4] & AT_SYMLINK_FOLLOW));
    }
    /* renameat2: only the no-replace form is made here (an exchange, or a whiteout, stays refused) */
    if (nr == __NR_renameat2 && a[4] == AEMU_NOREPLACE) {
        say("renameat2 NOREPLACE refused, copying instead", e);
        if (copy_for_link((int)a[0], (const char *)a[1], (int)a[2], (const char *)a[3], 0) != 0) return -1;
        unlinkat((int)a[0], (const char *)a[1], 0);
        return 0;
    }
    errno = e;
    return rc;
}

EXPORT ssize_t write(int fd, const void *buf, size_t n) {
    if (!real_write) find_real();
    ssize_t rc = real_write(fd, buf, n);
    if (fd >= 0 && fd < (int)sizeof traced && traced[fd]) trace("write", 0, 0, (long)rc);
    return rc;
}
#define OPENAT(name, real)                                                                  \
    EXPORT int name(int dir, const char *p, int flags, ...) {                               \
        mode_t m = 0;                                                                       \
        if (flags & O_CREAT) { va_list a; va_start(a, flags); m = va_arg(a, mode_t); va_end(a); } \
        if (!real) find_real();                                                             \
        return mark(p, flags, real(dir, p, flags, m));                                      \
    }
OPENAT(openat, real_openat)
OPENAT(openat64, real_openat64)
EXPORT int rename(const char *a, const char *b) {
    if (!real_rename) find_real();
    int rc = real_rename(a, b);
    if (hot(a) || hot(b)) trace(rc ? "rename failed" : "rename", a, b, rc ? errno : 0);
    return rc;
}
EXPORT int renameat(int d1, const char *a, int d2, const char *b) {
    if (!real_renameat) find_real();
    int rc = real_renameat(d1, a, d2, b);
    if (hot(a) || hot(b)) trace(rc ? "renameat failed" : "renameat", a, b, rc ? errno : 0);
    return rc;
}
EXPORT int unlink(const char *a) {
    if (!real_unlink) find_real();
    int rc = real_unlink(a);
    if (hot(a)) trace("unlink", a, 0, rc ? errno : 0);
    return rc;
}
EXPORT int unlinkat(int d, const char *a, int flags) {
    if (!real_unlinkat) find_real();
    int rc = real_unlinkat(d, a, flags);
    if (hot(a)) trace("unlinkat", a, 0, rc ? errno : 0);
    return rc;
}

/* ubuntu-app-launch's cgmanager is at a fixed path under /sys, which is the phone's. The stand-in (cgstub.py) listens in /tmp. */
EXPORT int connect(int fd, const struct sockaddr *addr, socklen_t len) {
    static int (*real)(int, const struct sockaddr *, socklen_t);
    NEXT("connect");
    if (addr && addr->sa_family == AF_UNIX && len > sizeof(sa_family_t)) {
        const struct sockaddr_un *u = (const struct sockaddr_un *)addr;
        static const char cg[] = "/sys/fs/cgroup/cgmanager/sock";
        if (!strncmp(u->sun_path, cg, sizeof cg)) {
            struct sockaddr_un to = { 0 };
            to.sun_family = AF_UNIX;
            strcpy(to.sun_path, "/tmp/aemu-cgm");
            return real(fd, (const struct sockaddr *)&to, sizeof to);
        }
    }
    return real(fd, addr, len);
}

/* Who is at the other end of a socket. The translator tells the guest it is root, but SO_PEERCRED gives the phone's app user, so a server
 * that asks refuses its own clients: Upstart rejected every initctl (REJECTED EXTERNAL, 2026-12-26). A peer with this app's own user is
 * reported as the guest's user. The own user is read off a socket pair of this process; anyone else's answer stays as it is. */
EXPORT int getsockopt(int fd, int level, int name, void *value, socklen_t *len) {
    static int (*real)(int, int, int, void *, socklen_t *);
    NEXT("getsockopt");
    int rc = real(fd, level, name, value, len);
    if (rc == 0 && level == SOL_SOCKET && name == SO_PEERCRED && value && len && *len >= sizeof(struct ucred)) {
        int saved = errno, pair[2];
        struct ucred own;
        socklen_t n = sizeof own;
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0) {
            struct ucred *peer = value;
            if (real(pair[0], SOL_SOCKET, SO_PEERCRED, &own, &n) == 0 && peer->uid == own.uid) {
                peer->uid = geteuid();
                peer->gid = getegid();
            }
            close(pair[0]);
            close(pair[1]);
        }
        errno = saved;
    }
    return rc;
}

/* waitid(WNOHANG) with nothing to report must leave si_pid 0. The translator copies out whatever was on its stack instead (seen: signo 65,
 * a negative pid): Upstart took it for a child with an unknown state and aborted ("Not reached assertion failed in nih_child_poll",
 * 2026-12-26). A real report is always SIGCHLD; anything else is cleared. */
EXPORT int waitid(idtype_t type, id_t id, siginfo_t *info, int options) {
    static int (*real)(idtype_t, id_t, siginfo_t *, int);
    NEXT("waitid");
    if (info) memset(info, 0, sizeof *info);
    int rc = real(type, id, info, options);
    if (rc == 0 && info && info->si_signo != SIGCHLD) memset(info, 0, sizeof *info);
    return rc;
}
