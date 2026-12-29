/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the waitpid, wait4 and waitid system calls on the host and checks the
 * flag with which the C library says the wait may end on a cancellation.
 *
 * The kernel source src/kern/syscall.c is included into this file, so the
 * calls go through kernel_syscall_handler() as the HAL makes them.  The
 * selection of a child is replaced by one that records the options it was
 * given and returns what the case says.  Whatever else the paths run here
 * call is a stand-in below; the rest of the file is left unresolved.
 *
 * It checks that the flag reaches the selection as PROCESS_WAIT_CANCELABLE
 * and only then; that any other bit of the flag argument, its high bits
 * included, another spare argument, or the internal bit among the options of
 * the user is refused without a selection; that the options of the user reach
 * the selection unchanged beside it; that a call restarted after a
 * stop, or after a handler installed with SA_RESTART, carries the flag
 * again.  The saving of the handler level by the signal delivery is not
 * covered.
 *
 * It also checks that a sigreturn and a close that end with EINTR are not
 * run again, whether or not a stop of another thread ended them or the thread
 * was told of a signal: the frame a sigreturn restores is gone, and the number
 * a close gave up may name another file by then.
 *
 * A call that was told of a signal (signal_interrupted) and for which none is
 * left, because another thread took it, runs again, once for each time it was
 * told; one whose signal is left for it ends with EINTR.  nanosleep keeps its
 * deadline when it runs again, and sigsuspend the caller's signal mask.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -Iinclude -Iinclude/libc \
 *      -Isrc -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/wait-cancel-syscall-host-test.c \
 *      -o build/tmp/wait-cancel-syscall-host-test
 *   build/tmp/wait-cancel-syscall-host-test
 *
 * -DWAIT_CANCEL_SYSCALL_TEST_SOURCE=\"path\" tests another copy of syscall.c.
 * The last line is "wait-cancel-syscall-host-test: PASS".
 */

#ifdef WAIT_CANCEL_SYSCALL_TEST_SOURCE
#include WAIT_CANCEL_SYSCALL_TEST_SOURCE
#else
#include "../src/kern/syscall.c"
#endif

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The most selections and stops a case records or scripts. */
#define RECORD_SLOTS 4

/* The child every case waits for. */
#define CHILD_PID 30

/* The most calls a stand-in answers before the case is taken to loop. */
#define CALL_LIMIT 16

/* The token of the handler level a sigreturn case leaves. */
#define SIGRETURN_TOKEN 5U

/*
 * What the judgment of a copy that ran short answers, and what a thread that
 * exits left behind.
 */
static enum signal_fatal copy_fatal;
static int exit_signal_seen;
static void *exit_jump[5];

/* The calling thread and its process, laid out by hand. */
static struct process caller_process;
static struct thread caller_thread;

/* Whether the interrupts of the one CPU are enabled. */
static int irq_enabled;

/* The options each selection was given, and how many selections were made. */
static int selected_options[RECORD_SLOTS];
static unsigned select_count;

/* What a selection answers, and whether the first one is interrupted by a stop. */
static pid_t select_result;
static int stop_on_first_selection;

/* What the inspection of a pending stop answers, call by call. */
static enum signal_stop_return_result stop_answers[RECORD_SLOTS];
static unsigned stop_count;

/*
 * What a close answers, how many closes and how many returns to an
 * interrupted context were made, and until which close a stop of another
 * thread ends the sleep of the close.
 */
static int close_result;
static unsigned close_calls;
static unsigned return_calls;
static unsigned stop_until;

/*
 * Until which selection, or close, the thread is told of a signal that another
 * thread then takes.
 */
static unsigned told_until;

/*
 * The ticks a copy from user memory, and each selection, sleeps for memory,
 * and what the caller had slept when each selection was entered.
 */
static uint64_t copy_sleeps;
static uint64_t selection_sleeps;
static uint64_t selected_slept[RECORD_SLOTS];

/*
 * The clock of the sleeping cases: the tick it stands at, the deadline of the
 * last sleep, how many sleeps and questions for a signal were made, and until
 * which question a signal is deliverable.
 */
static uint64_t clock_now;
static uint64_t slept_until;
static unsigned sleep_count;
static unsigned question_count;
static unsigned deliverable_until;

/* The descriptor table of the caller of a close; only its address is used. */
static char close_table;

/* The context a sigreturn hands back, the one the level saved: all zero. */
static struct uapi_ucontext user_context;

static void world_init(void);
static void check_selected(unsigned count, int cancelable);
static intptr_t call_waitpid(uintptr_t flag, uintptr_t spare4, uintptr_t spare5, uintptr_t options);
static intptr_t call_wait4(uintptr_t flag, uintptr_t spare5, uintptr_t options);
static intptr_t call_waitid(uintptr_t flag, uintptr_t spare5);
static void test_flag_reaches_selection(void);
static void test_bad_arguments(void);
static void test_user_options(void);
static void test_stop_restart(void);
static void test_handler_restart(void);
static void test_stopped_by_another(void);
static void check_handler_restart(uint32_t number, const uintptr_t args[6], unsigned flag_index);
static void test_sigreturn_once(void);
static void check_sigreturn_once(unsigned stopped, unsigned told);
static void test_sigreturn_killed(void);
static void test_redispatch_waits_anew(void);
static void test_stop_keeps_waits(void);
static void test_close_once(void);
static void test_told_of_gone(void);
static void sleep_world_init(void);
static void test_nanosleep_told(void);
static void test_sigsuspend_told(void);

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	test_flag_reaches_selection();
	test_bad_arguments();
	test_user_options();
	test_stop_restart();
	test_handler_restart();
	test_stopped_by_another();
	test_sigreturn_once();
	test_sigreturn_killed();
	test_redispatch_waits_anew();
	test_stop_keeps_waits();
	test_close_once();
	test_told_of_gone();
	test_nanosleep_told();
	test_sigsuspend_told();

	/* Succeeded: every check held. */
	printf("wait-cancel-syscall-host-test: PASS\n");
	return 0;
}

/* Reports the calling thread. */
struct thread *
thread_current(
	void)
{
	return &caller_thread;
}

/* Disables the interrupts and reports whether they were enabled. */
bool
hal_irq_disable(
	void)
{
	int enabled;

	enabled = irq_enabled;
	irq_enabled = 0;
	if (enabled != 0)
		return true;

	/* They were off already. */
	return false;
}

/* Enables the interrupts. */
void
hal_irq_enable(
	void)
{
	irq_enabled = 1;
}

/* Accounts nothing. */
void
sched_accounting_kernel_enter(
	void)
{
}

/* Accounts nothing. */
void
sched_accounting_kernel_leave(
	void)
{
}

/* Keeps the credential the thread has. */
void
process_cred_sync(
	struct thread *thread)
{
	(void)thread;
}

/* Answers what the case scripted, then that nothing stops the call. */
enum signal_stop_return_result
signal_stop_before_return(
	struct thread *thread)
{
	enum signal_stop_return_result answer;

	CHECK(thread == &caller_thread);
	CHECK(stop_count < CALL_LIMIT);
	answer = SIGNAL_STOP_RETURN_NONE;
	if (stop_count < RECORD_SLOTS)
		answer = stop_answers[stop_count];
	stop_count++;

	/* Reports the scripted answer. */
	return answer;
}

/* No kill is pending. */
enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	(void)thread;
	return SIGNAL_FATAL_NONE;
}

/* No copy runs short of memory: each result stands. */
int
signal_copy_again(
	int error,
	enum signal_fatal *fatal)
{
	(void)error;
	*fatal = copy_fatal;
	return 0;
}

/* A thread that exits here does not come back. */
void
exit1_signal(
	int signo)
{
	exit_signal_seen = signo;
	__builtin_longjmp(exit_jump, 1);
}

/* No stop of the process is pending. */
int
process_stop_requested(
	const struct thread *thread)
{
	(void)thread;
	return 0;
}

/* Takes a lock; nothing else runs beside the test. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/* Releases a lock. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

/* Releases a pin of a status that was not pinned. */
void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	(void)pin;
}

/* Ends the run at a state the kernel does not go on from. */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* Closes nothing; answers what the case says and lets a stop end its sleep. */
int
filedesc_close(
	struct filedesc *fd,
	int descriptor)
{
	(void)descriptor;
	CHECK(fd == (struct filedesc *)&close_table);
	CHECK(close_calls < CALL_LIMIT);
	close_calls++;

	/* Another thread starting a stop ends the sleep of the close. */
	if (close_calls <= stop_until)
		caller_thread.stop_interrupted = 1;

	/* A signal for the process is told, and taken by another thread. */
	if (close_calls <= told_until)
		caller_thread.signal_interrupted = 1;

	/* Reports what the case scripted. */
	return close_result;
}

/* Reads the user memory of the case, which is the test's own. */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	kern_memcpy(destination, (const void *)source, size);
	caller_thread.vm_shortage_slept += copy_sleeps;

	/* Succeeded: the address was the test's own. */
	return 0;
}

/* Returns to the interrupted context, whose call ended with EINTR. */
int
hal_task_signal_return(
	uint32_t token,
	intptr_t *return_value)
{
	CHECK(token == SIGRETURN_TOKEN);
	CHECK(return_calls < CALL_LIMIT);
	return_calls++;
	*return_value = -EINTR;

	/* Succeeded: the saved context is the one returned to. */
	return 0;
}

/* The tick the clock stands at, rounded up. */
uint64_t
clock_ticks_ceil(void)
{
	return clock_now;
}

/* The tick the clock stands at. */
uint64_t
sched_ticks(void)
{
	return clock_now;
}

/* Adds a wait to a time. */
int
kern_deadline_after(
	uint64_t now,
	uint64_t delta,
	uint64_t *deadline)
{
	*deadline = now + delta;

	/* Succeeded: the tick range is far wider than the case's. */
	return 0;
}

/* The ticks left until a deadline. */
uint64_t
kern_deadline_remaining(
	uint64_t now,
	uint64_t deadline)
{
	return deadline - now;
}

/* Every request of the case is a sleep of 100 ticks. */
int
kern_duration_to_ticks_ceil(
	const struct timespec *duration,
	uint64_t *ticks)
{
	(void)duration;
	*ticks = 100U;

	/* Succeeded: the request is one the case made. */
	return 0;
}

/*
 * Reports a deliverable signal up to the question the case names.  Each
 * question takes ten ticks, so that a deadline computed anew differs.
 */
int
signal_pending_unblocked_locked(
	const struct thread *thread)
{
	CHECK(thread == &caller_thread);
	CHECK(question_count < CALL_LIMIT);
	question_count++;
	clock_now += 10U;
	if (question_count <= deliverable_until)
		return 1;

	/* Nothing is deliverable any more. */
	return 0;
}

/* Sleeps to the deadline, which the case records. */
void
kern_thread_sleep_signal_locked(
	uint64_t deadline,
	struct spinlock *lock,
	const char *name)
{
	(void)lock;
	(void)name;
	CHECK(sleep_count < CALL_LIMIT);
	sleep_count++;
	slept_until = deadline;
	clock_now = deadline;
}

/* Records a selection and answers what the case says. */
static pid_t
record_selection(
	int options)
{
	CHECK(select_count < RECORD_SLOTS);
	selected_options[select_count] = options;
	selected_slept[select_count] = caller_thread.vm_shortage_slept;
	select_count++;
	caller_thread.vm_shortage_slept += selection_sleeps;

	/* Another thread starting a stop ends the first sleep. */
	if (stop_on_first_selection != 0 && select_count == 1)
		caller_thread.stop_interrupted = 1;

	/* A signal for the process is told, and taken by another thread. */
	if (select_count <= told_until)
		caller_thread.signal_interrupted = 1;

	/* Reports what the case scripted. */
	return select_result;
}

/* Stands for the selection of waitpid and wait4. */
pid_t
process_wait_select(
	struct process *parent,
	pid_t selector,
	int options,
	struct process_wait_event *event)
{
	pid_t result;

	(void)selector;
	(void)event;
	CHECK(parent == &caller_process);
	result = record_selection(options);

	/* Reports what the case scripted. */
	return result;
}

/* Stands for the selection of waitid. */
pid_t
process_wait_select_mask(
	struct process *parent,
	pid_t selector,
	int options,
	unsigned event_mask,
	struct process_wait_event *event)
{
	pid_t result;

	(void)selector;
	(void)event;
	CHECK(parent == &caller_process);
	CHECK(event_mask == PROCESS_WAIT_EVENT_EXITED);
	result = record_selection(options);

	/* Reports what the case scripted. */
	return result;
}

/* Lays out the caller with no selection made and no child to report. */
static void
world_init(
	void)
{
	unsigned index;

	kern_memset(&caller_process, 0, sizeof(caller_process));
	kern_memset(&caller_thread, 0, sizeof(caller_thread));
	copy_fatal = SIGNAL_FATAL_NONE;
	exit_signal_seen = 0;
	caller_thread.proc = &caller_process;
	caller_thread.state = THREAD_RUNNING;

	/* The interrupts are masked when the HAL calls the dispatcher. */
	irq_enabled = 0;

	select_count = 0;
	select_result = -ECHILD;
	stop_on_first_selection = 0;
	stop_count = 0;
	close_result = 0;
	close_calls = 0;
	return_calls = 0;
	stop_until = 0;
	told_until = 0;
	copy_sleeps = 0;
	selection_sleeps = 0;
	kern_memset(selected_slept, 0, sizeof(selected_slept));
	for (index = 0; index < RECORD_SLOTS; index++) {
		selected_options[index] = 0;
		stop_answers[index] = SIGNAL_STOP_RETURN_NONE;
	}
}

/* Checks how many selections were made and whether each may be cancelled. */
static void
check_selected(
	unsigned count,
	int cancelable)
{
	unsigned index;

	CHECK(select_count == count);
	for (index = 0; index < count; index++) {
		if (cancelable != 0)
			CHECK((selected_options[index] & PROCESS_WAIT_CANCELABLE) != 0);
		else
			CHECK((selected_options[index] & PROCESS_WAIT_CANCELABLE) == 0);
	}
}

/* Calls waitpid for the child, with no status. */
static intptr_t
call_waitpid(
	uintptr_t flag,
	uintptr_t spare4,
	uintptr_t spare5,
	uintptr_t options)
{
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = CHILD_PID;
	args[2] = options;
	args[3] = flag;
	args[4] = spare4;
	args[5] = spare5;
	return kernel_syscall_handler(KERN_SYS_waitpid, args);
}

/* Calls wait4 for the child, with no status and no usage. */
static intptr_t
call_wait4(
	uintptr_t flag,
	uintptr_t spare5,
	uintptr_t options)
{
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = CHILD_PID;
	args[2] = options;
	args[4] = flag;
	args[5] = spare5;
	return kernel_syscall_handler(KERN_SYS_wait4, args);
}

/*
 * Calls waitid for any child that exited.  The information pointer is never
 * written, since no case selects a child.
 */
static intptr_t
call_waitid(
	uintptr_t flag,
	uintptr_t spare5)
{
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = P_ALL;
	args[2] = 1;
	args[3] = WEXITED;
	args[4] = flag;
	args[5] = spare5;
	return kernel_syscall_handler(KERN_SYS_waitid, args);
}

/* The flag reaches the selection of each call, and nothing does without it. */
static void
test_flag_reaches_selection(
	void)
{
	world_init();
	CHECK(call_waitpid(KERN_WAIT_CANCELABLE, 0, 0, 0) == -ECHILD);
	check_selected(1, 1);
	world_init();
	CHECK(call_wait4(KERN_WAIT_CANCELABLE, 0, 0) == -ECHILD);
	check_selected(1, 1);
	world_init();
	CHECK(call_waitid(KERN_WAIT_CANCELABLE, 0) == -ECHILD);
	check_selected(1, 1);

	world_init();
	CHECK(call_waitpid(0, 0, 0, 0) == -ECHILD);
	check_selected(1, 0);
	world_init();
	CHECK(call_wait4(0, 0, 0) == -ECHILD);
	check_selected(1, 0);
	world_init();
	CHECK(call_waitid(0, 0) == -ECHILD);
	check_selected(1, 0);
}

/* Anything but the flag is refused before a child is selected. */
static void
test_bad_arguments(
	void)
{
	static const uintptr_t bad_flags[] = {
		2,
		(uintptr_t)1 << 32,
		((uintptr_t)1 << 32) | KERN_WAIT_CANCELABLE
	};
	unsigned index;

	/* A bit the flag argument does not define, low or high. */
	for (index = 0; index < 3; index++) {
		world_init();
		CHECK(call_waitpid(bad_flags[index], 0, 0, 0) == -EINVAL);
		CHECK(select_count == 0);
		world_init();
		CHECK(call_wait4(bad_flags[index], 0, 0) == -EINVAL);
		CHECK(select_count == 0);
		world_init();
		CHECK(call_waitid(bad_flags[index], 0) == -EINVAL);
		CHECK(select_count == 0);
	}

	/* A spare argument that must stay zero. */
	world_init();
	CHECK(call_waitpid(0, 1, 0, 0) == -EINVAL);
	CHECK(call_waitpid(0, 0, 1, 0) == -EINVAL);
	CHECK(call_wait4(0, 1, 0) == -EINVAL);
	CHECK(call_waitid(0, 1) == -EINVAL);
	CHECK(select_count == 0);

	/* The internal bit among the options of the user. */
	world_init();
	CHECK(call_waitpid(0, 0, 0, PROCESS_WAIT_CANCELABLE) == -EINVAL);
	CHECK(call_wait4(0, 0, PROCESS_WAIT_CANCELABLE) == -EINVAL);
	CHECK(select_count == 0);
}

/*
 * The options of the user reach the selection as they were, with the flag
 * adding its one bit and nothing else.  waitid passes on only WNOHANG of its
 * options; the events it asks for go in the mask.
 */
static void
test_user_options(
	void)
{
	const int all = WNOHANG | WUNTRACED | WCONTINUED;
	uintptr_t args[6];

	world_init();
	CHECK(call_waitpid(KERN_WAIT_CANCELABLE, 0, 0, (uintptr_t)all) == -ECHILD);
	CHECK(selected_options[0] == (all | PROCESS_WAIT_CANCELABLE));
	world_init();
	CHECK(call_waitpid(0, 0, 0, (uintptr_t)all) == -ECHILD);
	CHECK(selected_options[0] == all);

	world_init();
	CHECK(call_wait4(KERN_WAIT_CANCELABLE, 0, (uintptr_t)all) == -ECHILD);
	CHECK(selected_options[0] == (all | PROCESS_WAIT_CANCELABLE));
	world_init();
	CHECK(call_wait4(0, 0, (uintptr_t)all) == -ECHILD);
	CHECK(selected_options[0] == all);

	kern_memset(args, 0, sizeof(args));
	args[0] = P_ALL;
	args[2] = 1;
	args[3] = WEXITED | WNOHANG;
	args[4] = KERN_WAIT_CANCELABLE;
	world_init();
	CHECK(kernel_syscall_handler(KERN_SYS_waitid, args) == -ECHILD);
	CHECK(selected_options[0] == (WNOHANG | PROCESS_WAIT_CANCELABLE));
	args[4] = 0;
	world_init();
	CHECK(kernel_syscall_handler(KERN_SYS_waitid, args) == -ECHILD);
	CHECK(selected_options[0] == WNOHANG);
}

/* A call restarted after a stop asks for the cancellable wait again. */
static void
test_stop_restart(
	void)
{
	world_init();
	select_result = -EINTR;
	stop_answers[0] = SIGNAL_STOP_RETURN_REDISPATCH;
	stop_answers[1] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(call_waitpid(KERN_WAIT_CANCELABLE, 0, 0, 0) == -EINTR);
	check_selected(2, 1);

	world_init();
	select_result = -EINTR;
	stop_answers[0] = SIGNAL_STOP_RETURN_REDISPATCH;
	stop_answers[1] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(call_wait4(KERN_WAIT_CANCELABLE, 0, 0) == -EINTR);
	check_selected(2, 1);
}

/* A stop another thread starts ends the sleep, and the call runs again. */
static void
test_stopped_by_another(
	void)
{
	world_init();
	select_result = -EINTR;
	stop_on_first_selection = 1;
	CHECK(call_waitpid(KERN_WAIT_CANCELABLE, 0, 0, 0) == -EINTR);
	check_selected(2, 1);
}

/*
 * A call interrupted by a signal whose handler restarts it: the call saved
 * for the restart carries the flag, and the restart made by sigreturn asks
 * for the cancellable wait, which a pending cancellation ends once.
 */
static void
check_handler_restart(
	uint32_t number,
	const uintptr_t args[6],
	unsigned flag_index)
{
	uintptr_t none[6];

	world_init();
	select_result = -EINTR;
	CHECK(kernel_syscall_handler(number, args) == -EINTR);
	check_selected(1, 1);
	CHECK(caller_thread.syscall_restart_valid == 1U);
	CHECK(caller_thread.syscall_restart_number == number);
	CHECK(caller_thread.syscall_restart_args[flag_index] == KERN_WAIT_CANCELABLE);

	/*
	 * The handler returns: sigreturn itself fails for want of a context,
	 * and the dispatcher runs the saved call again all the same.
	 */
	select_count = 0;
	irq_enabled = 0;
	caller_thread.syscall_redispatch_valid = 1;
	kern_memset(none, 0, sizeof(none));
	CHECK(kernel_syscall_handler(KERN_SYS_sigreturn, none) == -EINTR);
	check_selected(1, 1);
}

/* Both calls that SA_RESTART restarts keep the flag. */
static void
test_handler_restart(
	void)
{
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = CHILD_PID;
	args[3] = KERN_WAIT_CANCELABLE;
	check_handler_restart(KERN_SYS_waitpid, args, 3);

	kern_memset(args, 0, sizeof(args));
	args[0] = CHILD_PID;
	args[4] = KERN_WAIT_CANCELABLE;
	check_handler_restart(KERN_SYS_wait4, args, 4);
}

/*
 * A sigreturn that ends with EINTR is not run again, neither after a stop
 * of another thread ended it nor for a stop it takes itself.
 */
static void
test_sigreturn_once(
	void)
{
	check_sigreturn_once(0, 0);
	check_sigreturn_once(1, 0);
	check_sigreturn_once(0, 1);
	check_sigreturn_once(1, 1);
}

/*
 * Runs one sigreturn whose interrupted call ended with EINTR; stopped says
 * whether a stop of another thread ended it too, and told whether the thread
 * was told of a signal.
 */
static void
check_sigreturn_once(
	unsigned stopped,
	unsigned told)
{
	uintptr_t args[6];

	/* Lays out the one handler level the sigreturn leaves. */
	world_init();
	stop_answers[0] = SIGNAL_STOP_RETURN_REDISPATCH;
	kern_memset(args, 0, sizeof(args));
	args[0] = SIGRETURN_TOKEN;
	args[1] = (uintptr_t)&user_context;
	caller_thread.signal_depth = 1;
	caller_thread.signal_levels[0].token = SIGRETURN_TOKEN;
	caller_thread.signal_levels[0].user_ucontext = args[1];
	caller_thread.stop_interrupted = stopped;
	caller_thread.signal_interrupted = told;

	/* Returns once, and takes no stop of its own. */
	CHECK(kernel_syscall_handler(KERN_SYS_sigreturn, args) == -EINTR);
	CHECK(return_calls == 1);
	CHECK(stop_count == 0);
}

/*
 * A sigreturn whose copy of the context ran short as the process was killed
 * ends the process by the kill, without returning to user mode.
 */
static void
test_sigreturn_killed(
	void)
{
	uintptr_t args[6];

	/* Lays out the one handler level the sigreturn would leave. */
	world_init();
	copy_fatal = SIGNAL_FATAL_KILL;
	kern_memset(args, 0, sizeof(args));
	args[0] = SIGRETURN_TOKEN;
	args[1] = (uintptr_t)&user_context;
	caller_thread.signal_depth = 1;
	caller_thread.signal_levels[0].token = SIGRETURN_TOKEN;
	caller_thread.signal_levels[0].user_ucontext = args[1];

	/* What the call before it slept for memory is not this one's. */
	caller_thread.vm_shortage_slept = 1000;

	/* The call does not return. */
	if (__builtin_setjmp(exit_jump) == 0) {
		(void)kernel_syscall_handler(KERN_SYS_sigreturn, args);
		CHECK(0);
	}

	CHECK(exit_signal_seen == SIGKILL);
	CHECK(caller_thread.vm_shortage_slept == 0);
}

/*
 * A call restarted after its handler returned counts its waits for memory
 * from nothing, not from what the sigreturn's copy slept.
 */
static void
test_redispatch_waits_anew(
	void)
{
	uintptr_t args[6];

	/* Lays out a level whose interrupted waitpid is to run again. */
	world_init();
	select_result = -EINTR;
	kern_memset(args, 0, sizeof(args));
	args[0] = SIGRETURN_TOKEN;
	args[1] = (uintptr_t)&user_context;
	caller_thread.signal_depth = 1;
	caller_thread.signal_levels[0].token = SIGRETURN_TOKEN;
	caller_thread.signal_levels[0].user_ucontext = args[1];
	caller_thread.signal_levels[0].restart_on_return = 1;
	caller_thread.signal_levels[0].restart_number = KERN_SYS_waitpid;
	caller_thread.signal_levels[0].restart_args[0] = CHILD_PID;
	caller_thread.signal_levels[0].restart_args[3] = KERN_WAIT_CANCELABLE;
	copy_sleeps = 1000;

	/* The redispatched call starts from nothing. */
	CHECK(kernel_syscall_handler(KERN_SYS_sigreturn, args) == -EINTR);
	CHECK(select_count == 1);
	CHECK(selected_slept[0] == 0);
}

/*
 * A call run again after a stop keeps what it had slept, so that the limit
 * holds for the call as a whole.
 */
static void
test_stop_keeps_waits(
	void)
{
	world_init();
	select_result = -EINTR;
	selection_sleeps = 700;
	stop_answers[0] = SIGNAL_STOP_RETURN_REDISPATCH;
	stop_answers[1] = SIGNAL_STOP_RETURN_INTERRUPT;

	/* What the call before this one slept is not this one's. */
	caller_thread.vm_shortage_slept = 500;
	CHECK(call_waitpid(KERN_WAIT_CANCELABLE, 0, 0, 0) == -EINTR);
	CHECK(select_count == 2);
	CHECK(selected_slept[0] == 0);
	CHECK(selected_slept[1] == 700);

	/* The same when another thread's stop ended the sleep. */
	world_init();
	select_result = -EINTR;
	selection_sleeps = 700;
	stop_on_first_selection = 1;
	CHECK(call_waitpid(KERN_WAIT_CANCELABLE, 0, 0, 0) == -EINTR);
	CHECK(select_count == 2);
	CHECK(selected_slept[1] == 700);
}

/* A close that ends with EINTR is not run again. */
static void
test_close_once(
	void)
{
	uintptr_t args[6];
	unsigned stopped;
	unsigned told;

	/* Closes with and without a stop of another thread and a signal told. */
	kern_memset(args, 0, sizeof(args));
	args[0] = 3;
	for (stopped = 0; stopped <= 1; stopped++) {
		for (told = 0; told <= 1; told++) {
			world_init();
			caller_process.fd = (struct filedesc *)&close_table;
			close_result = EINTR;
			stop_until = stopped;
			told_until = told;
			stop_answers[0] = SIGNAL_STOP_RETURN_REDISPATCH;
			CHECK(kernel_syscall_handler(KERN_SYS_close, args) == -EINTR);
			CHECK(close_calls == 1);
			CHECK(stop_count == 0);
		}
	}
}

/*
 * A call told of a signal that another thread took runs again, once for each
 * time it was told; one with a signal left for it does not.
 */
static void
test_told_of_gone(
	void)
{
	/* Told at the first selection only. */
	world_init();
	select_result = -EINTR;
	told_until = 1;
	CHECK(call_waitpid(0, 0, 0, 0) == -EINTR);
	CHECK(select_count == 2);
	CHECK(stop_count == 2);

	/* Told at each of the first three selections. */
	world_init();
	select_result = -EINTR;
	told_until = 3;
	CHECK(call_waitpid(0, 0, 0, 0) == -EINTR);
	CHECK(select_count == 4);

	/* Never told. */
	world_init();
	select_result = -EINTR;
	CHECK(call_waitpid(0, 0, 0, 0) == -EINTR);
	CHECK(select_count == 1);

	/* Told, and the signal is left for this thread. */
	world_init();
	select_result = -EINTR;
	told_until = 1;
	stop_answers[0] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(call_waitpid(0, 0, 0, 0) == -EINTR);
	CHECK(select_count == 1);
}

/* Lays out the caller of a sleeping call, whose clock stands at tick 1000. */
static void
sleep_world_init(
	void)
{
	world_init();
	clock_now = 1000U;
	slept_until = 0;
	sleep_count = 0;
	question_count = 0;
	deliverable_until = 0;
}

/* nanosleep told of a signal that is gone sleeps on to its deadline. */
static void
test_nanosleep_told(
	void)
{
	static struct timespec request;
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = (uintptr_t)&request;

	/* The end of the call finds nothing to take: the sleep goes on. */
	sleep_world_init();
	deliverable_until = 1;
	CHECK(kernel_syscall_handler(KERN_SYS_nanosleep, args) == 0);
	CHECK(stop_count == 1);
	CHECK(sleep_count == 1);
	CHECK(slept_until == 1100U);

	/*
	 * nanosleep ends for a signal that is gone at the end of the call: the
	 * call runs again and sleeps to the first deadline, not to one computed
	 * from the clock that has moved on.
	 */
	sleep_world_init();
	deliverable_until = 1;
	stop_answers[0] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(kernel_syscall_handler(KERN_SYS_nanosleep, args) == 0);
	CHECK(stop_count == 2);
	CHECK(sleep_count == 1);
	CHECK(slept_until == 1100U);

	/* A signal left for the thread ends the sleep with EINTR. */
	sleep_world_init();
	deliverable_until = 1;
	stop_answers[0] = SIGNAL_STOP_RETURN_INTERRUPT;
	stop_answers[1] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(kernel_syscall_handler(KERN_SYS_nanosleep, args) == -EINTR);
	CHECK(stop_count == 2);
	CHECK(sleep_count == 0);
}

/* sigsuspend told of a signal that is gone waits on under its mask. */
static void
test_sigsuspend_told(
	void)
{
	static sigset_t mask;
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = (uintptr_t)&mask;

	/* Nothing to take at first: the wait goes on to the next signal. */
	sleep_world_init();
	deliverable_until = CALL_LIMIT;
	stop_answers[1] = SIGNAL_STOP_RETURN_INTERRUPT;
	stop_answers[2] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(kernel_syscall_handler(KERN_SYS_sigsuspend, args) == -EINTR);
	CHECK(stop_count == 3);

	/*
	 * The signal that ended the wait is gone at the end of the call: the
	 * call runs again, from the mask the caller had before it.
	 */
	sleep_world_init();
	deliverable_until = CALL_LIMIT;
	caller_thread.signal_mask = 4U;
	stop_answers[0] = SIGNAL_STOP_RETURN_INTERRUPT;
	stop_answers[2] = SIGNAL_STOP_RETURN_INTERRUPT;
	stop_answers[3] = SIGNAL_STOP_RETURN_INTERRUPT;
	CHECK(kernel_syscall_handler(KERN_SYS_sigsuspend, args) == -EINTR);
	CHECK(stop_count == 4);
	CHECK(caller_thread.signal_suspended == 1);
	CHECK(caller_thread.signal_suspend_mask == 4U);
}
