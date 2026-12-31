/*
 * A guest process must not outlive the app process of its machine: after a crash, a force stop or an uninstall
 * nobody is left to stop it, and it goes on burning CPU and filling unlinked files.
 *
 * No polling, no /proc, no pid or start time to compare. The app process (OrphanGuard.kt) holds an exclusive fcntl lock on a
 * private lock file for as long as it lives; the kernel drops that lock however the process ends (crash, SIGKILL, low
 * memory killer, uninstall). Every translator process blocks on a shared lock of the same file, so it is released at the
 * very moment the owner is gone, and then ends itself. While the owner lives the lock cannot be taken, so nothing can
 * look dead by mistake (hidden /proc entries, a reused pid, a slow phone).
 *
 * GUEST_VM_OWNER=<pid>-<starttime>;<lock file path>  (set by OrphanGuard.kt; the part before ';' is only informative).
 * No path, or any error here (cannot open, cannot lock): no check at all. Only a lock that was granted ends the process.
 */
#include "qemu/osdep.h"
#include <pthread.h>
#include "guest_lifeline.h"

static int lock_fd = -1;
/* identity of the lock file. The guest shares our descriptor table and can close or dup3() over the number; a read lock on whatever
 * file then sits there is granted at once, which would pass for "the owner is gone" and kill the process with SIGKILL. */
static dev_t lock_dev;
static ino_t lock_ino;

static bool lock_fd_is_ours(void)
{
    struct stat st;
    return fstat(lock_fd, &st) == 0 && st.st_dev == lock_dev && st.st_ino == lock_ino;
}

/* a read lock on the whole file: blocking (wait) or not; conflicts only with the owner's write lock */
static int read_lock(int fd, bool wait)
{
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_RDLCK;
    fl.l_whence = SEEK_SET;
    return fcntl(fd, wait ? F_SETLKW : F_SETLK, &fl);
}

static void owner_gone(void)
{
    fprintf(stderr, "guest_lifeline: the owning app process is gone, ending pid %d\n", (int)getpid());
    kill(getpid(), SIGKILL);
}

static void *lifeline_thread(void *unused)
{
    int r;
    do {
        r = read_lock(lock_fd, true);         /* blocks until the owner's lock is released */
    } while (r < 0 && errno == EINTR);
    if (r == 0 && lock_fd_is_ours()) {
        owner_gone();
    }
    return NULL;                               /* an error (the guest closed the descriptor...) is not a death */
}

static void spawn_thread(void)
{
    sigset_t all, old;
    pthread_t t;
    pthread_attr_t attr;

    /* the new thread inherits a full mask, so no guest signal is ever delivered to it */
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &attr, lifeline_thread, NULL) != 0) {
        fprintf(stderr, "guest_lifeline: no watcher thread\n");
    }
    pthread_attr_destroy(&attr);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}

void guest_lifeline_start(void)
{
    const char *v = getenv("GUEST_VM_OWNER");
    const char *path = v ? strchr(v, ';') : NULL;
    if (!path || !path[1]) {
        return;
    }
    path++;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return;
    }
    /* the guest shares our descriptor table: keep the descriptor far above the numbers a guest hands out or sweeps */
    int hi = fcntl(fd, F_DUPFD_CLOEXEC, 900);
    if (hi >= 0) {
        close(fd);
        fd = hi;
    }
    if (read_lock(fd, false) == 0) {
        /* the shared lock was free: the owner holds it from before it starts any guest, so it is already gone */
        owner_gone();
    }
    if (errno != EAGAIN && errno != EACCES) {
        close(fd);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return;
    }
    lock_dev = st.st_dev;
    lock_ino = st.st_ino;
    lock_fd = fd;
    spawn_thread();
    /* a forked child has only the forking thread; it shares the descriptor */
    pthread_atfork(NULL, NULL, spawn_thread);
}
