/* Minimal user-mode runner: loads a static ELF (x86 or x86-64), runs it on x86jit, services a few Linux syscalls. */
#define _GNU_SOURCE
#include "../x86jit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

static uint64_t brk_cur, brk_base;
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    int mo = getenv("MO") ? atoi(getenv("MO")) : 1, par = getenv("PARALLEL") ? atoi(getenv("PARALLEL")) : 0;
    int fd = open(argv[1], O_RDONLY); struct stat sb; fstat(fd, &sb);
    uint8_t *img = mmap(NULL, sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    Elf64_Ehdr *eh = (Elf64_Ehdr *)img;
    int m64 = eh->e_ident[EI_CLASS] == ELFCLASS64;
    uint64_t entry, hi = 0;
    if (m64) {
        entry = eh->e_entry;
        for (int i = 0; i < eh->e_phnum; i++) {
            Elf64_Phdr *p = (Elf64_Phdr *)(img + eh->e_phoff) + i;
            if (p->p_type != PT_LOAD) continue;
            uint64_t a = p->p_vaddr & ~0xfffull, e = (p->p_vaddr + p->p_memsz + 0xfff) & ~0xfffull;
            mmap((void *)a, e - a, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            memcpy((void *)p->p_vaddr, img + p->p_offset, p->p_filesz);
            if (e > hi) hi = e;
        }
    } else {
        Elf32_Ehdr *e32 = (Elf32_Ehdr *)img; entry = e32->e_entry;
        for (int i = 0; i < e32->e_phnum; i++) {
            Elf32_Phdr *p = (Elf32_Phdr *)(img + e32->e_phoff) + i;
            if (p->p_type != PT_LOAD) continue;
            uint64_t a = p->p_vaddr & ~0xfffull, e = (p->p_vaddr + p->p_memsz + 0xfff) & ~0xfffull;
            mmap((void *)a, e - a, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            memcpy((void *)(uintptr_t)p->p_vaddr, img + p->p_offset, p->p_filesz);
            if (e > hi) hi = e;
        }
    }
    brk_base = brk_cur = hi;
    uint8_t *stk = mmap((void *)0x70000000, 0x100000, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    XJit *j = x86jit_new(32 << 20, m64);
    x86jit_set_mo(j, mo); x86jit_set_parallel(j, par);
    if (getenv("FAST_FLAGS")) x86jit_set_precise_flags(j, 0);
    X86State s; memset(&s, 0, sizeof s);
    x86_set_eflags(&s, 0x202);
    s.r[4] = (uint64_t)(uintptr_t)stk + 0x100000 - 64;
    s.rip = entry;
    uint64_t steps = 0, unsup = 0;
    for (;;) {
        int r = x86jit_run(j, &s);
        steps++;
        if (r == X86_EXIT_SYSCALL || r == X86_EXIT_INT80) {
            uint64_t nr = s.r[0], a1, a2, a3, ret = 0;
            int ex = 0;
            if (r == X86_EXIT_SYSCALL) { a1 = s.r[7]; a2 = s.r[6]; a3 = s.r[2]; if (nr == 1) ret = write(a1, (void *)a2, a3); else if (nr == 60 || nr == 231) ex = 1; else if (nr == 12) { if (a1 > brk_cur) { mmap((void *)brk_cur, a1 - brk_cur, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0); brk_cur = a1; } ret = brk_cur; } else ret = -38; }
            else { a1 = s.r[3] & 0xffffffff; a2 = s.r[1] & 0xffffffff; a3 = s.r[2] & 0xffffffff; if (nr == 4) ret = write(a1, (void *)(uintptr_t)a2, a3); else if (nr == 1 || nr == 252) ex = 1; else if (nr == 45) { if (a1 > brk_cur) { mmap((void *)brk_cur, a1 - brk_cur, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0); brk_cur = a1; } ret = brk_cur; } else ret = (uint64_t)-38; }
            if (ex) { X86Stats st; x86jit_stats(j, &st); if (getenv("STATS")) fprintf(stderr, "[blocks %llu insns %llu lookups %llu steps %llu unsup %llu]\n", (unsigned long long)st.blocks, (unsigned long long)st.insns, (unsigned long long)st.lookups, (unsigned long long)steps, (unsigned long long)unsup); fflush(stdout); return (int)a1; }
            s.r[0] = m64 ? ret : (ret & 0xffffffff);
            continue;
        }
        fprintf(stderr, "exit reason %d at rip %llx\n", r, (unsigned long long)s.rip);
        return 99;
    }
}
