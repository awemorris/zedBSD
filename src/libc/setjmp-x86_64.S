/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for x86-64.
 *
 * setjmp, _setjmp and sigsetjmp record what the System V calling
 * convention makes the callee's responsibility: rbx, rbp and r12 to r15,
 * the stack pointer the caller will have after the return, and the return
 * address.  The floating-point environment is left untouched so that a
 * jump preserves the caller's rounding direction and exception flags.
 *
 * The buffer is an array of 8-byte slots; the C side sizes it.  Slots 0 to
 * 5 hold rbx, rbp and r12 to r15, 6 the stack pointer, 7 the return
 * address, and 8 and 9 are reserved for layout compatibility.
 */

	.text

/*
 * int setjmp(jmp_buf environment), symbol __zed_setjmp_v2
 * int _setjmp(jmp_buf environment), the same symbol
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 */
	.balign 16
	.global __zed_setjmp_v2
	.type __zed_setjmp_v2, @function
__zed_setjmp_v2:
	xorl	%esi, %esi
	jmp	.Lsave_registers
	.size __zed_setjmp_v2, .-__zed_setjmp_v2

/*
 * int sigsetjmp(sigjmp_buf environment, int save), symbol
 * __zed_sigsetjmp_v2
 *
 * Records the caller's resumable state, and the signal mask when save is
 * not 0, and returns 0.  A later siglongjmp returns its value from here.
 */
	.balign 16
	.global __zed_sigsetjmp_v2
	.type __zed_sigsetjmp_v2, @function
__zed_sigsetjmp_v2:
.Lsave_registers:
	/* The callee-saved general registers. */
	movq	%rbx, 0(%rdi)
	movq	%rbp, 8(%rdi)
	movq	%r12, 16(%rdi)
	movq	%r13, 24(%rdi)
	movq	%r14, 32(%rdi)
	movq	%r15, 40(%rdi)

	/* The stack pointer after the return, and the return address. */
	leaq	8(%rsp), %rdx
	movq	%rdx, 48(%rdi)
	movq	(%rsp), %rdx
	movq	%rdx, 56(%rdi)

	/*
	 * The mask flag is written in C.  The return address is still on
	 * the stack, so its 0 goes straight back to the caller.
	 */
	jmp	__zed_sigsetjmp_save
	.size __zed_sigsetjmp_v2, .-__zed_sigsetjmp_v2

/*
 * void __zed_jmp_restore(void *state, int value)
 *
 * Restores the recorded state and returns value from the matching setjmp.
 * The caller has already forced a zero value to one.
 *
 * The floating-point environment (MXCSR and x87 control/status) is left
 * unchanged across the jump.
 */
	.balign 16
	.global __zed_jmp_restore
	.hidden __zed_jmp_restore
	.type __zed_jmp_restore, @function
__zed_jmp_restore:
	/* The callee-saved general registers. */
	movq	0(%rdi), %rbx
	movq	8(%rdi), %rbp
	movq	16(%rdi), %r12
	movq	24(%rdi), %r13
	movq	32(%rdi), %r14
	movq	40(%rdi), %r15

	/* Returns value from setjmp on the recorded stack. */
	movl	%esi, %eax
	movq	48(%rdi), %rsp
	jmpq	*56(%rdi)
	.size __zed_jmp_restore, .-__zed_jmp_restore

/*
 * void __zed_compat_jmp_restore(void *context)
 *
 * Resumes a point recorded by __builtin_setjmp, as the older setjmp macro
 * did: slot 0 holds the frame pointer, 1 the resume address and 2 the
 * stack pointer.  The function that recorded it keeps every other
 * callee-saved register in its own frame, and its resume code reads the
 * result from the buffer, so nothing else is passed.
 */
	.balign 16
	.global __zed_compat_jmp_restore
	.hidden __zed_compat_jmp_restore
	.type __zed_compat_jmp_restore, @function
__zed_compat_jmp_restore:
	movq	0(%rdi), %rbp
	movq	8(%rdi), %rax
	movq	16(%rdi), %rsp
	jmp	*%rax
	.size __zed_compat_jmp_restore, .-__zed_compat_jmp_restore

	.section .note.GNU-stack,"",@progbits
