/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MC68040 exception classification and the floating-point unit's
 * clean-up after an exception.
 */

#include "fault.h"

/* The frame's first byte of a null state. */
#define FP_FRAME_NULL			0x00

/* The format of the frame an unimplemented instruction leaves. */
#define FRAME_FORMAT_FP_UNIMPLEMENTED	M68040_FRAME_FORMAT_INSN

/*
 * Tells the kernel's cause for an exception vector.
 */
enum hal_trap_cause
m68040_fault_cause(
	unsigned vector)
{
	/* The access error is a page fault; its details are decoded by the caller. */
	if (vector == M68040_VECTOR_ACCESS)
		return HAL_TRAP_CAUSE_PAGE_FAULT;

	/* An address that the access cannot take. */
	if (vector == M68040_VECTOR_ADDRESS)
		return HAL_TRAP_CAUSE_ALIGNMENT;

	/* An instruction that cannot run: illegal, privileged, line A or line F. */
	if (vector == M68040_VECTOR_ILLEGAL)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;
	if (vector == M68040_VECTOR_PRIVILEGE)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;
	if (vector == M68040_VECTOR_LINE_A)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;
	if (vector == M68040_VECTOR_LINE_F)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;

	/* An integer division by zero, a bounds check, or a trap on a condition. */
	if (vector == M68040_VECTOR_ZERO_DIVIDE)
		return HAL_TRAP_CAUSE_ARITHMETIC;
	if (vector == M68040_VECTOR_CHK)
		return HAL_TRAP_CAUSE_ARITHMETIC;
	if (vector == M68040_VECTOR_TRAPCC)
		return HAL_TRAP_CAUSE_ARITHMETIC;

	/* A floating-point exception. */
	if (vector >= M68040_VECTOR_FP_FIRST && vector <= M68040_VECTOR_FP_LAST)
		return HAL_TRAP_CAUSE_ARITHMETIC;

	/* The trace exception. */
	if (vector == M68040_VECTOR_TRACE)
		return HAL_TRAP_CAUSE_BREAKPOINT;

	/* A trap that is not the system call is not an instruction the kernel serves. */
	if (vector >= M68040_VECTOR_TRAP_1 && vector <= M68040_VECTOR_TRAP_14)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;

	/* The last trap is the one a debugger of this processor family plants as a breakpoint. */
	if (vector == M68040_VECTOR_TRAP_15)
		return HAL_TRAP_CAUSE_BREAKPOINT;

	/* Anything else has no cause the kernel tells apart. */
	return HAL_TRAP_CAUSE_OTHER;
}

/*
 * Tells whether the frame carries the instruction's address.
 */
bool
m68040_fault_has_insn_address(
	unsigned vector,
	unsigned format)
{
	/* Only the frame of an instruction's exception carries it. */
	if (format != M68040_FRAME_FORMAT_INSN)
		return false;

	/* The integer zero divide, CHK and TRAPcc are the exceptions of an instruction. */
	if (vector == M68040_VECTOR_ZERO_DIVIDE)
		return true;
	if (vector == M68040_VECTOR_CHK)
		return true;
	if (vector == M68040_VECTOR_TRAPCC)
		return true;

	/* The others report the program counter. */
	return false;
}

/*
 * Tells whether the exception leaves state in the floating-point unit.
 */
bool
m68040_fault_fp_pending(
	unsigned vector,
	unsigned format)
{
	/* A floating-point exception vector always does. */
	if (vector >= M68040_VECTOR_FP_FIRST && vector <= M68040_VECTOR_FP_LAST)
		return true;

	/* An unimplemented floating-point instruction does too. */
	if (vector == M68040_VECTOR_LINE_F && format == FRAME_FORMAT_FP_UNIMPLEMENTED)
		return true;

	/* No other exception touches the floating-point unit. */
	return false;
}

/*
 * Clears the pending exception from a saved state frame.
 */
bool
m68040_fp_frame_settle(
	uint8_t *frame)
{
	/* A null state has nothing pending and needs no restore. */
	if (frame[0] == FP_FRAME_NULL)
		return false;

	/*
	 * Only a busy state is restored.  An idle one has nothing pending, and
	 * an unimplemented instruction's or one not known is dropped.
	 */
	if (frame[1] != M68040_FP_FRAME_BUSY)
		return false;

	/* A busy state is restored with both pending-exception flags cleared. */
	frame[M68040_FP_FRAME_E_OFFSET] &= (uint8_t)~(M68040_FP_FRAME_E1 | M68040_FP_FRAME_E3);
	return true;
}
