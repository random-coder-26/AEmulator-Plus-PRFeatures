/* Host test for pipes.h with a fake guest. Build and run on any Linux:
 *   cc -Wall -o /tmp/pt pipes_test.c && /tmp/pt */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
typedef uint32_t U;
typedef uint8_t B;
#define PTR(x) ((B *)(uintptr_t)(x))
#define WORD(x) (*(U *)PTR(x))
#define BASE 0x20000000u
#define SIZE 0x100000u
static void check(int ok, const char *m) { if (!ok) { fprintf(stderr, "check failed: %s\n", m); exit(2); } }
static U u16(const B *p) { return p[0] | p[1] << 8; }
static int readable(U p, U s) { return p >= BASE && p - BASE <= SIZE && s <= SIZE - (p - BASE); }
static int writable(U p, U s) { return readable(p, s); }
static int guest_name(U us, char *out) {
    if (!readable(us, 8)) return 0;
    U len = u16(PTR(us)), p = WORD(us + 4);
    if (len > 1022 || (len & 1) || (len && !readable(p, len))) return 0;
    for (U j = 0; j < len; j += 2) { U c = u16(PTR(p + j)); if (!c || c > 127) return 0; out[j / 2] = c; }
    out[len / 2] = 0;
    return 1;
}
static struct { B boot_id[16]; struct { U kind, owner, signaled; } events[32]; U sync_count; } sess;
static typeof(sess) *session = &sess;
#define syncs (session->events)
#define nsync (session->sync_count)
enum { PORT = 0x44 };
static U completion = 1, dir_open[2] = {1, 0};
typedef struct { U key, apc, status, info; } Packet;
static Packet posted[32]; static int nposted;
static void post(Packet p) { posted[nposted++] = p; }
#include "pipes.h"
static void sy_signal(U h) { (void)h; } // events of client processes are not part of this test

#define OK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static U bump = BASE + 0x1000;
static U gal(U n) { U r = bump; bump += (n + 15) & ~15u; return r; }
static U oa(const char *s, U root) {
    U len = strlen(s), buf = gal(len * 2), us = gal(8), o = gal(24);
    for (U i = 0; i < len; i++) { PTR(buf)[2 * i] = s[i]; PTR(buf)[2 * i + 1] = 0; }
    WORD(us) = len * 2 | (len * 2) << 16; WORD(us + 4) = buf;
    WORD(o) = 24; WORD(o + 4) = root; WORD(o + 8) = us; WORD(o + 12) = 0x40; WORD(o + 16) = WORD(o + 20) = 0;
    return o;
}
/* One NT request. st[] are the stack arguments. Returns the status (0 for "not handled" is reported by *handled). */
static U sys(const char *n, U r0, U r1, U r2, U r3, const U *st, int ns, int *handled) {
    U a[16] = {r0, r1, r2, r3}, sp = gal(64);
    for (int i = 0; i < ns; i++) WORD(sp + 4 * i) = st[i];
    a[13] = sp;
    *handled = pipe_call(n, a);
    pipes_complete();
    return a[0];
}
#define SYS(res, n, r0, r1, r2, r3, ...) U st_##res[] = {__VA_ARGS__}; int h_##res; U res = sys(n, r0, r1, r2, r3, st_##res, sizeof st_##res / 4, &h_##res)

int main(void) {
    OK(mmap((void *)(uintptr_t)BASE, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == (void *)(uintptr_t)BASE);
    for (int i = 0; i < 16; i++) sess.boot_id[i] = rand();
    sess.events[0].kind = 1; sess.sync_count = 1; /* handle 0x400 */
    U hp = gal(8), iosb = gal(8), name = oa("\\??\\PIPE\\TestPipe", 0);

    /* create, max 2 instances, message mode */
    SYS(c1, "NtCreateNamedPipeFile", hp, 0, name, iosb, 3, 2, 0, 1, 1, 0, 2, 4096, 4096, 0);
    OK(h_c1 && c1 == 0 && WORD(hp) == PIPE_HANDLE && WORD(iosb + 4) == 2);
    U srv = WORD(hp);
    SYS(c2, "NtCreateNamedPipeFile", hp, 0, name, iosb, 3, 3, 0, 1, 1, 0, 2, 4096, 4096, 0);
    OK(c2 == 0 && WORD(hp) == PIPE_HANDLE+4 && WORD(iosb + 4) == 1);
    U srv2 = WORD(hp);
    SYS(c3, "NtCreateNamedPipeFile", hp, 0, name, iosb, 3, 3, 0, 1, 1, 0, 2, 4096, 4096, 0);
    OK(c3 == PS_INSTANCE_NOT_AVAILABLE);
    SYS(c4, "NtClose", srv2, 0, 0, 0, 0);
    OK(c4 == 0);

    /* completion association, pending listen */
    U info = gal(8); WORD(info) = PORT; WORD(info + 4) = 0x1234;
    SYS(s1, "NtSetInformationFile", srv, iosb, info, 8, 30);
    OK(h_s1 && s1 == 0);
    U io2 = gal(8);
    SYS(l1, "NtFsControlFile", srv, 0x400, 0, 0xBEEF, io2, 0x110008, 0, 0, 0, 0);
    OK(l1 == 0x103 && WORD(io2) == 0x103 && !sess.events[0].signaled);

    /* a client arrives */
    U ch = gal(8), ciosb = gal(8);
    SYS(o1, "NtCreateFile", ch, 0, name, ciosb, 0, 0, 3, 1, 0, 0, 0);
    OK(h_o1 && o1 == 0 && WORD(ch) == PIPE_HANDLE+4 && WORD(ciosb + 4) == 1);
    U cli = WORD(ch);
    OK(nposted == 1 && posted[0].key == 0x1234 && posted[0].apc == 0xBEEF && posted[0].status == 0);
    OK(sess.events[0].signaled && WORD(io2) == 0);

    /* client writes, server reads in two steps (message larger than the buffer) */
    U data = gal(16), out = gal(16), wio = gal(8);
    memcpy(PTR(data), "hello", 5);
    SYS(w1, "NtWriteFile", cli, 0, 0, 0, wio, data, 5, 0, 0);
    OK(h_w1 && w1 == 0 && WORD(wio + 4) == 5);
    SYS(r1, "NtReadFile", srv, 0, 0, 0xCAFE, io2, out, 3, 0, 0);
    OK(r1 == NT_BUFFER_OVERFLOW && WORD(io2 + 4) == 3 && !memcmp(PTR(out), "hel", 3));
    OK(nposted == 2 && posted[1].apc == 0xCAFE && posted[1].info == 3);
    SYS(r2, "NtReadFile", srv, 0, 0, 0xCAFF, io2, out, 16, 0, 0);
    OK(r2 == 0 && WORD(io2 + 4) == 2 && !memcmp(PTR(out), "lo", 2));

    /* a read that has to wait completes when the client writes */
    SYS(r3, "NtReadFile", srv, 0, 0, 0xD00D, io2, out, 16, 0, 0);
    OK(r3 == 0x103 && WORD(io2) == 0x103);
    int before = nposted;
    memcpy(PTR(data), "x", 1);
    SYS(w2, "NtWriteFile", cli, 0, 0, 0, wio, data, 1, 0, 0);
    OK(w2 == 0 && nposted == before + 1); /* only the server's read, the client handle has no port */
    OK(posted[before].apc == 0xD00D && posted[before].info == 1 && PTR(out)[0] == 'x' && WORD(io2) == 0);

    /* information */
    U q = gal(40), qio = gal(8);
    SYS(i1, "NtQueryInformationFile", srv, qio, q, 40, 24);
    OK(i1 == 0 && WORD(q) == 1 && WORD(q + 8) == 2 && WORD(q + 12) == 1 && WORD(q + 32) == 3 && WORD(q + 36) == 1);
    SYS(i2, "NtQueryInformationFile", cli, qio, q, 40, 24);
    OK(i2 == 0 && WORD(q + 36) == 0 && WORD(q + 32) == 3);

    /* the client goes away: the server sees a broken pipe, then disconnects and listens again */
    SYS(k1, "NtClose", cli, 0, 0, 0, 0);
    OK(k1 == 0);
    SYS(r4, "NtReadFile", srv, 0, 0, 0, io2, out, 16, 0, 0);
    OK(r4 == NT_PIPE_BROKEN);
    SYS(d1, "NtFsControlFile", srv, 0, 0, 0, io2, 0x110004, 0, 0, 0, 0);
    OK(d1 == 0);
    SYS(i3, "NtQueryInformationFile", srv, qio, q, 40, 24);
    OK(i3 == 0 && WORD(q + 32) == 2); /* listening */
    SYS(o2, "NtOpenFile", ch, 0, name, ciosb, 3, 0);
    OK(o2 == 0);
    SYS(l2, "NtFsControlFile", srv, 0, 0, 0, io2, 0x110008, 0, 0, 0, 0);
    OK(l2 == 0); /* a client is already waiting */

    /* name handling */
    U nope = oa("\\Device\\NamedPipe\\Missing", 0);
    SYS(e1, "NtOpenFile", ch, 0, nope, ciosb, 3, 0);
    OK(h_e1 && e1 == PS_NOT_FOUND);
    U dir = oa("\\Device\\NamedPipe\\", 0), pre = oa("\\Device\\NamedPipe\\ProtectedPrefix\\Administrators", 0), file = oa("\\??\\C:\\x", 0);
    SYS(e2, "NtOpenFile", ch, 0, dir, ciosb, 3, 0); OK(!h_e2);
    SYS(e3, "NtCreateFile", ch, 0, pre, ciosb, 0, 0, 3, 1, 0, 0, 0); OK(!h_e3);
    SYS(e4, "NtOpenFile", ch, 0, file, ciosb, 3, 0); OK(!h_e4);
    U rel = oa("TestPipe", 0x700);
    SYS(e5, "NtOpenFile", ch, 0, rel, ciosb, 3, 0); OK(h_e5 && e5 == PS_PIPE_BUSY); /* the only instance is taken */
    SYS(c5, "NtCreateNamedPipeFile", hp, 0, name, iosb, 3, 3, 0, 1, 1, 0, 2, 4096, 4096, 0); OK(c5 == 0);
    SYS(e6, "NtOpenFile", ch, 0, rel, ciosb, 3, 0); OK(e6 == 0); /* relative to the pipe directory */
    (void)e6;
    (void)e2; (void)e3; (void)e4;

    /* PIPE_NOWAIT reads */
    WORD(info) = 1; WORD(info + 4) = 1;
    SYS(n1, "NtSetInformationFile", srv, iosb, info, 8, 23); OK(n1 == 0);
    SYS(n2, "NtReadFile", srv, 0, 0, 0, io2, out, 16, 0, 0);
    OK(n2 == NT_PIPE_EMPTY);
    /* Package manager subscribes before the client opens its pipe. */
    U pm = oa("\\Device\\NamedPipe\\PMCN-test", 0);
    SYS(pc, "NtCreateNamedPipeFile", hp, 0, pm, iosb, 3, 3, 0, 1, 1, 1, 2, 4096, 4096, 0);
    OK(pc == 0);
    U ps=WORD(hp);
    SYS(pl, "NtFsControlFile", ps, 0, 0, 0, io2, 0x110008, 0, 0, 0, 0);
    OK(pl == NT_PIPE_LISTENING);
    SYS(po, "NtOpenFile", ch, 0, pm, ciosb, 3, 0);
    OK(po == 0);
    SYS(pr, "NtReadFile", WORD(ch), 0, 0, 0, io2, out, 16, 0, 0);
    OK(pr == NT_PENDING);
    SYS(pw, "NtWriteFile", ps, 0, 0, 0, wio, data, 1, 0, 0);
    OK(pw == 0 && WORD(io2)==0 && WORD(io2+4)==1 && PTR(out)[0]=='x');
    puts("pipes OK");
    return 0;
}
