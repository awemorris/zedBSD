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
	movl	4(%esp), %ecx
	xorl	%edx, %edx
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
	.size __zed_sigsetjmp_v2, .-__zed_sigsetjmp_v2

/*
 * void __zed_jmp_restore(void *state, int value)
 *
 * Restores the recorded state and returns value from the matching setjmp.
 * The caller has already forced a zero value to one.
 */
	.balign 16
	.global __zed_jmp_restore
	.hidden __zed_jmp_restore
	.type __zed_jmp_restore, @function
__zed_jmp_restore:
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
	movl	4(%esp), %ecx
	movl	0(%ecx), %ebp
	movl	8(%ecx), %esp
	jmp	*4(%ecx)
	.size __zed_compat_jmp_restore, .-__zed_compat_jmp_restore

	.section .note.GNU-stack,"",@progbits
