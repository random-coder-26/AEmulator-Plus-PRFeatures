// AEmulator Plus, 2026-12-26 (test): fill compressed system files when the guest opens them.
// A packed file stays at its path as an empty (sparse) file of the same size and inode, so stat, directory listings,
// symlinks and ownership need no work. Its content is <root>/../pack/<inode>.z, described by <inode>.m
// ("size mtime mode path"). After an open the file is filled in place, under flock of the .z file:
// .ok = filled, .busy = a fill or an emptying was interrupted.
// Two builds of this file:
//  - the 64-bit runners (all releases): no libc, every system call goes through sc() (the runner's, inside its
//    seccomp-allowed range). The 32-bit translators they start (qemu-arm, the A32 JIT, qemu-i386) make their system
//    calls through that filter too, so this covers them as well.
//  - libqemu_aemuplus_* (32-bit machines, which have no runner): ZPK_HOSTED, linked with libc
//    (native/qemu_kk_new_aemuplus/src/guest_zpack.c).
#ifdef ZPK_HOSTED
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd/zstd.h"
#include "zpack.h"

static long sc(long nr, long a, long b, long c, long d, long e, long f) {
    long r = syscall(nr, a, b, c, d, e, f);
    return r == -1 ? -(long)errno : r;
}
typedef struct stat zpk_stat;
#else
#include <stddef.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>
#include "zpack.h"

long sc(long nr, long a, long b, long c, long d, long e, long f);
// arm64 system call numbers and structures (no libc headers here)
enum {
    SYS_faccessat = 48, SYS_ftruncate = 46, SYS_fchmod = 52, SYS_openat = 56, SYS_close = 57, SYS_read = 63, SYS_write = 64,
    SYS_fstat = 80, SYS_utimensat = 88, SYS_flock = 32, SYS_unlinkat = 35, SYS_munmap = 215, SYS_mmap = 222,
};
enum { PROT_READ = 1, PROT_WRITE = 2, MAP_SHARED = 1, MAP_PRIVATE = 2, MAP_ANONYMOUS = 0x20 };
typedef struct kst {
    unsigned long st_dev, st_ino; unsigned st_mode, st_nlink, st_uid, st_gid; unsigned long st_rdev, pad1; long st_size;
    int st_blksize, pad2; long st_blocks, st_atime_, atn, st_mtime_, mtn, st_ctime_, ctn; unsigned u4, u5;
} zpk_stat;
#define st_mtime st_mtime_
#endif
#define SC(n, a, b, c, d) sc(n, (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define AT_CWD (-100)
#define MIN_SIZE (64 * 1024)

static char g_pack[600];
static int g_packlen;

static char *put(char *o, const char *s) { while (*s) *o++ = *s++; *o = 0; return o; }
static char *num(char *o, unsigned long v, unsigned base) {
    char t[24]; int n = 0;
    do { t[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
    while (n) *o++ = t[--n];
    *o = 0; return o;
}
static unsigned long dec(const char **p) {
    unsigned long v = 0;
    while (**p >= '0' && **p <= '9') v = v * 10 + (unsigned long)(*(*p)++ - '0');
    if (**p == ' ') (*p)++;
    return v;
}
static void name(char *out, unsigned long ino, const char *ext) {
    char *o = put(out, g_pack); *o++ = '/'; o = num(o, ino, 16); put(o, ext);
}
static int exists(const char *p) { return SC(SYS_faccessat, AT_CWD, p, 0, 0) == 0; }

void zpk_init(const char *root) {
    int n = 0; while (root[n]) n++;
    while (n && root[n - 1] == '/') n--;
    while (n && root[n - 1] != '/') n--;              // the folder that holds root/
    g_packlen = 0;
    if (!n || n > 560) return;
    for (int i = 0; i < n; i++) g_pack[i] = root[i];
    put(g_pack + n, "pack");
    if (exists(g_pack)) g_packlen = n + 4;
}

static int die(const char *what) {
    long n = 0; while (what[n]) n++;
    SC(SYS_write, 2, what, n, 0);
    return -1;
}

static int fill(long fd, int zfd, unsigned long size) {
    zpk_stat z;
    if (SC(SYS_fstat, zfd, &z, 0, 0) != 0 || z.st_size <= 0) return die("aemu pack: no data\n");
    char self[40]; num(put(self, "/proc/self/fd/"), (unsigned long)fd, 10);
    long w = SC(SYS_openat, AT_CWD, self, 02000002 /* O_RDWR|O_CLOEXEC */, 0);
    if (w < 0) return die("aemu pack: cannot write file\n");
    int rc = -1;
    size_t ws = ZSTD_estimateDCtxSize();
    long src = sc(SYS_mmap, 0, z.st_size, PROT_READ, MAP_PRIVATE, zfd, 0);
    long work = sc(SYS_mmap, 0, (long)ws, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    long dst = SC(SYS_ftruncate, w, size, 0, 0) == 0 ? sc(SYS_mmap, 0, (long)size, PROT_READ | PROT_WRITE, MAP_SHARED, w, 0) : -1;
    if ((unsigned long)src < -4095UL && (unsigned long)work < -4095UL && (unsigned long)dst < -4095UL) {
        ZSTD_DCtx *d = ZSTD_initStaticDCtx((void *)work, ws);
        if (d) {
            size_t got = ZSTD_decompressDCtx(d, (void *)dst, size, (const void *)src, (size_t)z.st_size);
            if (!ZSTD_isError(got) && got == size) rc = 0;
        }
    }
    if ((unsigned long)src < -4095UL) SC(SYS_munmap, src, z.st_size, 0, 0);
    if ((unsigned long)work < -4095UL) SC(SYS_munmap, work, ws, 0, 0);
    if ((unsigned long)dst < -4095UL) SC(SYS_munmap, dst, size, 0, 0);
    SC(SYS_close, w, 0, 0, 0);
    return rc ? die("aemu pack: decompression failed\n") : 0;
}

void zpk_hydrate(long fd) {
    zpk_stat st;
    if (!g_packlen || fd < 0 || SC(SYS_fstat, fd, &st, 0, 0) != 0) return;
    if ((st.st_mode & 0170000) != 0100000) return;
    char z[640], m[640], ok[640], busy[640];
    name(z, st.st_ino, ".z");
    long zfd = SC(SYS_openat, AT_CWD, z, 02000000 /* O_RDONLY|O_CLOEXEC */, 0);
    if (zfd < 0) return;                                // not a packed file
    zpk_stat zs;
    // the same inode number on another filesystem (sdcard, tmpfs) is another file
    if (SC(SYS_fstat, zfd, &zs, 0, 0) != 0 || zs.st_dev != st.st_dev) { SC(SYS_close, zfd, 0, 0, 0); return; }
    long locked;
    // a signal without SA_RESTART must not leave the file empty
    do locked = SC(SYS_flock, zfd, 2 /* LOCK_EX */, 0, 0); while (locked == -4 /* EINTR */);
    if (locked == 0) {
        name(m, st.st_ino, ".m"); name(ok, st.st_ino, ".ok"); name(busy, st.st_ino, ".busy");
        char meta[64] = {0};
        long mf = SC(SYS_openat, AT_CWD, m, 02000000, 0);
        if (mf >= 0 && !exists(ok) && SC(SYS_read, mf, meta, sizeof meta - 1, 0) > 0 && SC(SYS_fstat, fd, &st, 0, 0) == 0) {
            const char *p = meta;
            unsigned long size = dec(&p), mtime = dec(&p), mode = dec(&p);
            int interrupted = exists(busy);
            // another size or time: not the placeholder any more (rewritten, or a recycled inode)
            if (size >= MIN_SIZE && (interrupted || ((unsigned long)st.st_size == size && (unsigned long)st.st_mtime == mtime))) {
                long b = SC(SYS_openat, AT_CWD, busy, 02000101 /* O_WRONLY|O_CREAT|O_CLOEXEC */, 0600);
                if (b >= 0) SC(SYS_close, b, 0, 0, 0);
                if (!(mode & 0200)) SC(SYS_fchmod, fd, mode | 0200, 0, 0);
                if (fill(fd, (int)zfd, size) == 0) {
                    struct { long s, n; } t[2] = { { (long)mtime, 0 }, { (long)mtime, 0 } };
                    SC(SYS_utimensat, fd, 0, t, 0);
                    long o = SC(SYS_openat, AT_CWD, ok, 02000101, 0600);
                    if (o >= 0) SC(SYS_close, o, 0, 0, 0);
                    SC(SYS_unlinkat, AT_CWD, busy, 0, 0);
                }
                if (!(mode & 0200)) SC(SYS_fchmod, fd, mode, 0, 0);
            }
        }
        if (mf >= 0) SC(SYS_close, mf, 0, 0, 0);
    }
    // explicit: a child forked by another thread may still hold a copy of the descriptor
    SC(SYS_flock, zfd, 8 /* LOCK_UN */, 0, 0);
    SC(SYS_close, zfd, 0, 0, 0);
}

#ifndef ZPK_HOSTED
// referenced by zstd's allocating entry points, which are never called here
void *malloc(size_t n) { (void)n; return 0; }
void *calloc(size_t n, size_t m) { (void)n; (void)m; return 0; }
void free(void *p) { (void)p; }
#endif
