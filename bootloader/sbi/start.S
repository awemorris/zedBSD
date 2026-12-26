/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entries of the firmware and its two ways out.
 *
 * Every hart may arrive here at once from a loader, with the device tree in
 * a1.  One wins the lottery and runs sbi_boot(); the others wait for it to
 * raise sbi_boot_ready.  A hart released through a mailbox enters at
 * sbi_release_entry after the flag is up.  Harts beyond the table sleep.
 *
 * The CSR numbers are written out, as not every assembler knows the machine
 * mode names.
 */

#include "sbi.h"

	.section .text.start, "ax", @progbits

/*
 * Puts the hart's machine state in a known shape, whatever ran before: a
 * restart may come without a CPU reset.
 */
.macro QUIET_MACHINE
	fence.i
	csrci	SBI_CSR_MSTATUS, SBI_STATUS_MIE
	csrw	SBI_CSR_MIE, zero
	csrw	SBI_CSR_SATP, zero
	csrw	SBI_CSR_MSCRATCH, zero
	csrw	SBI_CSR_MEDELEG, zero
	csrw	SBI_CSR_MIDELEG, zero
	lla	t0, sbi_halt_entry
	csrw	SBI_CSR_MTVEC, t0
.endm

/* Points sp at the top of the stack of the hart in s0. */
.macro TAKE_STACK
	lla	sp, __stacks_start
	addi	t0, s0, 1
	li	t1, SBI_HART_STACK_SIZE
	mul	t0, t0, t1
	add	sp, sp, t0
.endm

	.balign	4
	.globl	_start
	.type	_start, @function
_start:
	QUIET_MACHINE
	csrr	s0, SBI_CSR_MHARTID
	mv	s1, a1
	li	t0, SBI_HART_MAX
	bgeu	s0, t0, sbi_halt_entry
	TAKE_STACK

	/* The first hart to swap the lottery word is the boot hart. */
	lla	t0, sbi_boot_lottery
	li	t1, 1
	amoswap.w.aqrl t2, t1, (t0)
	bnez	t2, 1f
	mv	a0, s0
	mv	a1, s1
	call	sbi_boot
	j	sbi_halt_entry

	/* The others wait for it. */
1:	lla	t0, sbi_boot_ready
2:	lw	t1, 0(t0)
	beqz	t1, 2b
	fence	r, rw
	mv	a0, s0
	call	sbi_secondary
	j	sbi_halt_entry
	.size	_start, . - _start

/* A hart the boot hart calls through its mailbox. */
	.balign	4
	.globl	sbi_release_entry
	.type	sbi_release_entry, @function
sbi_release_entry:
	QUIET_MACHINE
	csrr	s0, SBI_CSR_MHARTID
	li	t0, SBI_HART_MAX
	bgeu	s0, t0, sbi_halt_entry
	TAKE_STACK
	j	1b
	.size	sbi_release_entry, . - sbi_release_entry

/*
 * Where a hart that must not run stops; also the trap vector until the
 * hart's own is set.
 */
	.balign	4
	.globl	sbi_halt_entry
	.type	sbi_halt_entry, @function
sbi_halt_entry:
	wfi
	j	sbi_halt_entry
	.size	sbi_halt_entry, . - sbi_halt_entry

/* sbi_enter_supervisor(pc, a0, a1): returns to pc in the mode mstatus names. */
	.balign	4
	.globl	sbi_enter_supervisor
	.type	sbi_enter_supervisor, @function
sbi_enter_supervisor:
	csrw	SBI_CSR_MEPC, a0
	mv	a0, a1
	mv	a1, a2
	mret
	.size	sbi_enter_supervisor, . - sbi_enter_supervisor

/* sbi_jump(pc): leaves the firmware with interrupts and translation off. */
	.balign	4
	.globl	sbi_jump
	.type	sbi_jump, @function
sbi_jump:
	csrci	SBI_CSR_MSTATUS, SBI_STATUS_MIE
	csrw	SBI_CSR_MIE, zero
	csrw	SBI_CSR_SATP, zero
	sfence.vma
	fence.i
	jr	a0
	.size	sbi_jump, . - sbi_jump

/*
 * The words the harts touch before .bss is cleared.
 */
	.section .data.start, "aw", @progbits
	.balign	4
	.globl	sbi_boot_lottery
	.type	sbi_boot_lottery, @object
sbi_boot_lottery:
	.word	0
	.size	sbi_boot_lottery, 4
	.globl	sbi_boot_ready
	.type	sbi_boot_ready, @object
sbi_boot_ready:
	.word	0
	.size	sbi_boot_ready, 4
