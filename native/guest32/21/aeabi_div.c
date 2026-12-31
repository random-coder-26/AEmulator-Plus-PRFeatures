// Integer division for a program that links no compiler runtime: ARMv7-A cores before the Cortex-A15 class have no divide
// instruction, so the compiler calls these. Shift-and-subtract; nothing in the engine divides in a hot path (the hot paths
// divide by constants, which the compiler turns into multiplications).
typedef unsigned int u32; typedef unsigned long long u64; typedef int i32; typedef long long i64;

u32 aemu_udivmod32(u32 n, u32 d, u32 *rem) {
    u32 q = 0, r = 0;
    if (!d) { if (rem) *rem = n; return 0xffffffffu; }
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    if (rem) *rem = r;
    return q;
}
i32 aemu_sdivmod32(i32 n, i32 d, i32 *rem) {
    u32 un = n < 0 ? 0u - (u32)n : (u32)n, ud = d < 0 ? 0u - (u32)d : (u32)d, r;
    u32 q = aemu_udivmod32(un, ud, &r);
    if (rem) *rem = n < 0 ? (i32)(0u - r) : (i32)r;
    return (n < 0) != (d < 0) ? (i32)(0u - q) : (i32)q;
}
void aemu_udivmod64(u64 n, u64 d, u64 *q, u64 *rem) {
    u64 qq = 0, r = 0;
    if (!d) { *q = ~0ull; *rem = n; return; }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; qq |= 1ull << i; }
    }
    *q = qq; *rem = r;
}
void aemu_sdivmod64(i64 n, i64 d, i64 *q, i64 *rem) {
    u64 un = n < 0 ? 0ull - (u64)n : (u64)n, ud = d < 0 ? 0ull - (u64)d : (u64)d, uq, ur;
    aemu_udivmod64(un, ud, &uq, &ur);
    *q = (n < 0) != (d < 0) ? (i64)(0ull - uq) : (i64)uq;
    *rem = n < 0 ? (i64)(0ull - ur) : (i64)ur;
}

// AEABI entry points. Results: __aeabi_uidivmod / idivmod return {quotient, remainder} in r0, r1; the 64-bit ones in r0:r1, r2:r3.
__asm__(
    ".arm\n.text\n"
    ".globl __aeabi_uidivmod\n.type __aeabi_uidivmod,%function\n"
    "__aeabi_uidivmod:\n push {r4, lr}\n sub sp, sp, #8\n mov r2, sp\n bl aemu_udivmod32\n ldr r1, [sp]\n add sp, sp, #8\n pop {r4, pc}\n"
    ".globl __aeabi_uidiv\n.type __aeabi_uidiv,%function\n__aeabi_uidiv:\n b __aeabi_uidivmod\n"
    ".globl __aeabi_idivmod\n.type __aeabi_idivmod,%function\n"
    "__aeabi_idivmod:\n push {r4, lr}\n sub sp, sp, #8\n mov r2, sp\n bl aemu_sdivmod32\n ldr r1, [sp]\n add sp, sp, #8\n pop {r4, pc}\n"
    ".globl __aeabi_idiv\n.type __aeabi_idiv,%function\n__aeabi_idiv:\n b __aeabi_idivmod\n"
    ".globl __aeabi_uldivmod\n.type __aeabi_uldivmod,%function\n"
    "__aeabi_uldivmod:\n push {r4, r5, r6, lr}\n sub sp, sp, #24\n add r4, sp, #8\n add r5, sp, #16\n str r4, [sp]\n str r5, [sp, #4]\n"
    " bl aemu_udivmod64\n ldr r0, [sp, #8]\n ldr r1, [sp, #12]\n ldr r2, [sp, #16]\n ldr r3, [sp, #20]\n add sp, sp, #24\n pop {r4, r5, r6, pc}\n"
    ".globl __aeabi_ldivmod\n.type __aeabi_ldivmod,%function\n"
    "__aeabi_ldivmod:\n push {r4, r5, r6, lr}\n sub sp, sp, #24\n add r4, sp, #8\n add r5, sp, #16\n str r4, [sp]\n str r5, [sp, #4]\n"
    " bl aemu_sdivmod64\n ldr r0, [sp, #8]\n ldr r1, [sp, #12]\n ldr r2, [sp, #16]\n ldr r3, [sp, #20]\n add sp, sp, #24\n pop {r4, r5, r6, pc}\n"
    ".globl __aeabi_idiv0\n.type __aeabi_idiv0,%function\n__aeabi_idiv0:\n bx lr\n"
    ".globl __aeabi_ldiv0\n.type __aeabi_ldiv0,%function\n__aeabi_ldiv0:\n bx lr\n"
);
