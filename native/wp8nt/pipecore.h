/* Guest-only named pipe namespace: host-side core.
 * Nothing here touches guest memory, so it is also built by pipecore_test.c.
 *
 * A pipe instance is a pair of abstract AF_UNIX names that every guest process of one boot
 * sees and that disappear with the process holding them:
 *   wp8nt-pipe.<boot>.<hash of name>.<n>        taken for as long as the instance exists
 *   the same with "+" at the end                bound and listening while a client may connect
 * Byte pipes use SOCK_STREAM, message pipes SOCK_SEQPACKET. Names never leave the app's
 * network namespace and no host file is created.
 * Design follows the idea used by WinDroid's pipe.cpp; no code was copied from it. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define PIPE_MAX_INSTANCES 254
#define PIPE_NAME_MAX 240

#define PS_NOT_FOUND 0xc0000034u
#define PS_INVALID_PARAMETER 0xc000000du
#define PS_NAME_INVALID 0xc0000033u
#define PS_PIPE_BUSY 0xc00000aeu
#define PS_INSTANCE_NOT_AVAILABLE 0xc00000abu
#define PS_ACCESS_DENIED 0xc0000022u

typedef struct {
    int messages;          /* 0 byte stream, 1 message */
    uint32_t max_instances;/* 0xffffffff means unlimited */
} PipeSpec;

typedef struct {
    char canon[PIPE_NAME_MAX]; /* upper-cased, aliases resolved */
    uint32_t index;            /* instance number */
    int marker;                /* holds the instance name */
    int listener;              /* bound with "+" and listening, or -1 */
    int messages;
} PipeInstance;

/* Strip \Device\NamedPipe\ or \??\PIPE\ and canonicalize. Returns 0 on success, else an NTSTATUS. */
static uint32_t pipe_canonical(const char *path, char *out, size_t size) {
    static const char *roots[] = {"\\Device\\NamedPipe\\", "\\??\\PIPE\\", "\\GLOBAL??\\PIPE\\"};
    const char *leaf = NULL;
    for (size_t i = 0; i < 3 && !leaf; i++) {
        size_t n = strlen(roots[i]);
        if (!strncasecmp(path, roots[i], n)) leaf = path + n;
    }
    if (!leaf) return PS_NOT_FOUND;
    size_t len = strlen(leaf);
    if (!len || len >= size || leaf[len - 1] == '\\' || strstr(leaf, "\\\\")) return PS_NAME_INVALID;
    for (size_t i = 0; i < len; i++) out[i] = (leaf[i] >= 'a' && leaf[i] <= 'z') ? leaf[i] - 32 : leaf[i];
    out[len] = 0;
    /* Npfs\Aliases from the stock registry: these names reach another pipe. */
    static const char *lsass[] = {"PROTECTED_STORAGE", "NETLOGON", "LSARPC", "SAMR"};
    for (size_t i = 0; i < 4; i++)
        if (!strcmp(out, lsass[i])) { strcpy(out, "LSASS"); return 0; }
    if (!strcmp(out, "SVCCTL")) strcpy(out, "NTSVCS");
    return 0;
}

static void pipe_address(char *out, size_t size, const uint8_t boot[8], const char *canon, uint32_t n, int listen) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char *p = canon; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
    uint64_t b;
    memcpy(&b, boot, 8);
    snprintf(out, size, "wp8nt-pipe.%016llx.%016llx.%u%s", (unsigned long long)b, (unsigned long long)h, n, listen ? "+" : "");
}

static socklen_t pipe_sockaddr(struct sockaddr_un *a, const char *name) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    size_t n = strlen(name);
    memcpy(a->sun_path + 1, name, n);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

static int pipe_bound(int type, const char *name) {
    int s = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct sockaddr_un a;
    socklen_t n = pipe_sockaddr(&a, name);
    if (!bind(s, (struct sockaddr *)&a, n)) return s;
    int e = errno;
    close(s);
    errno = e;
    return -1;
}

static int pipe_type(int messages) { return messages ? SOCK_SEQPACKET : SOCK_STREAM; }

static int pipe_listen_on(PipeInstance *p, const uint8_t boot[8]) {
    char name[160];
    pipe_address(name, sizeof name, boot, p->canon, p->index, 1);
    int s = pipe_bound(pipe_type(p->messages), name);
    if (s < 0) return 0;
    if (listen(s, 1)) { close(s); return 0; }
    fcntl(s, F_SETFL, O_NONBLOCK);
    p->listener = s;
    return 1;
}

/* Create the lowest free instance. Returns 0 or an NTSTATUS. */
static uint32_t pipe_create(PipeInstance *p, const uint8_t boot[8], const char *canon, const PipeSpec *spec) {
    uint32_t limit = spec->max_instances > PIPE_MAX_INSTANCES ? PIPE_MAX_INSTANCES : spec->max_instances;
    if (!limit) return PS_INVALID_PARAMETER;
    memset(p, 0, sizeof *p);
    p->marker = p->listener = -1;
    p->messages = spec->messages;
    snprintf(p->canon, sizeof p->canon, "%s", canon);
    for (uint32_t n = 0; n < limit; n++) {
        char name[160];
        pipe_address(name, sizeof name, boot, canon, n, 0);
        int m = pipe_bound(SOCK_DGRAM, name);
        if (m < 0) {
            if (errno == EADDRINUSE) continue;
            return PS_ACCESS_DENIED;
        }
        p->marker = m;
        p->index = n;
        if (!pipe_listen_on(p, boot)) {
            close(m);
            p->marker = -1;
            return PS_ACCESS_DENIED;
        }
        return 0;
    }
    return PS_INSTANCE_NOT_AVAILABLE;
}

/* Client side: connect to a listening instance. On success *fd is the data socket. */
static uint32_t pipe_connect(int *fd, const uint8_t boot[8], const char *canon, int *messages_out) {
    int seen = 0;
    for (int pass = 0; pass < 2; pass++) {
        int messages = pass; /* the type is not known to a client: try a byte pipe, then a message pipe */
        for (uint32_t n = 0; n < PIPE_MAX_INSTANCES; n++) {
            char name[160];
            pipe_address(name, sizeof name, boot, canon, n, 0);
            int probe = pipe_bound(SOCK_DGRAM, name);
            if (probe >= 0) { close(probe); continue; } /* free, so no such instance */
            seen = 1;
            pipe_address(name, sizeof name, boot, canon, n, 1);
            int s = socket(AF_UNIX, pipe_type(messages) | SOCK_CLOEXEC, 0);
            if (s < 0) return PS_ACCESS_DENIED;
            struct sockaddr_un a;
            socklen_t len = pipe_sockaddr(&a, name);
            if (!connect(s, (struct sockaddr *)&a, len)) { *fd = s; if (messages_out) *messages_out = messages; return 0; }
            close(s);
        }
    }
    return seen ? PS_PIPE_BUSY : PS_NOT_FOUND;
}

/* How many instances of a pipe exist right now. */
static uint32_t pipe_count(const uint8_t boot[8], const char *canon) {
    uint32_t c = 0;
    for (uint32_t n = 0; n < PIPE_MAX_INSTANCES; n++) {
        char name[160];
        pipe_address(name, sizeof name, boot, canon, n, 0);
        int probe = pipe_bound(SOCK_DGRAM, name);
        if (probe >= 0) close(probe); else c++;
    }
    return c;
}

/* Server side: take a waiting client. Returns the data socket or -1. The instance stops listening, so
 * a second client sees it busy until pipe_disconnect. */
static int pipe_accept(PipeInstance *p) {
    if (p->listener < 0) return -1;
    int d = accept4(p->listener, NULL, NULL, SOCK_CLOEXEC);
    if (d < 0) return -1;
    close(p->listener);
    p->listener = -1;
    return d;
}

static int pipe_relisten(PipeInstance *p, const uint8_t boot[8]) {
    return p->listener >= 0 || pipe_listen_on(p, boot);
}

static void pipe_destroy(PipeInstance *p) {
    if (p->listener >= 0) close(p->listener);
    if (p->marker >= 0) close(p->marker);
    p->listener = p->marker = -1;
}
