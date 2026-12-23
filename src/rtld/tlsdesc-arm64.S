/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the arm64 runtime-linker TLSDESC resolver.
 */

	.text
	.globl d_tlsdesc_resolver
	.hidden d_tlsdesc_resolver
	.type d_tlsdesc_resolver,%function
d_tlsdesc_resolver:
	/*
	 * A TLSDESC call may change x0, x30 and the flags only; x0 already
	 * holds the descriptor.  The C code keeps x19-x28 itself and uses no
	 * floating-point or vector register (rtld.h), so only the other
	 * general registers are saved.
	 */
	sub sp, sp, #160
	stp x1, x2, [sp, #0]
	stp x3, x4, [sp, #16]
	stp x5, x6, [sp, #32]
	stp x7, x8, [sp, #48]
	stp x9, x10, [sp, #64]
	stp x11, x12, [sp, #80]
	stp x13, x14, [sp, #96]
	stp x15, x16, [sp, #112]
	stp x17, x18, [sp, #128]
	stp x29, x30, [sp, #144]
	bl d_tlsdesc_resolve
	ldp x1, x2, [sp, #0]
	ldp x3, x4, [sp, #16]
	ldp x5, x6, [sp, #32]
	ldp x7, x8, [sp, #48]
	ldp x9, x10, [sp, #64]
	ldp x11, x12, [sp, #80]
	ldp x13, x14, [sp, #96]
	ldp x15, x16, [sp, #112]
	ldp x17, x18, [sp, #128]
	ldp x29, x30, [sp, #144]
	add sp, sp, #160
	ret
	.size d_tlsdesc_resolver,.-d_tlsdesc_resolver

	/*
	 * The resolver of a variable in the static TLS area, which lies at
	 * the same offset from every thread's pointer: the loader stored
	 * that offset as the descriptor's argument, the word after the
	 * resolver, and the offset is the answer.
	 */
	.globl d_tlsdesc_static
	.hidden d_tlsdesc_static
	.type d_tlsdesc_static,%function
d_tlsdesc_static:
	ldr x0, [x0, #8]
	ret
	.size d_tlsdesc_static,.-d_tlsdesc_static
	.section .note.GNU-stack,"",%progbits
