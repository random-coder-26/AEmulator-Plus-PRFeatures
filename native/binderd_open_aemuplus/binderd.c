/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * binderd for the 32-bit guests: the binder driver in user space, speaking the "shim <-> binderd" protocol of
 * native/qemu_kk_new_aemuplus/src/binder_proto.h. Replaces the prebuilt libbinderd_kk.so, which has no source.
 * Written from that header and from the disassembly of the prebuilt (including its one-way routing patch,
 * tools/patch_binderd_oneway.py). This is a reimplementation by reverse engineering, not a clean-room one.
 *
 *   binderd -s <socket> [-v] [-l <log>]        env BINDERD_ASYNC_OFF=1: do not serialize one-way calls per node
 *
 * Single thread, one poll loop. The host may be 32 or 64 bit: every wire field has a fixed width.
 *
 * Log lines that BinderGuard.kt parses are kept word for word (Russian); do not translate them.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../qemu_kk_new_aemuplus/src/binder_proto.h"

#define MAX_CONN 512
#define MAX_PROC 192
#define MAX_NODE 8192
#define MAX_REF 32768
#define MAX_TXN 4096
#define MAX_MSG 0x200000u
#define RX_STEP 0x4000u
/* the prebuilt kept 8 and lost the rest; the protocol header promises SB_MAXFDS */
#define MAXFDS SB_MAXFDS

#define NODE_LOCK_SECS 5
#define STALE_WORK_SECS 10
#define STUCK_TXN_SECS 20

struct proc;
struct conn;
struct node;

struct txn {                        /* a two-way call that is waiting for its reply */
    int used, reported;
    time_t since;
    struct conn *from;              /* NULL once the caller's thread is gone */
    struct proc *to;
    struct node *node;
    uint32_t code, flags;
    struct txn *next;               /* under this one on the receiving thread's stack */
};

struct work {                       /* queued for a process */
    struct work *next;
    struct txn *txn;
    uint16_t type;
    uint32_t code;
    int counted, oneway;
    struct node *node;
    int nfds, fds[MAXFDS];
    uint32_t len;
    void *data;
    time_t since;
    int reported;
};

struct conn {                       /* one guest thread */
    int used, fd;
    struct proc *proc;
    uint32_t tid, seq;
    int looper, waiting, pending;   /* pending: own calls without a reply */
    int bell;                       /* the connection that only wakes the guest's poll() */
    struct node *async;             /* node whose one-way call this thread is running */
    struct txn *stack;              /* calls this thread is serving */
    uint8_t *rx;
    size_t cap, len;
    int fds[MAXFDS], nfds;
};

struct proc {
    int used;
    uint32_t pid, uid, gid, next_handle, max_threads;
    int loopers, spawn_asked;
    struct work *head, *tail;
};

struct node {                       /* a local binder object */
    int used;
    uint64_t id;
    struct proc *proc;
    uint64_t ptr, cookie;
    int strong, weak, announced;    /* announced: the owner got BR_INCREFS / BR_ACQUIRE */
    struct conn *busy;              /* one-way calls to one node run one at a time */
    time_t busy_since;
};

struct ref {                        /* a process's handle to a node */
    int used;
    struct proc *proc;
    uint32_t handle;
    struct node *node;              /* NULL: the owner died */
    int strong, weak, death;
    uint64_t death_cookie;
};

static struct conn conns[MAX_CONN];
static struct proc procs[MAX_PROC];
static struct node nodes[MAX_NODE];
static struct ref refs[MAX_REF];
static struct txn txns[MAX_TXN];
static struct node *ctx_mgr;
static uint64_t next_node_id = 1;

static int verbose, async_off, table_full_reported;
static volatile sig_atomic_t report_wanted;
static struct {
    unsigned requeued, dead_target, bad_offset, void_handle, nested, bare_reply, stale;
} stats;

/* ------------------------------------------------------------------ logging */

static void vlog(const char *prefix, const char *fmt, va_list ap) {
    fputs(prefix, stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
}
static void __attribute__((format(printf, 1, 2))) err(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog("binderd: ", fmt, ap);
    va_end(ap);
}
static void __attribute__((format(printf, 1, 2))) lg(const char *fmt, ...) {
    if (!verbose) return;
    struct timespec t;
    char stamp[32];
    clock_gettime(CLOCK_MONOTONIC, &t);
    snprintf(stamp, sizeof stamp, "[%3ld.%03ld] ", (long)(t.tv_sec % 1000), t.tv_nsec / 1000000);
    va_list ap;
    va_start(ap, fmt);
    vlog(stamp, fmt, ap);
    va_end(ap);
}

static unsigned pid_of(const struct conn *c) { return c && c->proc ? c->proc->pid : 0; }

static void pool_report(const char *why);

static void table_full(const char *what) {
    err("out of %s", what);
    if (!table_full_reported) {
        table_full_reported = 1;
        pool_report(what);
    }
}

/* ------------------------------------------------------------------ sending */

static int write_all(int fd, const void *p, size_t n) {
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p = (const char *)p + r;
        n -= (size_t)r;
    }
    return 0;
}

static int send_msg(struct conn *c, int type, const void *body, uint32_t len, const int *fds, int nfds) {
    struct sb_hdr h = {
        .len = len + sizeof h,
        .type = (uint16_t)type,
        .nfds = (uint16_t)nfds,
        .tid = ++c->seq,
        .flags = SB_F_MAGIC | (c->proc && c->proc->head ? SB_F_MORE : 0),
    };
    c->waiting = 0;
    if (nfds > 0) {
        union {
            struct cmsghdr align;
            char buf[CMSG_SPACE(MAXFDS * sizeof(int))];
        } u;
        struct iovec iov = { &h, sizeof h };
        struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf,
                            .msg_controllen = CMSG_SPACE((size_t)nfds * sizeof(int)) };
        memset(&u, 0, sizeof u);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&m);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN((size_t)nfds * sizeof(int));
        memcpy(CMSG_DATA(cm), fds, (size_t)nfds * sizeof(int));
        ssize_t r;
        do r = sendmsg(c->fd, &m, MSG_NOSIGNAL);
        while (r < 0 && errno == EINTR);
        if (r != (ssize_t)sizeof h) {
            err("sendmsg (fds) tid=%u: %s", c->tid, r < 0 ? strerror(errno) : "short write");
            return -1;
        }
    } else if (write_all(c->fd, &h, sizeof h)) {
        err("write tid=%u: %s", c->tid, strerror(errno));
        return -1;
    }
    if (len && write_all(c->fd, body, len)) {
        err("write body tid=%u: %s", c->tid, strerror(errno));
        return -1;
    }
    return 0;
}

static void send_empty(struct conn *c, int type) { send_msg(c, type, NULL, 0, NULL, 0); }

/* ------------------------------------------------------------------ work queue */

static void push(struct proc *p, struct work *w) {
    w->next = NULL;
    if (p->head) p->tail->next = w;
    else p->head = w;
    p->tail = w;
}

static void unlink_work(struct proc *p, struct work *prev, struct work *w) {
    if (prev) prev->next = w->next;
    else p->head = w->next;
    if (p->tail == w) p->tail = prev;
}

static void free_work(struct work *w) {
    for (int i = 0; i < w->nfds; i++) close(w->fds[i]);
    free(w->data);
    free(w);
}

static struct work *new_work(int type, const void *data, uint32_t len) {
    struct work *w = calloc(1, sizeof *w);
    if (!w || !(w->data = malloc(len ? len : 1))) {
        err("no memory for work");
        free(w);
        return NULL;
    }
    w->type = (uint16_t)type;
    w->len = len;
    if (len) memcpy(w->data, data, len);
    w->since = time(NULL);
    return w;
}

/* one-way work whose node is still running the previous one-way call */
static int held_back(const struct work *w) {
    return !async_off && w->oneway && w->node && w->node->busy && w->node->busy->used;
}

static struct conn *idle_looper(struct proc *p, int skip_main) {
    for (struct conn *c = conns; c < conns + MAX_CONN; c++) {
        if (c->used && c->proc == p && c->waiting && !c->pending && !c->stack && c->looper && !c->bell &&
            !(skip_main && c->tid == p->pid))
            return c;
    }
    return NULL;
}

/* Only the callback belonging to a waiting caller may re-enter that thread.
 * A process queue can already contain unrelated transactions (including AMS
 * broadcasts) when SurfaceFlinger calls back into Window Manager. Re-evaluate
 * the route on SB_WAIT as the callback may arrive before the caller waits. */
static struct conn *callback_target(struct proc *p, const struct work *w) {
    struct conn *sender = w->txn ? w->txn->from : NULL;
    for (struct txn *t = sender ? sender->stack : NULL; t; t = t->next) {
        if (t->from && t->from->proc == p && t->from->pending)
            return t->from;
    }
    return NULL;
}

static void proc_kick(struct proc *p) {
    while (p->head) {
        struct work *prev = NULL, *w = NULL, *last = NULL;
        struct conn *c = NULL;
        for (struct work *it = p->head; it; last = it, it = it->next) {
            if (held_back(it)) continue;
            struct conn *target = callback_target(p, it);
            if (target) {
                if (!target->waiting) continue;
                w = it;
                prev = last;
                c = target;
                break;
            }
            if (!w) {
                w = it;
                prev = last;
            }
        }
        if (!w) return;

        if (!c) c = idle_looper(p, 1);
        if (!c) c = idle_looper(p, 0);

        if (!c) {
            for (struct conn *o = conns; o < conns + MAX_CONN; o++) {
                if (o->used && o->proc == p && o->waiting && o->pending && !o->bell) {
                    lg("  pid=%u/%u waits for its own reply: no work for it", p->pid, o->tid);
                    break;
                }
            }
            struct conn *bell = NULL;
            for (struct conn *o = conns; o < conns + MAX_CONN && !bell; o++)
                if (o->used && o->proc == p && o->bell) bell = o;
            if (bell) {
                send_empty(bell, SB_R_OK);
                lg("  bell pid=%u", p->pid);
            } else {
                lg("  pid=%u has no bell, work waits for an ioctl", p->pid);
            }
            if (!p->spawn_asked && p->loopers < (int)p->max_threads) {
                p->spawn_asked = 1;
                struct work *s = new_work(SB_R_SPAWN, NULL, 0);
                if (s) push(p, s);
            }
            return;
        }

        unlink_work(p, prev, w);
        struct txn *t = w->txn;
        struct node *n = w->node;
        if (t && c->stack && !c->pending) {
            stats.nested++;
            err("pid=%u/%u gets call code=%u without having answered the previous one", p->pid, c->tid, w->code);
        }
        if (t) {
            t->next = c->stack;
            c->stack = t;
        }
        if (w->type == SB_R_SPAWN) p->loopers++;

        lg("  work -> pid=%u/%u type=%u", p->pid, c->tid, w->type);
        if (send_msg(c, w->type, w->data, w->len, w->fds, w->nfds) == 0) {
            int oneway = w->oneway;
            free_work(w);
            if (oneway && n) {
                n->busy = c;
                c->async = n;
                n->busy_since = time(NULL);
            }
            continue;
        }
        if (t && c->stack == t) c->stack = t->next;
        if (w->type == SB_R_SPAWN && p->loopers > 0) p->loopers--;
        err("work not sent to pid=%u/%u (type=%u): connection is dead, requeued", p->pid, c->tid, w->type);
        stats.requeued++;
        w->next = p->head;
        p->head = w;
        if (!w->next) p->tail = w;
    }
}

/* ------------------------------------------------------------------ nodes and references */

static void node_retire(struct node *n) {
    for (struct ref *r = refs; r < refs + MAX_REF; r++) {
        if (!r->used || r->node != n) continue;
        if (r->death) {
            struct work *w = new_work(SB_R_DEAD_BINDER, &r->death_cookie, sizeof r->death_cookie);
            if (w) push(r->proc, w);
            proc_kick(r->proc);
        }
        r->node = NULL;
    }
    if (n->proc)
        for (struct work *w = n->proc->head; w; w = w->next)
            if (w->node == n) w->node = NULL;
    for (struct conn *c = conns; c < conns + MAX_CONN; c++)
        if (c->used && c->async == n) c->async = NULL;
    n->busy = NULL;
    if (ctx_mgr == n) ctx_mgr = NULL;
    n->used = 0;
}

static struct node *node_get(struct proc *p, uint64_t ptr, uint64_t cookie) {
    for (struct node *n = nodes; n < nodes + MAX_NODE; n++) {
        if (!n->used || n->proc != p || n->ptr != ptr) continue;
        if (n->cookie == cookie) return n;
        lg("node address reused: pid=%u ptr=0x%llx cookie 0x%llx -> 0x%llx", p->pid, (unsigned long long)ptr,
           (unsigned long long)n->cookie, (unsigned long long)cookie);
        node_retire(n);
        break;
    }
    for (struct node *n = nodes; n < nodes + MAX_NODE; n++) {
        if (n->used) continue;
        memset(n, 0, sizeof *n);
        n->used = 1;
        n->id = next_node_id++;
        n->proc = p;
        n->ptr = ptr;
        n->cookie = cookie;
        lg("node %llu: pid=%u ptr=0x%llx", (unsigned long long)n->id, p->pid, (unsigned long long)ptr);
        return n;
    }
    table_full("nodes");
    return NULL;
}

static struct ref *ref_by_handle(struct proc *p, uint32_t handle) {
    for (struct ref *r = refs; r < refs + MAX_REF; r++)
        if (r->used && r->proc == p && r->handle == handle) return r;
    return NULL;
}

/* the reference of p to n, made if it does not exist. Handle 0 is the context manager's. */
static struct ref *ref_get(struct proc *p, struct node *n) {
    struct ref *free_slot = NULL;
    for (struct ref *r = refs; r < refs + MAX_REF; r++) {
        if (!r->used) {
            if (!free_slot) free_slot = r;
        } else if (r->proc == p && r->node == n) {
            return r;
        }
    }
    if (!free_slot) {
        table_full("references");
        return NULL;
    }
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = 1;
    free_slot->proc = p;
    free_slot->node = n;
    if (n != ctx_mgr) {
        free_slot->handle = p->next_handle ? p->next_handle : 1;
        p->next_handle = free_slot->handle + 1;
    }
    lg("ref: pid=%u handle=%u -> node %llu", p->pid, free_slot->handle, (unsigned long long)n->id);
    return free_slot;
}

/* handle of p; handle 0 gets its reference on first use */
static struct ref *ref_lookup(struct proc *p, uint32_t handle) {
    struct ref *r = ref_by_handle(p, handle);
    if (!r && handle == 0 && ctx_mgr) r = ref_get(p, ctx_mgr);
    return r;
}

/* ------------------------------------------------------------------ object translation */

/* the owner is told before its first strong reference is used; its sending thread gets the news directly */
static void announce(struct node *n, struct conn *sender) {
    n->announced = 1;
    for (uint32_t op = SB_REF_INCREFS; op <= SB_REF_ACQUIRE; op++) {
        struct sb_ptr_cookie pc = { .op = op, .ptr = n->ptr, .cookie = n->cookie };
        if (sender && sender->used && sender->proc == n->proc) {
            send_msg(sender, SB_R_REF, &pc, sizeof pc, NULL, 0);
        } else {
            struct proc *owner = n->proc;
            struct work *w = new_work(SB_R_REF, &pc, sizeof pc);
            if (w) push(owner, w);
            proc_kick(owner);
        }
    }
}

/* Rewrite the objects of a parcel from the sender's view into the receiver's. Descriptors are picked in the order of
 * the FD objects. 0 on success. */
static int translate(struct conn *sc, struct proc *to, uint8_t *data, uint64_t size, const uint8_t *offs,
                     uint64_t count, int *out_fds, int *nout) {
    struct proc *from = sc->proc;
    int used_fds = 0;
    *nout = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t off;
        memcpy(&off, offs + i * 8, 8);
        if (size < 16 || off > size - 16 || (off & 3)) {
            stats.bad_offset++;
            err("object offset %llu outside the data (%llu bytes)", (unsigned long long)off, (unsigned long long)size);
            return -1;
        }
        struct flat_binder_object o;
        memcpy(&o, data + off, sizeof o);
        uint32_t type = o.type;

        if (type == BINDER_TYPE_HANDLE || type == BINDER_TYPE_WEAK_HANDLE) {
            struct ref *r = ref_lookup(from, o.handle);
            if (!r) {
                err("no reference handle=%u in pid=%u", o.handle, from->pid);
                return -1;
            }
            struct node *n = r->node;
            if (!n) {
                err("reference handle=%u points to a dead node", o.handle);
                return -1;
            }
            if (n->proc == to) {            /* going home: back to the local object */
                o.type = type == BINDER_TYPE_HANDLE ? BINDER_TYPE_BINDER : BINDER_TYPE_WEAK_BINDER;
                o.binder = (uint32_t)n->ptr;
                o.cookie = (uint32_t)n->cookie;
            } else {
                struct ref *tr = ref_get(to, n);
                if (!tr) return -1;
                if (type == BINDER_TYPE_HANDLE) tr->strong++, n->strong++;
                else tr->weak++, n->weak++;
                o.binder = tr->handle;
                o.cookie = 0;
            }
        } else if (type == BINDER_TYPE_BINDER || type == BINDER_TYPE_WEAK_BINDER) {
            struct node *n = node_get(from, o.binder, o.cookie);
            if (!n) return -1;
            if (n->proc == to) continue;
            struct ref *tr = ref_get(to, n);
            if (!tr) return -1;
            int announce_it = 0;
            if (type == BINDER_TYPE_BINDER) {
                tr->strong++, n->strong++;
                o.type = BINDER_TYPE_HANDLE;
                announce_it = !n->announced;
            } else {
                tr->weak++, n->weak++;
                o.type = BINDER_TYPE_WEAK_HANDLE;
            }
            o.binder = tr->handle;
            o.cookie = 0;
            memcpy(data + off, &o, sizeof o);
            if (announce_it) announce(n, sc);
            continue;
        } else if (type == BINDER_TYPE_FD) {
            if (used_fds >= sc->nfds) {
                err("FD object without a descriptor in SCM_RIGHTS");
                return -1;
            }
            out_fds[(*nout)++] = sc->fds[used_fds];
            o.handle = (uint32_t)used_fds++;
        } else {
            err("object type 0x%08x is not supported", type);
            return -1;
        }
        memcpy(data + off, &o, sizeof o);
    }
    return 0;
}

static int parcel_fits(const struct sb_txn *m, uint32_t body) {
    if (body < sizeof *m) return 0;
    uint64_t room = body - sizeof *m;
    return m->data_size <= room && m->offsets_size <= room - m->data_size;
}

/* ------------------------------------------------------------------ calls and replies */

static void do_transaction(struct conn *c, uint8_t *body) {
    struct sb_txn m;
    memcpy(&m, body, sizeof m);
    struct proc *p = c->proc;
    struct node *n = NULL;

    if (m.handle) {
        struct ref *r = ref_by_handle(p, m.handle);
        if (!r) err("pid=%u does not own handle=%u", p->pid, m.handle);
        else if (!(n = r->node)) {
            stats.void_handle++;
            err("handle=%u of pid=%u points into the void (node gone)", m.handle, p->pid);
        }
    } else if (!(n = ctx_mgr)) {
        err("no context manager, but handle 0 is called");
    }
    if (!n || !n->proc->used) goto dead;

    struct proc *to = n->proc;
    uint8_t *data = body + sizeof m;
    int out[MAXFDS], nout = 0;
    if (translate(c, to, data, m.data_size, data + m.data_size, m.offsets_size / 8, out, &nout)) {
        send_empty(c, SB_R_FAILED_REPLY);
        return;
    }

    int oneway = m.flags & TF_ONE_WAY;
    struct txn *t = NULL;
    if (!oneway) {
        for (t = txns; t < txns + MAX_TXN && t->used; t++) {}
        if (t == txns + MAX_TXN) {
            table_full("transaction records");
            goto dead;
        }
        *t = (struct txn){ .used = 1, .since = time(NULL), .from = c, .to = to, .node = n,
                           .code = m.code, .flags = m.flags };
        if (c->pending)
            err("pid=%u/%u already has %d open calls, adding code=%u", p->pid, c->tid, c->pending, m.code);
        c->pending++;
    }

    uint32_t size = (uint32_t)(sizeof m + m.data_size + m.offsets_size);
    struct sb_txn fwd;
    memcpy(&fwd, body, sizeof fwd);
    fwd.sender_pid = p->pid;
    fwd.sender_euid = p->uid;
    fwd.node_ptr = n->ptr;
    fwd.node_cookie = n->cookie;

    lg("call pid=%u/%u -> pid=%u code=%u %s(%llu bytes, %llu objects)", p->pid, c->tid, to->pid, m.code,
       oneway ? "oneway " : "", (unsigned long long)m.data_size, (unsigned long long)(m.offsets_size / 8));

    struct work *w = new_work(SB_R_TRANSACTION, body, size);
    if (w) {
        memcpy(w->data, &fwd, sizeof fwd);
        w->txn = t;
        w->node = n;
        w->code = m.code;
        w->oneway = oneway != 0;
        for (int i = 0; i < nout; i++) {
            int fd = dup(out[i]);
            if (fd >= 0) w->fds[w->nfds++] = fd;
        }
        push(to, w);
    }
    proc_kick(to);
    return;

dead:
    stats.dead_target++;
    err("refused, target is dead: pid=%u/%u handle=%u code=%u", pid_of(c), c->tid, m.handle, m.code);
    send_empty(c, SB_R_DEAD_REPLY);
}

static void do_reply(struct conn *c, uint8_t *body, uint32_t len) {
    struct sb_txn m;
    memcpy(&m, body, sizeof m);
    struct txn *t = c->stack;
    if (!t) {
        err("reply without a transaction from pid=%u/%u", pid_of(c), c->tid);
        return;
    }
    c->stack = t->next;
    struct conn *to = t->from && t->from->used ? t->from : NULL;
    if (to && !to->pending)
        err("reply to code=%u goes to pid=%u/%u, which waits for nothing", t->code, pid_of(to), to->tid);

    uint8_t *data = body + sizeof m;
    /* a reply that STARTS with a local object is the fault BinderGuard watches for */
    if (m.data_size >= 4 && t->node != ctx_mgr) {
        uint32_t type;
        memcpy(&type, data, 4);
        if ((type == BINDER_TYPE_BINDER || type == BINDER_TYPE_WEAK_BINDER || type == BINDER_TYPE_HANDLE ||
             type == BINDER_TYPE_WEAK_HANDLE) && stats.bare_reply < 40) {
            stats.bare_reply++;
            err("★★★ ОТВЕТ ГОЛЫМ ОБЪЕКТОМ (тип 0x%08x) на код=%u: отвечает pid=%u/%u -> pid=%u/%u, смещений %llu",
                type, t->code, pid_of(c), c->tid, pid_of(to), to ? to->tid : 0, (unsigned long long)(m.offsets_size / 8));
        }
    }

    if (to && to->pending > 0) to->pending--;
    uint32_t code = t->code;
    t->used = 0;
    if (!to) return;

    int out[MAXFDS], nout = 0;
    if (translate(c, to->proc, data, m.data_size, data + m.data_size, m.offsets_size / 8, out, &nout)) {
        send_empty(to, SB_R_FAILED_REPLY);
        return;
    }
    to->waiting = 0;
    lg("reply pid=%u/%u -> pid=%u/%u code=%u (%llu bytes, %d fds)", pid_of(c), c->tid, pid_of(to), to->tid, code,
       (unsigned long long)m.data_size, nout);
    send_msg(to, SB_R_REPLY, body, len, out, nout);
}

static void do_ref(struct conn *c, const struct sb_ref *m) {
    struct ref *r = ref_lookup(c->proc, m->handle);
    if (!r) {
        if (m->op <= SB_REF_ACQUIRE) err("BC_%u on unknown handle=%u (pid=%u)", m->op, m->handle, c->proc->pid);
        return;
    }
    struct node *n = r->node;   /* NULL after the owner's death: only the reference's own counts move */
    switch (m->op) {
    case SB_REF_INCREFS: r->weak++; if (n) n->weak++; break;
    case SB_REF_ACQUIRE: r->strong++; if (n) n->strong++; break;
    case SB_REF_RELEASE: if (r->strong > 0) { r->strong--; if (n) n->strong--; } break;
    case SB_REF_DECREFS: if (r->weak > 0) { r->weak--; if (n) n->weak--; } break;
    case SB_REF_RELEASE_BUF: if (r->strong > 0) r->strong--; break;
    case SB_REF_DECREFS_BUF: if (r->weak > 0) r->weak--; break;
    default: return;
    }
    if (!n && !r->strong && !r->weak) r->used = 0;
}

static void do_death(struct conn *c, const struct sb_death *m) {
    struct ref *r = ref_lookup(c->proc, m->handle);
    if (!r) {
        err("death notification on unknown handle=%u", m->handle);
        return;
    }
    uint64_t cookie = m->cookie;
    if (m->op == 0) {
        if (!r->node) {
            send_msg(c, SB_R_DEAD_BINDER, &cookie, sizeof cookie, NULL, 0);
            return;
        }
        r->death = 1;
        r->death_cookie = cookie;
        lg("death watch: pid=%u handle=%u", c->proc->pid, m->handle);
    } else {
        r->death = 0;
        send_msg(c, SB_R_CLEAR_DEATH_DONE, &cookie, sizeof cookie, NULL, 0);
    }
}

/* ------------------------------------------------------------------ connections */

static void fail_caller(struct txn *t) {
    struct conn *from = t->from;
    if (from && from->used) {
        from->waiting = 0;
        send_empty(from, SB_R_DEAD_REPLY);
        if (from->pending > 0) from->pending--;
    }
    t->used = 0;
}

static void close_fds(struct conn *c) {
    for (int i = 0; i < c->nfds; i++) close(c->fds[i]);
    c->nfds = 0;
}

static void conn_close(struct conn *c) {
    if (!c->used) return;
    struct proc *p = c->proc;
    lg("connection closed: pid=%u tid=%u", pid_of(c), c->tid);
    c->used = 0;
    close(c->fd);
    close_fds(c);

    for (struct txn *t = c->stack, *next; t; t = next) {
        next = t->next;
        fail_caller(t);
    }
    c->stack = NULL;
    for (struct txn *t = txns; t < txns + MAX_TXN; t++)
        if (t->used && t->from == c) t->from = NULL;

    struct node *n = c->async;
    c->async = NULL;
    if (n && n->used && n->busy == c) n->busy = NULL;
    free(c->rx);
    c->rx = NULL;
    c->cap = c->len = 0;
    if (!p) return;

    for (struct conn *o = conns; o < conns + MAX_CONN; o++) {
        if (o->used && o->proc == p) {
            proc_kick(p);
            return;
        }
    }

    lg("process pid=%u is gone", p->pid);
    for (struct node *d = nodes; d < nodes + MAX_NODE; d++)
        if (d->used && d->proc == p) node_retire(d);
    for (struct ref *r = refs; r < refs + MAX_REF; r++)
        if (r->used && r->proc == p) r->used = 0;
    for (struct txn *t = txns; t < txns + MAX_TXN; t++)
        if (t->used && t->to == p) fail_caller(t);
    while (p->head) {
        struct work *w = p->head;
        p->head = w->next;
        free_work(w);
    }
    p->used = 0;
}

static void hello(struct conn *c, const struct sb_hdr *h, const struct sb_hello *m) {
    c->tid = h->tid;
    struct proc *p = NULL;
    for (int i = 0; i < MAX_PROC && !p; i++)
        if (procs[i].used && procs[i].pid == m->pid) p = &procs[i];
    for (int i = 0; i < MAX_PROC && !p; i++) {
        if (procs[i].used) continue;
        p = &procs[i];
        *p = (struct proc){ .used = 1, .pid = m->pid, .uid = m->uid, .gid = m->gid };
        lg("process pid=%u uid=%u", p->pid, p->uid);
    }
    if (!p) {
        table_full("processes");
        conn_close(c);
        return;
    }
    c->proc = p;
    c->bell = m->first == 2;
    send_empty(c, SB_R_OK);
}

static void dispatch(struct conn *c, const struct sb_hdr *h, uint8_t *body) {
    uint32_t len = h->len - sizeof *h;
    uint32_t v = 0;
    if (len >= 4) memcpy(&v, body, 4);

    if (h->type == SB_HELLO) {
        struct sb_hello m;
        if (len >= sizeof m) {
            memcpy(&m, body, sizeof m);
            hello(c, h, &m);
        }
        return;
    }
    if (h->type == SB_BYE) {
        conn_close(c);
        return;
    }
    if (!c->proc) {                 /* the prebuilt would crash here */
        err("message type %u before HELLO", h->type);
        conn_close(c);
        return;
    }

    switch (h->type) {
    case SB_SET_CTX_MGR:
        if (ctx_mgr) {
            err("the context manager is already set");
            send_empty(c, SB_R_ERROR);
            break;
        }
        ctx_mgr = node_get(c->proc, 0, 0);
        lg("context manager: pid=%u", c->proc->pid);
        send_empty(c, SB_R_OK);
        break;
    case SB_SET_MAX_THREADS:
        if (len >= 4) c->proc->max_threads = v;
        break;
    case SB_TRANSACT:
    case SB_REPLY:
        if (len < sizeof(struct sb_txn)) err("short transaction");
        else if (!parcel_fits((const struct sb_txn *)body, len)) err("transaction does not fit its message");
        else if (h->type == SB_TRANSACT) do_transaction(c, body);
        else do_reply(c, body, len);
        close_fds(c);
        send_empty(c, SB_R_ACK);    /* the shim stays in its ioctl until this arrives */
        break;
    case SB_REF:
        if (len >= sizeof(struct sb_ref)) do_ref(c, (const struct sb_ref *)body);
        break;
    case SB_REF_DONE:
    case SB_DEAD_DONE:
        break;
    case SB_LOOPER:
        if (len < 4) break;
        if (v == 2) {
            c->looper = 0;
            if (c->proc->loopers > 0) c->proc->loopers--;
        } else if (v == 1) {
            c->proc->loopers++;
            c->looper = 1;
        } else if (v == 0) {        /* registered on our request: counted when the request was sent */
            c->proc->spawn_asked = 0;
            c->looper = 1;
        }
        break;
    case SB_DEATH:
        if (len >= sizeof(struct sb_death)) {
            struct sb_death m;
            memcpy(&m, body, sizeof m);
            do_death(c, &m);
        }
        break;
    case SB_WAIT:
        lg("  waiting: pid=%u/%u (queue %s)", c->proc->pid, c->tid, c->proc->head ? "not empty" : "empty");
        c->waiting = 1;
        proc_kick(c->proc);
        break;
    case SB_UNWAIT:
        c->waiting = 0;
        break;
    case SB_ASYNC_DONE: {
        struct node *n = c->async;
        if (!n) break;
        c->async = NULL;
        if (n->used && n->busy == c) n->busy = NULL;
        proc_kick(c->proc);
        break;
    }
    case SB_NODE_FREE:              /* newer shims send it; the prebuilt only logged it */
        break;
    default:
        err("unknown message type %u", h->type);
    }
}

static int grow(struct conn *c, size_t need) {
    if (need > MAX_MSG) {
        err("message of %zu bytes is over the limit %u: dropping the connection", need, MAX_MSG);
        return -1;
    }
    if (c->rx && c->cap >= need) return 0;
    size_t cap = c->cap ? c->cap : RX_STEP;
    while (cap < need) cap *= 2;
    if (cap > MAX_MSG) cap = MAX_MSG;
    uint8_t *p = realloc(c->rx, cap);
    if (!p) {
        err("no memory for a receive buffer (%zu bytes)", cap);
        return -1;
    }
    c->rx = p;
    c->cap = cap;
    return 0;
}

static void conn_read(struct conn *c) {
    if (grow(c, c->len + RX_STEP)) {
        conn_close(c);
        return;
    }
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(MAXFDS * sizeof(int))];
    } u;
    struct iovec iov = { c->rx + c->len, c->cap - c->len };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof u.buf };
    ssize_t got = recvmsg(c->fd, &m, 0);
    if (got < 1) {
        conn_close(c);
        return;
    }
    c->len += (size_t)got;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&m); cm; cm = CMSG_NXTHDR(&m, cm)) {
        if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS) continue;
        int count = (int)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < count; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(cm) + i * sizeof(int), sizeof fd);
            if (c->nfds < MAXFDS) c->fds[c->nfds++] = fd;
            else close(fd);
        }
    }

    size_t off = 0;
    while (c->len - off >= sizeof(struct sb_hdr)) {
        struct sb_hdr h;
        memcpy(&h, c->rx + off, sizeof h);
        if ((h.flags & SB_F_MAGIC_MASK) != SB_F_MAGIC || h.len < sizeof h || h.len > MAX_MSG) {
            err("★ РАССИНХРОН от pid=%u/%u: len=%u тип=%u флаги=%#x — рвём связь", pid_of(c), c->tid,
                h.len, h.type, h.flags);
            conn_close(c);
            return;
        }
        if (c->len - off < h.len) {
            if (grow(c, off + h.len)) {
                conn_close(c);
                return;
            }
            break;
        }
        /* a private aligned copy: handlers rewrite it, and messages are not aligned in the stream */
        uint8_t *body = malloc(h.len);
        if (!body) {
            err("no memory for a message");
            conn_close(c);
            return;
        }
        memcpy(body, c->rx + off + sizeof h, h.len - sizeof h);
        dispatch(c, &h, body);
        free(body);
        if (!c->used) return;
        off += h.len;
    }
    if (off) {
        memmove(c->rx, c->rx + off, c->len - off);
        c->len -= off;
    }
}

static void conn_accept(int ls) {
    int fd = accept(ls, NULL, NULL);
    if (fd < 0) return;
    int total = 1;
    struct conn *c = NULL;
    for (int i = 0; i < MAX_CONN; i++) {
        if (conns[i].used) total++;
        else if (!c) c = &conns[i];
    }
    if (!c) {
        err("out of connections (limit %d)", MAX_CONN);
        close(fd);
        return;
    }
    memset(c, 0, sizeof *c);
    c->used = 1;
    c->fd = fd;
    if (total >= MAX_CONN * 9 / 10) err("%d connections of %d: the limit is near", total, MAX_CONN);
}

/* ------------------------------------------------------------------ watchdogs and report */

static void watchdogs(void) {
    time_t now = time(NULL);
    for (struct proc *p = procs; p < procs + MAX_PROC; p++) {
        if (!p->used || !p->head) continue;
        int queued = 0;
        for (struct work *w = p->head; w; w = w->next) queued++;

        for (struct work *w = p->head; w; w = w->next) {
            struct node *n = w->node;
            if (held_back(w) && now - n->busy_since >= NODE_LOCK_SECS) {
                err("node locked for %ld s (pid=%u, held by thread %u): releasing; the shim never said it was done",
                    (long)(now - n->busy_since), p->pid, n->busy->tid);
                stats.stale++;
                n->busy->async = NULL;
                n->busy = NULL;
                proc_kick(p);
                break;
            }
        }
        for (struct work *w = p->head; w; w = w->next) {
            if (w->reported || !w->since || now - w->since < STALE_WORK_SECS) continue;
            w->reported = 1;
            stats.stale++;
            err("work undelivered for %ld s: pid=%u type=%u (queue %d, pool %d, more asked: %s)",
                (long)(now - w->since), p->pid, w->type, queued, p->loopers, p->spawn_asked ? "yes" : "no");
        }
    }

    for (struct txn *t = txns; t < txns + MAX_TXN; t++) {
        if (!t->used || t->reported || !t->since || now - t->since < STUCK_TXN_SECS) continue;
        t->reported = 1;
        err("★★ ЗАВИСШАЯ ТРАНЗАКЦИЯ %ld с: от pid=%u/%u -> pid=%u код=%u флаги=0x%x%s", (long)(now - t->since),
            pid_of(t->from), t->from ? t->from->tid : 0, t->to ? t->to->pid : 0, t->code, t->flags,
            t->from ? "" : " (отправитель уже отвалился)");
        if (t->to) {
            int total = 0, waiting = 0;
            for (struct conn *c = conns; c < conns + MAX_CONN; c++)
                if (c->used && c->proc == t->to) total++, waiting += c->waiting != 0;
            err("   target pid=%u: %d connections (%d waiting, %d in the pool), queued work: %s", t->to->pid, total,
                waiting, t->to->loopers, t->to->head ? "yes" : "no");
        }
        pool_report("stuck transaction");
    }
}

static void pool_report(const char *why) {
    int nc = 0, np = 0, nn = 0, nr = 0, nt = 0, dead = 0, zero = 0;
    for (int i = 0; i < MAX_CONN; i++) nc += conns[i].used;
    for (int i = 0; i < MAX_PROC; i++) np += procs[i].used;
    for (int i = 0; i < MAX_NODE; i++) nn += nodes[i].used;
    for (int i = 0; i < MAX_TXN; i++) nt += txns[i].used;
    for (int i = 0; i < MAX_REF; i++) {
        if (!refs[i].used) continue;
        nr++;
        dead += !refs[i].node;
        zero += !refs[i].strong && !refs[i].weak;
    }
    err("=== pool report (%s) ===", why);
    err("  connections %d/%d, processes %d/%d, nodes %d/%d, references %d/%d, transactions %d/%d", nc, MAX_CONN, np,
        MAX_PROC, nn, MAX_NODE, nr, MAX_REF, nt, MAX_TXN);
    err("  references to dead nodes %d, with zero counts %d", dead, zero);
    /* "ответов голым объектом N" is parsed by BinderGuard.bareCount */
    err("  ★ неисправности с начала работы: работа возвращена в очередь %u, адресат мёртв %u, битых смещений %u, "
        "handle в пустоту %u, вложенных вызовов %u, ответов голым объектом %u, залежавшейся работы %u",
        stats.requeued, stats.dead_target, stats.bad_offset, stats.void_handle, stats.nested, stats.bare_reply,
        stats.stale);
    for (struct proc *p = procs; p < procs + MAX_PROC; p++) {
        if (!p->used) continue;
        int q = 0, total = 0, waiting = 0, pending = 0, mine = 0, held = 0, owned = 0;
        for (struct work *w = p->head; w; w = w->next) q++, held += held_back(w);
        for (struct conn *c = conns; c < conns + MAX_CONN; c++)
            if (c->used && c->proc == p) total++, waiting += c->waiting != 0, pending += c->pending;
        for (int i = 0; i < MAX_REF; i++) mine += refs[i].used && refs[i].proc == p;
        for (int i = 0; i < MAX_NODE; i++) owned += nodes[i].used && nodes[i].proc == p;
        err("  pid=%-6u queue %d, connections %d (waiting %d, pool %d), open calls %d, blocked oneway %d, "
            "references %d, own nodes %d", p->pid, q, total, waiting, p->loopers, pending, held, mine, owned);
    }
    int shown = 0;
    for (struct txn *t = txns; t < txns + MAX_TXN && shown < 24; t++) {
        if (!t->used) continue;
        err("  txn: pid=%u/%u -> pid=%u code=%u flags=0x%x", pid_of(t->from), t->from ? t->from->tid : 0,
            t->to ? t->to->pid : 0, t->code, t->flags);
        shown++;
    }
    shown = 0;
    for (struct conn *c = conns; c < conns + MAX_CONN && shown < 24; c++) {
        if (!c->used || (!c->pending && !c->stack)) continue;
        err("  thread pid=%u/%u: waiting=%d, open calls=%d, stack=%s", pid_of(c), c->tid, c->waiting, c->pending,
            c->stack ? "yes" : "empty");
        shown++;
    }
    err("=== end of report ===");
}

/* ------------------------------------------------------------------ main */

static void on_usr1(int sig) {
    (void)sig;
    report_wanted = 1;
}

static void on_fatal(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    char b[128];
    int n = snprintf(b, sizeof b, "\nbinderd: crash, signal %d code %d at %p\n", sig, si ? si->si_code : 0,
                     si ? si->si_addr : NULL);
    if (n > 0 && write(2, b, (size_t)n) < 0) {}
    _exit(128 + sig);
}

int main(int argc, char **argv) {
    const char *path = NULL, *logpath = NULL, *off = getenv("BINDERD_ASYNC_OFF");
    async_off = off && *off && *off != '0';
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-s") && i + 1 < argc) path = argv[++i];
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-l") && i + 1 < argc) logpath = argv[++i];
    }
    if (!path) {
        fputs("binderd -s <socket> [-v] [-l log]\n", stderr);
        return 2;
    }
    if (logpath) {
        int fd = open(logpath, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        lg("=== binderd started, log continues ===");
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_usr1);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fatal;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);

    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof a.sun_path) {
        fputs("binderd: socket path too long\n", stderr);
        return 1;
    }
    strcpy(a.sun_path, path);
    unlink(path);
    int ls = socket(AF_UNIX, SOCK_STREAM, 0);
    if (ls < 0) return perror("socket"), 1;
    if (bind(ls, (struct sockaddr *)&a, sizeof a) < 0) return perror("bind"), 1;
    if (listen(ls, 64) < 0) return perror("listen"), 1;
    chmod(path, 0666);
    err("binderd слушает %s", path);

    static struct pollfd pf[MAX_CONN + 1];
    static struct conn *who[MAX_CONN + 1];
    for (;;) {
        int n = 1;
        pf[0] = (struct pollfd){ ls, POLLIN, 0 };
        for (struct conn *c = conns; c < conns + MAX_CONN; c++) {
            if (!c->used) continue;
            who[n] = c;
            pf[n++] = (struct pollfd){ c->fd, POLLIN, 0 };
        }
        int r = poll(pf, (nfds_t)n, 5000);
        if (r < 0 && errno != EINTR) {
            perror("poll");
            return 0;
        }
        if (report_wanted) {
            report_wanted = 0;
            pool_report("on request");
        }
        if (r < 0) continue;
        watchdogs();
        for (int i = 1; i < n; i++)     /* before accept: a closed slot must not be refilled under our feet */
            if ((pf[i].revents & (POLLIN | POLLERR | POLLHUP)) && who[i]->used && who[i]->fd == pf[i].fd)
                conn_read(who[i]);
        if (pf[0].revents & POLLIN) conn_accept(ls);
    }
}
