/* x86 / x86-64 -> AArch64 JIT. Guest address == host address (guest_base 0).
 *
 * Register convention in generated code:
 *   x0..x15   guest rax rcx rdx rbx rsp rbp rsi rdi r8..r15 (32-bit guests: upper 32 bits always zero)
 *   v16..v31  guest xmm0..xmm15
 *   x28 X86State*, x27 dispatch table
 *   x16, x17  short-lived scratch (addresses, branch keys; the dispatch stub takes the key in x16)
 *   x19..x22  operand temporaries, x23..x25 ALU scratch, x26 spare
 *   host NZCV  guest SF/ZF/CF/OF. N = SF, Z = ZF, V = OF; C = CF after add-like operations and !CF after sub-like ones.
 *              The translator tracks that polarity statically (t->fk) and normalises C (x86 polarity) wherever flags leave a block.
 *   PF / AF    lazy: state.pfres (result) and state.afv (a^b^result) are written only where liveness says they can be read.
 */
#define _GNU_SOURCE
#include "x86jit.h"
#include "a64x.h"
#include "x86dec.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/mman.h>
#include <pthread.h>

#define STATE 28
#define DTAB 27
#define T0 16
#define T1 17
#define RA 19
#define RB 20
#define RC 21
#define RD 22
#define S0 23      /* ALU scratch */
#define S1 24
#define S2 25
#define XOFF(f) ((uint32_t)offsetof(X86State, f))

#define DT_BITS 14
#define DT_SIZE (1u << DT_BITS)
#define MAP_BITS 19
#define MAP_SIZE (1u << MAP_BITS)
#define MAX_INSNS 64
#define MAX_BLOCKS (1u << 18)
#define PEND_BITS 16
#define PG_BITS 18
#define PG_SIZE (1u << PG_BITS)

typedef struct { uint32_t off; uint16_t gdelta; uint8_t fk, pad; } MapEnt;
struct Block;
typedef struct { uint32_t *site; struct Block *owner; } Link;
typedef struct Block {
    uint64_t key, gstart, gend, dlo, dhi;
    uint32_t *code;
    uint32_t ncode, dead, nmap, capmap;
    MapEnt *map;
    Link *in; uint32_t nin, capin;
} Block;
typedef struct { uint32_t *site; Block *owner; uint64_t key; uint32_t next; } Pending;
typedef struct { Block *b; uint32_t next; } PageRef;
typedef struct { uint64_t pn1; uint32_t head, pad; } PageEnt;     /* pn1 = page number + 1, 0 = empty */
typedef struct { uint64_t key_inv, code; } DEnt;

struct XJit {
    uint32_t *cache;
    size_t cap, pos;
    void (*enter)(X86State *, void *);
    uint32_t *exit_common, *lookup_exit, *irq_exit, *dispatch;
    size_t base_pos;
    Block **map; size_t nblocks;
    Pending *pend; uint32_t npend, cappend, pendfree; uint32_t *pendhead;
    Block **all; size_t nall;
    PageEnt *pages; PageRef *pref; uint32_t npref, cappref, preffree;
    void (*code_lock)(void), (*code_unlock)(void);
    pthread_mutex_t lock;
    uint64_t id, epoch;
    int shared, profile, m64, mo, parallel, precise;
    X86Stats st;
    uint64_t killed;
    int (*fetch)(uint64_t pc);
};

static __thread DEnt *tl_dtab;
static __thread uint64_t tl_id, tl_epoch;
static uint64_t next_id;

static inline uint32_t dt_hash(uint64_t key) { return (uint32_t)(key ^ (key >> 13)) & (DT_SIZE - 1); }
static inline uint32_t map_hash(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> (64 - MAP_BITS)); }
static inline uint32_t pend_hash(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> (64 - PEND_BITS)); }
static inline uint32_t pg_hash(uint64_t pn) { return (uint32_t)((pn * 0x9E3779B97F4A7C15ull) >> (64 - PG_BITS)); }

/* ------------------------------------------------------------------ eflags <-> state */
uint32_t x86_get_eflags(const X86State *s) {
    uint32_t n = s->nzcv, e = s->eflags_misc & ~(0x8d5u | 0x400u);
    e |= (n >> 29) & 1;                                  /* CF */
    e |= !__builtin_parity(s->pfres & 0xff) << 2;        /* PF */
    e |= ((s->afv >> 4) & 1) << 4;                       /* AF */
    e |= ((n >> 30) & 1) << 6;                           /* ZF */
    e |= ((n >> 31) & 1) << 7;                           /* SF */
    e |= ((n >> 28) & 1) << 11;                          /* OF */
    e |= (s->df < 0) << 10;                              /* DF */
    return e | 2;
}
void x86_set_eflags(X86State *s, uint32_t e) {
    s->nzcv = ((e & 1) << 29) | (((e >> 6) & 1) << 30) | (((e >> 7) & 1) << 31) | (((e >> 11) & 1) << 28);
    s->pfres = (e & 4) ? 0 : 1;
    s->afv = e & 0x10;
    s->df = (e & 0x400) ? -1 : 1;
    s->eflags_misc = e & ~(0x8d5u | 0x400u);
}

/* ------------------------------------------------------------------ block map */
static Block *map_find(XJit *j, uint64_t key) {
    uint32_t h = map_hash(key);
    for (;;) {
        Block *b = __atomic_load_n(&j->map[h], __ATOMIC_ACQUIRE);
        if (!b) return NULL;
        if (b->key == key && !__atomic_load_n(&b->dead, __ATOMIC_RELAXED)) return b;
        h = (h + 1) & (MAP_SIZE - 1);
    }
}
static void map_add(XJit *j, Block *b) {
    uint32_t h = map_hash(b->key);
    for (Block *o; (o = j->map[h]); h = (h + 1) & (MAP_SIZE - 1))
        if (o->dead && o->key == b->key) break;
    if (!j->map[h]) j->nblocks++;
    __atomic_store_n(&j->map[h], b, __ATOMIC_RELEASE);
}
static void all_add(XJit *j, Block *b) {
    j->all[j->nall] = b;
    __atomic_store_n(&j->nall, j->nall + 1, __ATOMIC_RELEASE);
}
static void dtab_set(Block *b) {
    DEnt *d = &tl_dtab[dt_hash(b->key)];
    d->key_inv = ~b->key; d->code = (uint64_t)(uintptr_t)b->code;     /* inverted: an all-zero entry matches no key */
}

/* ------------------------------------------------------------------ pending (unresolved) chain sites */
static void pend_sweep(XJit *j) {
    for (uint32_t h = 0; h < (1u << PEND_BITS); h++) {
        uint32_t *link = &j->pendhead[h];
        while (*link) {
            uint32_t i = *link;
            Pending *p = &j->pend[i - 1];
            if (p->owner->dead) { *link = p->next; p->next = j->pendfree; j->pendfree = i; }
            else link = &p->next;
        }
    }
}
static void pend_add(XJit *j, uint32_t *site, Block *owner, uint64_t key) {
    if (!j->pendfree && j->npend == j->cappend) {
        if (j->cappend) pend_sweep(j);
        uint32_t nfree = 0;
        for (uint32_t i = j->pendfree; i && nfree < j->cappend / 4; i = j->pend[i - 1].next) nfree++;
        if (!j->cappend || nfree < j->cappend / 4) { j->cappend = j->cappend ? j->cappend * 2 : 1024; j->pend = realloc(j->pend, j->cappend * sizeof(Pending)); }
    }
    uint32_t i = j->pendfree;
    if (i) j->pendfree = j->pend[i - 1].next; else i = ++j->npend;
    uint32_t h = pend_hash(key);
    j->pend[i - 1] = (Pending){ site, owner, key, j->pendhead[h] };
    j->pendhead[h] = i;
}
static void patch_live_b(uint32_t *site, uint32_t *target) {
    a_patch_b(site, target);
    __builtin___clear_cache((char *)site, (char *)(site + 1));
}
static void link_to(Block *to, uint32_t *site, Block *owner) {
    patch_live_b(site, to->code);
    if (to->nin == to->capin) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < to->nin; i++) if (!to->in[i].owner->dead) to->in[n++] = to->in[i];
        to->nin = n;
        if (n >= to->capin / 2) { to->capin = to->capin ? to->capin * 2 : 4; to->in = realloc(to->in, to->capin * sizeof(Link)); }
    }
    to->in[to->nin++] = (Link){ site, owner };
}
static void pend_resolve(XJit *j, Block *b) {
    uint32_t *link = &j->pendhead[pend_hash(b->key)];
    while (*link) {
        uint32_t i = *link;
        Pending *p = &j->pend[i - 1];
        if (p->key == b->key || p->owner->dead) {
            if (p->key == b->key && !p->owner->dead) link_to(b, p->site, p->owner);
            *link = p->next; p->next = j->pendfree; j->pendfree = i;
        } else link = &p->next;
    }
}

/* ------------------------------------------------------------------ page index (guest page -> blocks translated from it) */
static PageEnt *pg_slot(XJit *j, uint64_t pn, int create) {
    uint32_t h = pg_hash(pn);
    for (uint32_t n = 0; n < PG_SIZE; n++, h = (h + 1) & (PG_SIZE - 1)) {
        PageEnt *p = &j->pages[h];
        if (p->pn1 == pn + 1) return p;
        if (!p->pn1) { if (!create) return NULL; p->pn1 = pn + 1; p->head = 0; return p; }
    }
    return NULL;
}
static void page_add(XJit *j, Block *b, uint64_t lo, uint64_t hi) {
    if (hi <= lo) return;
    for (uint64_t pn = lo >> 12; pn <= (hi - 1) >> 12; pn++) {
        PageEnt *pe = pg_slot(j, pn, 1);
        if (!pe) continue;                                   /* table full: the next flush clears it */
        if (pe->head && j->pref[pe->head - 1].b == b) continue;
        uint32_t i = j->preffree;
        if (i) j->preffree = j->pref[i - 1].next;
        else {
            if (j->npref == j->cappref) { j->cappref = j->cappref ? j->cappref * 2 : 4096; j->pref = realloc(j->pref, j->cappref * sizeof(PageRef)); }
            i = ++j->npref;
        }
        j->pref[i - 1] = (PageRef){ b, pe->head };
        pe->head = i;
    }
}

/* ------------------------------------------------------------------ stubs */
static void gen_stubs(XJit *j) {
    Em e = { j->cache + j->pos };
    uint32_t *enter = e.p;
    /* void enter(X86State *s [x0], void *code [x1]) */
    a_stp_x_pre(&e, 29, 30, SPR, -96);
    a_stp_x(&e, 19, 20, SPR, 16); a_stp_x(&e, 21, 22, SPR, 32); a_stp_x(&e, 23, 24, SPR, 48);
    a_stp_x(&e, 25, 26, SPR, 64); a_stp_x(&e, 27, 28, SPR, 80);
    a_mov(&e, 1, STATE, 0);
    a_mov(&e, 1, T0, 1);
    a_ldr_u(&e, SZ_X, DTAB, STATE, XOFF(dtab));
    a_ldr_u(&e, SZ_W, T1, STATE, XOFF(nzcv)); a_msr_nzcv(&e, T1);
    a_ldr_u(&e, SZ_W, T1, STATE, XOFF(fpcr)); a_msr_fpcr(&e, T1);
    for (int i = 0; i < 16; i += 2) a_ldp_x(&e, i, i + 1, STATE, i * 8);
    for (int i = 0; i < 16; i += 2) a_ldp_q(&e, 16 + i, 17 + i, STATE, XOFF(xmm) + i * 16);
    a_br(&e, T0);

    j->exit_common = e.p;
    for (int i = 0; i < 16; i += 2) a_stp_x(&e, i, i + 1, STATE, i * 8);
    for (int i = 0; i < 16; i += 2) a_stp_q(&e, 16 + i, 17 + i, STATE, XOFF(xmm) + i * 16);
    a_mrs_nzcv(&e, T1); a_str_u(&e, SZ_W, T1, STATE, XOFF(nzcv));
    a_msr_fpcr(&e, ZR);                                  /* QEMU and libc expect the default FP control state */
    a_ldp_x(&e, 19, 20, SPR, 16); a_ldp_x(&e, 21, 22, SPR, 32); a_ldp_x(&e, 23, 24, SPR, 48);
    a_ldp_x(&e, 25, 26, SPR, 64); a_ldp_x(&e, 27, 28, SPR, 80);
    a_ldp_x_post(&e, 29, 30, SPR, 96);
    a_ret(&e);

    /* key in x16 */
    j->lookup_exit = e.p;
    a_str_u(&e, SZ_X, T0, STATE, XOFF(rip));
    a_movz(&e, 0, T1, X86_EXIT_LOOKUP, 0); a_str_u(&e, SZ_W, T1, STATE, XOFF(exit_reason));
    a_b(&e, (int32_t)(j->exit_common - e.p));
    j->irq_exit = e.p;
    a_str_u(&e, SZ_X, T0, STATE, XOFF(rip));
    a_movz(&e, 0, T1, X86_EXIT_IRQ, 0); a_str_u(&e, SZ_W, T1, STATE, XOFF(exit_reason));
    a_b(&e, (int32_t)(j->exit_common - e.p));

    /* indirect dispatch: key in x16, flags untouched. The table holds ~key. */
    j->dispatch = e.p;
    a_ldr_u(&e, SZ_W, T1, STATE, XOFF(irq));
    uint32_t *pending = e.p; a_cbnz(&e, 0, T1, 0);
    a_eor(&e, 1, T1, T0, T0, SH_LSR, 13);
    { uint32_t f = 0; a_bitmask(1, DT_SIZE - 1, &f); a_and_i(&e, 1, T1, T1, f); }
    a_add(&e, 1, T1, DTAB, T1, SH_LSL, 4, 0);
    a_ldr_u(&e, SZ_X, 19, T1, 0);
    a_eon(&e, 1, 19, 19, T0, 0, 0);
    uint32_t *miss = e.p; a_cbnz(&e, 1, 19, 0);
    a_ldr_u(&e, SZ_X, T1, T1, 8);
    a_br(&e, T1);
    a_patch_imm19(miss, e.p);
    a_patch_imm19(pending, j->irq_exit);
    a_b(&e, (int32_t)(j->lookup_exit - e.p));

    j->enter = (void (*)(X86State *, void *))enter;
    j->pos = e.p - j->cache;
    j->base_pos = j->pos;
    __builtin___clear_cache((char *)j->cache, (char *)e.p);
}

XJit *x86jit_new(size_t cache_bytes, int mode64) {
    XJit *j = calloc(1, sizeof *j);
    if (cache_bytes > (96u << 20)) cache_bytes = 96u << 20;
    void *m = mmap(NULL, cache_bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { free(j); return NULL; }
    j->cache = m; j->cap = cache_bytes / 4; j->m64 = mode64 ? 1 : 0; j->mo = 1; j->precise = 1;
    j->map = calloc(MAP_SIZE, sizeof(Block *));
    j->all = calloc(MAX_BLOCKS, sizeof(Block *));
    j->pendhead = calloc(1u << PEND_BITS, sizeof(uint32_t));
    j->pages = calloc(PG_SIZE, sizeof(PageEnt));
    pthread_mutex_init(&j->lock, NULL);
    j->id = __atomic_add_fetch(&next_id, 1, __ATOMIC_RELAXED);
    gen_stubs(j);
    return j;
}

static void free_blocks(XJit *j) {
    for (size_t i = 0; i < j->nall; i++) { Block *b = j->all[i]; free(b->map); free(b->in); free(b); }
    j->nall = 0; j->nblocks = 0; j->npend = 0; j->pendfree = 0; j->npref = 0; j->preffree = 0;
    memset(j->map, 0, MAP_SIZE * sizeof(Block *));
    memset(j->pendhead, 0, (1u << PEND_BITS) * sizeof(uint32_t));
    memset(j->pages, 0, PG_SIZE * sizeof(PageEnt));
}
void x86jit_flush(XJit *j) {
    pthread_mutex_lock(&j->lock);
    free_blocks(j); j->pos = j->base_pos; j->st.flushes++;
    __atomic_store_n(&j->epoch, j->epoch + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&j->lock);
}
void x86jit_free(XJit *j) { free_blocks(j); free(j->all); free(j->pend); free(j->pendhead); free(j->pref); free(j->pages); free(j->map); munmap(j->cache, j->cap * 4); pthread_mutex_destroy(&j->lock); free(j); }
void x86jit_stats(XJit *j, X86Stats *st) { *st = j->st; }
void x86jit_set_profile(XJit *j, int on) { j->profile = on; }
void x86jit_set_shared(XJit *j, int on) { j->shared = on; }
void x86jit_set_mo(XJit *j, int m) { j->mo = m; }
void x86jit_set_parallel(XJit *j, int on) { j->parallel = on; }
void x86jit_set_precise_flags(XJit *j, int on) { j->precise = on; }
void x86jit_set_fetch_hook(XJit *j, int (*hook)(uint64_t pc)) { j->fetch = hook; }
void x86jit_set_code_lock(XJit *j, void (*lock)(void), void (*unlock)(void)) { j->code_lock = lock; j->code_unlock = unlock; }
void x86jit_fork_prepare(XJit *j) { pthread_mutex_lock(&j->lock); }
void x86jit_fork_parent(XJit *j) { pthread_mutex_unlock(&j->lock); }
void x86jit_fork_child(XJit *j) { pthread_mutex_init(&j->lock, NULL); }
void x86jit_thread_exit(void) { free(tl_dtab); tl_dtab = NULL; tl_id = 0; }

static int full(const XJit *j) { return j->pos + 16384 > j->cap || j->nall + 1 >= MAX_BLOCKS; }

/* Make a block unreachable while other threads may run it: its first instruction (a NOP until now) becomes a branch to a
 * small exit; branches into it are queued to be re-pointed at the next translation. */
static int kill_block(XJit *j, Block *b) {
    if (j->pos + 16 > j->cap) return 0;
    uint32_t *stub = j->cache + j->pos;
    Em e = { stub };
    a_mov_imm(&e, 1, T0, b->key);
    a_b(&e, (int32_t)(j->lookup_exit - e.p));
    j->pos = e.p - j->cache;
    __builtin___clear_cache((char *)stub, (char *)e.p);
    __atomic_store_n(&b->dead, 1, __ATOMIC_RELEASE);
    patch_live_b(b->code, stub);
    for (uint32_t i = 0; i < b->nin; i++)
        if (!b->in[i].owner->dead) pend_add(j, b->in[i].site, b->in[i].owner, b->key);
    free(b->in); b->in = NULL; b->nin = b->capin = 0;
    return 1;
}

int x86jit_invalidate(XJit *j, uint64_t start, uint64_t end) {
    int ok = 1;
    if (end <= start) return 1;
    pthread_mutex_lock(&j->lock);
    for (uint64_t pn = start >> 12; pn <= (end - 1) >> 12; pn++) {
        PageEnt *pe = pg_slot(j, pn, 0);
        if (!pe) continue;
        uint32_t *link = &pe->head;
        while (*link) {
            uint32_t i = *link;
            Block *b = j->pref[i - 1].b;
            if (!b->dead && ((b->gstart < end && b->gend > start) || (b->dlo < end && b->dhi > start))) {
                ok &= kill_block(j, b);
                uint64_t n = ++j->killed;
                if (n >= 1024 && !(n & (n - 1)) && (__builtin_ctzll(n) - 10) % 3 == 0)
                    fprintf(stderr, "x86jit: %llu blocks invalidated, last at %llx\n", (unsigned long long)n, (unsigned long long)b->gstart);
            }
            if (b->dead) { *link = j->pref[i - 1].next; j->pref[i - 1].next = j->preffree; j->preffree = i; }
            else link = &j->pref[i - 1].next;
        }
    }
    if (!ok && !j->shared) { pthread_mutex_unlock(&j->lock); x86jit_flush(j); return 1; }
    pthread_mutex_unlock(&j->lock);
    return ok;
}

int x86jit_fault_info(XJit *j, const void *host_pc, X86FaultInfo *out) {
    const uint32_t *p = host_pc;
    size_t lo = 0, hi = __atomic_load_n(&j->nall, __ATOMIC_ACQUIRE);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        Block *b = j->all[mid];
        if (p < b->code) hi = mid;
        else if (p >= b->code + b->ncode) lo = mid + 1;
        else {
            uint32_t off = p - b->code, gd = 0, fk = 0;
            for (uint32_t k = 0; k < b->nmap && b->map[k].off <= off; k++) { gd = b->map[k].gdelta; fk = b->map[k].fk; }
            out->pc = b->gstart + gd; out->fk = fk;
            return 1;
        }
    }
    return 0;
}

/* May the byte at pc be read? 0 or the X86_EXIT_* reason. */
static int fetch_check(XJit *j, uint64_t pc) { return j->fetch ? j->fetch(pc) : 0; }

/* ------------------------------------------------------------------ translator */
#include "x86tr.inc"

int x86jit_run(XJit *j, X86State *s) {
    if (!tl_dtab) tl_dtab = calloc(DT_SIZE, sizeof(DEnt));
    s->dtab = (uint64_t)(uintptr_t)tl_dtab;
    uint64_t key = j->m64 ? s->rip : (s->rip & 0xffffffffu);
    for (;;) {
        if (s->irq) { s->rip = key; return s->exit_reason = X86_EXIT_IRQ; }
        Block *b = map_find(j, key);
        if (!b) {
            int why = 0; uint64_t waddr = 0;
            if (j->code_lock) j->code_lock();
            pthread_mutex_lock(&j->lock);
            if (!(b = map_find(j, key)) && !(why = fetch_check(j, key)) && !full(j)) b = translate(j, key, &why, &waddr);
            else if (why) waddr = key;
            pthread_mutex_unlock(&j->lock);
            if (j->code_unlock) j->code_unlock();
            if (why) { s->rip = key; s->exit_addr = waddr; return s->exit_reason = why; }
            if (!b) {
                if (j->shared) { s->rip = key; return s->exit_reason = X86_EXIT_FULL; }
                x86jit_flush(j);
                continue;
            }
        }
        uint64_t epoch = __atomic_load_n(&j->epoch, __ATOMIC_ACQUIRE);
        if (tl_id != j->id || tl_epoch != epoch) {
            if (tl_id) memset(tl_dtab, 0, DT_SIZE * sizeof(DEnt));
            tl_id = j->id; tl_epoch = epoch;
        }
        dtab_set(b);
        __asm__ volatile("isb");
        s->exit_reason = 0;
        {   /* x86 MXCSR rounding / flush-to-zero -> host FPCR (changes with ldmxcsr, so every entry) */
            uint32_t rc = (s->mxcsr >> 13) & 3, a64 = rc == 1 ? 2 : rc == 2 ? 1 : rc;
            s->fpcr = (a64 << 22) | (((s->mxcsr >> 15) & 1) << 24);
        }
        j->enter(s, b->code);
        key = s->rip;
        if (s->exit_reason == X86_EXIT_LOOKUP) { j->st.lookups++; continue; }
        return s->exit_reason;
    }
}
