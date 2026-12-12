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
 * Stores the callee-saved state into the buffer r0 points at, in the
 * slot order above.  Every entry that records a resumable point uses it.
 */
	.macro save_registers
	mov	ip, r0
	stmia	ip!, {r4-r11}
	str	sp, [ip], #4
	str	lr, [ip], #4
	vstmia	ip, {d8-d15}
	.endm

/*
 * int setjmp(jmp_buf environment), symbol __zed_setjmp_v2
 * int _setjmp(jmp_buf environment), the same symbol
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 */
	.balign 4
	.global __zed_setjmp_v2
	.type __zed_setjmp_v2, %function
__zed_setjmp_v2:
	mov	r1, #0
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
	.type __zed_sigsetjmp_v2, %function
__zed_sigsetjmp_v2:
.Lsave_registers:
	save_registers

	/*
	 * The mask flag is written in C.  The link register still holds the
	 * caller's return address, so its 0 goes straight back to the caller.
	 */
	b	__zed_sigsetjmp_save
	.size __zed_sigsetjmp_v2, .-__zed_sigsetjmp_v2

/*
 * int __zed_setjmp(void *context)
 *
 * Records the caller's resumable state and returns 0.  This is the entry
 * of the older jmp_buf layout, whose setjmp macro programs built before
 * still inline; the register slots are the same as in the new buffer.
 */
	.balign 4
	.global __zed_setjmp
	.type __zed_setjmp, %function
__zed_setjmp:
	save_registers
	mov	r0, #0
	bx	lr
	.size __zed_setjmp, .-__zed_setjmp

/*
 * void __zed_jmp_restore(void *state, int value)
 *
 * Restores the recorded state and returns value from the matching
 * setjmp.  The caller has already forced a zero value to one.
 */
	.balign 4
	.global __zed_jmp_restore
	.hidden __zed_jmp_restore
	.type __zed_jmp_restore, %function
__zed_jmp_restore:
	mov	ip, r0
	ldmia	ip!, {r4-r11}
	ldr	sp, [ip], #4
	ldr	lr, [ip], #4
	vldmia	ip, {d8-d15}
	mov	r0, r1
	bx	lr
	.size __zed_jmp_restore, .-__zed_jmp_restore

	.section .note.GNU-stack,"",%progbits
