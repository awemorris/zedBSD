/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how src/hal/i386/debug.c keeps a tracer's step apart from the
 * trap flag a program sets itself: asking for a step and taking it back, what
 * is reported as asked for, the flags a debugger reads, and what writing the
 * flags leaves of the trap flag.
 *
 * A 32-bit program that includes the real debug.c.  Only hal_memcpy is
 * provided; debug.c calls nothing else.
 *
 * Build and run:
 *   sh tests/i386-single-step-host-test.sh
 *
 * The last line is "PASS" or "FAIL".  The expected flag values are worked
 * out by hand from the bits of EFLAGS: 0x202 is the interrupt flag and the
 * reserved bit, and 0x302 adds the trap flag (bit 8).
 */

#include <stdint.h>
#include <stdio.h>

#include "../src/hal/i386/debug.c"

/* The flags of a user frame without and with the trap flag. */
#define FLAGS_PLAIN   0x00000202U
#define FLAGS_TRAP    0x00000302U

static void expect(int condition, const char *what);
static void prepare(uint32_t flags);
static uint32_t shown_flags(void);
static void write_flags(uint32_t flags);
static void test_step_taken_back(void);
static void test_registers_hide_step(void);
static void test_registers_written(void);
static void test_single_step_reports_request(void);

/* The task a debugger works on, and its user frame. */
static struct task_info stopped;
static struct interrupt_frame user_frame;

/* The two kinds of program: without and with a trap flag of its own. */
static const uint32_t both_flags[2] = {
	FLAGS_PLAIN,
	FLAGS_TRAP
};

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_step_taken_back();
	test_registers_hide_step();
	test_registers_written();
	test_single_step_reports_request();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Copies memory, as the kernel's own routine does.
 */
void *
hal_memcpy(
	void *dest,
	const void *src,
	size_t n)
{
	unsigned char *to;
	const unsigned char *from;
	size_t index;

	to = dest;
	from = src;

	/* Copies each byte of the range. */
	for (index = 0; index < n; index++)
		to[index] = from[index];

	/* Returns the start of the destination. */
	return dest;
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
 * Makes a fresh stopped task, its frame with the given flags.
 */
static void
prepare(
	uint32_t flags)
{
	static const struct task_info empty_task;
	static const struct interrupt_frame empty_frame;

	/* Clears what the previous check left. */
	stopped = empty_task;
	user_frame = empty_frame;

	/* The task stopped in user mode with these flags. */
	user_frame.eflags = flags;
	stopped.active_user_frame = &user_frame;
}

/*
 * Gives the flags a debugger reads of the stopped task.
 */
static uint32_t
shown_flags(
	void)
{
	struct hal_gpregs registers;
	int error;

	/* Reads all the registers and keeps the flags. */
	error = hal_task_get_user_gpregs(&stopped, &registers);
	expect(error == HAL_OK, "the registers are read");

	/* Succeeded. */
	return registers.eflags;
}

/*
 * Writes the registers of the stopped task with the given flags, as a debugger
 * does: all are read, the flags are changed and all are written back.
 */
static void
write_flags(
	uint32_t flags)
{
	struct hal_gpregs registers;
	int error;

	/* Reads all the registers. */
	error = hal_task_get_user_gpregs(&stopped, &registers);
	expect(error == HAL_OK, "the registers are read before writing");

	/* Writes them back with the given flags. */
	registers.eflags = flags;
	error = hal_task_set_user_gpregs(&stopped, &registers);
	expect(error == HAL_OK, "the registers are written");
}

/*
 * Taking a step back leaves the trap flag the program had, however often the
 * step was asked for, and a flag the program dropped stays dropped.
 */
static void
test_step_taken_back(
	void)
{
	size_t index;

	for (index = 0; index < 2U; index++) {
		prepare(both_flags[index]);
		(void)hal_task_set_single_step(&stopped, 1);
		expect(user_frame.eflags == FLAGS_TRAP, "a step sets the trap flag");
		(void)hal_task_set_single_step(&stopped, 1);
		(void)hal_task_set_single_step(&stopped, 0);
		expect(user_frame.eflags == both_flags[index], "a step leaves the program's flags");
	}

	/* A stepped popf drops the trap flag, which the step does not bring back. */
	prepare(FLAGS_TRAP);
	(void)hal_task_set_single_step(&stopped, 1);
	user_frame.eflags = FLAGS_PLAIN;
	(void)hal_task_set_single_step(&stopped, 0);
	expect(user_frame.eflags == FLAGS_PLAIN, "a flag the program dropped during a step stays dropped");
}

/*
 * A debugger reads the program's own trap flag, with the step still on.
 */
static void
test_registers_hide_step(
	void)
{
	uint32_t shown;
	size_t index;

	for (index = 0; index < 2U; index++) {
		prepare(both_flags[index]);
		(void)hal_task_set_single_step(&stopped, 1);
		shown = shown_flags();
		expect(shown == both_flags[index], "a debugger reads the program's own trap flag");
		expect(user_frame.eflags == FLAGS_TRAP, "reading leaves the step on");
	}
}

/*
 * Writing the registers changes neither a step nor the program's trap flag: the
 * trap flag written is not taken.
 */
static void
test_registers_written(
	void)
{
	/* Writing the plain flags during a step leaves the step on. */
	prepare(FLAGS_PLAIN);
	(void)hal_task_set_single_step(&stopped, 1);
	write_flags(FLAGS_PLAIN);
	expect(user_frame.eflags == FLAGS_TRAP, "writing the flags leaves the step on");
	(void)hal_task_set_single_step(&stopped, 0);
	expect(user_frame.eflags == FLAGS_PLAIN, "writing the flags adds no trap flag to a step's");

	/* A debugger cannot give a program that is not stepped a trap flag. */
	prepare(FLAGS_PLAIN);
	write_flags(FLAGS_TRAP);
	expect(user_frame.eflags == FLAGS_PLAIN, "a written trap flag is not taken");
}

/*
 * What is reported as asked for is the step, not the program's own trap flag.
 */
static void
test_single_step_reports_request(
	void)
{
	int enable;
	int error;

	prepare(FLAGS_TRAP);
	enable = -1;
	error = hal_task_get_single_step(&stopped, &enable);
	expect(error == HAL_OK, "the step request is reported");
	expect(enable == 0, "the program's own trap flag is no step request");

	(void)hal_task_set_single_step(&stopped, 1);
	error = hal_task_get_single_step(&stopped, &enable);
	expect(error == HAL_OK, "the step request is reported during a step");
	expect(enable == 1, "a step asked for is reported");
}
