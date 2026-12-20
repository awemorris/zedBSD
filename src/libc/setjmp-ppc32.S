/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for 32-bit PowerPC (System V ABI, big endian, hard float).
 *
 * setjmp, _setjmp and sigsetjmp record what the calling convention makes
 * the callee's responsibility: r14 to r31, f14 to f31, the stack pointer
 * the caller has, the return address (the link register) and the condition
 * register fields cr2 to cr4.  r2 and r13 belong to the thread and the
 * small data area, and the jump does not change them.
 *
 * The buffer is an array of 4-byte slots; the C side sizes it (64 words,
 * then the mask flag at byte 256 and the mask at byte 264, which this file
 * does not touch).  Slot 0 holds r1, 1 the link register, 2 the condition
 * register, 3 to 20 r14 to r31 (byte 12 + 4 * (n - 14)), and 22 to 57 f14
 * to f31 (byte 88 + 8 * (n - 14)).
 */

	.text

/*
 * int setjmp(jmp_buf environment), symbol __zed_setjmp_v2
 * int _setjmp(jmp_buf environment), the same symbol
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 */
	.balign 4
	.global __zed_setjmp_v2
	.type __zed_setjmp_v2, @function
__zed_setjmp_v2:
	li	%r4, 0
	b	.Lsave_registers
	.size __zed_setjmp_v2, .-__zed_setjmp_v2

/*
 * int sigsetjmp(sigjmp_buf environment, int save), symbol
 * __zed_sigsetjmp_v2
 *
 * Records the caller's resumable state, and the signal mask when save is
 * not 0, and returns 0.  A later siglongjmp returns its value from here.
 */
	.balign 4
	.global __zed_sigsetjmp_v2
	.type __zed_sigsetjmp_v2, @function
__zed_sigsetjmp_v2:
.Lsave_registers:
	/* The stack pointer, the return address and the condition register. */
	stw	%r1, 0(%r3)
	mflr	%r0
	stw	%r0, 4(%r3)
	mfcr	%r0
	stw	%r0, 8(%r3)

	/* The callee-saved general registers. */
	stw	%r14, 12(%r3)
	stw	%r15, 16(%r3)
	stw	%r16, 20(%r3)
	stw	%r17, 24(%r3)
	stw	%r18, 28(%r3)
	stw	%r19, 32(%r3)
	stw	%r20, 36(%r3)
	stw	%r21, 40(%r3)
	stw	%r22, 44(%r3)
	stw	%r23, 48(%r3)
	stw	%r24, 52(%r3)
	stw	%r25, 56(%r3)
	stw	%r26, 60(%r3)
	stw	%r27, 64(%r3)
	stw	%r28, 68(%r3)
	stw	%r29, 72(%r3)
	stw	%r30, 76(%r3)
	stw	%r31, 80(%r3)

	/* The callee-saved floating-point registers. */
	stfd	%f14, 88(%r3)
	stfd	%f15, 96(%r3)
	stfd	%f16, 104(%r3)
	stfd	%f17, 112(%r3)
	stfd	%f18, 120(%r3)
	stfd	%f19, 128(%r3)
	stfd	%f20, 136(%r3)
	stfd	%f21, 144(%r3)
	stfd	%f22, 152(%r3)
	stfd	%f23, 160(%r3)
	stfd	%f24, 168(%r3)
	stfd	%f25, 176(%r3)
	stfd	%f26, 184(%r3)
	stfd	%f27, 192(%r3)
	stfd	%f28, 200(%r3)
	stfd	%f29, 208(%r3)
	stfd	%f30, 216(%r3)
	stfd	%f31, 224(%r3)

	/*
	 * Records the mask flag in C and returns its 0.  The link register
	 * still holds the caller's return address, so the C function returns
	 * to the caller.
	 */
	b	__zed_sigsetjmp_save
	.size __zed_sigsetjmp_v2, .-__zed_sigsetjmp_v2

/*
 * void __zed_jmp_restore(void *state, int value)
 *
 * Restores the recorded state and returns value from the matching setjmp.
 * The caller has already forced a zero value to one.
 */
	.balign 4
	.global __zed_jmp_restore
	.hidden __zed_jmp_restore
	.type __zed_jmp_restore, @function
__zed_jmp_restore:
	/* The return address and the condition register fields cr2 to cr4. */
	lwz	%r0, 4(%r3)
	mtlr	%r0
	lwz	%r0, 8(%r3)
	mtcrf	0x38, %r0

	/* The callee-saved general registers. */
	lwz	%r14, 12(%r3)
	lwz	%r15, 16(%r3)
	lwz	%r16, 20(%r3)
	lwz	%r17, 24(%r3)
	lwz	%r18, 28(%r3)
	lwz	%r19, 32(%r3)
	lwz	%r20, 36(%r3)
	lwz	%r21, 40(%r3)
	lwz	%r22, 44(%r3)
	lwz	%r23, 48(%r3)
	lwz	%r24, 52(%r3)
	lwz	%r25, 56(%r3)
	lwz	%r26, 60(%r3)
	lwz	%r27, 64(%r3)
	lwz	%r28, 68(%r3)
	lwz	%r29, 72(%r3)
	lwz	%r30, 76(%r3)
	lwz	%r31, 80(%r3)

	/* The callee-saved floating-point registers. */
	lfd	%f14, 88(%r3)
	lfd	%f15, 96(%r3)
	lfd	%f16, 104(%r3)
	lfd	%f17, 112(%r3)
	lfd	%f18, 120(%r3)
	lfd	%f19, 128(%r3)
	lfd	%f20, 136(%r3)
	lfd	%f21, 144(%r3)
	lfd	%f22, 152(%r3)
	lfd	%f23, 160(%r3)
	lfd	%f24, 168(%r3)
	lfd	%f25, 176(%r3)
	lfd	%f26, 184(%r3)
	lfd	%f27, 192(%r3)
	lfd	%f28, 200(%r3)
	lfd	%f29, 208(%r3)
	lfd	%f30, 216(%r3)
	lfd	%f31, 224(%r3)

	/* Returns value from setjmp on the recorded stack. */
	lwz	%r1, 0(%r3)
	mr	%r3, %r4
	blr
	.size __zed_jmp_restore, .-__zed_jmp_restore

	.section .note.GNU-stack,"",@progbits
