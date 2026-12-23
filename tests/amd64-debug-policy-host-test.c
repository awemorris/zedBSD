/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/debug-policy.c: what the amd64 kernel does
 * with a debug exception taken in ring 0.  A hit of a point is dropped, the
 * status is cleared, and every point is turned off until control goes back
 * to the user; a single step loses its trap flag; an exception that neither
 * explains is only counted.  When control goes back to the user, the
 * control word comes back for a task with points and is zero for one
 * without.  A switch of tasks writes the debug registers when this CPU
 * still holds a task's points or the arriving task has some.  While a
 * tracer steps a task, what the program sees of its frame (a signal
 * handler's saved frame, a forked child's, the registers a debugger reads)
 * loses a trap flag the program did not set itself, and the live frame has
 * the trap flag while the program or the step asks for it.  An exception
 * that lands inside the debug stack is a nesting the
 * stack cannot hold, except at the first instruction of the system-call
 * entry, where the stack pointer is the user's.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-debug-policy-host-test.c -o build/amd64-debug-policy-host-test && \
 *     ./build/amd64-debug-policy-host-test
 *
 * The last line is "PASS" or "FAIL".  The expected values are the DR6 bit
 * assignments (bits 0 to 3 the points, bit 13 BD, bit 14 BS, bit 15 BT,
 * bit 16 the RTM bit that reads as one) and the TF bit of RFLAGS (bit 8)
 * worked out by hand below.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86_64/debug-policy.c"

static void expect(int condition, const char *what);
static void test_point_hits_disarm(void);
static void test_point_hit_keeps_flags(void);
static void test_step_drops_trap_flag(void);
static void test_step_does_not_disarm(void);
static void test_point_and_step(void);
static void test_status_cleared(void);
static void test_status_keeps_other_bits(void);
static void test_spurious(void);
static void test_not_spurious(void);
static void test_user_control(void);
static void test_switch_loads(void);
static void test_step_program_flags(void);
static void test_step_live_flags(void);
static void test_nested_inside(void);
static void test_nested_bounds(void);
static void test_nested_outside(void);
static void test_nested_entry_is_user_stack(void);

/* How many checks failed. */
static int failures;

/* A debug stack of 16 KiB placed in the upper half, and the entry address. */
#define STACK_BASE  0xffffffff90000000ULL
#define STACK_TOP   0xffffffff90004000ULL
#define ENTRY       0xffffffff80123450ULL

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_point_hits_disarm();
	test_point_hit_keeps_flags();
	test_step_drops_trap_flag();
	test_step_does_not_disarm();
	test_point_and_step();
	test_status_cleared();
	test_status_keeps_other_bits();
	test_spurious();
	test_not_spurious();
	test_user_control();
	test_switch_loads();
	test_step_program_flags();
	test_step_live_flags();
	test_nested_inside();
	test_nested_bounds();
	test_nested_outside();
	test_nested_entry_is_user_stack();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Each of the four points, alone, turns the points off.
 */
static void
test_point_hits_disarm(void)
{
	struct amd64_debug_kernel_action action;
	unsigned index;

	/* Process each of the four points. */
	for (index = 0; index < 4U; index++) {
		amd64_debug_kernel_decide(0xffff0ff0ULL | (1ULL << index), &action);
		expect(action.disarm == 1, "a point hit turns the points off");
		expect(action.spurious == 0, "a point hit is not spurious");
	}
}

/*
 * A point hit leaves the flags alone: it is a trap, and resumes as it is.
 */
static void
test_point_hit_keeps_flags(void)
{
	struct amd64_debug_kernel_action action;

	amd64_debug_kernel_decide(0xffff0ff1ULL, &action);
	expect(action.rflags_keep == ~0ULL, "a point hit keeps every flag");
	expect((0x0000000000000302ULL & action.rflags_keep) == 0x0000000000000302ULL,
	    "a point hit keeps the trap flag as it was");
}

/*
 * A single step drops the trap flag, and nothing else.
 */
static void
test_step_drops_trap_flag(void)
{
	struct amd64_debug_kernel_action action;

	/* BS is bit 14. */
	amd64_debug_kernel_decide(0xffff4ff0ULL, &action);
	expect(action.rflags_keep == 0xfffffffffffffeffULL, "a step drops only bit 8 of the flags");
	expect((0x0000000000000302ULL & action.rflags_keep) == 0x0000000000000202ULL,
	    "a step leaves the trap flag clear and the rest as it was");
	expect(action.spurious == 0, "a step is not spurious");
}

/*
 * A step alone does not turn the points off.
 */
static void
test_step_does_not_disarm(void)
{
	struct amd64_debug_kernel_action action;

	amd64_debug_kernel_decide(0xffff4ff0ULL, &action);
	expect(action.disarm == 0, "a step alone does not turn the points off");
}

/*
 * A step with a point hit does both.
 */
static void
test_point_and_step(void)
{
	struct amd64_debug_kernel_action action;

	amd64_debug_kernel_decide(0xffff4ff4ULL, &action);
	expect(action.disarm == 1, "a point and a step turn the points off");
	expect(action.rflags_keep == 0xfffffffffffffeffULL, "a point and a step drop the trap flag");
	expect(action.spurious == 0, "a point and a step are not spurious");
}

/*
 * The status is written back with every event bit clear.
 */
static void
test_status_cleared(void)
{
	struct amd64_debug_kernel_action action;

	/* All of B0-B3, BD, BS and BT set. */
	amd64_debug_kernel_decide(0xffffefffULL | 0x000000000000e00fULL, &action);
	expect(action.status == 0xffff0ff0ULL, "every event bit is cleared");

	/* Each event bit alone is cleared. */
	amd64_debug_kernel_decide(0xffff0ff0ULL | 0x0000000000002000ULL, &action);
	expect(action.status == 0xffff0ff0ULL, "BD is cleared");
	amd64_debug_kernel_decide(0xffff0ff0ULL | 0x0000000000008000ULL, &action);
	expect(action.status == 0xffff0ff0ULL, "BT is cleared");
	amd64_debug_kernel_decide(0xffff0ff0ULL | 0x0000000000004000ULL, &action);
	expect(action.status == 0xffff0ff0ULL, "BS is cleared");
	amd64_debug_kernel_decide(0xffff0ff0ULL | 0x0000000000000008ULL, &action);
	expect(action.status == 0xffff0ff0ULL, "B3 is cleared");
}

/*
 * The bits that are not events are written back as they were read.
 */
static void
test_status_keeps_other_bits(void)
{
	struct amd64_debug_kernel_action action;

	/* Bit 16 reads as one, and bits 4 to 11 as ones. */
	amd64_debug_kernel_decide(0xffff0ff1ULL, &action);
	expect((action.status & 0x00000000fffffff0ULL) == 0xffff0ff0ULL, "the reserved bits are kept");
	expect((action.status & 0x0000000000010000ULL) != 0ULL, "bit 16 is kept");
	expect((action.status & 0x0000000000001000ULL) == 0ULL, "bit 12 stays clear");
}

/*
 * An exception with no point and no step is only counted.
 */
static void
test_spurious(void)
{
	struct amd64_debug_kernel_action action;

	/* Nothing set but the bits that read as ones. */
	amd64_debug_kernel_decide(0xffff0ff0ULL, &action);
	expect(action.spurious == 1, "no event is spurious");
	expect(action.disarm == 0, "a spurious exception does not turn the points off");
	expect(action.rflags_keep == ~0ULL, "a spurious exception keeps the flags");

	/* Zero. */
	amd64_debug_kernel_decide(0ULL, &action);
	expect(action.spurious == 1, "a zero status is spurious");
	expect(action.disarm == 0, "a zero status does not turn the points off");

	/* Only BD or BT. */
	amd64_debug_kernel_decide(0xffff0ff0ULL | 0x0000000000002000ULL, &action);
	expect(action.spurious == 1, "BD alone is spurious");
	amd64_debug_kernel_decide(0xffff0ff0ULL | 0x0000000000008000ULL, &action);
	expect(action.spurious == 1, "BT alone is spurious");
	expect(action.disarm == 0, "BT alone does not turn the points off");
	expect(action.rflags_keep == ~0ULL, "BT alone keeps the flags");
}

/*
 * A point or a step is not spurious.
 */
static void
test_not_spurious(void)
{
	struct amd64_debug_kernel_action action;

	amd64_debug_kernel_decide(0xffff0ff8ULL, &action);
	expect(action.spurious == 0, "B3 is not spurious");
	amd64_debug_kernel_decide(0xffff4ff0ULL, &action);
	expect(action.spurious == 0, "BS is not spurious");
}

/*
 * The control word goes back for a task with points, zero for one without.
 */
static void
test_user_control(void)
{
	/* A task with no points. */
	expect(amd64_debug_user_control(0U, 0ULL) == 0ULL, "no points, no control word");
	expect(amd64_debug_user_control(0U, 0x0000000000030701ULL) == 0ULL,
	    "no points, a stale control word is not written");

	/* A task with points. */
	expect(amd64_debug_user_control(1U, 0x0000000000030701ULL) == 0x0000000000030701ULL,
	    "one point gets its control word back");
	expect(amd64_debug_user_control(4U, 0x000000007777ff55ULL) == 0x000000007777ff55ULL,
	    "four points get their control word back");
}

/*
 * A switch writes the registers when the CPU holds points or the task has some.
 */
static void
test_switch_loads(void)
{
	/* Nothing loaded, and the arriving task has no points. */
	expect(amd64_debug_switch_loads(0U, 0U) == 0, "no load without points");

	/* Points left in the registers are taken off. */
	expect(amd64_debug_switch_loads(1U, 0U) == 1, "loaded points are taken off");

	/* The arriving task brings points. */
	expect(amd64_debug_switch_loads(0U, 1U) == 1, "arriving points are loaded");

	/* Both. */
	expect(amd64_debug_switch_loads(1U, 1U) == 1, "loaded and arriving points are loaded");
}

/*
 * The program's view of its frame loses the trap flag only while a step is
 * asked for and the program did not set it itself.  0x202 is IF and the
 * reserved bit; 0x302 adds TF (bit 8).
 */
static void
test_step_program_flags(void)
{
	/* No step: the flags are the program's own, whatever was recorded. */
	expect(amd64_debug_step_program_flags(0, 0, 0x0000000000000202ULL) == 0x0000000000000202ULL,
	    "no step, no record: a frame without the trap flag is kept");
	expect(amd64_debug_step_program_flags(0, 0, 0x0000000000000302ULL) == 0x0000000000000302ULL,
	    "no step, no record: the program's trap flag is kept");
	expect(amd64_debug_step_program_flags(0, 1, 0x0000000000000202ULL) == 0x0000000000000202ULL,
	    "no step, a record: a frame without the trap flag is kept");
	expect(amd64_debug_step_program_flags(0, 1, 0x0000000000000302ULL) == 0x0000000000000302ULL,
	    "no step, a record: the program's trap flag is kept");

	/* A step: the trap flag stays only when the program set it itself. */
	expect(amd64_debug_step_program_flags(1, 0, 0x0000000000000202ULL) == 0x0000000000000202ULL,
	    "a step, no record: a frame without the trap flag stays without it");
	expect(amd64_debug_step_program_flags(1, 0, 0x0000000000000302ULL) == 0x0000000000000202ULL,
	    "a step, no record: the step's trap flag is taken out");
	expect(amd64_debug_step_program_flags(1, 1, 0x0000000000000202ULL) == 0x0000000000000202ULL,
	    "a step, a record: a trap flag the program dropped is not added");
	expect(amd64_debug_step_program_flags(1, 1, 0x0000000000000302ULL) == 0x0000000000000302ULL,
	    "a step, a record: the program's trap flag is kept");

	/* Every other bit is left as it was. */
	expect(amd64_debug_step_program_flags(1, 0, ~0ULL) == 0xfffffffffffffeffULL,
	    "a step, no record: only bit 8 is taken out");
	expect(amd64_debug_step_program_flags(1, 1, ~0ULL) == ~0ULL,
	    "a step, a record: every bit is kept");
	expect(amd64_debug_step_program_flags(1, 0, 0xfffffffffffffeffULL) == 0xfffffffffffffeffULL,
	    "a step, no record: every other bit is kept");
}

/*
 * The live frame has the trap flag while a step is asked for or the program
 * set it itself, and not otherwise.
 */
static void
test_step_live_flags(void)
{
	/* Neither asks for it. */
	expect(amd64_debug_step_live_flags(0, 0, 0x0000000000000202ULL) == 0x0000000000000202ULL,
	    "neither: the trap flag stays clear");
	expect(amd64_debug_step_live_flags(0, 0, 0x0000000000000302ULL) == 0x0000000000000202ULL,
	    "neither: the trap flag is cleared");

	/* The program asks for it. */
	expect(amd64_debug_step_live_flags(0, 1, 0x0000000000000202ULL) == 0x0000000000000302ULL,
	    "the program: the trap flag is set");
	expect(amd64_debug_step_live_flags(0, 1, 0x0000000000000302ULL) == 0x0000000000000302ULL,
	    "the program: the trap flag stays set");

	/* A step asks for it. */
	expect(amd64_debug_step_live_flags(1, 0, 0x0000000000000202ULL) == 0x0000000000000302ULL,
	    "a step: the trap flag is set");
	expect(amd64_debug_step_live_flags(1, 0, 0x0000000000000302ULL) == 0x0000000000000302ULL,
	    "a step: the trap flag stays set");
	expect(amd64_debug_step_live_flags(1, 1, 0x0000000000000202ULL) == 0x0000000000000302ULL,
	    "both: the trap flag is set");
	expect(amd64_debug_step_live_flags(1, 1, 0x0000000000000302ULL) == 0x0000000000000302ULL,
	    "both: the trap flag stays set");

	/* Every other bit is left as it was. */
	expect(amd64_debug_step_live_flags(0, 0, ~0ULL) == 0xfffffffffffffeffULL,
	    "neither: only bit 8 is cleared");
	expect(amd64_debug_step_live_flags(1, 0, 0xfffffffffffffeffULL) == ~0ULL,
	    "a step: only bit 8 is added");
	expect(amd64_debug_step_live_flags(0, 1, 0xfffffffffffffeffULL) == ~0ULL,
	    "the program: only bit 8 is added");
	expect(amd64_debug_step_live_flags(0, 0, 0xfffffffffffffeffULL) == 0xfffffffffffffeffULL,
	    "neither: every other bit is kept");
}

/*
 * A stack pointer in the debug stack is a nesting.
 */
static void
test_nested_inside(void)
{
	expect(amd64_debug_stack_nested(STACK_BASE + 0x2000ULL, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 1,
	    "a stack pointer in the middle of the debug stack is nested");
	expect(amd64_debug_stack_nested(STACK_TOP - 0xb0ULL, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 1,
	    "a stack pointer near the top of the debug stack is nested");
}

/*
 * The ends of the debug stack are inside it.
 */
static void
test_nested_bounds(void)
{
	expect(amd64_debug_stack_nested(STACK_BASE, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 1,
	    "the lowest address of the debug stack is nested");
	expect(amd64_debug_stack_nested(STACK_TOP, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 1,
	    "the top of the debug stack is nested");
	expect(amd64_debug_stack_nested(STACK_BASE - 1ULL, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 0,
	    "one below the debug stack is not nested");
	expect(amd64_debug_stack_nested(STACK_TOP + 1ULL, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 0,
	    "one above the debug stack is not nested");
}

/*
 * A stack pointer elsewhere is an ordinary interruption.
 */
static void
test_nested_outside(void)
{
	expect(amd64_debug_stack_nested(0x00007ffffffff000ULL, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 0,
	    "a user stack pointer is not nested");
	expect(amd64_debug_stack_nested(0xffffffffa0010000ULL, 0xffffffff80001000ULL, ENTRY, STACK_BASE, STACK_TOP) == 0,
	    "a kernel stack pointer is not nested");
	expect(amd64_debug_stack_nested(0ULL, 0ULL, ENTRY, STACK_BASE, STACK_TOP) == 0,
	    "zero is not nested");
}

/*
 * At the first instruction of the system-call entry the stack pointer is the
 * user's to choose, whatever it names.
 */
static void
test_nested_entry_is_user_stack(void)
{
	expect(amd64_debug_stack_nested(STACK_BASE + 0x2000ULL, ENTRY, ENTRY, STACK_BASE, STACK_TOP) == 0,
	    "a user stack pointer naming the debug stack at the entry is not nested");
	expect(amd64_debug_stack_nested(STACK_BASE + 0x2000ULL, ENTRY + 1ULL, ENTRY, STACK_BASE, STACK_TOP) == 1,
	    "the next instruction after the entry is nested");
	expect(amd64_debug_stack_nested(STACK_BASE + 0x2000ULL, ENTRY - 1ULL, ENTRY, STACK_BASE, STACK_TOP) == 1,
	    "the instruction before the entry is nested");
}
