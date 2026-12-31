// ARM EABI (32-bit) system call numbers and kernel layouts for the native32 engine. The counterpart of the arm64
// NR_* enum in native/guest64/<tag>/run64.c: same names, ARM numbers, so the engine code reads the same.
#ifndef AEMU_ABI_ARM_H
#define AEMU_ABI_ARM_H
enum {
    NR_restart_syscall = 0, NR_read = 3, NR_write = 4, NR_open = 5, NR_close = 6, NR_creat = 8, NR_link = 9, NR_unlink = 10,
    NR_execve = 11, NR_chdir = 12, NR_mknod = 14, NR_chmod = 15, NR_lseek = 19, NR_getpid = 20, NR_mount = 21, NR_umount = 22, NR_umount2 = 52, NR_access = 33,
    NR_kill = 37, NR_rename = 38, NR_mkdir = 39, NR_rmdir = 40, NR_dup = 41, NR_ioctl = 54, NR_umask = 60, NR_chroot = 61,
    NR_dup2 = 63, NR_getppid = 64, NR_symlink = 83, NR_readlink = 85, NR_reboot = 88, NR_munmap = 91, NR_truncate = 92,
    NR_ftruncate = 93, NR_fchmod = 94, NR_statfs = 266 /* statfs64(path, size, buf) */, NR_sysinfo_ = 116, NR_clone = 120, NR_mprotect = 125, NR_fchdir = 133,
    NR_personality = 136, NR_madvise = 220, NR_uname_ = 122, NR_writev = 146, NR_mlock = 150, NR_mlockall = 152, NR_sched_setscheduler = 156,
    NR_sched_yield = 158, NR_nanosleep = 162, NR_prctl = 172, NR_rt_sigaction = 174, NR_rt_sigprocmask = 175,
    NR_sigaction_ = 67 /* old_sigaction: 32-bit mask */, NR_sigprocmask_ = 126 /* 32-bit set */,
    NR_pread64 = 180, NR_pwrite64 = 181, NR_getcwd = 183, NR_capget = 184, NR_capset = 185, NR_sigaltstack = 186,
    NR_mmap = 192 /* mmap2: the offset is in pages */, NR_truncate64 = 193, NR_stat64 = 195, NR_lstat64 = 196, NR_fstat = 197 /* fstat64 */,
    NR_lchown32 = 198, NR_getuid = 199, NR_getgid = 200, NR_geteuid = 201, NR_getegid = 202, NR_setreuid = 203,
    NR_setregid = 204, NR_getgroups = 205, NR_setgroups = 206, NR_fchown = 207, NR_setresuid = 208, NR_getresuid = 209,
    NR_setresgid = 210, NR_getresgid = 211, NR_chown32 = 212, NR_setuid = 213, NR_setgid = 214, NR_setfsuid = 215,
    NR_setfsgid = 216, NR_getdents64 = 217, NR_mincore = 219, NR_fcntl = 221 /* fcntl64 */, NR_gettid = 224,
    NR_setxattr = 226, NR_lsetxattr = 227, NR_fsetxattr = 228, NR_getxattr = 229, NR_lgetxattr = 230, NR_fgetxattr = 231,
    NR_listxattr = 232, NR_llistxattr = 233, NR_flistxattr = 234, NR_removexattr = 235, NR_lremovexattr = 236,
    NR_fremovexattr = 237, NR_exit_group = 248, NR_timer_create = 257, NR_clock_gettime = 263,
    NR_tgkill = 268, NR_utimes = 269, NR_socket = 281, NR_bind = 282, NR_connect = 283, NR_listen = 284, NR_getsockname = 286,
    NR_getpeername = 287, NR_socketpair = 288, NR_sendto = 290, NR_shutdown = 293, NR_setsockopt = 294,
    NR_getsockopt = 295, NR_sendmsg = 296, NR_recvmsg = 297, NR_inotify_add_watch = 317, NR_openat = 322,
    NR_mkdirat = 323, NR_mknodat = 324, NR_fchownat = 325, NR_newfstatat = 327 /* fstatat64 */, NR_unlinkat = 328,
    NR_renameat = 329, NR_linkat = 330, NR_symlinkat = 331, NR_readlinkat = 332, NR_fchmodat = 333, NR_faccessat = 334,
    NR_unshare = 337, NR_getcpu = 345, NR_utimensat = 348, NR_timerfd_create = 350, NR_dup3 = 358, NR_setns = 375,
    NR_process_vm_readv = 376, NR_renameat2 = 382, NR_seccomp = 383, NR_memfd_create = 385, NR_execveat = 387,
    NR_mlock2 = 390, NR_statx = 397, NR_faccessat2 = 439,
};

// struct stat64 of ARM EABI (what fstat64 / fstatat64 fill), with the field names the engine uses for arm64's struct stat
struct kstat {
    unsigned long long st_dev; unsigned char pad0[4]; unsigned int st_ino32, st_mode, st_nlink, st_uid, st_gid;
    unsigned long long st_rdev; unsigned char pad3[4]; long long st_size; unsigned int st_blksize;
    unsigned long long st_blocks; int at; unsigned int atn; int mt; unsigned int mtn; int ct; unsigned int ctn;
    unsigned long long st_ino;
};
_Static_assert(sizeof(struct kstat) == 104 && __builtin_offsetof(struct kstat, st_size) == 48 &&
               __builtin_offsetof(struct kstat, st_ino) == 96, "struct stat64");
#endif
