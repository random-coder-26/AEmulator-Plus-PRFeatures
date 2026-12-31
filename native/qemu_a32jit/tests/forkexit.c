/* What ART's zygote does: end a thread, wait until /proc/self/stat counts one thread, fork, start a thread in the child.
 * Build: arm-linux-gnueabihf-gcc -O2 -static -o forkexit forkexit.c -lpthread    Exit status 0 and "ok": no hang. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void *nop(void *a) { return a; }

static int threads(void)
{
    char b[1024] = {0};
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f || !fgets(b, sizeof b, f)) exit(2);
    fclose(f);
    char *p = strrchr(b, ')') + 2;                  /* field 3 */
    for (int i = 3; i < 20; i++) p = strchr(p, ' ') + 1;
    return atoi(p);
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 3000;
    for (int i = 0; i < n; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, nop, NULL)) return 2;
        pthread_detach(t);
        while (threads() != 1) ;
        pid_t pid = fork();
        if (pid < 0) return 2;
        if (!pid) {
            if (pthread_create(&t, NULL, nop, NULL)) _exit(2);
            pthread_join(t, NULL);
            _exit(0);
        }
        int st, ms = 0;
        pid_t got;
        /* a stuck child has signals blocked (it is inside QEMU), so the parent times it out, not alarm() */
        while (!(got = waitpid(pid, &st, WNOHANG)) && ms < 5000) { usleep(1000); ms++; }
        if (!got) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
        if (got < 0) return 2;
        if (!WIFEXITED(st) || WEXITSTATUS(st)) {
            printf("HANG/FAIL at fork %d (status %#x)\n", i, st);
            return 1;
        }
    }
    printf("ok, %d forks\n", n);
    return 0;
}
