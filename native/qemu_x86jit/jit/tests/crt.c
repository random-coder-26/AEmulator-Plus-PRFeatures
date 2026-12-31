void start_c(void);
#ifdef M64
__attribute__((naked, noreturn)) void _start(void) { __asm__ volatile("and $-16, %rsp\n call start_c\n"); }
#else
__attribute__((naked, noreturn)) void _start(void) { __asm__ volatile("and $-16, %esp\n call start_c\n"); }
#endif
