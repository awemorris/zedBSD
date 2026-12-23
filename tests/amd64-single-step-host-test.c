/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how src/hal/x86_64/task.c keeps a tracer's step apart from
 * the trap flag a program sets itself: asking for a step and taking it back,
 * the entry into a signal handler and the return from it, and the registers
 * a debugger reads and writes.  The live frame has the trap flag while either
 * asks for it; a saved frame and the registers a debugger reads show only the
 * program's own one.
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
static void init_task(struct amd64_task *task, struct amd64_interrupt_frame *frame, uint64_t flags);
static void read_registers(struct amd64_task *task, struct hal_gpregs *registers);
static void write_registers(struct amd64_task *task, const struct hal_gpregs *registers);
static uint64_t shown_flags(struct amd64_task *task);
static void write_flags(struct amd64_task *task, uint64_t flags);
static void enter(uintptr_t handler, uint32_t token);
static void leave(uint32_t token);
static void test_step_asked_and_taken_back(void);
static void test_step_without_frame(void);
static void test_signal_entry_keeps_step_live(void);
static void test_let_go_inside_handler(void);
static void test_step_over_returns(void);
static void test_program_trap_flag(void);
static void test_no_trap_flag_added(void);
static void test_step_entry_with_program_trap(void);
static void test_step_taken_back_keeps_program_trap(void);
static void test_registers_hide_step(void);
static void test_registers_written_during_step(void);
static void test_step_returns_by_iretq(void);
static void test_single_step_reports_request(void);
static void test_return_in_step_keeps_program_trap(void);
static void test_nested_return_in_step(void);
static void test_written_program_trap(void);

/* The processor, the running task and its user frame. */
static struct amd64_percpu processor;
static struct amd64_task running;
static struct amd64_interrupt_frame user_frame;

/* A second task that does not run, and its user frame. */
static struct amd64_task other;
static struct amd64_interrupt_frame other_frame;

/* The two kinds of program: without and with a trap flag of its own. */
static const uint64_t both_flags[2] = {
	FLAGS_PLAIN,
	FLAGS_TRAP
};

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
	test_step_entry_with_program_trap();
	test_step_taken_back_keeps_program_trap();
	test_registers_hide_step();
	test_registers_written_during_step();
	test_step_returns_by_iretq();
	test_single_step_reports_request();
	test_return_in_step_keeps_program_trap();
	test_nested_return_in_step();
	test_written_program_trap();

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
	/* The task is the one that runs. */
	init_task(&running, &user_frame, flags);
	processor.running_task = &running;
}

/*
 * Makes a fresh task in user mode, its frame with the given flags.
 */
static void
init_task(
	struct amd64_task *task,
	struct amd64_interrupt_frame *frame,
	uint64_t flags)
{
	/* Clears what the previous check left. */
	hal_memset(task, 0, sizeof(*task));
	hal_memset(frame, 0, sizeof(*frame));

	/* The frame returns to ring three, from a system call entered by SYSCALL. */
	frame->cs = SEG_USER_CODE | 3U;
	frame->ss = SEG_USER_DATA | 3U;
	frame->rip = PROGRAM_PC;
	frame->rsp = PROGRAM_SP;
	frame->rflags = flags;
	frame->vector = INT_SYSCALL_FAST;

	/* The task has room for its handlers. */
	task->active_user_frame = frame;
	task->signal_fp_areas = save_areas;
}

/*
 * Reads the registers of a task as a debugger does.
 */
static void
read_registers(
	struct amd64_task *task,
	struct hal_gpregs *registers)
{
	int error;

	/* With no running task the thread pointer is taken from the task, not the MSR. */
	processor.running_task = NULL;
	error = hal_task_get_user_gpregs(task, registers);
	expect(error == 0, "the registers are read");
	processor.running_task = &running;
}

/*
 * Writes the registers of a task as a debugger does.
 */
static void
write_registers(
	struct amd64_task *task,
	const struct hal_gpregs *registers)
{
	int error;

	/* With no running task the thread pointer goes to the task, not the MSR. */
	processor.running_task = NULL;
	error = hal_task_set_user_gpregs(task, registers);
	expect(error == 0, "the registers are written");
	processor.running_task = &running;
}

/*
 * Gives the flags a debugger reads of a task.
 */
static uint64_t
shown_flags(
	struct amd64_task *task)
{
	struct hal_gpregs registers;

	/* Reads all the registers and keeps the flags. */
	read_registers(task, &registers);

	/* Succeeded. */
	return registers.rflags;
}

/*
 * Writes the flags of a task as a debugger does, the other registers kept.
 */
static void
write_flags(
	struct amd64_task *task,
	uint64_t flags)
{
	struct hal_gpregs registers;

	/* Reads the registers, changes the flags and writes them back. */
	read_registers(task, &registers);
	registers.rflags = flags;
	write_registers(task, &registers);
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
 * A trap flag the program set itself is saved and restored with its frame,
 * and the handler runs without it.
 */
static void
test_program_trap_flag(
	void)
{
	prepare(FLAGS_TRAP);

	enter(HANDLER_1, 1);
	expect(user_frame.rflags == FLAGS_PLAIN, "the handler starts without the program's trap flag");
	expect(running.signal_frame[0].rflags == FLAGS_TRAP, "the saved frame keeps the program's trap flag");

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

/*
 * A step goes on into the handler of a program that has the trap flag set, and
 * the saved frame keeps the program's one.
 */
static void
test_step_entry_with_program_trap(
	void)
{
	prepare(FLAGS_TRAP);
	(void)hal_task_set_single_step(&running, 1);

	enter(HANDLER_1, 1);

	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on into the handler");
	expect(running.signal_frame[0].rflags == FLAGS_TRAP, "the saved frame keeps the program's trap flag");

	/* The step is taken back inside the handler, which has no flag of its own. */
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "the handler runs on without a trap flag");

	leave(1);

	expect(user_frame.rflags == FLAGS_TRAP, "the return restores the program's trap flag");
}

/*
 * Taking a step back leaves the trap flag the program had, however often the
 * step was asked for.
 */
static void
test_step_taken_back_keeps_program_trap(
	void)
{
	size_t index;

	prepare(FLAGS_TRAP);
	(void)hal_task_set_single_step(&running, 1);
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_TRAP, "the program's trap flag survives a step");
	expect(running.single_step == 0, "no step is left asked for");

	/* A second request does not take the step's flag for the program's. */
	for (index = 0; index < 2U; index++) {
		prepare(both_flags[index]);
		(void)hal_task_set_single_step(&running, 1);
		(void)hal_task_set_single_step(&running, 1);
		(void)hal_task_set_single_step(&running, 0);
		expect(user_frame.rflags == both_flags[index], "a step asked for twice leaves the flags as they were");
	}

	/* A stepped popf drops the trap flag, which the step does not bring back. */
	prepare(FLAGS_TRAP);
	(void)hal_task_set_single_step(&running, 1);
	user_frame.rflags = FLAGS_PLAIN;
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "a flag the program dropped during a step stays dropped");
}

/*
 * A debugger reads the program's own trap flag during a step, and writing that
 * to another thread gives it no trap flag.
 */
static void
test_registers_hide_step(
	void)
{
	struct hal_gpregs registers;
	uint64_t shown;
	size_t index;

	for (index = 0; index < 2U; index++) {
		prepare(both_flags[index]);
		(void)hal_task_set_single_step(&running, 1);
		shown = shown_flags(&running);
		expect(shown == both_flags[index], "a debugger reads the program's own trap flag");
		expect(user_frame.rflags == FLAGS_TRAP, "reading leaves the step on");
	}

	/* The registers of a stepped program without the flag go to another thread. */
	prepare(FLAGS_PLAIN);
	(void)hal_task_set_single_step(&running, 1);
	read_registers(&running, &registers);
	init_task(&other, &other_frame, FLAGS_PLAIN);
	write_registers(&other, &registers);
	expect(other_frame.rflags == FLAGS_PLAIN, "the other thread gets no trap flag");
	expect(other.single_step == 0, "the other thread is not stepped");
}

/*
 * A trap flag written during a step is the program's own, and the step stays.
 */
static void
test_registers_written_during_step(
	void)
{
	size_t index;

	/* Each value is written over a program that has the other one. */
	for (index = 0; index < 2U; index++) {
		prepare(both_flags[1U - index]);
		(void)hal_task_set_single_step(&running, 1);
		write_flags(&running, both_flags[index]);
		expect(user_frame.rflags == FLAGS_TRAP, "the step stays after the registers are written");

		(void)hal_task_set_single_step(&running, 0);
		expect(user_frame.rflags == both_flags[index], "the written flag is left when the step ends");
	}
}

/*
 * A step asked for returns by IRETQ, since SYSRET would trap before the next
 * instruction.
 */
static void
test_step_returns_by_iretq(
	void)
{
	prepare(FLAGS_PLAIN);

	(void)hal_task_set_single_step(&running, 1);
	expect(user_frame.vector == INT_SYSCALL, "a step returns by IRETQ");

	/* A step asked for again, the mark already set. */
	user_frame.vector = INT_SYSCALL_FAST;
	(void)hal_task_set_single_step(&running, 1);
	expect(user_frame.vector == INT_SYSCALL, "a step asked for again returns by IRETQ");

	/* Taking back a step that was not asked for changes no return path. */
	prepare(FLAGS_PLAIN);
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.vector == INT_SYSCALL_FAST, "taking a step back keeps the return path");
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
	error = hal_task_get_single_step(&running, &enable);
	expect(error == 0, "the step request is reported");
	expect(enable == 0, "the program's own trap flag is no step request");

	(void)hal_task_set_single_step(&running, 1);
	error = hal_task_get_single_step(&running, &enable);
	expect(error == 0, "the step request is reported during a step");
	expect(enable == 1, "a step asked for is reported");
}

/*
 * A return made during a step brings back the program's own trap flag, and
 * the handler's flag does not reach the program.
 */
static void
test_return_in_step_keeps_program_trap(
	void)
{
	uint64_t shown;

	prepare(FLAGS_TRAP);
	enter(HANDLER_1, 1);
	(void)hal_task_set_single_step(&running, 1);
	leave(1);
	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on over the return");
	shown = shown_flags(&running);
	expect(shown == FLAGS_TRAP, "the restored program's trap flag is read");
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_TRAP, "the restored program's trap flag stays");

	/* The handler sets the trap flag, which its return undoes. */
	prepare(FLAGS_PLAIN);
	enter(HANDLER_1, 1);
	user_frame.rflags = FLAGS_TRAP;
	(void)hal_task_set_single_step(&running, 1);
	leave(1);
	expect(user_frame.rflags == FLAGS_TRAP, "the step goes on over the handler's return");
	shown = shown_flags(&running);
	expect(shown == FLAGS_PLAIN, "the handler's trap flag is not the program's");
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "the handler's trap flag does not stay");
}

/*
 * Each level of nested handlers gets back its own trap flag.
 */
static void
test_nested_return_in_step(
	void)
{
	prepare(FLAGS_TRAP);
	enter(HANDLER_1, 1);
	enter(HANDLER_2, 2);
	expect(running.signal_frame[0].rflags == FLAGS_TRAP, "the program's frame keeps its trap flag");
	expect(running.signal_frame[1].rflags == FLAGS_PLAIN, "the first handler's frame has no trap flag");

	/* The step covers the return into the first handler and then ends. */
	(void)hal_task_set_single_step(&running, 1);
	leave(2);
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "the first handler runs without a trap flag");

	leave(1);
	expect(user_frame.rflags == FLAGS_TRAP, "the program gets its trap flag back");
}

/*
 * A trap flag written to a thread that is not stepped is the program's own,
 * and an old record of it is not believed once the program has dropped it.
 */
static void
test_written_program_trap(
	void)
{
	uint64_t shown;

	prepare(FLAGS_PLAIN);
	write_flags(&running, FLAGS_TRAP);
	expect(user_frame.rflags == FLAGS_TRAP, "a written trap flag is set");
	(void)hal_task_set_single_step(&running, 1);
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_TRAP, "a written trap flag survives a step");

	/* The program drops the flag written to it before the next step. */
	prepare(FLAGS_PLAIN);
	write_flags(&running, FLAGS_TRAP);
	user_frame.rflags = FLAGS_PLAIN;
	(void)hal_task_set_single_step(&running, 1);
	shown = shown_flags(&running);
	expect(shown == FLAGS_PLAIN, "a dropped trap flag is not read back");
	(void)hal_task_set_single_step(&running, 0);
	expect(user_frame.rflags == FLAGS_PLAIN, "a dropped trap flag does not return");
}
