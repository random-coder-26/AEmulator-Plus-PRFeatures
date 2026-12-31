// aemu32: entry, raw syscalls and the jump into the guest (the ARM32 counterpart of guest64/<tag>/start.S)
	.syntax unified
	.arm
	.text
	.globl _start
	.type _start,%function
_start:
	mov fp, #0
	mov lr, #0
	mov r0, sp
	bic sp, sp, #7
	bl aemu_main
	udf #1

// long sc(long nr, long a, long b, long c, long d, long e, long f)
	.globl sc
	.type sc,%function
sc:
	push {r4, r5, r7, lr}
	mov r7, r0
	mov r0, r1
	mov r1, r2
	mov r2, r3
	ldr r3, [sp, #16]
	ldr r4, [sp, #20]
	ldr r5, [sp, #24]
	svc #0
	pop {r4, r5, r7, pc}

// void enter_guest(void *entry, void *sp): r0 = 0 (no atexit handler); bx keeps a Thumb entry point working
	.globl enter_guest
	.type enter_guest,%function
enter_guest:
	mov ip, r0
	mov sp, r1
	mov r0, #0
	mov r1, #0
	mov r2, #0
	mov r3, #0
	mov fp, #0
	mov lr, #0
	bx ip

// void on_stack(int sig, void *info, void *uc, long idx, void *top, void (*fn)(int, void *, void *, long))
// Calls fn(sig, info, uc, idx) with sp = top (8-aligned) and comes back to the caller's stack. r0-r3 pass through.
	.globl on_stack
	.type on_stack,%function
on_stack:
	push {fp, lr}
	mov fp, sp
	ldr ip, [sp, #8]
	ldr lr, [sp, #12]
	mov sp, ip
	blx lr
	mov sp, fp
	pop {fp, pc}
	.section .note.GNU-stack,"",%progbits
