/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for 32-bit x86.
 *
 * setjmp, _setjmp and sigsetjmp record what the i386 System V calling
 * convention makes the callee's responsibility: ebx, esi, edi and ebp,
 * the stack pointer the caller will have after the return, and the return
 * address.  No floating-point state is recorded: these targets build for
 * processors that may have no floating-point unit, where touching the x87
 * control word would trap.
 *
 * The buffer is an array of 4-byte slots; the C side sizes it.  Slots 0 to
 * 3 hold ebx, esi, edi and ebp, 4 the stack pointer and 5 the return
 * address.
 */

	.text

/*
 * int setjmp(jmp_buf environment)
 * int _setjmp(jmp_buf environment)
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 */
	.balign 16
	.global setjmp
	.type setjmp, @function
	.global _setjmp
	.type _setjmp, @function
setjmp:
_setjmp:
	movl	4(%esp), %ecx
	xorl	%edx, %edx
	jmp	.Lsave_registers
	.size setjmp, .-setjmp
	.size _setjmp, .-_setjmp

/*
 * int sigsetjmp(sigjmp_buf environment, int save)
 *
 * Records the caller's resumable state, and the signal mask when save is
 * not 0, and returns 0.  A later siglongjmp returns its value from here.
 */
	.balign 16
	.global sigsetjmp
	.type sigsetjmp, @function
sigsetjmp:
	movl	4(%esp), %ecx
	movl	8(%esp), %edx
.Lsave_registers:
	/* The callee-saved general registers. */
	movl	%ebx, 0(%ecx)
	movl	%esi, 4(%ecx)
	movl	%edi, 8(%ecx)
	movl	%ebp, 12(%ecx)

	/* The stack pointer after the return, and the return address. */
	leal	4(%esp), %eax
	movl	%eax, 16(%ecx)
	movl	(%esp), %eax
	movl	%eax, 20(%ecx)

	/*
	 * Records the mask flag in C, with the stack aligned to 16 bytes at
	 * the call, and returns its 0.
	 */
	subl	$4, %esp
	pushl	%edx
	pushl	%ecx
	call	__zed_sigsetjmp_save
	addl	$12, %esp
	ret
	.size sigsetjmp, .-sigsetjmp

/*
 * void __zed_longjmp(long *state, int value)
 *
 * Restores the recorded state and returns value from the matching setjmp.
 * The caller has already forced a zero value to one.
 */
	.balign 16
	.global __zed_longjmp
	.type __zed_longjmp, @function
__zed_longjmp:
	movl	4(%esp), %ecx
	movl	8(%esp), %eax

	/* The callee-saved general registers. */
	movl	0(%ecx), %ebx
	movl	4(%ecx), %esi
	movl	8(%ecx), %edi
	movl	12(%ecx), %ebp

	/* Returns value from setjmp on the recorded stack. */
	movl	16(%ecx), %esp
	jmp	*20(%ecx)
	.size __zed_longjmp, .-__zed_longjmp

	.section .note.GNU-stack,"",@progbits
