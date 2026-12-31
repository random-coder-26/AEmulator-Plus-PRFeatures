/* x86 / x86-64 -> AArch64 JIT for AEmulator Plus. Guest address == host address (guest_base 0).
 * Same architecture as a32jit (block cache with direct chaining, shared code cache, per-thread dispatch tables, precise
 * faults through a per-instruction map, anything untranslated is handed back to the embedder as X86_EXIT_UNSUPPORTED).
 * GPL-2.0-or-later. */
#ifndef X86JIT_H
#define X86JIT_H
#include <stdint.h>
#include <stddef.h>

/* Guest CPU state. Offsets are used by generated code; keep r[] first. */
typedef struct X86State {
    uint64_t r[16];          /* 0    rax rcx rdx rbx rsp rbp rsi rdi r8..r15 (host x0..x15 while running) */
    uint64_t rip;            /* 128  next rip on exit */
    uint32_t nzcv;           /* 136  host-format flags in bits 31..28: N=SF Z=ZF C=CF V=OF (carry in x86 polarity at every boundary) */
    uint32_t pfres;          /* 140  PF = even parity of the low byte of this */
    uint32_t afv;            /* 144  AF = bit 4 of this */
    int32_t df;              /* 148  +1 / -1 (direction flag) */
    uint32_t exit_reason;    /* 152 */
    uint32_t exit_info;      /* 156 */
    uint32_t irq;            /* 160  nonzero: leave at the next block boundary */
    uint32_t mxcsr;          /* 164 */
    uint64_t dtab;           /* 168  dispatch table base (set by the JIT) */
    uint64_t fs_base;        /* 176 */
    uint64_t gs_base;        /* 184 */
    uint32_t eflags_misc;    /* 192  EFLAGS bits the JIT does not model (IF, AC, ID, bit 1, ...) */
    uint32_t fpcr;           /* 196  host FPCR image derived from mxcsr (set by x86jit_run) */
    uint64_t scratch[4];     /* 200  helper results */
    uint64_t exit_addr;      /* 232  fault address for X86_EXIT_PREFETCH */
    uint8_t xmm[16][16] __attribute__((aligned(16)));   /* 256  xmm0..xmm15 (host v16..v31 while running) */
    uint64_t prof[4];        /* profile mode: host insns, guest insns, blocks */
    /* x87 (only touched by the C helper; QEMU's layout: fpr[] is indexed by physical register, fptag 1 = empty) */
    struct { uint64_t m; uint16_t se; uint16_t pad[3]; } fpr[8];
    uint8_t fptag[8];
    int32_t fptop;           /* TOP, 0..7 */
    uint16_t fpus;           /* status word without TOP */
    uint16_t fpuc;           /* control word */
} X86State;

enum {
    X86_EXIT_NONE = 0,
    X86_EXIT_LOOKUP = 1,     /* internal */
    X86_EXIT_IRQ = 2,
    X86_EXIT_SYSCALL = 3,    /* syscall insn, rip = next insn */
    X86_EXIT_INT80 = 4,      /* int $0x80, rip = next insn */
    X86_EXIT_UNSUPPORTED = 5,/* rip = the instruction (embedder runs it elsewhere) */
    X86_EXIT_DIVIDE = 6,     /* #DE, rip = the instruction */
    X86_EXIT_PREFETCH = 7,   /* fetch hook refused: rip = insn, exit_addr = first unreadable address */
    X86_EXIT_BKPT = 8,       /* int3, rip = the instruction */
    X86_EXIT_FULL = 9,       /* shared mode: flush with every thread outside x86jit_run, then run again */
    X86_EXIT_KTRAP = 10,     /* reserved for the embedder's fetch hook (vsyscall page) */
};

/* static flag-polarity tags recorded per instruction for fault reporting */
enum { X86_FK_ADD = 0, X86_FK_SUB = 1 };

typedef struct XJit XJit;

XJit *x86jit_new(size_t cache_bytes, int mode64);
void x86jit_free(XJit *j);
void x86jit_set_profile(XJit *j, int on);
void x86jit_set_shared(XJit *j, int on);
/* memory-ordering policy: 0 none, 1 (default) x86 TSO for every access except rsp based ones, 2 TSO for all */
void x86jit_set_mo(XJit *j, int mode);
/* the process has more than one thread: barriers are emitted (call x86jit_flush afterwards, with all threads stopped) */
void x86jit_set_parallel(XJit *j, int on);
/* flag precision (set before the first run, or call x86jit_flush afterwards with all threads stopped).
 * 1 (default): flags are architecturally exact wherever the guest or a signal handler can observe them: they are live across
 *              call/ret/indirect jumps and at every instruction that can fault (a handler sees the true EFLAGS).
 * 0: fast, assumes flags are dead across call/ret/indirect jumps (ABI) and are not reconstructed at faults. */
void x86jit_set_precise_flags(XJit *j, int on);
int x86jit_run(XJit *j, X86State *s);
int x86jit_invalidate(XJit *j, uint64_t start, uint64_t end);
void x86jit_thread_exit(void);
void x86jit_fork_prepare(XJit *j);
void x86jit_fork_parent(XJit *j);
void x86jit_fork_child(XJit *j);
void x86jit_flush(XJit *j);
void x86jit_set_fetch_hook(XJit *j, int (*hook)(uint64_t pc));
void x86jit_set_code_lock(XJit *j, void (*lock)(void), void (*unlock)(void));
typedef struct { uint64_t pc; int fk; } X86FaultInfo;
int x86jit_fault_info(XJit *j, const void *host_pc, X86FaultInfo *out);
typedef struct { uint64_t blocks, insns, flushes, lookups; } X86Stats;
void x86jit_stats(XJit *j, X86Stats *st);

/* EFLAGS <-> state flag fields (state flags must be in canonical form, i.e. at an exit) */
uint32_t x86_get_eflags(const X86State *s);
void x86_set_eflags(X86State *s, uint32_t eflags);
/* host NZCV (bits 31..28) captured at a fault -> canonical */
static inline uint32_t x86_fault_nzcv(uint32_t host_nzcv, int fk) { return fk == X86_FK_SUB ? host_nzcv ^ (1u << 29) : host_nzcv; }

#endif
