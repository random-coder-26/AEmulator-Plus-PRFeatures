/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * dhdrun for the KK engine: the launcher in front of a guest program. Replaces the prebuilt libdhdrun_kk.so, which has no
 * source; reverse engineered from its arm64 build.
 *
 *   dhdrun <property area file> <descriptor> <program> [arguments...]
 *
 *   - maps the property area file to <descriptor> and sets ANDROID_PROPERTY_WORKSPACE=<descriptor>,<size>
 *   - DHD_ENV_<NAME>=<value>: passed on as <NAME>=<value>
 *   - DHD_SOCK_<name>=<path>[,<octal mode>]: creates the init-style listening socket and sets ANDROID_SOCKET_<name>=<fd>
 *   - execs <program> with the remaining arguments
 *
 * Exit codes: 2 usage, 3 property area, 4 exec failed. A socket that cannot be made is reported and skipped.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

extern char **environ;

#define MAX_ENV 16
#define MAX_SOCK 8

/* copies of the variables that start with prefix: environ changes while they are processed */
static int collect(const char *prefix, char **out, int max) {
    size_t len = strlen(prefix);
    int n = 0;
    for (char **e = environ; e && *e && n < max; e++)
        if (!strncmp(*e, prefix, len) && (out[n] = strdup(*e))) n++;
    return n;
}

static void keep_across_exec(int fd) {
    int f = fcntl(fd, F_GETFD);
    if (f >= 0) fcntl(fd, F_SETFD, f & ~FD_CLOEXEC);
}

static void pass_environment(void) {
    char *vars[MAX_ENV];
    int n = collect("DHD_ENV_", vars, MAX_ENV);
    for (int i = 0; i < n; i++) {
        char *eq = strchr(vars[i], '=');
        if (eq) {
            *eq = 0;
            if (vars[i][8]) {
                setenv(vars[i] + 8, eq + 1, 1);
                unsetenv(vars[i]);
            }
        }
        free(vars[i]);
    }
}

/* every directory named before the last one of the path (the prebuilt stops one level short of the socket) */
static void make_parents(const char *path) {
    char dir[4096];
    const char *slash = strrchr(path, '/');
    if (!slash || (size_t)(slash - path) >= sizeof dir) return;
    memcpy(dir, path, (size_t)(slash - path));
    dir[slash - path] = 0;
    for (char *p = dir[0] ? dir + 1 : dir; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(dir, 0755);
        *p = '/';
    }
}

static void make_socket(const char *name, const char *path, mode_t mode) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    size_t len = strlen(path);
    if (len >= sizeof a.sun_path) {
        fprintf(stderr, "dhdrun: socket path longer than %zu: %s\n", sizeof a.sun_path - 1, path);
        return;
    }
    memcpy(a.sun_path, path, len + 1);
    make_parents(path);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "dhdrun: socket: %s\n", strerror(errno));
        return;
    }
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) {
        fprintf(stderr, "dhdrun: bind %s: %s\n", path, strerror(errno));
        close(fd);
        return;
    }
    if (chmod(path, mode)) fprintf(stderr, "dhdrun: chmod %s: %s\n", path, strerror(errno));
    if (listen(fd, 8)) {
        fprintf(stderr, "dhdrun: listen %s: %s\n", path, strerror(errno));
        close(fd);
        return;
    }
    keep_across_exec(fd);
    char var[128], num[16];
    snprintf(var, sizeof var, "ANDROID_SOCKET_%s", name);
    snprintf(num, sizeof num, "%d", fd);
    setenv(var, num, 1);
    fprintf(stderr, "dhdrun: socket %s -> %s, descriptor %d\n", name, path, fd);
}

static void create_sockets(void) {
    char *vars[MAX_SOCK];
    int n = collect("DHD_SOCK_", vars, MAX_SOCK);
    for (int i = 0; i < n; i++) {
        char *eq = strchr(vars[i], '=');
        if (eq) {
            *eq = 0;
            char *path = eq + 1, *comma = strrchr(path, ',');
            mode_t mode = 0666;
            if (comma) {
                *comma = 0;
                mode = (mode_t)strtol(comma + 1, NULL, 8);
            }
            if (vars[i][9] && *path) make_socket(vars[i] + 9, path, mode);
            unsetenv(vars[i]);
        }
        free(vars[i]);
    }
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fputs("dhdrun <area file> <descriptor> <program> [arguments...]\n", stderr);
        return 2;
    }
    setpgid(0, 0);
    int want = atoi(argv[2]);
    if (want < 3 || want > 1000) {
        fprintf(stderr, "dhdrun: descriptor %d out of range (3..1000)\n", want);
        return 2;
    }
    int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "dhdrun: cannot open the property area %s: %s\n", argv[1], strerror(errno));
        return 3;
    }
    struct stat st;
    if (fstat(fd, &st)) {
        fprintf(stderr, "dhdrun: fstat of the area: %s\n", strerror(errno));
        return 3;
    }
    if (fd == want) {
        keep_across_exec(want);
    } else {
        if (dup2(fd, want) < 0) {
            fprintf(stderr, "dhdrun: dup2 %d -> %d: %s\n", fd, want, strerror(errno));
            return 3;
        }
        close(fd);
    }

    pass_environment();
    create_sockets();

    char area[64];
    snprintf(area, sizeof area, "%d,%lld", want, (long long)st.st_size);
    if (setenv("ANDROID_PROPERTY_WORKSPACE", area, 1)) {
        fprintf(stderr, "dhdrun: setenv: %s\n", strerror(errno));
        return 3;
    }
    execv(argv[3], argv + 3);
    fprintf(stderr, "dhdrun: cannot run %s: %s\n", argv[3], strerror(errno));
    return 4;
}
