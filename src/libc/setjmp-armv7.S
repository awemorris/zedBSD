/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for 32-bit ARM.
 *
 * setjmp, _setjmp and sigsetjmp record exactly what the calling
 * convention makes the callee's responsibility: r4 to r11, the stack
 * pointer, the link register and, with the floating-point unit's calling
 * convention, d8 to d15.  The value of a later jump comes back in r0, so
 * the caller never reads the buffer again.
 *
 * The buffer is an array of 4-byte slots; the C side sizes it.  Slots 0
 * to 7 hold r4 to r11, 8 the stack pointer, 9 the link register and 10 to
 * 25 d8 to d15, two slots each.
 */

	.syntax unified
	.arm
	.fpu	neon-vfpv3
	.text

/*
 * int setjmp(jmp_buf environment)
 * int _setjmp(jmp_buf environment)
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 */
	.balign 4
	.global setjmp
	.type setjmp, %function
	.global _setjmp
	.type _setjmp, %function
setjmp:
_setjmp:
	mov	r1, #0
	b	.Lsave_registers
	.size setjmp, .-setjmp
	.size _setjmp, .-_setjmp

/*
 * int sigsetjmp(sigjmp_buf environment, int save)
 *
 * Records the caller's resumable state, and the signal mask when save is
 * not 0, and returns 0.  A later siglongjmp returns its value from here.
 */
	.balign 4
	.global sigsetjmp
	.type sigsetjmp, %function
sigsetjmp:
.Lsave_registers:
	mov	ip, r0
	stmia	ip!, {r4-r11}
	str	sp, [ip], #4
	str	lr, [ip], #4
	vstmia	ip, {d8-d15}

	/*
	 * The mask flag is written in C.  The link register still holds the
	 * caller's return address, so its 0 goes straight back to the caller.
	 */
	b	__zed_sigsetjmp_save
	.size sigsetjmp, .-sigsetjmp

/*
 * void __zed_longjmp(long *state, int value)
 *
 * Restores the recorded state and returns value from the matching
 * setjmp.  The caller has already forced a zero value to one.
 */
	.balign 4
	.global __zed_longjmp
	.type __zed_longjmp, %function
__zed_longjmp:
	mov	ip, r0
	ldmia	ip!, {r4-r11}
	ldr	sp, [ip], #4
	ldr	lr, [ip], #4
	vldmia	ip, {d8-d15}
	mov	r0, r1
	bx	lr
	.size __zed_longjmp, .-__zed_longjmp

	.section .note.GNU-stack,"",%progbits
