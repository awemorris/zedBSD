/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The trap vector and the accesses that may trap.
 *
 * While the supervisor or user runs, mscratch holds the hart's record; in
 * the firmware it is zero.  A trap that finds zero came from the firmware
 * itself and is fatal.  Otherwise the registers go to a struct sbi_frame on
 * the hart's own stack, with x0's slot holding the record until the return.
 */

#include "sbi.h"

	.section .text, "ax", @progbits

	.balign	4
	.globl	sbi_trap_entry
	.type	sbi_trap_entry, @function
sbi_trap_entry:
	csrrw	sp, SBI_CSR_MSCRATCH, sp
	beqz	sp, fatal

	/* sp is the record: keep t0 in its spare word and go to the stack. */
	sd	t0, SBI_HART_SCRATCH(sp)
	ld	t0, SBI_HART_STACK_TOP(sp)
	addi	t0, t0, -SBI_FRAME_BYTES

	/* Everything but x0, x2 and x5, which follow. */
	sd	x1, 1 * 8(t0)
	sd	x3, 3 * 8(t0)
	sd	x4, 4 * 8(t0)
	sd	x6, 6 * 8(t0)
	sd	x7, 7 * 8(t0)
	sd	x8, 8 * 8(t0)
	sd	x9, 9 * 8(t0)
	sd	x10, 10 * 8(t0)
	sd	x11, 11 * 8(t0)
	sd	x12, 12 * 8(t0)
	sd	x13, 13 * 8(t0)
	sd	x14, 14 * 8(t0)
	sd	x15, 15 * 8(t0)
	sd	x16, 16 * 8(t0)
	sd	x17, 17 * 8(t0)
	sd	x18, 18 * 8(t0)
	sd	x19, 19 * 8(t0)
	sd	x20, 20 * 8(t0)
	sd	x21, 21 * 8(t0)
	sd	x22, 22 * 8(t0)
	sd	x23, 23 * 8(t0)
	sd	x24, 24 * 8(t0)
	sd	x25, 25 * 8(t0)
	sd	x26, 26 * 8(t0)
	sd	x27, 27 * 8(t0)
	sd	x28, 28 * 8(t0)
	sd	x29, 29 * 8(t0)
	sd	x30, 30 * 8(t0)
	sd	x31, 31 * 8(t0)

	/* The interrupted sp, then t0, then the record into x0's slot. */
	csrr	t1, SBI_CSR_MSCRATCH
	sd	t1, 2 * 8(t0)
	ld	t1, SBI_HART_SCRATCH(sp)
	sd	t1, 5 * 8(t0)
	sd	sp, 0 * 8(t0)
	csrw	SBI_CSR_MSCRATCH, zero

	mv	sp, t0
	mv	a0, sp
	call	sbi_trap

	/* Restores, with mscratch naming the record again. */
	ld	t0, 0 * 8(sp)
	csrw	SBI_CSR_MSCRATCH, t0
	ld	x1, 1 * 8(sp)
	ld	x3, 3 * 8(sp)
	ld	x4, 4 * 8(sp)
	ld	x5, 5 * 8(sp)
	ld	x6, 6 * 8(sp)
	ld	x7, 7 * 8(sp)
	ld	x8, 8 * 8(sp)
	ld	x9, 9 * 8(sp)
	ld	x10, 10 * 8(sp)
	ld	x11, 11 * 8(sp)
	ld	x12, 12 * 8(sp)
	ld	x13, 13 * 8(sp)
	ld	x14, 14 * 8(sp)
	ld	x15, 15 * 8(sp)
	ld	x16, 16 * 8(sp)
	ld	x17, 17 * 8(sp)
	ld	x18, 18 * 8(sp)
	ld	x19, 19 * 8(sp)
	ld	x20, 20 * 8(sp)
	ld	x21, 21 * 8(sp)
	ld	x22, 22 * 8(sp)
	ld	x23, 23 * 8(sp)
	ld	x24, 24 * 8(sp)
	ld	x25, 25 * 8(sp)
	ld	x26, 26 * 8(sp)
	ld	x27, 27 * 8(sp)
	ld	x28, 28 * 8(sp)
	ld	x29, 29 * 8(sp)
	ld	x30, 30 * 8(sp)
	ld	x31, 31 * 8(sp)
	ld	x2, 2 * 8(sp)
	mret

	/*
	 * A trap from the firmware itself: report from the top of the hart's
	 * own stack, so that a fault that repeats cannot carry the stack down
	 * into the firmware.  The frames given up are never returned to.
	 */
fatal:
	csrw	SBI_CSR_MSCRATCH, zero
	csrr	t0, SBI_CSR_MHARTID
	addi	t0, t0, 1
	li	t1, SBI_HART_STACK_SIZE
	mul	t0, t0, t1
	lla	sp, __stacks_start
	add	sp, sp, t0
	csrr	a0, SBI_CSR_MCAUSE
	csrr	a1, SBI_CSR_MEPC
	csrr	a2, SBI_CSR_MTVAL
	call	sbi_fault
	j	sbi_halt_entry
	.size	sbi_trap_entry, . - sbi_trap_entry

/*
 * The handler while an access is tried: steps over the instruction and makes
 * a1 zero, which the trying function returns.
 */
	.balign	4
	.type	probe_entry, @function
probe_entry:
	csrr	t0, SBI_CSR_MEPC
	addi	t0, t0, 4
	csrw	SBI_CSR_MEPC, t0
	li	a1, 0
	mret
	.size	probe_entry, . - probe_entry

/*
 * A function that writes the register with a0 and returns 1, or 0 when the
 * write trapped.
 */
.macro TRY_WRITE name, register
	.balign	4
	.globl	\name
	.type	\name, @function
\name:
	lla	t0, probe_entry
	csrrw	t1, SBI_CSR_MTVEC, t0
	li	a1, 1
	csrw	\register, a0
	mv	a0, a1
	csrw	SBI_CSR_MTVEC, t1
	ret
	.size	\name, . - \name
.endm

/*
 * A function that reads the register into *a0 and returns 1, or 0 when the
 * read trapped.
 */
.macro TRY_READ name, register
	.balign	4
	.globl	\name
	.type	\name, @function
\name:
	lla	t0, probe_entry
	csrrw	t1, SBI_CSR_MTVEC, t0
	li	a1, 1
	li	a2, 0
	csrr	a2, \register
	sd	a2, 0(a0)
	mv	a0, a1
	csrw	SBI_CSR_MTVEC, t1
	ret
	.size	\name, . - \name
.endm

	TRY_WRITE sbi_csr_try_write_pmpaddr0, SBI_CSR_PMPADDR0
	TRY_WRITE sbi_csr_try_write_pmpaddr1, SBI_CSR_PMPADDR1
	TRY_WRITE sbi_csr_try_write_pmpcfg0, SBI_CSR_PMPCFG0
	TRY_WRITE sbi_csr_try_write_mcounteren, SBI_CSR_MCOUNTEREN
	TRY_WRITE sbi_csr_try_write_menvcfg, SBI_CSR_MENVCFG
	TRY_READ sbi_csr_try_read_menvcfg, SBI_CSR_MENVCFG
	TRY_READ sbi_csr_try_read_scounteren, SBI_CSR_SCOUNTEREN
	TRY_READ sbi_csr_try_read_mvendorid, SBI_CSR_MVENDORID
	TRY_READ sbi_csr_try_read_marchid, SBI_CSR_MARCHID
	TRY_READ sbi_csr_try_read_mimpid, SBI_CSR_MIMPID
