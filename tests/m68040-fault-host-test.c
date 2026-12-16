/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the MC68040 HAL's exception decisions
 * (src/hal/m68k/m68040/fault.c): the kernel's cause for every vector (the
 * integer, bounds and trap-on-condition exceptions and the floating-point
 * ones are arithmetic), which exceptions leave the floating-point unit
 * with a state to save, which frames carry the address of the instruction
 * that raised them, and how a saved state frame is cleaned up (only a
 * busy frame is restored, with both pending-exception flags cleared).
 *
 * cc -m32 -std=c11 -Wall -Wextra -Werror -DHAL_ARCH_M68K -DHAL_ARCH_M68040 \
 *    -Iinclude -Isrc/hal/m68k/m68040 src/hal/m68k/m68040/fault.c \
 *    tests/m68040-fault-host-test.c -o <out> && <out>
 */

#include <stdio.h>
#include <string.h>
#include <hal/hal.h>
#include "fault.h"

static int failures;

static void check(int condition, const char *what);
static enum hal_trap_cause expected_cause(unsigned vector);
static void check_causes(void);
static void check_pending(void);
static void check_insn_address(void);
static void check_settle(void);
static void check_unchanged(const uint8_t *frame, const uint8_t *before, const char *what);

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	/* Every group of checks, then the verdict. */
	check_causes();
	check_pending();
	check_insn_address();
	check_settle();
	if (failures != 0) {
		printf("m68040 fault host test FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every decision was as expected. */
	printf("m68040 fault host test PASS\n");
	return 0;
}

/* Counts and reports one failed check. */
static void
check(
	int condition,
	const char *what)
{
	/* A passed check says nothing. */
	if (condition)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Writes the cause the table of the MC68040 vectors says, by number. */
static enum hal_trap_cause
expected_cause(
	unsigned vector)
{
	/* Access error, address error. */
	if (vector == 2)
		return HAL_TRAP_CAUSE_PAGE_FAULT;
	if (vector == 3)
		return HAL_TRAP_CAUSE_ALIGNMENT;

	/* Illegal instruction, privilege violation, line A, line F. */
	if (vector == 4 || vector == 8 || vector == 10 || vector == 11)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;

	/* Division by zero, CHK, TRAPcc, then the floating-point exceptions. */
	if (vector >= 5 && vector <= 7)
		return HAL_TRAP_CAUSE_ARITHMETIC;
	if (vector >= 48 && vector <= 55)
		return HAL_TRAP_CAUSE_ARITHMETIC;

	/* Trace. */
	if (vector == 9)
		return HAL_TRAP_CAUSE_BREAKPOINT;

	/* Trap 0 is the system call and stays with the caller; traps 1 to 14 are not served, trap 15 is the breakpoint. */
	if (vector == 32)
		return HAL_TRAP_CAUSE_OTHER;
	if (vector >= 33 && vector <= 46)
		return HAL_TRAP_CAUSE_ILLEGAL_INSN;
	if (vector == 47)
		return HAL_TRAP_CAUSE_BREAKPOINT;

	/* Everything else. */
	return HAL_TRAP_CAUSE_OTHER;
}

/* Checks the cause of every vector the processor can take. */
static void
check_causes(
	void)
{
	unsigned vector;
	char what[64];

	/* Every vector from 0 to 255 is compared with the table. */
	for (vector = 0; vector < 256; vector++) {
		snprintf(what, sizeof(what), "cause of vector %u", vector);
		check(m68040_fault_cause(vector) == expected_cause(vector), what);
	}

	/* The ones the Bug was about, by name. */
	check(m68040_fault_cause(5) == HAL_TRAP_CAUSE_ARITHMETIC, "zero divide is arithmetic");
	check(m68040_fault_cause(55) == HAL_TRAP_CAUSE_ARITHMETIC, "unsupported data type is arithmetic");
	check(m68040_fault_cause(33) == HAL_TRAP_CAUSE_ILLEGAL_INSN, "trap 1 is an illegal instruction");
	check(m68040_fault_cause(46) == HAL_TRAP_CAUSE_ILLEGAL_INSN, "trap 14 is an illegal instruction");
	check(m68040_fault_cause(47) == HAL_TRAP_CAUSE_BREAKPOINT, "trap 15 is a breakpoint");
}

/* Checks which exceptions leave a floating-point state to save. */
static void
check_pending(
	void)
{
	unsigned vector;
	unsigned format;
	char what[64];

	/* The floating-point vectors are pending whatever the frame's format. */
	for (vector = 48; vector <= 55; vector++) {
		for (format = 0; format <= 3; format++) {
			if (format == 1)
				continue;
			snprintf(what, sizeof(what), "vector %u format %u pending", vector, format);
			check(m68040_fault_fp_pending(vector, format), what);
		}
	}

	/* Line F is pending only for an unimplemented floating-point instruction. */
	check(m68040_fault_fp_pending(11, 2), "line F with format 2 pending");
	check(!m68040_fault_fp_pending(11, 0), "line F with format 0 not pending");

	/* The integer exceptions and the vectors beside the range are not. */
	check(!m68040_fault_fp_pending(5, 2), "zero divide not pending");
	check(!m68040_fault_fp_pending(6, 2), "CHK not pending");
	check(!m68040_fault_fp_pending(7, 2), "TRAPcc not pending");
	check(!m68040_fault_fp_pending(47, 0), "trap #15 not pending");
	check(!m68040_fault_fp_pending(56, 0), "vector 56 not pending");
	check(!m68040_fault_fp_pending(4, 2), "illegal instruction not pending");
}

/* Checks which frames carry the address of the instruction. */
static void
check_insn_address(
	void)
{
	/* The format 2 frame of a zero divide, CHK and TRAPcc does. */
	check(m68040_fault_has_insn_address(5, 2), "zero divide frame has the instruction");
	check(m68040_fault_has_insn_address(6, 2), "CHK frame has the instruction");
	check(m68040_fault_has_insn_address(7, 2), "TRAPcc frame has the instruction");

	/* Another format of those vectors does not. */
	check(!m68040_fault_has_insn_address(5, 0), "zero divide with format 0 has none");
	check(!m68040_fault_has_insn_address(7, 3), "TRAPcc with format 3 has none");

	/* The other vectors do not, even with format 2. */
	check(!m68040_fault_has_insn_address(4, 2), "illegal instruction has none");
	check(!m68040_fault_has_insn_address(11, 2), "line F has none");
	check(!m68040_fault_has_insn_address(48, 2), "floating-point vector has none");
	check(!m68040_fault_has_insn_address(8, 2), "privilege violation has none");
}

/* Checks that a frame is as it was. */
static void
check_unchanged(
	const uint8_t *frame,
	const uint8_t *before,
	const char *what)
{
	check(memcmp(frame, before, M68040_FP_FRAME_MAX) == 0, what);
}

/* Checks how a saved state frame is cleaned up. */
static void
check_settle(
	void)
{
	uint8_t frame[M68040_FP_FRAME_MAX];
	uint8_t before[M68040_FP_FRAME_MAX];

	/* A null state: the first byte is zero; it is left as it is. */
	memset(frame, 0, sizeof(frame));
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "null frame needs no restore");
	check_unchanged(frame, before, "null frame untouched");

	/* A null state whose other bytes are not zero is still null. */
	memset(frame, 0x55, sizeof(frame));
	frame[0] = 0x00;
	frame[1] = 0x60;
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "null frame with data needs no restore");
	check_unchanged(frame, before, "null frame with data untouched");

	/* An idle state, in both versions: nothing is pending. */
	memset(frame, 0xaa, sizeof(frame));
	frame[0] = 0x41;
	frame[1] = 0x00;
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "idle frame (0x41) needs no restore");
	check_unchanged(frame, before, "idle frame (0x41) untouched");
	frame[0] = 0x40;
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "idle frame (0x40) needs no restore");
	check_unchanged(frame, before, "idle frame (0x40) untouched");

	/* A busy state with both flags and other bits: only E1 and E3 go. */
	memset(frame, 0xaa, sizeof(frame));
	frame[0] = 0x41;
	frame[1] = 0x60;
	frame[0x48] = 0x07;
	frame[0x49] = 0x10;
	memcpy(before, frame, sizeof(frame));
	check(m68040_fp_frame_settle(frame), "busy frame is restored");
	check(frame[0x48] == 0x01, "busy frame keeps only the S flag");
	before[0x48] = 0x01;
	check_unchanged(frame, before, "busy frame changes only the flags byte");

	/* A busy state with E3 alone, then E1 alone. */
	memset(frame, 0, sizeof(frame));
	frame[0] = 0x41;
	frame[1] = 0x60;
	frame[0x48] = 0x02;
	check(m68040_fp_frame_settle(frame), "busy frame with E3 is restored");
	check(frame[0x48] == 0x00, "E3 cleared");
	frame[0x48] = 0x04;
	check(m68040_fp_frame_settle(frame), "busy frame with E1 is restored");
	check(frame[0x48] == 0x00, "E1 cleared");

	/* A busy state with no flag is restored as it is. */
	frame[0x48] = 0x01;
	memcpy(before, frame, sizeof(frame));
	check(m68040_fp_frame_settle(frame), "busy frame without flags is restored");
	check_unchanged(frame, before, "busy frame without flags untouched");

	/* An unimplemented-instruction state, in both versions, is dropped. */
	memset(frame, 0xff, sizeof(frame));
	frame[0] = 0x41;
	frame[1] = 0x30;
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "unimplemented frame (0x41) is dropped");
	check_unchanged(frame, before, "unimplemented frame (0x41) untouched");
	frame[0] = 0x40;
	frame[1] = 0x28;
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "unimplemented frame (0x40) is dropped");
	check_unchanged(frame, before, "unimplemented frame (0x40) untouched");

	/* A state of a size not known is dropped. */
	frame[0] = 0x41;
	frame[1] = 0x10;
	memcpy(before, frame, sizeof(frame));
	check(!m68040_fp_frame_settle(frame), "unknown frame is dropped");
	check_unchanged(frame, before, "unknown frame untouched");
}
