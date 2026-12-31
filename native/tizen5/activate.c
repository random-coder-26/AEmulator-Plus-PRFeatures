/*
 * Added for AEmulator Plus. GPL-3.0.
 *
 * aemu-activate MODE:PATH [MODE:PATH ...] -- COMMAND [ARGS]
 * What systemd does for a socket-activated service: the sockets are bound and listening before the program runs, which finds them as
 * descriptors 3, 4, ... named by LISTEN_FDS / LISTEN_PID (sd_listen_fds). Tizen's cynara and security-manager end at once without them.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

static void mkdirs(char *path)
{
    char *p;
    for (p = path + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(path, 0755); *p = '/'; }
}

int main(int argc, char **argv)
{
    int i, n = 0, cmd = 0;
    for (i = 1; i < argc; i++) if (!strcmp(argv[i], "--")) { cmd = i + 1; break; }
    if (!cmd || cmd >= argc) { fprintf(stderr, "usage: aemu-activate MODE:PATH... -- COMMAND\n"); return 2; }
    for (i = 1; i < cmd - 1; i++) {
        char *spec = strdup(argv[i]), *path = strchr(spec, ':');
        struct sockaddr_un a;
        int fd, want = 3 + n;
        mode_t mode;
        if (!path) return 2;
        *path++ = 0;
        mode = (mode_t)strtol(spec, NULL, 8);
        mkdirs(strdup(path));
        unlink(path);
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        strncpy(a.sun_path, path, sizeof a.sun_path - 1);
        if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || chmod(path, mode) != 0 || listen(fd, 128) != 0) {
            fprintf(stderr, "aemu-activate: %s: %s\n", path, strerror(errno));
            return 1;
        }
        if (fd != want) { dup2(fd, want); close(fd); }
        else { int fl = fcntl(fd, F_GETFD); (void)fl; }
        /* the descriptor must survive the exec */
        {
            fcntl(want, F_SETFD, 0);
        }
        n++;
    }
    {
        char buf[32];
        snprintf(buf, sizeof buf, "%d", n);
        setenv("LISTEN_FDS", buf, 1);
        snprintf(buf, sizeof buf, "%d", (int)getpid());
        setenv("LISTEN_PID", buf, 1);
    }
    execv(argv[cmd], argv + cmd);
    fprintf(stderr, "aemu-activate: %s: %s\n", argv[cmd], strerror(errno));
    return 127;
}
