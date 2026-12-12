/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps for 64-bit RISC-V.
 *
 * setjmp, _setjmp and sigsetjmp record what the calling convention makes
 * the callee's responsibility: s0 to s11, the return address, the stack
 * pointer and, with the double-precision floating-point ABI, fs0 to fs11.
 * The value of a later jump comes back in a0, so the caller never reads
 * the buffer again.
 *
 * The buffer is an array of 8-byte slots; the C side sizes it.  Slots 0 to
 * 11 hold s0 to s11, 12 the return address, 13 the stack pointer and 14 to
 * 25 fs0 to fs11.
 */

	.text

/*
 * Stores the callee-saved state into the buffer a0 points at, in the
 * slot order above.  Every entry that records a resumable point uses it.
 */
	.macro save_registers
	sd	s0, 0(a0)
	sd	s1, 8(a0)
	sd	s2, 16(a0)
	sd	s3, 24(a0)
	sd	s4, 32(a0)
	sd	s5, 40(a0)
	sd	s6, 48(a0)
	sd	s7, 56(a0)
	sd	s8, 64(a0)
	sd	s9, 72(a0)
	sd	s10, 80(a0)
	sd	s11, 88(a0)
	sd	ra, 96(a0)
	sd	sp, 104(a0)
#if defined(__riscv_flen) && __riscv_flen >= 64
	fsd	fs0, 112(a0)
	fsd	fs1, 120(a0)
	fsd	fs2, 128(a0)
	fsd	fs3, 136(a0)
	fsd	fs4, 144(a0)
	fsd	fs5, 152(a0)
	fsd	fs6, 160(a0)
	fsd	fs7, 168(a0)
	fsd	fs8, 176(a0)
	fsd	fs9, 184(a0)
	fsd	fs10, 192(a0)
	fsd	fs11, 200(a0)
#endif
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
	li	a1, 0
	j	.Lsave_registers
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
	 * The mask flag is written in C.  ra still holds the caller's return
	 * address, so its 0 goes straight back to the caller.
	 */
	tail	__zed_sigsetjmp_save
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
	li	a0, 0
	ret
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
	ld	s0, 0(a0)
	ld	s1, 8(a0)
	ld	s2, 16(a0)
	ld	s3, 24(a0)
	ld	s4, 32(a0)
	ld	s5, 40(a0)
	ld	s6, 48(a0)
	ld	s7, 56(a0)
	ld	s8, 64(a0)
	ld	s9, 72(a0)
	ld	s10, 80(a0)
	ld	s11, 88(a0)
	ld	ra, 96(a0)
	ld	sp, 104(a0)
#if defined(__riscv_flen) && __riscv_flen >= 64
	fld	fs0, 112(a0)
	fld	fs1, 120(a0)
	fld	fs2, 128(a0)
	fld	fs3, 136(a0)
	fld	fs4, 144(a0)
	fld	fs5, 152(a0)
	fld	fs6, 160(a0)
	fld	fs7, 168(a0)
	fld	fs8, 176(a0)
	fld	fs9, 184(a0)
	fld	fs10, 192(a0)
	fld	fs11, 200(a0)
#endif
	mv	a0, a1
	ret
	.size __zed_jmp_restore, .-__zed_jmp_restore

	.section .note.GNU-stack,"",%progbits
