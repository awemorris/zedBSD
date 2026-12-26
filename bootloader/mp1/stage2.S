/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of stage 2, its trap entry and its entry into the SBI firmware.
 *
 * The image starts with 64 bytes of zeros where tools/mp1-stage.py seals the
 * header.  Stage 1 enters _start on hart 0 in M mode with the address of the
 * record in a0.  The symbols of the stack and bss come from stage2.ld.  The
 * CSRs are written as numbers, which every assembler takes.
 */

	.section .header, "a"
	.zero	64

	.section .text.start, "ax"
	.globl	_start
	.balign	4
_start:
	/* No interrupt is ever taken. */
	csrw	0x304, zero		/* mie */
	csrci	0x300, 8		/* mstatus.MIE */

	/* Sets the stack. */
	lla	sp, __stack_top

	/* Clears bss; a0 keeps the record. */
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

	call	mp1_stage2_main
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

/*
 * void mp1_enter_firmware(uint64_t firmware, uint64_t device_tree)
 *
 * The firmware takes the hart's id from mhartid and the tree's address in a1;
 * a0 and a2 are given as zero.  The loader's trap vector stays until the
 * firmware sets its own, and interrupts have been off since _start.
 */
	.globl	mp1_enter_firmware
	.balign	4
mp1_enter_firmware:
	/* The firmware, the kernel and the tree were written as data. */
	fence	rw, rw
	fence.i
	mv	t0, a0
	li	a0, 0
	li	a2, 0
	jr	t0
