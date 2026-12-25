/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of stage 1, its trap entry and its jump to stage 2.
 *
 * The boot ROM enters _start on hart 0 in M mode with no stack of ours.  The
 * symbols of the stack and bss come from stage1.ld.  The CSRs are written as
 * numbers, which every assembler takes.
 */

	.section .text.start, "ax"
	.globl	_start
	.balign	4
_start:
	/*
	 * No interrupt is ever taken.  tools/mp1-stage.py knows stage 1 by this
	 * first instruction; change the two together.
	 */
	csrw	0x304, zero		/* mie */
	csrci	0x300, 8		/* mstatus.MIE */

	/* Sets the stack. */
	lla	sp, __stack_top

	/* Clears bss, which holds no data from the card. */
	lla	t0, __bss_start
	lla	t1, __bss_end
clear_bss:
	bgeu	t0, t1, enter_main
	sd	zero, 0(t0)
	addi	t0, t0, 8
	j	clear_bss

enter_main:
	/*
	 * Sets the place an exception goes, only now that the flag it reads in bss
	 * is clear; until here the handler of the stage before is in place.
	 */
	lla	t0, trap_entry
	csrw	0x305, t0		/* mtvec */

	call	mp1_stage1_main
halt:
	wfi
	j	halt

	/* An exception reports and stops; the stack is reused from its top. */
	.balign	4
trap_entry:
	lla	sp, __stack_top
	csrr	a0, 0x342		/* mcause */
	csrr	a1, 0x341		/* mepc */
	csrr	a2, 0x343		/* mtval */
	call	mp1_trap
	j	halt

/* void mp1_jump(const struct mp1_record *record, uint64_t entry) */
	.globl	mp1_jump
	.balign	4
mp1_jump:
	/* The image was written as data; the fences make it code. */
	fence	rw, rw
	fence.i
	jr	a1
