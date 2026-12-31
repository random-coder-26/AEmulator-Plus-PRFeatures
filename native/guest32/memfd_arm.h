// memfd_create is Linux 3.17; most ARM32 Android kernels are older. There the object is a file under the image's
// dev/, removed at once: it has a size, can be mapped shared and passed over a socket like a memfd. No seals
// (F_ADD_SEALS fails, and the ashmem protection mask then lives in the file mode, as the arm64 engine's fallback does).
    long r = S2(NR_memfd_create, name, flags);
    if (r != -ENOSYS) return r;
    static volatile u32 seq_no;
    char p[640], d[24], *n;
    uw o = g_rootlen;
    if (o + 80 > sizeof p) return -ENAMETOOLONG;
    memcpy(p, g_root, o);
    memcpy(p + o, "/dev/.aemu-shm-", 15); o += 15;
    uw l = slen(name); if (l > 24) l = 24;
    memcpy(p + o, name, l); o += l;
    p[o++] = '.'; n = utoa((uw)S0(NR_getpid), d + sizeof d); memcpy(p + o, n, slen(n)); o += slen(n);
    p[o++] = '.'; n = utoa(__atomic_add_fetch(&seq_no, 1, __ATOMIC_RELAXED), d + sizeof d); memcpy(p + o, n, slen(n) + 1);
    r = S4(NR_openat, AT_FDCWD, p, 02 /*O_RDWR*/ | 0100 /*O_CREAT*/ | 01000 /*O_TRUNC*/ | ((flags & 1) ? 02000000 : 0), 0600);
    if (r >= 0) S3(NR_unlinkat, AT_FDCWD, p, 0);
    return r;
