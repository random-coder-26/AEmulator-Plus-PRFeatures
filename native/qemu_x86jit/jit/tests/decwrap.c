#include "../x86dec.h"
int dec(const uint8_t *p, int n, uint64_t pc, int m64, int *out) {
    Insn i; int l = x86_decode(&i, p, n, pc, m64);
    out[0] = i.op; out[1] = i.fr; out[2] = i.fw; out[3] = i.fund; out[4] = i.ends; out[5] = i.osz;
    return l;
}
