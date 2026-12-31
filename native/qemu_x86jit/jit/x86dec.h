/* x86 / x86-64 instruction decoder for the x86jit translator.
 *
 * It decodes only what the JIT translates; everything else comes back as X_UNSUP (len 0), which the JIT turns into an
 * exit so that QEMU's TCG runs that one instruction. A decoded instruction always has the exact length and flag effects.
 * Flag masks (fr = read, fw = definitely written, fund = written with an undefined value) use the F_* bits below.
 * GPL-2.0-or-later (AEmulator Plus). */
#ifndef X86DEC_H
#define X86DEC_H
#include <stdint.h>
#include <string.h>

/* flag bits (not the EFLAGS positions) */
#define F_C 0x01
#define F_P 0x02
#define F_A 0x04
#define F_Z 0x08
#define F_S 0x10
#define F_O 0x20
#define F_D 0x40
#define F_ARITH (F_C | F_P | F_A | F_Z | F_S | F_O)
#define F_ALL (F_ARITH | F_D)

enum {
    /* 0..7 in the opcode order of the classic ALU group */
    X_ADD, X_OR, X_ADC, X_SBB, X_AND, X_SUB, X_XOR, X_CMP,
    X_TEST, X_MOV, X_MOVZX, X_MOVSX, X_LEA, X_XCHG, X_PUSH, X_POP,
    X_INC, X_DEC, X_NOT, X_NEG, X_MUL, X_IMUL1, X_IMUL2, X_IMUL3, X_DIV, X_IDIV,
    X_ROL, X_ROR, X_RCL, X_RCR, X_SHL, X_SHR, X_SAR, X_SHLD, X_SHRD,
    X_BT, X_BTS, X_BTR, X_BTC, X_BSF, X_BSR, X_TZCNT, X_LZCNT, X_POPCNT, X_BSWAP,
    X_CMOV, X_SETCC, X_CMPXCHG8B, X_JRCXZ, X_JCC, X_JMP, X_JMPI, X_CALL, X_CALLI, X_RET, X_LEAVE,
    X_CBW, X_CWD, X_CLC, X_STC, X_CMC, X_CLD, X_STD, X_LAHF, X_SAHF, X_PUSHF, X_POPF,
    X_MOVS, X_STOS, X_LODS, X_SCAS, X_CMPS, X_XADD, X_CMPXCHG, X_XLAT, X_NOP, X_PAUSE,
    X_SYSCALL, X_INT80, X_INT3, X_RDTSC, X_FENCE, X_PREFETCH,
    X_SSE, X_LDMXCSR, X_STMXCSR, X_X87, X_MMX,
    X_UNSUP
};

enum { K_NONE = 0, K_REG, K_MEM, K_IMM };
typedef struct { uint8_t k, r, hi8; } Op;     /* hi8: AH/CH/DH/BH (r = 0..3) */
typedef struct { int8_t base, index; uint8_t scale; uint8_t abs; int64_t disp; } Mem;   /* abs: disp is the whole address */

typedef struct {
    uint64_t pc;
    int len;
    int op;
    uint8_t osz, asz, ssz;        /* operand size, address size, source size (movzx/movsx/movsxd) */
    uint8_t seg;                  /* 0 none, 1 = FS, 2 = GS */
    uint8_t rep;                  /* 0, 0xF3, 0xF2 */
    uint8_t lock, cc, rex, has_mem;
    Op d, s;                      /* destination / source operands */
    Mem m;
    int64_t imm, imm2;
    uint8_t fr, fw, fund;
    uint8_t ssel, b2, map;        /* X_SSE: mandatory prefix (0 none, 1 66, 2 F3, 3 F2), opcode byte, opcode map (0: 0F, 1: 0F38, 2: 0F3A) */
    uint8_t ends;                 /* control transfer or exit: the block stops after it */
    uint8_t modrm, reg, rm;       /* raw ModRM byte; reg/rm with REX extension applied (rm only if mod == 3) */
} Insn;

static inline uint8_t x86_cc_flags(int cc) {
    static const uint8_t t[8] = { F_O, F_C, F_Z, F_C | F_Z, F_S, F_P, F_S | F_O, F_Z | F_S | F_O };
    return t[(cc >> 1) & 7];
}

typedef struct { const uint8_t *p; int n, i, bad; } DecCur;   /* bytes available, position, ran out */
static inline uint8_t dc8(DecCur *c) { if (c->i >= c->n) { c->bad = 1; return 0; } return c->p[c->i++]; }
static inline uint32_t dc16(DecCur *c) { uint32_t v = dc8(c); v |= (uint32_t)dc8(c) << 8; return v; }
static inline uint32_t dc32(DecCur *c) { uint32_t v = dc16(c); v |= dc16(c) << 16; return v; }
static inline uint64_t dc64(DecCur *c) { uint64_t v = dc32(c); v |= (uint64_t)dc32(c) << 32; return v; }

static inline void dec_setreg(Op *o, int r, int size, int rex) {
    o->k = K_REG; o->r = r; o->hi8 = 0;
    if (size == 1 && !rex && r >= 4 && r < 8) { o->r = r - 4; o->hi8 = 1; }
}


/* SSE / SSE2 / SSSE3 opcodes the JIT translates. p: 0 none, 1 = 66, 2 = F3, 3 = F2.
 * Returns 0 (not translated) or bit0 ok | bit1 imm8 follows | bit2 register operand only | bit3 memory operand only. */
static inline int sse_attr(int map, int p, int b) {
    if (map == 1) {
        if (b == 0xF0 || b == 0xF1) return p == 3 ? 1 : 0;                              /* crc32 */
        if (p != 1) return 0;
        if (b == 0x2A) return 1 | 8;
        return (b <= 0x0B || b == 0x10 || b == 0x14 || b == 0x15 || b == 0x17 || (b >= 0x1C && b <= 0x1E) || (b >= 0x20 && b <= 0x25) ||
                (b >= 0x28 && b <= 0x2B) || (b >= 0x30 && b <= 0x35) || (b >= 0x37 && b <= 0x41)) ? 1 : 0;
    }
    if (map == 2) return (p == 1 && ((b >= 0x08 && b <= 0x0F) || (b >= 0x14 && b <= 0x17) || (b >= 0x20 && b <= 0x22) ||
                                     (b >= 0x40 && b <= 0x42) || (b >= 0x60 && b <= 0x63))) ? 3 : 0;
    switch (b) {
    case 0x10: case 0x11: return 1;
    case 0x12: return p == 1 ? (1 | 8) : 1;                /* F2 movddup, F3 movsldup */
    case 0x16: return p == 0 || p == 2 ? 1 : p == 1 ? (1 | 8) : 0;
    case 0x52: case 0x53: return p == 0 || p == 2;
    case 0x7C: case 0x7D: case 0xD0: return p == 1 || p == 3;
    case 0x13: case 0x17: return p <= 1 ? (1 | 8) : 0;
    case 0x14: case 0x15: case 0x28: case 0x29: case 0x2E: case 0x2F: case 0x54: case 0x55: case 0x56: case 0x57: return p <= 1;
    case 0x2A: case 0x2C: case 0x2D: return p >= 2;
    case 0x2B: return p <= 1 ? (1 | 8) : 0;
    case 0x50: return p <= 1 ? (1 | 4) : 0;
    case 0x51: case 0x58: case 0x59: case 0x5A: case 0x5C: case 0x5D: case 0x5E: case 0x5F: return 1;
    case 0x5B: return p <= 2;
    case 0x6E: case 0x74: case 0x75: case 0x76: return p == 1;
    case 0x6F: case 0x7E: case 0x7F: return p == 1 || p == 2;
    case 0x70: return p >= 1 ? 3 : 0;
    case 0x71: case 0x72: case 0x73: return p == 1 ? (3 | 4) : 0;
    case 0xC2: return 3;
    case 0xC4: return p == 1 ? 3 : 0;
    case 0xC5: return p == 1 ? (3 | 4) : 0;
    case 0xC6: return p <= 1 ? 3 : 0;
    case 0xD6: return p == 1;
    case 0xD7: return p == 1 ? (1 | 4) : 0;
    case 0xE6: return p >= 1;
    case 0xE7: return p == 1 ? (1 | 8) : 0;
    case 0xF0: return p == 3 ? (1 | 8) : 0;
    default:
        if (b >= 0x60 && b <= 0x6D) return p == 1;
        if ((b >= 0xD1 && b <= 0xD5) || (b >= 0xD8 && b <= 0xE5) || (b >= 0xE8 && b <= 0xEF) || (b >= 0xF1 && b <= 0xF6) || (b >= 0xF8 && b <= 0xFE)) return b == 0xE6 ? 0 : p == 1;
        return 0;
    }
}

/* MMX (0F xx without a mandatory prefix). bit 0: supported, bit 1: has an imm8, bit 2: register form only.
 * Executed by the C helper h_mmx on the x87 register file (mm0..mm7 alias fpr[0..7]), memory is accessed by the generated code.
 * Left to TCG: pshufw, pextrw/pinsrw, pmovmskb, movntq, maskmovq, movq2dq and friends. */
static inline int mmx_attr(unsigned b) {
    switch (b) {
    case 0x6E: case 0x7E: case 0x6F: case 0x7F: case 0x77: case 0x74: case 0x75: case 0x76: return 1;
    case 0x71: case 0x72: case 0x73: return 1 | 2 | 4;
    }
    if (b >= 0x60 && b <= 0x6B) return 1;
    if ((b >= 0xD1 && b <= 0xD5) || (b >= 0xD8 && b <= 0xE5) || (b >= 0xE8 && b <= 0xEF) || (b >= 0xF1 && b <= 0xF6) || (b >= 0xF8 && b <= 0xFE)) return 1;
    return 0;
}

/* which (opcode, modrm) forms the JIT executes; 0 = leave to TCG. bit 0: supported, bit 1: the result is stored to memory,
 * bit 2: pops after the store, bit 3: loads (memory source), bit 4: writes eflags (fcomi family), bit 5: result goes to AX */
static inline int x87_attr(unsigned b, unsigned mr) {
    int mod = mr >> 6, reg = (mr >> 3) & 7, rm = mr & 7;
    if (mod != 3) {
        switch (b) {
        case 0xD8: case 0xDC: case 0xDA: case 0xDE: return 1 | 8;
        case 0xD9: return reg == 0 || reg == 5 ? (1 | 8) : reg == 2 ? (1 | 2) : reg == 3 ? (1 | 2 | 4) : reg == 7 ? (1 | 2) : 0;
        case 0xDB: return reg == 0 || reg == 5 ? (1 | 8) : reg == 2 ? (1 | 2) : reg == 1 || reg == 3 || reg == 7 ? (1 | 2 | 4) : 0;
        case 0xDD: return reg == 0 ? (1 | 8) : reg == 2 || reg == 7 ? (1 | 2) : reg == 1 || reg == 3 ? (1 | 2 | 4) : 0;
        case 0xDF: return reg == 0 || reg == 5 ? (1 | 8) : reg == 2 ? (1 | 2) : reg == 1 || reg == 3 || reg == 7 ? (1 | 2 | 4) : 0;
        }
        return 0;
    }
    switch (b) {
    case 0xD8: return reg != 2 && reg != 3 ? 1 : 1;
    case 0xDC: return (reg == 0 || reg == 1 || reg >= 4) ? 1 : 0;
    case 0xDE: return (reg == 0 || reg == 1 || reg >= 4 || (reg == 3 && rm == 1)) ? 1 : 0;
    case 0xD9:
        if (reg == 0 || reg == 1) return 1;
        if (reg == 2) return rm == 0 ? 1 : 0;
        if (reg == 4) return (rm == 0 || rm == 1 || rm == 4 || rm == 5) ? 1 : 0;
        if (reg == 5) return rm <= 6 ? 1 : 0;
        if (reg == 6) return rm >= 6 ? 1 : 0;
        if (reg == 7) return (rm == 2 || rm == 4) ? 1 : 0;
        return 0;
    case 0xDA: return (reg == 5 && rm == 1) ? 1 : 0;
    case 0xDB: return (reg == 4 && (rm == 2 || rm == 3)) ? 1 : (reg == 5 || reg == 6) ? (1 | 16) : 0;
    case 0xDD: return (reg == 0 || reg == 2 || reg == 3 || reg == 4 || reg == 5) ? 1 : 0;
    case 0xDF: return (reg == 4 && rm == 0) ? (1 | 32) : (reg == 5 || reg == 6) ? (1 | 16) : 0;
    }
    return 0;
}

/* Decodes one instruction at p (n bytes readable, guest address pc). m64: 64-bit mode.
 * Returns the length, 0 if unsupported (i->op == X_UNSUP), -1 if more bytes are needed. */
static inline int x86_decode(Insn *i, const uint8_t *p, int n, uint64_t pc, int m64) {
    DecCur c = { p, n > 15 ? 15 : n, 0, 0 };
    memset(i, 0, sizeof *i);
    i->pc = pc; i->op = X_UNSUP;
    int opsz16 = 0, adsz32 = 0, rex = 0, seg = 0, rep = 0, lock = 0;
    uint8_t b;
    for (;;) {                                       /* legacy prefixes */
        b = dc8(&c);
        if (c.bad) return -1;
        if (b == 0x66) { opsz16 = 1; rex = 0; }
        else if (b == 0x67) { adsz32 = 1; rex = 0; }
        else if (b == 0xF0) { lock = 1; rex = 0; }
        else if (b == 0xF2 || b == 0xF3) { rep = b; rex = 0; }
        else if (b == 0x64) { seg = 1; rex = 0; }
        else if (b == 0x65) { seg = 2; rex = 0; }
        else if (b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26) { rex = 0; }
        else break;
    }
    if (m64 && (b & 0xF0) == 0x40) { rex = b; b = dc8(&c); if (c.bad) return -1; }
    int W = (rex >> 3) & 1, R = (rex >> 2) & 1, X = (rex >> 1) & 1, B = rex & 1;
    i->rex = rex; i->seg = seg; i->rep = rep; i->lock = lock;
    int osz = (m64 && W) ? 8 : opsz16 ? 2 : 4;
    int asz = m64 ? (adsz32 ? 4 : 8) : (adsz32 ? 2 : 4);
    if (asz == 2) return 0;                          /* 16-bit addressing: TCG */
    i->osz = osz; i->asz = asz;

    int has_modrm = 0, mod = 0, regf = 0, rmf = 0;
    Mem m = { -1, -1, 0, 0, 0 };
    int rip_rel = 0;

    /* ModRM / SIB / displacement */
#define MODRM() do { \
        has_modrm = 1; uint8_t mr = dc8(&c); i->modrm = mr; mod = mr >> 6; regf = ((mr >> 3) & 7) | (R << 3); rmf = (mr & 7); \
        if (mod == 3) { rmf |= B << 3; } \
        else { \
            int rm = mr & 7; i->has_mem = 1; \
            if (rm == 4) { \
                uint8_t sib = dc8(&c); int sc = sib >> 6, ix = ((sib >> 3) & 7) | (X << 3), bs = (sib & 7); \
                m.scale = sc; m.index = (ix == 4) ? -1 : ix; \
                if (bs == 5 && mod == 0) { m.base = -1; m.disp = (int32_t)dc32(&c); } else m.base = bs | (B << 3); \
            } else if (rm == 5 && mod == 0) { \
                if (m64) { rip_rel = 1; m.disp = (int32_t)dc32(&c); } else { m.base = -1; m.disp = (int32_t)dc32(&c); } \
            } else m.base = rm | (B << 3); \
            if (mod == 1) m.disp = (int8_t)dc8(&c); else if (mod == 2) m.disp = (int32_t)dc32(&c); \
        } \
    } while (0)
#define RM_OP(o, size) do { if (mod == 3) dec_setreg(&(o), rmf, (size), rex); else (o).k = K_MEM; } while (0)
#define REG_OP(o, size) dec_setreg(&(o), regf, (size), rex)
#define IMM_OP(o) ((o).k = K_IMM)
#define SET(opc) (i->op = (opc))

    int op = X_UNSUP;
    uint8_t fr = 0, fw = 0, fund = 0, ends = 0;
    int bsz = 1, esz = 0;
    int64_t imm = 0;
    uint8_t cc = 0;

    if (b == 0x0F) {
        uint8_t b2 = dc8(&c);
        if (c.bad) return -1;
        if (b2 == 0x05 && m64) { op = X_SYSCALL; fr = F_ALL; ends = 1; }
        else if (b2 == 0x31) { op = X_RDTSC; }
        else if ((b2 >= 0x18 && b2 <= 0x1F) || b2 == 0x0D) {        /* prefetch, hint NOPs (incl. endbr, multi-byte nops) */
            MODRM();
            if (b2 == 0x18 || b2 == 0x0D) op = X_PREFETCH; else op = X_NOP;
            if (b2 == 0x1E && rep == 0xF3 && mod == 3) op = X_NOP;
        }
        else if (b2 >= 0x40 && b2 <= 0x4F) { MODRM(); op = X_CMOV; cc = b2 & 15; REG_OP(i->d, osz); RM_OP(i->s, osz); fr = x86_cc_flags(cc); }
        else if (b2 >= 0x80 && b2 <= 0x8F) { op = X_JCC; cc = b2 & 15; imm = (int32_t)dc32(&c); fr = x86_cc_flags(cc); ends = 1; }
        else if (b2 >= 0x90 && b2 <= 0x9F) { MODRM(); op = X_SETCC; cc = b2 & 15; esz = 1; RM_OP(i->d, 1); fr = x86_cc_flags(cc); }
        else if (b2 == 0xA3 || b2 == 0xAB || b2 == 0xB3 || b2 == 0xBB) {
            MODRM(); if (mod != 3) goto done_unsup;     /* bit-string addressing in memory: TCG */
            op = b2 == 0xA3 ? X_BT : b2 == 0xAB ? X_BTS : b2 == 0xB3 ? X_BTR : X_BTC;
            RM_OP(i->d, osz); REG_OP(i->s, osz); fw = F_C; fund = F_O | F_S | F_A | F_P;
            if (op != X_BT && lock) i->lock = 1;
        }
        else if (b2 == 0xBA) {
            MODRM(); int r = regf & 7; if (r < 4) goto done_unsup;
            op = X_BT + (r - 4); RM_OP(i->d, osz); IMM_OP(i->s); imm = dc8(&c); fw = F_C; fund = F_O | F_S | F_A | F_P;
        }
        else if (b2 == 0xA4 || b2 == 0xA5 || b2 == 0xAC || b2 == 0xAD) {
            MODRM(); op = (b2 < 0xA8) ? X_SHLD : X_SHRD; RM_OP(i->d, osz); REG_OP(i->s, osz);
            if (b2 & 1) { i->imm2 = -1; /* count in CL */ } else { imm = dc8(&c); i->imm2 = 0; }
            fund = F_O | F_A; fw = 0;       /* flags are written only when the count is non-zero */
        }
        else if (b2 == 0xAF) { MODRM(); op = X_IMUL2; REG_OP(i->d, osz); RM_OP(i->s, osz); fw = F_C | F_O; fund = F_S | F_Z | F_A | F_P; }
        else if (b2 == 0xB0 || b2 == 0xB1) { MODRM(); op = X_CMPXCHG; int sz = (b2 & 1) ? osz : 1; esz = sz; RM_OP(i->d, sz); REG_OP(i->s, sz); fw = F_ARITH; }
        else if (b2 == 0xC7) {                                                   /* cmpxchg8b / cmpxchg16b: only ZF */
            MODRM(); if ((regf & 7) != 1 || mod == 3 || opsz16 || rep) goto done_unsup;
            op = X_CMPXCHG8B; osz = esz = (m64 && W) ? 16 : 8; RM_OP(i->d, osz); fw = F_Z;
        }
        else if (b2 == 0xC0 || b2 == 0xC1) { MODRM(); op = X_XADD; int sz = (b2 & 1) ? osz : 1; esz = sz; RM_OP(i->d, sz); REG_OP(i->s, sz); fw = F_ARITH; }
        else if (b2 == 0xB6 || b2 == 0xB7 || b2 == 0xBE || b2 == 0xBF) {
            MODRM(); op = (b2 < 0xB8) ? X_MOVZX : X_MOVSX; int ss = (b2 & 1) ? 2 : 1;
            REG_OP(i->d, osz); RM_OP(i->s, ss); i->ssz = ss;
        }
        else if (b2 == 0xBC || b2 == 0xBD || b2 == 0xB8) {
            MODRM();
            if (b2 == 0xB8) { if (rep != 0xF3) goto done_unsup; op = X_POPCNT; fw = F_Z | F_C | F_O | F_S | F_A | F_P; }
            else if (rep == 0xF3) { op = b2 == 0xBC ? X_TZCNT : X_LZCNT; fw = F_C | F_Z; fund = F_O | F_S | F_A | F_P; }
            else { op = b2 == 0xBC ? X_BSF : X_BSR; fw = F_Z; fund = F_C | F_O | F_S | F_A | F_P; }
            REG_OP(i->d, osz); RM_OP(i->s, osz);
        }
        else if (b2 >= 0xC8 && b2 <= 0xCF) { op = X_BSWAP; if (osz == 2) goto done_unsup; dec_setreg(&i->d, (b2 & 7) | (B << 3), osz, rex); }
        else if (b2 == 0xAE) {
            MODRM();
            if (mod == 3 && (regf & 7) >= 5) { op = X_FENCE; }                 /* lfence / mfence / sfence */
            else if (mod != 3 && (regf & 7) == 2 && !rep && !opsz16) op = X_LDMXCSR;
            else if (mod != 3 && (regf & 7) == 3 && !rep && !opsz16) op = X_STMXCSR;
            else goto done_unsup;
        }
        else {
            int pfx = rep == 0xF3 ? 2 : rep == 0xF2 ? 3 : opsz16 ? 1 : 0, map = 0, bb = b2;
            if (b2 == 0x38 || b2 == 0x3A) { map = b2 == 0x38 ? 1 : 2; bb = dc8(&c); if (c.bad) return -1; }
            int mat = (pfx == 0 && map == 0) ? mmx_attr(bb) : 0;
            if (mat) {                                                         /* MMX */
                if (bb != 0x77) MODRM();                                       /* emms has no ModRM */
                if ((mat & 4) && mod != 3) goto done_unsup;
                if (bb >= 0x71 && bb <= 0x73) {                                /* shift by imm8: /2 srl, /4 sra (not for q), /6 sll */
                    int sub = regf & 7;
                    if (!(sub == 2 || sub == 6 || (sub == 4 && bb != 0x73))) goto done_unsup;
                }
                if (mat & 2) imm = dc8(&c);
                op = X_MMX; i->ssel = 0; i->b2 = bb; i->map = 0;
                esz = (m64 && W) ? 8 : 4;                                      /* movd / movq general register operand */
            } else {
            int at = sse_attr(map, pfx, bb);
            if (!(at & 1)) goto done_unsup;
            MODRM();
            if (((at & 4) && mod != 3) || ((at & 8) && mod == 3)) goto done_unsup;
            if (at & 2) imm = dc8(&c);
            op = X_SSE; i->ssel = pfx; i->b2 = bb; i->map = map;
            esz = (m64 && W) ? 8 : 4;                                          /* general register operands */
            if (map == 0 && (bb == 0x2E || bb == 0x2F)) fw = F_ARITH;          /* (u)comiss/sd define all six flags */
            if ((map == 1 && bb == 0x17) || (map == 2 && bb >= 0x60)) fw = F_ARITH;   /* ptest, pcmp?str? too */
            if (map == 1 && (bb == 0xF0 || bb == 0xF1)) {                      /* crc32: imm = source size */
                imm = bb == 0xF0 ? 1 : (m64 && W) ? 8 : opsz16 ? 2 : 4;
                if (bb == 0xF0 && mod == 3 && !rex && (rmf & 7) >= 4) goto done_unsup;     /* ah..bh */
            }
            }
        }
    } else {
        switch (b) {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x08: case 0x09: case 0x0A: case 0x0B:
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x18: case 0x19: case 0x1A: case 0x1B:
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x28: case 0x29: case 0x2A: case 0x2B:
        case 0x30: case 0x31: case 0x32: case 0x33: case 0x38: case 0x39: case 0x3A: case 0x3B: {
            op = b >> 3; int sz = (b & 1) ? osz : 1; esz = sz; MODRM();
            if (b & 2) { REG_OP(i->d, sz); RM_OP(i->s, sz); } else { RM_OP(i->d, sz); REG_OP(i->s, sz); }
            break;
        }
        case 0x04: case 0x05: case 0x0C: case 0x0D: case 0x14: case 0x15: case 0x1C: case 0x1D:
        case 0x24: case 0x25: case 0x2C: case 0x2D: case 0x34: case 0x35: case 0x3C: case 0x3D: {
            op = b >> 3; int sz = (b & 1) ? osz : 1; esz = sz;
            dec_setreg(&i->d, 0, sz, rex); IMM_OP(i->s); bsz = sz;
            imm = sz == 1 ? (int8_t)dc8(&c) : sz == 2 ? (int16_t)dc16(&c) : (int32_t)dc32(&c);
            break;
        }
        case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
            if (opsz16) goto done_unsup;
            op = X_PUSH; osz = m64 ? 8 : 4; dec_setreg(&i->d, (b & 7) | (B << 3), osz, rex); break;
        case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
            if (opsz16) goto done_unsup;
            op = X_POP; osz = m64 ? 8 : 4; dec_setreg(&i->d, (b & 7) | (B << 3), osz, rex); break;
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:     /* 32-bit mode only */
            op = X_INC; dec_setreg(&i->d, b & 7, osz, 1); fw = F_ARITH & ~F_C; break;
        case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
            op = X_DEC; dec_setreg(&i->d, b & 7, osz, 1); fw = F_ARITH & ~F_C; break;
        case 0x63:
            if (!m64) goto done_unsup;
            MODRM(); op = X_MOVSX; i->ssz = 4; if (osz != 8) { op = X_MOV; REG_OP(i->d, osz); RM_OP(i->s, 4); i->osz = osz = 4; }
            else { REG_OP(i->d, 8); RM_OP(i->s, 4); }
            break;
        case 0x68: if (opsz16) goto done_unsup; op = X_PUSH; osz = m64 ? 8 : 4; IMM_OP(i->s); imm = (int32_t)dc32(&c); bsz = 4; break;
        case 0x6A: if (opsz16) goto done_unsup; op = X_PUSH; osz = m64 ? 8 : 4; IMM_OP(i->s); imm = (int8_t)dc8(&c); bsz = 1; break;
        case 0x69: case 0x6B:
            MODRM(); op = X_IMUL3; REG_OP(i->d, osz); RM_OP(i->s, osz);
            if (b == 0x6B) imm = (int8_t)dc8(&c); else imm = osz == 2 ? (int16_t)dc16(&c) : (int32_t)dc32(&c);
            fw = F_C | F_O; fund = F_S | F_Z | F_A | F_P; break;
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
            op = X_JCC; cc = b & 15; imm = (int8_t)dc8(&c); fr = x86_cc_flags(cc); ends = 1; break;
        case 0x80: case 0x81: case 0x83: {
            int sz = (b == 0x80) ? 1 : osz; esz = sz; MODRM(); op = (regf & 7); RM_OP(i->d, sz); IMM_OP(i->s); bsz = sz;
            if (b == 0x81) imm = sz == 2 ? (int16_t)dc16(&c) : (int32_t)dc32(&c); else imm = (int8_t)dc8(&c);
            break;
        }
        case 0x82: goto done_unsup;
        case 0x84: case 0x85: { int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); op = X_TEST; RM_OP(i->d, sz); REG_OP(i->s, sz); break; }
        case 0x86: case 0x87: { int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); op = X_XCHG; RM_OP(i->d, sz); REG_OP(i->s, sz); break; }
        case 0x88: case 0x89: { int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); op = X_MOV; RM_OP(i->d, sz); REG_OP(i->s, sz); break; }
        case 0x8A: case 0x8B: { int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); op = X_MOV; REG_OP(i->d, sz); RM_OP(i->s, sz); break; }
        case 0x8D: MODRM(); if (mod == 3) goto done_unsup; op = X_LEA; REG_OP(i->d, osz); i->s.k = K_MEM; break;
        case 0x8F: MODRM(); if ((regf & 7) != 0 || opsz16) goto done_unsup; op = X_POP; osz = m64 ? 8 : 4; RM_OP(i->d, osz); break;
        case 0x90:
            if (B && m64) { op = X_XCHG; dec_setreg(&i->d, 0, osz, rex); dec_setreg(&i->s, 8, osz, rex); }
            else if (rep == 0xF3) op = X_PAUSE; else op = X_NOP;
            break;
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
            op = X_XCHG; dec_setreg(&i->d, 0, osz, rex); dec_setreg(&i->s, (b & 7) | (B << 3), osz, rex); break;
        case 0x98: op = X_CBW; break;
        case 0x99: op = X_CWD; break;
        case 0x9C: if (opsz16) goto done_unsup; op = X_PUSHF; osz = m64 ? 8 : 4; fr = F_ALL; break;
        case 0x9D: if (opsz16) goto done_unsup; op = X_POPF; osz = m64 ? 8 : 4; fw = F_ALL; break;
        case 0x9E: op = X_SAHF; fw = F_C | F_P | F_A | F_Z | F_S; break;
        case 0x9F: op = X_LAHF; fr = F_C | F_P | F_A | F_Z | F_S; break;
        case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
            int sz = (b & 1) ? osz : 1; esz = sz; op = X_MOV;
            m.abs = 1; m.disp = (int64_t)(asz == 8 ? dc64(&c) : dc32(&c)); i->has_mem = 1;
            if (b < 0xA2) { dec_setreg(&i->d, 0, sz, rex); i->s.k = K_MEM; } else { i->d.k = K_MEM; dec_setreg(&i->s, 0, sz, rex); }
            break;
        }
        case 0xA4: case 0xA5: op = X_MOVS; osz = (b & 1) ? osz : 1; fr = F_D; break;
        case 0xA6: case 0xA7: op = X_CMPS; osz = (b & 1) ? osz : 1; fr = F_D; fw = F_ARITH; break;
        case 0xA8: case 0xA9: { int sz = (b & 1) ? osz : 1; esz = sz; op = X_TEST; dec_setreg(&i->d, 0, sz, rex); IMM_OP(i->s); bsz = sz;
            imm = sz == 1 ? (int8_t)dc8(&c) : sz == 2 ? (int16_t)dc16(&c) : (int32_t)dc32(&c); break; }
        case 0xAA: case 0xAB: op = X_STOS; osz = (b & 1) ? osz : 1; fr = F_D; break;
        case 0xAC: case 0xAD: op = X_LODS; osz = (b & 1) ? osz : 1; fr = F_D; break;
        case 0xAE: case 0xAF: op = X_SCAS; osz = (b & 1) ? osz : 1; fr = F_D; fw = F_ARITH; break;
        case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            op = X_MOV; esz = 1; dec_setreg(&i->d, (b & 7) | (B << 3), 1, rex); IMM_OP(i->s); imm = dc8(&c); bsz = 1; break;
        case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
            op = X_MOV; dec_setreg(&i->d, (b & 7) | (B << 3), osz, rex); IMM_OP(i->s);
            if (osz == 8) imm = (int64_t)dc64(&c); else if (osz == 2) imm = dc16(&c); else imm = (int64_t)(uint32_t)dc32(&c);
            bsz = osz; break;
        case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
            int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); int r = regf & 7;
            static const uint8_t map[8] = { X_ROL, X_ROR, X_RCL, X_RCR, X_SHL, X_SHR, X_SHL, X_SAR };
            op = map[r]; RM_OP(i->d, sz);
            if (b < 0xD0) { IMM_OP(i->s); imm = dc8(&c); }
            else if (b < 0xD2) { IMM_OP(i->s); imm = 1; }
            else { i->s.k = K_REG; i->s.r = 1; i->s.hi8 = 0; imm = -1; }          /* count in CL */
            break;
        }
        case 0xC2: op = X_RET; imm = dc16(&c); ends = 1; osz = m64 ? 8 : 4; if (opsz16) goto done_unsup; break;
        case 0xC3: op = X_RET; imm = 0; ends = 1; osz = m64 ? 8 : 4; if (opsz16) goto done_unsup; break;
        case 0xC6: case 0xC7: {
            int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); if ((regf & 7) != 0) goto done_unsup;
            op = X_MOV; RM_OP(i->d, sz); IMM_OP(i->s); bsz = sz;
            imm = sz == 1 ? (int8_t)dc8(&c) : sz == 2 ? (int16_t)dc16(&c) : (int32_t)dc32(&c);
            break;
        }
        case 0xC9: if (opsz16) goto done_unsup; op = X_LEAVE; osz = m64 ? 8 : 4; break;
        case 0xCC: op = X_INT3; ends = 1; break;
        case 0xCD: { uint8_t v = dc8(&c); if (v != 0x80) goto done_unsup; op = X_INT80; fr = F_ALL; ends = 1; break; }
        case 0xD7: op = X_XLAT; break;
        case 0xE3: if (!m64 && adsz32) goto done_unsup; op = X_JRCXZ; imm = (int8_t)dc8(&c); ends = 1; break;   /* jcxz (16-bit) stays with TCG */
        case 0x9B: op = X_NOP; break;                                            /* fwait: all x87 exceptions are masked */
        case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
            if (opsz16 && 0) goto done_unsup;
            MODRM();
            int at = x87_attr(b, i->modrm);
            if (!(at & 1)) goto done_unsup;
            op = X_X87; i->b2 = b;
            if (at & 16) fw = F_ARITH;                                           /* fcomi / fucomi(p) define all six flags */
            break;
        }
        case 0xE8: op = X_CALL; imm = (int32_t)dc32(&c); ends = 1; osz = m64 ? 8 : 4; if (opsz16) goto done_unsup; break;
        case 0xE9: op = X_JMP; imm = (int32_t)dc32(&c); ends = 1; break;
        case 0xEB: op = X_JMP; imm = (int8_t)dc8(&c); ends = 1; break;
        case 0xF5: op = X_CMC; fr = F_C; fw = F_C; break;
        case 0xF8: op = X_CLC; fw = F_C; break;
        case 0xF9: op = X_STC; fw = F_C; break;
        case 0xFC: op = X_CLD; fw = F_D; break;
        case 0xFD: op = X_STD; fw = F_D; break;
        case 0xF6: case 0xF7: {
            int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); int r = regf & 7; RM_OP(i->d, sz);
            switch (r) {
            case 0: case 1: op = X_TEST; IMM_OP(i->s); bsz = sz; imm = sz == 1 ? (int8_t)dc8(&c) : sz == 2 ? (int16_t)dc16(&c) : (int32_t)dc32(&c); break;
            case 2: op = X_NOT; break;
            case 3: op = X_NEG; break;
            case 4: op = X_MUL; fw = F_C | F_O; fund = F_S | F_Z | F_A | F_P; break;
            case 5: op = X_IMUL1; fw = F_C | F_O; fund = F_S | F_Z | F_A | F_P; break;
            case 6: op = X_DIV; fund = F_ARITH; break;
            default: op = X_IDIV; fund = F_ARITH; break;
            }
            break;
        }
        case 0xFE: case 0xFF: {
            int sz = (b & 1) ? osz : 1; esz = sz; MODRM(); int r = regf & 7;
            if (r == 0) { op = X_INC; RM_OP(i->d, sz); }
            else if (r == 1) { op = X_DEC; RM_OP(i->d, sz); }
            else if (b == 0xFE) goto done_unsup;
            else if (r == 2) { if (opsz16) goto done_unsup; op = X_CALLI; osz = m64 ? 8 : 4; RM_OP(i->d, osz); ends = 1; }
            else if (r == 4) { if (opsz16) goto done_unsup; op = X_JMPI; osz = m64 ? 8 : 4; RM_OP(i->d, osz); ends = 1; }
            else if (r == 6) { if (opsz16) goto done_unsup; op = X_PUSH; osz = m64 ? 8 : 4; RM_OP(i->d, osz); }
            else goto done_unsup;
            break;
        }
        default: goto done_unsup;
        }
    }
    if (c.bad) return -1;

    /* flag effects not already set */
    if (op <= X_CMP) {
        fw = F_ARITH;
        if (op == X_AND || op == X_OR || op == X_XOR) fund = F_A;
        if (op == X_ADC || op == X_SBB) fr = F_C;
    } else switch (op) {
    case X_TEST: fw = F_ARITH; fund = F_A; break;
    case X_INC: case X_DEC: fw = F_ARITH & ~F_C; break;
    case X_NEG: fw = F_ARITH; break;
    case X_ROL: case X_ROR: case X_RCL: case X_RCR: {
        int cnt = (i->s.k == K_IMM) ? (int)imm : -1;
        int mask = osz == 8 ? 63 : 31;
        fw = (cnt > 0 && (cnt & mask)) ? (F_C | F_O) : 0;      /* rotates leave S, Z, P, A alone */
        fr = (op == X_RCL || op == X_RCR) ? F_C : 0;
        fund = 0;
        break;
    }
    case X_SHL: case X_SHR: case X_SAR: {
        int cnt = (i->s.k == K_IMM) ? (int)imm : -1;
        int mask = osz == 8 ? 63 : 31;
        if (cnt > 0 && (cnt & mask)) { fw = F_ARITH; fund = F_A | (((cnt & mask) != 1) ? F_O : 0); }
        else { fw = 0; fund = 0; }
        break;
    }
    case X_SHLD: case X_SHRD: {
        int cnt = (i->imm2 == -1) ? -1 : (int)imm;
        int mask = osz == 8 ? 63 : 31;
        if (cnt > 0 && (cnt & mask)) { fw = F_ARITH; fund = F_A | (((cnt & mask) != 1) ? F_O : 0); }
        else { fw = 0; fund = 0; }
        break;
    }
    default: break;
    }
    if (rep && (op == X_SCAS || op == X_CMPS)) { fw = 0; fund = 0; }       /* a zero count leaves the flags alone */
    if (op == X_PUSH || op == X_POP || op == X_CALL || op == X_CALLI || op == X_RET || op == X_LEAVE) { /* sizes set above */ }

    /* address: RIP-relative becomes absolute */
    i->len = c.i;
    if (rip_rel) { m.abs = 1; m.disp += (int64_t)(pc + c.i); if (asz == 4) m.disp &= 0xffffffffll; }
    if (m.abs == 0 && !m64 && m.base < 0 && m.index < 0) { m.abs = 1; m.disp &= 0xffffffffll; }       /* [disp32] */
    if (m.abs == 0 && m64 && m.base < 0 && m.index < 0) { m.abs = 1; if (asz == 4) m.disp &= 0xffffffffll; }
    i->m = m; i->op = op; i->cc = cc; i->imm = imm; i->osz = esz ? esz : osz;
    i->fr = fr; i->fw = fw; i->fund = fund; i->ends = ends;
    i->reg = regf; i->rm = rmf;
    (void)has_modrm; (void)bsz;
    /* a LOCK prefix is only valid on a memory destination of a read-modify-write instruction */
    if (lock) {
        int rmw = (op <= X_XOR && op != X_CMP) || op == X_INC || op == X_DEC || op == X_NOT || op == X_NEG || op == X_XCHG ||
                  op == X_XADD || op == X_CMPXCHG || op == X_CMPXCHG8B || op == X_BTS || op == X_BTR || op == X_BTC;
        if (!rmw || i->d.k != K_MEM) goto done_unsup;
    }
    if (rep && !(op == X_MOVS || op == X_STOS || op == X_LODS || op == X_SCAS || op == X_CMPS || op == X_NOP || op == X_PAUSE ||
                 op == X_TZCNT || op == X_LZCNT || op == X_POPCNT || op == X_RET || op == X_PREFETCH || op == X_SSE)) {
        /* F2/F3 with an instruction that does not define them: mandatory-prefix SSE etc. */
        goto done_unsup;
    }
    return i->len;

done_unsup:
    memset(i, 0, sizeof *i);
    i->pc = pc; i->op = X_UNSUP; i->fr = F_ALL;
    return 0;
}

#endif
