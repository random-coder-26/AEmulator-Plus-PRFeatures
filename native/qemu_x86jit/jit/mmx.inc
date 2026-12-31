/* MMX for the JIT. mm0..mm7 alias the x87 register file (fpr[0..7].m), exactly as on hardware and in QEMU's layout.
 * Memory is accessed by the generated code (so faults stay precise); h_mmx only sees register values.
 * Without this every MMX instruction left the block, stopped all other threads and ran through TCG (BoringSSL's 32-bit
 * Montgomery multiplication is built on pmuludq/paddq/psrlq/movd on mm registers: a 1024-bit modular exponentiation took
 * 26x longer than under plain TCG). GPL-2.0-or-later. */
typedef union { uint64_t q; uint8_t b[8]; int8_t sb[8]; uint16_t w[4]; int16_t sw[4]; uint32_t d[2]; int32_t sd[2]; } Mm;

static inline uint8_t mm_s8(int v) { return v > 127 ? 0x7f : v < -128 ? 0x80 : (uint8_t)v; }
static inline uint8_t mm_u8(int v) { return v > 255 ? 0xff : v < 0 ? 0 : (uint8_t)v; }
static inline uint16_t mm_s16(int64_t v) { return v > 32767 ? 0x7fff : v < -32768 ? 0x8000 : (uint16_t)v; }
static inline uint16_t mm_u16(int v) { return v > 65535 ? 0xffff : v < 0 ? 0 : (uint16_t)v; }

/* shift kinds: 0 logical right, 1 arithmetic right, 2 left; lane size in bits; cnt is the full (unsigned) count */
static uint64_t mm_shift(int kind, int bits, uint64_t xq, uint64_t cnt) {
    Mm x = { .q = xq }, r = { .q = 0 };
    int n = 64 / bits;
    for (int k = 0; k < n; k++) {
        uint64_t v;
        if (bits == 16) v = x.w[k]; else if (bits == 32) v = x.d[k]; else v = x.q;
        int64_t sv = bits == 16 ? (int64_t)x.sw[k] : bits == 32 ? (int64_t)x.sd[k] : (int64_t)x.q;
        uint64_t o;
        if (kind == 1) o = (uint64_t)(sv >> (cnt >= (uint64_t)bits ? bits - 1 : (int)cnt));
        else if (cnt >= (uint64_t)bits) o = 0;
        else o = kind == 0 ? v >> cnt : v << cnt;
        if (bits == 16) r.w[k] = (uint16_t)o; else if (bits == 32) r.d[k] = (uint32_t)o; else r.q = o;
    }
    return r.q;
}

static uint64_t mm_op(unsigned op, uint64_t xq, uint64_t yq) {
    Mm x = { .q = xq }, y = { .q = yq }, r = { .q = 0 };
    switch (op) {
    case 0x60: for (int k = 0; k < 4; k++) { r.b[2 * k] = x.b[k]; r.b[2 * k + 1] = y.b[k]; } break;                       /* punpcklbw */
    case 0x61: for (int k = 0; k < 2; k++) { r.w[2 * k] = x.w[k]; r.w[2 * k + 1] = y.w[k]; } break;                     /* punpcklwd */
    case 0x62: r.d[0] = x.d[0]; r.d[1] = y.d[0]; break;                                                                 /* punpckldq */
    case 0x63: for (int k = 0; k < 4; k++) { r.b[k] = mm_s8(x.sw[k]); r.b[k + 4] = mm_s8(y.sw[k]); } break;            /* packsswb */
    case 0x64: for (int k = 0; k < 8; k++) r.b[k] = x.sb[k] > y.sb[k] ? 0xff : 0; break;                               /* pcmpgtb */
    case 0x65: for (int k = 0; k < 4; k++) r.w[k] = x.sw[k] > y.sw[k] ? 0xffff : 0; break;                             /* pcmpgtw */
    case 0x66: for (int k = 0; k < 2; k++) r.d[k] = x.sd[k] > y.sd[k] ? 0xffffffffu : 0; break;                        /* pcmpgtd */
    case 0x67: for (int k = 0; k < 4; k++) { r.b[k] = mm_u8(x.sw[k]); r.b[k + 4] = mm_u8(y.sw[k]); } break;            /* packuswb */
    case 0x68: for (int k = 0; k < 4; k++) { r.b[2 * k] = x.b[k + 4]; r.b[2 * k + 1] = y.b[k + 4]; } break;            /* punpckhbw */
    case 0x69: for (int k = 0; k < 2; k++) { r.w[2 * k] = x.w[k + 2]; r.w[2 * k + 1] = y.w[k + 2]; } break;            /* punpckhwd */
    case 0x6A: r.d[0] = x.d[1]; r.d[1] = y.d[1]; break;                                                                 /* punpckhdq */
    case 0x6B: for (int k = 0; k < 2; k++) { r.w[k] = mm_s16(x.sd[k]); r.w[k + 2] = mm_s16(y.sd[k]); } break;          /* packssdw */
    case 0x74: for (int k = 0; k < 8; k++) r.b[k] = x.b[k] == y.b[k] ? 0xff : 0; break;                                /* pcmpeqb */
    case 0x75: for (int k = 0; k < 4; k++) r.w[k] = x.w[k] == y.w[k] ? 0xffff : 0; break;                              /* pcmpeqw */
    case 0x76: for (int k = 0; k < 2; k++) r.d[k] = x.d[k] == y.d[k] ? 0xffffffffu : 0; break;                         /* pcmpeqd */
    case 0xD1: return mm_shift(0, 16, xq, yq);                                                                          /* psrlw */
    case 0xD2: return mm_shift(0, 32, xq, yq);                                                                          /* psrld */
    case 0xD3: return mm_shift(0, 64, xq, yq);                                                                          /* psrlq */
    case 0xD4: r.q = x.q + y.q; break;                                                                                  /* paddq */
    case 0xD5: for (int k = 0; k < 4; k++) r.w[k] = (uint16_t)((int)x.sw[k] * (int)y.sw[k]); break;                    /* pmullw */
    case 0xD8: for (int k = 0; k < 8; k++) r.b[k] = x.b[k] > y.b[k] ? (uint8_t)(x.b[k] - y.b[k]) : 0; break;           /* psubusb */
    case 0xD9: for (int k = 0; k < 4; k++) r.w[k] = x.w[k] > y.w[k] ? (uint16_t)(x.w[k] - y.w[k]) : 0; break;          /* psubusw */
    case 0xDA: for (int k = 0; k < 8; k++) r.b[k] = x.b[k] < y.b[k] ? x.b[k] : y.b[k]; break;                          /* pminub */
    case 0xDB: r.q = x.q & y.q; break;                                                                                  /* pand */
    case 0xDC: for (int k = 0; k < 8; k++) r.b[k] = mm_u8(x.b[k] + y.b[k]); break;                                     /* paddusb */
    case 0xDD: for (int k = 0; k < 4; k++) r.w[k] = mm_u16(x.w[k] + y.w[k]); break;                                    /* paddusw */
    case 0xDE: for (int k = 0; k < 8; k++) r.b[k] = x.b[k] > y.b[k] ? x.b[k] : y.b[k]; break;                          /* pmaxub */
    case 0xDF: r.q = ~x.q & y.q; break;                                                                                 /* pandn */
    case 0xE0: for (int k = 0; k < 8; k++) r.b[k] = (uint8_t)((x.b[k] + y.b[k] + 1) >> 1); break;                      /* pavgb */
    case 0xE1: return mm_shift(1, 16, xq, yq);                                                                          /* psraw */
    case 0xE2: return mm_shift(1, 32, xq, yq);                                                                          /* psrad */
    case 0xE3: for (int k = 0; k < 4; k++) r.w[k] = (uint16_t)((x.w[k] + y.w[k] + 1) >> 1); break;                     /* pavgw */
    case 0xE4: for (int k = 0; k < 4; k++) r.w[k] = (uint16_t)(((uint32_t)x.w[k] * y.w[k]) >> 16); break;              /* pmulhuw */
    case 0xE5: for (int k = 0; k < 4; k++) r.w[k] = (uint16_t)(((int)x.sw[k] * (int)y.sw[k]) >> 16); break;            /* pmulhw */
    case 0xE8: for (int k = 0; k < 8; k++) r.b[k] = mm_s8(x.sb[k] - y.sb[k]); break;                                   /* psubsb */
    case 0xE9: for (int k = 0; k < 4; k++) r.w[k] = mm_s16((int)x.sw[k] - (int)y.sw[k]); break;                        /* psubsw */
    case 0xEA: for (int k = 0; k < 4; k++) r.sw[k] = x.sw[k] < y.sw[k] ? x.sw[k] : y.sw[k]; break;                     /* pminsw */
    case 0xEB: r.q = x.q | y.q; break;                                                                                  /* por */
    case 0xEC: for (int k = 0; k < 8; k++) r.b[k] = mm_s8(x.sb[k] + y.sb[k]); break;                                   /* paddsb */
    case 0xED: for (int k = 0; k < 4; k++) r.w[k] = mm_s16((int)x.sw[k] + (int)y.sw[k]); break;                        /* paddsw */
    case 0xEE: for (int k = 0; k < 4; k++) r.sw[k] = x.sw[k] > y.sw[k] ? x.sw[k] : y.sw[k]; break;                     /* pmaxsw */
    case 0xEF: r.q = x.q ^ y.q; break;                                                                                  /* pxor */
    case 0xF1: return mm_shift(2, 16, xq, yq);                                                                          /* psllw */
    case 0xF2: return mm_shift(2, 32, xq, yq);                                                                          /* pslld */
    case 0xF3: return mm_shift(2, 64, xq, yq);                                                                          /* psllq */
    case 0xF4: r.q = (uint64_t)x.d[0] * (uint64_t)y.d[0]; break;                                                        /* pmuludq */
    case 0xF5:                                                                                                          /* pmaddwd */
        for (int k = 0; k < 2; k++) r.d[k] = (uint32_t)((int64_t)x.sw[2 * k] * y.sw[2 * k] + (int64_t)x.sw[2 * k + 1] * y.sw[2 * k + 1]);
        break;
    case 0xF6: { unsigned sum = 0; for (int k = 0; k < 8; k++) sum += x.b[k] > y.b[k] ? x.b[k] - y.b[k] : y.b[k] - x.b[k]; r.q = sum; break; }   /* psadbw */
    case 0xF8: for (int k = 0; k < 8; k++) r.b[k] = (uint8_t)(x.b[k] - y.b[k]); break;                                 /* psubb */
    case 0xF9: for (int k = 0; k < 4; k++) r.w[k] = (uint16_t)(x.w[k] - y.w[k]); break;                                /* psubw */
    case 0xFA: for (int k = 0; k < 2; k++) r.d[k] = x.d[k] - y.d[k]; break;                                            /* psubd */
    case 0xFB: r.q = x.q - y.q; break;                                                                                  /* psubq */
    case 0xFC: for (int k = 0; k < 8; k++) r.b[k] = (uint8_t)(x.b[k] + y.b[k]); break;                                 /* paddb */
    case 0xFD: for (int k = 0; k < 4; k++) r.w[k] = (uint16_t)(x.w[k] + y.w[k]); break;                                /* paddw */
    case 0xFE: for (int k = 0; k < 2; k++) r.d[k] = x.d[k] + y.d[k]; break;                                            /* paddd */
    }
    return r.q;
}

/* desc: bits 7..0 opcode, 10..8 ModRM.reg, 13..11 ModRM.rm (both mod 8: REX does not extend mm registers), 14 register form
 * (mod == 3), 15 64-bit movd (REX.W). a: the memory / general register value / shift count as loaded by the generated code.
 * Returns the value to store (movd/movq to r/m). */
static uint64_t h_mmx(X86State *s, uint64_t desc, uint64_t a, uint64_t b, uint64_t c) {
    (void)b; (void)c;
    unsigned op = desc & 0xff, d = (desc >> 8) & 7, r = (desc >> 11) & 7;
    int m3 = (desc >> 14) & 1, q = (desc >> 15) & 1;
#define MM_SET(k, v) do { s->fpr[(k)].m = (v); s->fpr[(k)].se = 0xffff; } while (0)
    if (op == 0x77) {                                           /* emms: the x87 stack is empty again */
        for (int k = 0; k < 8; k++) s->fptag[k] = 1;
        return 0;
    }
    s->fptop = 0;                                               /* any other MMX instruction: TOP = 0, every tag valid */
    for (int k = 0; k < 8; k++) s->fptag[k] = 0;
    switch (op) {
    case 0x6E: MM_SET(d, q ? a : (uint64_t)(uint32_t)a); return 0;                       /* movd/movq mm, r/m */
    case 0x7E: { uint64_t v = s->fpr[d].m; return q ? v : (uint64_t)(uint32_t)v; }     /* movd/movq r/m, mm */
    case 0x6F: MM_SET(d, m3 ? s->fpr[r].m : a); return 0;                                /* movq mm, mm/m64 */
    case 0x7F: if (m3) MM_SET(r, s->fpr[d].m); return s->fpr[d].m;                       /* movq mm/m64, mm */
    case 0x71: case 0x72: case 0x73: {                                                   /* shift by imm8: dest = ModRM.rm, /2 srl /4 sra /6 sll */
        int bits = op == 0x71 ? 16 : op == 0x72 ? 32 : 64, kind = d == 2 ? 0 : d == 4 ? 1 : 2;
        MM_SET(r, mm_shift(kind, bits, s->fpr[r].m, a & 0xff));
        return 0;
    }
    default: MM_SET(d, mm_op(op, s->fpr[d].m, m3 ? s->fpr[r].m : a)); return 0;
    }
#undef MM_SET
}
