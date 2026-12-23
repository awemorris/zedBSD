/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how src/hal/x86_64/task.c keeps a tracer's step to the live
 * frame: asking for a step and taking it back, the entry into a signal
 * handler, and the return from it.
 *
 * The real task.c is included.  The running task is read through GS, so the
 * GS base is pointed at a processor record of the test.  Of what task.c
 * calls, only what these paths reach is provided; the other names stay
 * unresolved, and a path that reached one would crash the test.
 *
 * Build and run (Linux on x86_64):
 *   sh tests/amd64-single-step-host-test.sh
 *
 * The last line is "PASS" or "FAIL".  The expected flag values are worked
 * out by hand from the bits of RFLAGS: 0x202 is the interrupt flag and the
 * reserved bit, and 0x302 adds the trap flag (bit 8).
 */

#include <asm/prctl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "../src/hal/x86_64/task.c"

/* The flags of a user frame without and with the trap flag. */
#define FLAGS_PLAIN   0x0000000000000202ULL
#define FLAGS_TRAP    0x0000000000000302ULL

/* Where the program runs and where its handlers start. */
#define PROGRAM_PC    0x0000000000401000ULL
#define PROGRAM_SP    0x000000007fff0000ULL
#define HANDLER_1     0x0000000000501000ULL
#define HANDLER_2     0x0000000000502000ULL
#define HANDLER_3     0x0000000000503000ULL
#define HANDLER_SP    0x000000007ffe0000ULL

static void expect(int condition, const char *what);
static void prepare(uint64_t flags);
static void enter(uintptr_t handler, uint32_t token);
static void leave(uint32_t token);
static void test_step_asked_and_taken_back(void);
static void test_step_without_frame(void);
static void test_signal_entry_keeps_step_live(void);
static void test_let_go_inside_handler(void);
static void test_step_over_returns(void);
static void test_program_trap_flag(void);
static void test_no_trap_flag_added(void);

/* The processor, the running task and its user frame. */
static struct amd64_percpu processor;
static struct amd64_task running;
static struct amd64_interrupt_frame user_frame;

/* Stands for the save areas of the handlers; the stubs never write it. */
static char save_areas[64];

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	long status;

	/* hal_task_get_current() reads the running task through GS. */
	processor.self = &processor;
	status = syscall(SYS_arch_prctl, ARCH_SET_GS, &processor);
	if (status != 0) {
		perror("arch_prctl");
		printf("FAIL\n");
		return 1;
	}

	/* Runs the checks. */
	test_step_asked_and_taken_back();
	test_step_without_frame();
	test_signal_entry_keeps_step_live();
	test_let_go_inside_handler();
	test_step_over_returns();
	test_program_trap_flag();
	test_no_trap_flag_added();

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
 * Gives task.c the processor record of the test.
 */
struct amd64_percpu *
amd64_percpu_current(
	void)
{
	/* There is one processor. */
	return &processor;
}

/*
 * Fills memory, as the kernel's own routine does.
 */
void *
hal_memset(
	void *s,
	int c,
	size_t n)
{
	unsigned char *byte;
	size_t index;

	byte = s;

	/* Sets each byte of the range. */
	for (index = 0; index < n; index++)
		byte[index] = (unsigned char)c;

	/* Returns the start of the range. */
	return s;
}

/*
 * Saves no extended state: the test does not look at it.
 */
void
amd64_xstate_save(
	void *area)
{
	UNUSED_PARAMETER(area);
}

/*
 * Restores no extended state: the test does not look at it.
 */
void
amd64_xstate_restore(
	const void *area)
{
	UNUSED_PARAMETER(area);
}

/*
 * Gives the same area for every handler, which nothing reads.
 */
void *
amd64_xstate_area_at(
	void *areas,
	unsigned index)
{
	UNUSED_PARAMETER(index);

	/* Returns the block itself. */
	return areas;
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
 * Makes a fresh running task in user mode, its frame with the given flags.
 */
static void
prepare(
	uint64_t flags)
{
	/* Clears what the previous check left. */
	hal_memset(&running, 0, sizeof(running));
	hal_memset(&user_frame, 0, sizeof(user_frame));

	/* The frame returns to ring three. */
	user_frame.cs = SEG_USER_CODE | 3U;
	user_frame.ss = SEG_USER_DATA | 3U;
	user_frame.rip = PROGRAM_PC;
	user_frame.rsp = PROGRAM_SP;
	user_frame.rflags = flags;

	/* The task is the one that runs, with room for its handlers. */
	running.active_user_frame = &user_frame;
	running.signal_fp_areas = save_areas;
	processor.running_task = &running;
}

/*
 * Enters a signal handler of the running task.
 */
static void
enter(
	uintptr_t handler,
	uint32_t token)
{
	int error;

	error = hal_task_signal_enter(handler, HANDLER_SP, 5, 0, 0, 0, token);
	expect(error == 0, "a signal handler is entered");
}

/*
 * Returns from the innermost signal handler of the running task.
 */
static void
leave(
	uint32_t token)
{
	intptr_t value;
	int error;

	error = hal_task_signal_return(token, &value);
	expect(error == 0, "a signal handler returns");
}

/*
 * Asking for a step sets the trap flag; taking it back drops it.
 */
static void
test_step_asked_and_taken_back(
	void)
{
	int error;

	prepare(FLAGS_PLAIN);

	/* A step is asked for. */
	error = hal_task_set_single_step(&running, 1);
	expect(error == 0, "a step is accepted");
	expect(user_frame.rflags == FLAGS_TRAP, "a step sets the trap flag");
	expect(running.single_step == 1, "a step is recorded on the task");

	/* The step is taken back. */
	error = hal_task_set_single_step(&running, 0);
	expect(error == 0, "taking a step back is accepted");
	expect(user_frame.rflags == FLAGS_PLAIN, "taking a step back drops the trap flag");
	expect(running.single_step == 0, "taking a step back drops the record");
}

/*
 * A task with no user frame is refused, and its record stays as it was.
 */
static void
test_step_without_frame(
	void)
{
	int error;

	prepare(FLAGS_PLAIN);
	running.active_user_frame = NULL;

	/* Asking records nothing. */
	error = hal_task_set_single_step(&running, 1);
	expect(error == -1, "a step without a frame is refused");
	expect(running.single_step == 0, "a refused step records nothing");

	/* Taking back drops nothing. */
	running.single_step = 1;
	error = hal_task_set_single_step(&running, 0);
	expect(error == -1, "taking a step back without a frame is refused");
	expect(running.single_step == 1, "a refused request keeps the record");
}

/*
 * The step goes on into the handler, and the saved frame is left without it.
 */
static void
test_signal_entry_keeps_step_live(
	void)
{
	prepare(FLAGS_PLAIN);
	(void)hal_task_set_single_step(&running, 1);

	enter(HANDLER_1, 1);

	expect(user_frame.rip == HANDLER_1, "the handler is entered");
	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on into the handler");
	expect(running.signal_frame[0].rflags == FLAGS_PLAIN, "the saved frame has no trap flag");
}

/*
 * A step taken back inside a handler does not come back with its return.
 */
static void
test_let_go_inside_handler(
	void)
{
	prepare(FLAGS_PLAIN);
	(void)hal_task_set_single_step(&running, 1);
	enter(HANDLER_1, 1);

	/* The tracer lets go while the handler runs. */
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "the handler runs on without the step");

	leave(1);

	expect(user_frame.rip == PROGRAM_PC, "the program goes on where it was");
	expect(user_frame.rflags == FLAGS_PLAIN, "the return brings no trap flag back");
}

/*
 * A step asked for inside nested handlers goes on over each return.
 */
static void
test_step_over_returns(
	void)
{
	prepare(FLAGS_PLAIN);
	enter(HANDLER_1, 1);
	enter(HANDLER_2, 2);
	enter(HANDLER_3, 3);

	/* Returns from the third handler into the second. */
	(void)hal_task_set_single_step(&running, 1);
	leave(3);
	expect(user_frame.rip == HANDLER_2, "the second handler is resumed");
	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on over the third return");

	/* Returns from the second handler into the first. */
	leave(2);
	expect(user_frame.rip == HANDLER_1, "the first handler is resumed");
	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on over the second return");

	/* Returns from the first handler into the program. */
	leave(1);
	expect(user_frame.rip == PROGRAM_PC, "the program is resumed");
	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on over the first return");

	/* The step is taken back. */
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "the step ends when it is taken back");
}

/*
 * A trap flag the program set itself is saved and restored with its frame.
 */
static void
test_program_trap_flag(
	void)
{
	prepare(FLAGS_TRAP);

	enter(HANDLER_1, 1);
	expect(running.signal_frame[0].rflags == FLAGS_TRAP, "the saved frame keeps the program's trap flag");

	/* The handler clears its own flag, which the return undoes. */
	user_frame.rflags = FLAGS_PLAIN;
	leave(1);

	expect(user_frame.rflags == FLAGS_TRAP, "the return restores the program's trap flag");
	expect(running.single_step == 0, "no step is recorded");
}

/*
 * Without a step, an entry and a return add no trap flag.
 */
static void
test_no_trap_flag_added(
	void)
{
	prepare(FLAGS_PLAIN);

	enter(HANDLER_1, 1);
	expect(user_frame.rflags == FLAGS_PLAIN, "the handler starts without a trap flag");

	leave(1);
	expect(user_frame.rflags == FLAGS_PLAIN, "the return adds no trap flag");
}
