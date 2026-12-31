// The 32-bit ABI has calls arm64 never had. Each is rewritten here into the call the engine's dispatch already knows.
// Returns the number to dispatch, or -1 with *done holding the result.
static long arm_normalize(long nr, long *a, long *done) {
    long p0 = a[0], p1 = a[1], p2 = a[2];
#define AT3(n, x, y, z) do { a[0] = (x); a[1] = (y); a[2] = (z); a[3] = a[4] = a[5] = 0; return (n); } while (0)
#define AT4(n, x, y, z, u) do { a[0] = (x); a[1] = (y); a[2] = (z); a[3] = (u); a[4] = a[5] = 0; return (n); } while (0)
#define AT5(n, x, y, z, u, v) do { a[0] = (x); a[1] = (y); a[2] = (z); a[3] = (u); a[4] = (v); a[5] = 0; return (n); } while (0)
    switch (nr) {
    case NR_open: AT4(NR_openat, AT_FDCWD, p0, p1, p2);
    case NR_creat: AT4(NR_openat, AT_FDCWD, p0, 01101 /*O_WRONLY|O_CREAT|O_TRUNC*/, p1);
    case NR_link: AT5(NR_linkat, AT_FDCWD, p0, AT_FDCWD, p1, 0);
    case NR_unlink: AT3(NR_unlinkat, AT_FDCWD, p0, 0);
    case NR_rmdir: AT3(NR_unlinkat, AT_FDCWD, p0, 0x200 /*AT_REMOVEDIR*/);
    case NR_mknod: AT4(NR_mknodat, AT_FDCWD, p0, p1, p2);
    case NR_chmod: AT3(NR_fchmodat, AT_FDCWD, p0, p1);
    case NR_access: AT4(NR_faccessat, AT_FDCWD, p0, p1, 0);
    case NR_rename: AT5(NR_renameat, AT_FDCWD, p0, AT_FDCWD, p1, 0);
    case NR_mkdir: AT3(NR_mkdirat, AT_FDCWD, p0, p1);
    case NR_symlink: AT3(NR_symlinkat, p0, AT_FDCWD, p1);
    case NR_readlink: AT4(NR_readlinkat, AT_FDCWD, p0, p1, p2);
    case NR_stat64: AT4(NR_newfstatat, AT_FDCWD, p0, p1, 0);
    case NR_lstat64: AT4(NR_newfstatat, AT_FDCWD, p0, p1, 0x100 /*AT_SYMLINK_NOFOLLOW*/);
    case NR_chown32: AT5(NR_fchownat, AT_FDCWD, p0, p1, p2, 0);
    case NR_lchown32: AT5(NR_fchownat, AT_FDCWD, p0, p1, p2, 0x100);
    case NR_truncate64:                                     // (path, pad, low, high)
        if (a[3] || a[2] < 0) { *done = -EINVAL; return -1; }
        AT3(NR_truncate, p0, p2, 0);
    case NR_dup2:
        if (p0 == p1) { long r = S3(NR_fcntl, p0, 1 /*F_GETFD*/, 0); *done = r < 0 ? r : p0; return -1; }
        AT3(NR_dup3, p0, p1, 0);
    case NR_utimes: *done = -ENOSYS; return -1;             // (bionic uses utimensat)
    }
    return nr;
#undef AT3
#undef AT4
#undef AT5
}
