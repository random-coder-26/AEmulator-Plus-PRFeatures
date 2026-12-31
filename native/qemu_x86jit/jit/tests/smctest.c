#define _GNU_SOURCE
#include "../x86jit.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/mman.h>
#define CODE 0x10000000ull
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)
static X86State s; static XJit *j;
static void *killer(void *a) { usleep(150000); s.irq = 1; return 0; }
int main(void) {
    uint8_t *code = mmap((void *)CODE, 0x10000, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    for (int mode = 0; mode < 2; mode++) {
        j = x86jit_new(8 << 20, mode);
        int m64 = mode;
        /* main: call f; add ebx, eax; dec ecx; jnz main; int3        f (at +0x100): mov eax, 1; ret */
        uint8_t main_[] = { 0xE8, 0xFB, 0x00, 0x00, 0x00, 0x01, 0xC3, 0x49 - 0x49 + 0xFF, 0xC9, 0x75, 0xF5, 0xCC };   /* call +0xFB; add ebx,eax; dec ecx; jnz -12; int3 */
        memset(code, 0x90, 0x1000);
        memcpy(code, main_, sizeof main_);
        uint8_t f[] = { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 };
        memcpy(code + 0x100, f, sizeof f);
        memset(&s, 0, sizeof s); x86_set_eflags(&s, 2);
        s.r[4] = 0x20000000 + 0x8000; mmap((void *)0x20000000, 0x10000, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        s.r[1] = 10; s.rip = CODE;
        int r = x86jit_run(j, &s);
        CHECK(r == X86_EXIT_BKPT, "mode%d run1 reason %d", m64 ? 64 : 32, r);
        CHECK((uint32_t)s.r[3] == 10, "mode%d run1 ebx %llu expected 10", m64 ? 64 : 32, (unsigned long long)s.r[3]);
        /* patch f in place (as a JIT or loader would) and invalidate */
        code[0x101] = 2; x86jit_invalidate(j, CODE + 0x100, CODE + 0x106);
        s.r[1] = 10; s.r[3] = 0; s.rip = CODE; s.r[4] = 0x20000000 + 0x8000;
        r = x86jit_run(j, &s);
        CHECK(r == X86_EXIT_BKPT && (uint32_t)s.r[3] == 20, "mode%d after invalidate: ebx %llu expected 20 (reason %d)", m64 ? 64 : 32, (unsigned long long)s.r[3], r);
        /* patch the loop block itself too: inc ebx instead of add ebx,eax   (add ebx,eax = 01 C3 -> 90 43 : nop; inc ebx)  -- 32-bit only encoding */
        if (!m64) {
            code[5] = 0x90; code[6] = 0x43; x86jit_invalidate(j, CODE, CODE + 12);
            s.r[1] = 10; s.r[3] = 0; s.rip = CODE; s.r[4] = 0x20000000 + 0x8000;
            r = x86jit_run(j, &s);
            CHECK(r == X86_EXIT_BKPT && (uint32_t)s.r[3] == 10, "mode0 patched loop: ebx %llu expected 10", (unsigned long long)s.r[3]);
        }
        /* asynchronous interrupt out of a tight loop: jmp $ */
        code[0x200] = 0xEB; code[0x201] = 0xFE;
        memset(&s, 0, sizeof s); x86_set_eflags(&s, 2); s.rip = CODE + 0x200; s.r[4] = 0x20000000 + 0x8000;
        pthread_t th; pthread_create(&th, NULL, killer, NULL);
        r = x86jit_run(j, &s);
        CHECK(r == X86_EXIT_IRQ && s.rip == CODE + 0x200, "mode%d irq: reason %d rip %llx", m64 ? 64 : 32, r, (unsigned long long)s.rip);
        pthread_join(th, NULL);
        /* mutual self-loop across two blocks, then interrupt */
        uint8_t loop2[] = { 0x31, 0xC0, 0xEB, 0x00, 0xFF, 0xC0, 0x74, 0x02, 0xEB, 0xF8, 0x90 };   /* xor eax,eax; jmp +0; inc eax; jz +2 ; jmp back */
        memcpy(code + 0x300, loop2, sizeof loop2);
        memset(&s, 0, sizeof s); x86_set_eflags(&s, 2); s.rip = CODE + 0x300; s.r[4] = 0x20000000 + 0x8000;
        pthread_create(&th, NULL, killer, NULL);
        r = x86jit_run(j, &s);
        CHECK(r == X86_EXIT_IRQ, "mode%d irq2: reason %d", m64 ? 64 : 32, r);
        pthread_join(th, NULL);
        X86Stats st; x86jit_stats(j, &st);
        printf("mode%d ok so far (blocks %llu)\n", m64 ? 64 : 32, (unsigned long long)st.blocks);
        x86jit_free(j);
    }
    printf(fails ? "FAILURES: %d\n" : "smc/irq tests passed\n", fails);
    return fails != 0;
}
