/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for AArch64.
 *
 * setjmp, _setjmp and sigsetjmp record exactly what the procedure call
 * standard makes the callee's responsibility: x19 through x28, the frame
 * pointer, the link register, the stack pointer, and the low halves of v8
 * to v15.  The value of a later jump comes back in w0, so the caller never
 * reads the buffer again.
 *
 * The buffer is an array of 8-byte slots; the C side sizes it.  Slots 0 to
 * 9 hold x19 to x28, 10 the frame pointer, 11 the link register, 12 the
 * stack pointer and 13 to 20 d8 to d15.
 */

/*
 * The FP registers below are callee-saved state this code has to
 * preserve for its caller. The kernel compiles its C with
 * -mgeneral-regs-only so the compiler never emits FP of its own; this
 * states that the assembler may.
 */
	.arch armv8-a+fp+simd

	.text

/*
 * Stores the callee-saved state into the buffer x0 points at, in the
 * slot order above.  Every entry that records a resumable point uses it.
 */
	.macro save_registers
	stp x19, x20, [x0, #0]
	stp x21, x22, [x0, #16]
	stp x23, x24, [x0, #32]
	stp x25, x26, [x0, #48]
	stp x27, x28, [x0, #64]
	stp x29, x30, [x0, #80]
	mov x2, sp
	str x2, [x0, #96]
	stp d8, d9, [x0, #104]
	stp d10, d11, [x0, #120]
	stp d12, d13, [x0, #136]
	stp d14, d15, [x0, #152]
	.endm

/*
 * int setjmp(jmp_buf environment), symbol __zed_setjmp_v2
 * int _setjmp(jmp_buf environment), the same symbol
 *
 * Records the caller's resumable state without the signal mask and
 * returns 0.  A later longjmp returns its value from here.
 */
	.balign 16
	.global __zed_setjmp_v2
	.type __zed_setjmp_v2, %function
__zed_setjmp_v2:
	mov w1, #0
	b .Lsave_registers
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
	.type __zed_sigsetjmp_v2, %function
__zed_sigsetjmp_v2:
.Lsave_registers:
	save_registers

	/*
	 * The mask flag is written in C.  The link register still holds the
	 * caller's return address, so its 0 goes straight back to the caller.
	 */
	b __zed_sigsetjmp_save
	.size __zed_sigsetjmp_v2, .-__zed_sigsetjmp_v2

/*
 * int __zed_setjmp(void *context)
 *
 * Records the caller's resumable state and returns 0.  This is the entry
 * of the older jmp_buf layout, whose setjmp macro programs built before
 * still inline; the register slots are the same as in the new buffer.
 */
	.balign 16
	.global __zed_setjmp
	.type __zed_setjmp, %function
__zed_setjmp:
	save_registers
	mov w0, #0
	ret
	.size __zed_setjmp, .-__zed_setjmp

/*
 * void __zed_jmp_restore(void *state, int value)
 *
 * Restores the recorded state and returns value from the matching
 * setjmp.  The caller has already forced a zero value to one.
 */
	.balign 16
	.global __zed_jmp_restore
	.hidden __zed_jmp_restore
	.type __zed_jmp_restore, %function
__zed_jmp_restore:
	ldp x19, x20, [x0, #0]
	ldp x21, x22, [x0, #16]
	ldp x23, x24, [x0, #32]
	ldp x25, x26, [x0, #48]
	ldp x27, x28, [x0, #64]
	ldp x29, x30, [x0, #80]
	ldr x2, [x0, #96]
	ldp d8, d9, [x0, #104]
	ldp d10, d11, [x0, #120]
	ldp d12, d13, [x0, #136]
	ldp d14, d15, [x0, #152]
	mov sp, x2
	mov w0, w1
	ret
	.size __zed_jmp_restore, .-__zed_jmp_restore

	.section .note.GNU-stack,"",%progbits
