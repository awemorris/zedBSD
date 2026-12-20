/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for 64-bit PowerPC (ELFv2 ABI, big endian, no AltiVec).
 *
 * setjmp, _setjmp and sigsetjmp record what the calling convention makes
 * the callee's responsibility: r14 to r31, f14 to f31, the stack pointer
 * the caller has, the return address (the link register) and the condition
 * register fields cr2 to cr4.  r13 is the thread pointer and the jump does
 * not change it.
 *
 * r2 (the table of contents pointer) is not recorded.  In a dynamic
 * program the caller restores its own r2 after every call from the slot
 * the call stub saved on the stack, and a longjmp returns to the same
 * place, so the caller's r2 is back by itself; a static program has one
 * table of contents.  This differs from the system call routines, which
 * never read the table of contents and have one entry.
 *
 * The buffer is an array of 8-byte slots; the C side sizes it (64 words,
 * then the mask flag at byte 512).  Slot 0 holds r1, 1 the link register,
 * 2 the condition register, 3 to 20 r14 to r31 (byte 24 + 8 * (n - 14)),
 * and 21 to 38 f14 to f31 (byte 168 + 8 * (n - 14)).  Slots 39 to 63 are
 * free for the vector state a later processor setting adds.
 */

	.abiversion 2
	.text

/*
 * int setjmp(jmp_buf environment), symbol __zed_setjmp_v2
 * int _setjmp(jmp_buf environment), the same symbol
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 *
 * The global entry sets the table of contents of this library up for the
 * C function the routine ends in, which a call through the procedure
 * linkage table enters with the caller's table of contents.
 */
	.balign 4
	.global __zed_setjmp_v2
	.type __zed_setjmp_v2, @function
__zed_setjmp_v2:
0:	addis	%r2, %r12, (.TOC.-0b)@ha
	addi	%r2, %r2, (.TOC.-0b)@l
	.localentry __zed_setjmp_v2, .-__zed_setjmp_v2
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
0:	addis	%r2, %r12, (.TOC.-0b)@ha
	addi	%r2, %r2, (.TOC.-0b)@l
	.localentry __zed_sigsetjmp_v2, .-__zed_sigsetjmp_v2
.Lsave_registers:
	/* The stack pointer, the return address and the condition register. */
	std	%r1, 0(%r3)
	mflr	%r0
	std	%r0, 8(%r3)
	mfcr	%r0
	std	%r0, 16(%r3)

	/* The callee-saved general registers. */
	std	%r14, 24(%r3)
	std	%r15, 32(%r3)
	std	%r16, 40(%r3)
	std	%r17, 48(%r3)
	std	%r18, 56(%r3)
	std	%r19, 64(%r3)
	std	%r20, 72(%r3)
	std	%r21, 80(%r3)
	std	%r22, 88(%r3)
	std	%r23, 96(%r3)
	std	%r24, 104(%r3)
	std	%r25, 112(%r3)
	std	%r26, 120(%r3)
	std	%r27, 128(%r3)
	std	%r28, 136(%r3)
	std	%r29, 144(%r3)
	std	%r30, 152(%r3)
	std	%r31, 160(%r3)

	/* The callee-saved floating-point registers. */
	stfd	%f14, 168(%r3)
	stfd	%f15, 176(%r3)
	stfd	%f16, 184(%r3)
	stfd	%f17, 192(%r3)
	stfd	%f18, 200(%r3)
	stfd	%f19, 208(%r3)
	stfd	%f20, 216(%r3)
	stfd	%f21, 224(%r3)
	stfd	%f22, 232(%r3)
	stfd	%f23, 240(%r3)
	stfd	%f24, 248(%r3)
	stfd	%f25, 256(%r3)
	stfd	%f26, 264(%r3)
	stfd	%f27, 272(%r3)
	stfd	%f28, 280(%r3)
	stfd	%f29, 288(%r3)
	stfd	%f30, 296(%r3)
	stfd	%f31, 304(%r3)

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
 * The caller has already forced a zero value to one.  It never reads the
 * table of contents, so it has one entry.
 */
	.balign 4
	.global __zed_jmp_restore
	.hidden __zed_jmp_restore
	.type __zed_jmp_restore, @function
__zed_jmp_restore:
	/* The return address and the condition register fields cr2 to cr4. */
	ld	%r0, 8(%r3)
	mtlr	%r0
	ld	%r0, 16(%r3)
	mtcrf	0x38, %r0

	/* The callee-saved general registers. */
	ld	%r14, 24(%r3)
	ld	%r15, 32(%r3)
	ld	%r16, 40(%r3)
	ld	%r17, 48(%r3)
	ld	%r18, 56(%r3)
	ld	%r19, 64(%r3)
	ld	%r20, 72(%r3)
	ld	%r21, 80(%r3)
	ld	%r22, 88(%r3)
	ld	%r23, 96(%r3)
	ld	%r24, 104(%r3)
	ld	%r25, 112(%r3)
	ld	%r26, 120(%r3)
	ld	%r27, 128(%r3)
	ld	%r28, 136(%r3)
	ld	%r29, 144(%r3)
	ld	%r30, 152(%r3)
	ld	%r31, 160(%r3)

	/* The callee-saved floating-point registers. */
	lfd	%f14, 168(%r3)
	lfd	%f15, 176(%r3)
	lfd	%f16, 184(%r3)
	lfd	%f17, 192(%r3)
	lfd	%f18, 200(%r3)
	lfd	%f19, 208(%r3)
	lfd	%f20, 216(%r3)
	lfd	%f21, 224(%r3)
	lfd	%f22, 232(%r3)
	lfd	%f23, 240(%r3)
	lfd	%f24, 248(%r3)
	lfd	%f25, 256(%r3)
	lfd	%f26, 264(%r3)
	lfd	%f27, 272(%r3)
	lfd	%f28, 280(%r3)
	lfd	%f29, 288(%r3)
	lfd	%f30, 296(%r3)
	lfd	%f31, 304(%r3)

	/* Returns value from setjmp on the recorded stack. */
	ld	%r1, 0(%r3)
	mr	%r3, %r4
	blr
	.size __zed_jmp_restore, .-__zed_jmp_restore

	.section .note.GNU-stack,"",@progbits
