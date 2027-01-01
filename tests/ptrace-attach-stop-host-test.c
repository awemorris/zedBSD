/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the SIGSTOP that a tracer's attach sends through the kernel's signal
 * and tracing code on the host.
 *
 * The kernel sources src/kern/proc/process.c (included into this file) and
 * src/kern/proc/signal.c (linked) run as they are built, over processes this
 * file lays out by hand.  The locks call a hook just before one is taken with
 * none held, where another CPU could act: the tracer ends there.
 *
 * It checks that the SIGSTOP of an attach never stops a process that its
 * tracer has let go, whether it is still pending then or a thread has taken
 * it, and that every other SIGSTOP (one sent by kill or sigqueue, before the
 * attach or after the tracer is gone, and that of the next tracer) still does.
 *
 * It also checks what the signal code does once a tracer has let go: the
 * return to user mode takes back the stepping and debug points of a marked
 * thread, and a SIGTRAP of a step or a watched point never ends the process,
 * at whatever point of the delivery the tracer ends.
 *
 * It checks how the start of a stop takes what comes while a thread takes the
 * stop signal: a SIGCONT, the parent that leaves its session and orphans the
 * group, and the end of the tracer, each at every point of the way, never
 * leave the process stopped; SIGSTOP stops an orphaned group all the same, and
 * only a SIGCONT is counted.
 *
 * It checks that a SIGCONT ends no stop whose signal came after it: its sender
 * counts it first and ends the stop in a later step, and a stop begun or
 * joined between the two stays, until the next SIGCONT.
 *
 * It checks that a signal refused for want of a queue entry changes nothing.
 *
 * It checks that two stops that meet each keep their own record for the
 * tracer and their own answer: another thread's stop begins just before a
 * lock on the way of a stop signal, or a thread that was held in a stop goes
 * on before the thread that began it has run again.  Also what comes while the
 * first stop ends: a further stop, a tracer that lets go, a kill and a
 * retirement, and a SIGCONT that comes in the middle of a tracer's request.
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.  What the two sources name and these paths never call is
 * left unresolved.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc -Isrc \
 *      -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/ptrace-attach-stop-host-test.c src/kern/proc/signal.c \
 *      -o build/tmp/ptrace-attach-stop-host-test
 *   build/tmp/ptrace-attach-stop-host-test
 *
 * -DPTRACE_ATTACH_STOP_TEST_SOURCE=\"path\" tests another copy of process.c
 * (the mutation check does).  The last line is
 * "ptrace-attach-stop-host-test: PASS".
 */

/*
 * The test takes exit1_signal(), which the signal code calls for a fatal
 * signal; the one of process.c is put out of the way under another name.
 */
#define exit1_signal unused_exit1_signal
#ifdef PTRACE_ATTACH_STOP_TEST_SOURCE
#include PTRACE_ATTACH_STOP_TEST_SOURCE
#else
#include "../src/kern/proc/process.c"
#endif
#undef exit1_signal

void exit1_signal(int signo) __attribute__((noreturn));

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s (%s, lock %u)\n",	\
			    __FILE__, __LINE__, #condition, case_name,	\
			    case_at);					\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define STOP_BIT ((sigset_t)1 << ((unsigned)SIGSTOP - 1U))

/* The bit of a signal in a set of pending signals. */
#define PENDING_BIT(signo)	((sigset_t)1U << ((signo) - 1))

static const char *case_name = "";
static unsigned case_at;
static struct process shell, debugger, second, target;
static struct thread target_thread, other_thread;
static struct thread *current_thread;
struct vmspace kernel_vmspace;
struct thread thread0;

/* The locks held, and what another CPU does before one is taken with none held. */
static unsigned held;
static void (*lock_hook)(void);

/* How often the target stopped, and how often with no tracer to continue it. */
static unsigned stops;
static unsigned untraced_stops;

/*
 * Set once a SIGCONT is sent or the group is orphaned while a stop is on its
 * way: no stop may outlast that.
 */
static int stop_must_end;

/*
 * Set for a case in which the sender of a SIGCONT comes to end a stop only
 * when the target sleeps in one that is newer.
 */
static int continue_is_late;

/* The number of the signal the last such stop reports. */
static int late_stop_status;

/* Optional action run by the stop stub before continuing the target. */
static void (*stop_action)(void);

/* Set for a case that plays itself what happens while a thread sleeps. */
static void (*sleep_action)(void);

/* A fatal signal ends the delivery; a case that expects one sets the jump. */
static void *exit_jump[5];
static int exit_expected;

/* How often a step and the debug points were taken back, and the IRQ state. */
static unsigned steps_taken_back;
static unsigned points_taken_back;
static int irq_on;

struct thread *thread_current(void) { return current_thread; }
void sched_interrupt(struct thread *thread) { (void)thread; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
void tty_detach_process(struct process *process) { (void)process; }
/* Only a fault that ends the process is logged, which no case here expects. */
void
kern_logf(const char *format, ...)
{
	(void)format;
	CHECK(exit_expected);
}

void
exit1_signal(int signo)
{
	CHECK(exit_expected && signo == SIGKILL);
	__builtin_longjmp(exit_jump, 1);
}

int
hal_task_set_single_step(hal_task_t task, int enable)
{
	CHECK(task == (hal_task_t)&target_thread ||
	    task == (hal_task_t)&other_thread);
	if (!enable)
		steps_taken_back++;
	return 0;
}

int
hal_task_set_debug_points(hal_task_t task,
    const struct hal_debug_point *points, unsigned count)
{
	CHECK(task == (hal_task_t)&target_thread ||
	    task == (hal_task_t)&other_thread);
	if (points == NULL && count == 0)
		points_taken_back++;
	return 0;
}

/* What the return to user mode calls around its work. */
bool
hal_irq_disable(void)
{
	bool was;

	was = irq_on != 0;
	irq_on = 0;
	return was;
}

void hal_irq_enable(void) { irq_on = 1; }
void sched_accounting_kernel_enter(void) { }
void sched_accounting_kernel_leave(void) { }
void sched_preempt_point(void) { }
void kern_freeze_user_return(void) { }
int cred_may_trace(const struct ucred *tracer, const struct ucred *subject,
    unsigned set_id)
{ (void)tracer; (void)subject; (void)set_id; return 1; }

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;
	if (held == 0 && lock_hook != NULL)
		lock_hook();
	held++;
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)lock;
	(void)irq;
	CHECK(held != 0);
	held--;
}

void
sched_wakeup(struct thread *thread)
{
	thread->state = THREAD_RUNNING;
}

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* The target sleeps in its stop: its tracer, or else a SIGCONT, continues it. */
void
sched_sleep_locked_notify(uint64_t deadline, struct spinlock *lock,
    void (*notify)(void *), void *argument)
{
	(void)deadline;
	stops++;
	current_thread->state = THREAD_SLEEPING;
	spin_unlock_irqrestore(lock, 0);
	CHECK(held == 0);
	notify(argument);
	if (sleep_action != NULL) {
		sleep_action();
		(void)spin_lock_irqsave(lock);
		return;
	}
	if (continue_is_late) {
		continue_is_late = 0;
		(void)process_continue(&target, 1);
		CHECK(target.stop_requested && target.state == PROCESS_STOPPED);
		CHECK(!target.wait_continued);
		late_stop_status = target.wait_status;

		/* The next SIGCONT ends it. */
		CHECK(signal_send_process(&target, SIGCONT) == 0);
		CHECK(!target.stop_requested && target.wait_continued);
	}
	if (stop_must_end)
		CHECK(!target.stop_requested);
	if (target.stop_requested && !target.traced)
		untraced_stops++;
	if (stop_action != NULL)
		stop_action();
	(void)process_continue(&target, 0);
	CHECK(current_thread->state == THREAD_RUNNING);
	(void)spin_lock_irqsave(lock);
}

/*
 * When a second stop begins while other_thread is still attached, this
 * simulates other_thread arriving at its safe point, completing the stop for
 * the tracer, and the tracer continuing the target.
 */
void
sched_sleep_locked(uint64_t deadline, struct spinlock *lock)
{
	(void)deadline;
	if (sleep_action != NULL) {
		current_thread->state = THREAD_SLEEPING;
		spin_unlock_irqrestore(lock, 0);
		CHECK(held == 0);
		sleep_action();
		(void)spin_lock_irqsave(lock);
		return;
	}
	CHECK(target.stop_requested);
	CHECK(other_thread.proc == &target && !other_thread.exit_committed);
	CHECK(other_thread.stop_generation != target.stop_generation);
	other_thread.stop_generation = target.stop_generation;
	target.stop_ack_count++;
	CHECK(target.stop_ack_count == target.stop_target_count);
	target.state = PROCESS_STOPPED;
	target.wait_status = ((target.stop_signo & 0xff) << 8) | 0x7f;
	target.wait_stopped = 1;
	target.wait_continued = 0;
	stops++;
	current_thread->state = THREAD_SLEEPING;
	spin_unlock_irqrestore(lock, 0);
	CHECK(held == 0);
	if (stop_must_end)
		CHECK(!target.stop_requested);
	if (target.stop_requested && !target.traced)
		untraced_stops++;
	if (stop_action != NULL)
		stop_action();
	(void)process_continue(&target, 0);
	CHECK(current_thread->state == THREAD_RUNNING);
	(void)spin_lock_irqsave(lock);
}

static void
world_init(void)
{
	struct process *process;

	kern_memset(&shell, 0, sizeof(shell));
	kern_memset(&debugger, 0, sizeof(debugger));
	kern_memset(&second, 0, sizeof(second));
	kern_memset(&target, 0, sizeof(target));
	kern_memset(&target_thread, 0, sizeof(target_thread));
	kern_memset(&other_thread, 0, sizeof(other_thread));
	shell.pid = 10;
	debugger.pid = 20;
	second.pid = 25;
	target.pid = 30;

	/* The target's job is kept by its shell, in another group of the session. */
	shell.session = 100;
	shell.pgrp = 50;
	target.session = 100;
	target.pgrp = 30;
	shell.all_next = &debugger;
	debugger.all_next = &second;
	second.all_next = &target;
	for (process = &shell; process != NULL; process = process->all_next) {
		refcount_init(&process->refs, 1000);
		process->state = PROCESS_RUNNING;
	}
	process_test_set_registry(&shell);
	shell.children = &target;
	target.parent = &shell;
	target.trace_signal = -1;
	target.threads = &target_thread;
	target_thread.proc = &target;
	target_thread.tid = 300;
	target_thread.state = THREAD_RUNNING;
	target_thread.task = (struct task *)&target_thread;
	current_thread = &target_thread;
	lock_hook = NULL;
	held = 0;
	stops = 0;
	untraced_stops = 0;
	stop_must_end = 0;
	continue_is_late = 0;
	late_stop_status = 0;
	stop_action = NULL;
	sleep_action = NULL;
	exit_expected = 0;
	steps_taken_back = 0;
	points_taken_back = 0;
	irq_on = 0;
}

/* Attaches as ptrace(PT_ATTACH) does. */
static void
attach(struct process *tracer)
{
	CHECK(process_trace_attach(&target, tracer, NULL) == 0);
	CHECK(signal_send_process(&target, SIGSTOP) == 0);
}

/* Sends a SIGSTOP as kill or sigqueue does. */
static void
send_stop(int code)
{
	struct signal_info info;

	kern_memset(&info, 0, sizeof(info));
	info.code = code;
	info.pid = shell.pid;
	CHECK(signal_send_process_info(&target, SIGSTOP, &info) == 0);
}

/* The two ways a thread takes a stop signal: on its way to user mode, and in a call. */
static void
take_signals(int in_call)
{
	if (in_call)
		(void)signal_stop_before_return(&target_thread);
	else
		signal_deliver_on_user_return();
	CHECK(held == 0);
	CHECK(target.state == PROCESS_RUNNING && !target.stop_requested);
	CHECK(!target_thread.trace_attach_taken);
}

/* Counts down to the end of the debugger; the second one may take its place. */
static unsigned death_countdown;
static int attach_next;

static void
debugger_dies(void)
{
	if (death_countdown == 0 || --death_countdown != 0)
		return;
	process_trace_exit(&debugger);
	if (attach_next)
		attach(&second);
}

/*
 * The debugger ends at every point of the way from the attach's SIGSTOP to the
 * stop: the target is never left stopped, and no SIGSTOP is left for later.
 */
static void
test_tracer_dies(void)
{
	unsigned unstopped;
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "dies, in a call" : "dies";
		unstopped = 0;
		for (case_at = 1;; case_at++) {
			world_init();
			attach(&debugger);
			death_countdown = case_at;
			lock_hook = debugger_dies;
			take_signals(in_call);
			lock_hook = NULL;
			if (death_countdown != 0)
				break;
			CHECK(!target.traced && target.parent == &shell);
			CHECK(untraced_stops == 0);
			CHECK((target.signal_pending & STOP_BIT) == 0);
			if (stops == 0)
				unstopped++;

			/* A SIGSTOP of a process stops it as ever. */
			stops = 0;
			send_stop(SI_USER);
			take_signals(in_call);
			CHECK(stops == 1 && untraced_stops == 1);
		}

		/* It ended before and after the signal was taken, and in the stop. */
		CHECK(unstopped >= 2 && case_at > unstopped + 1);
	}
	death_countdown = 0;
	case_at = 0;
}

/* A debugger that attaches at once when the first ends has its own stop. */
static void
test_next_tracer(void)
{
	int in_call;

	attach_next = 1;
	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "next, in a call" : "next";
		for (case_at = 1;; case_at++) {
			world_init();
			attach(&debugger);
			death_countdown = case_at;
			lock_hook = debugger_dies;
			take_signals(in_call);
			lock_hook = NULL;
			if (death_countdown != 0)
				break;
			CHECK(target.traced && target.parent == &second);

			/* What is pending of it is taken next, or is let go with it. */
			if ((target.signal_pending & STOP_BIT) != 0)
				take_signals(in_call);
			CHECK(stops != 0 && untraced_stops == 0);
			CHECK(process_trace_detach(&target, &second) == 0);
			CHECK((target.signal_pending & STOP_BIT) == 0);
		}
	}
	attach_next = 0;
	death_countdown = 0;
	case_at = 0;
}

/* The SIGSTOPs of sigqueue are taken first; a detach then drops the attach's alone. */
static void
test_queued(void)
{
	unsigned queued;
	unsigned index;

	case_name = "queued";
	for (queued = 1; queued < 3; queued++) {
		world_init();
		for (index = 0; index < queued; index++)
			send_stop(SI_QUEUE);
		attach(&debugger);
		take_signals(1);
		CHECK(stops == 1);
		CHECK(process_trace_detach(&target, &debugger) == 0);
		CHECK((target.signal_unqueued_pending & STOP_BIT) == 0);
		CHECK(target.signal_queue_count == queued - 1U);
		CHECK(((target.signal_pending & STOP_BIT) != 0) == (queued == 2));

		/* A queued one that is left stops the target with no tracer. */
		take_signals(1);
		CHECK(stops == queued && untraced_stops == queued - 1U);
	}

	/* One queued after the thread took the attach's does not take its place. */
	world_init();
	attach(&debugger);
	take_signals(1);
	send_stop(SI_QUEUE);
	CHECK(process_trace_detach(&target, &debugger) == 0);
	take_signals(1);
	CHECK(stops == 2 && untraced_stops == 1);
}

/* A SIGSTOP of kill that came before the attach is not the debugger's to take back. */
static void
test_sent_before(void)
{
	/* It is still pending when the debugger lets go. */
	case_name = "sent before";
	world_init();
	send_stop(SI_USER);
	attach(&debugger);
	CHECK(process_trace_detach(&target, &debugger) == 0);
	CHECK((target.signal_pending & STOP_BIT) != 0);
	take_signals(0);
	CHECK(stops == 1 && untraced_stops == 1);

	/* It is taken after the attach, and before the attach's own is sent. */
	case_name = "taken between";
	world_init();
	send_stop(SI_USER);
	CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
	take_signals(1);
	CHECK(stops == 1);
	CHECK(signal_send_process(&target, SIGSTOP) == 0);
	CHECK(process_trace_detach(&target, &debugger) == 0);
	CHECK((target.signal_pending & STOP_BIT) == 0);
	CHECK((target.signal_unqueued_pending & STOP_BIT) == 0);
	CHECK(target.signal_info[SIGSTOP].code == 0);

	/* A stop signal of the terminal comes from the kernel, but no tracer sent it. */
	case_name = "terminal";
	world_init();
	CHECK(signal_send_process(&target, SIGTSTP) == 0);
	take_signals(0);
	CHECK(stops == 1 && untraced_stops == 1);
}

/* A second thread waits in a stop of this signal that it began. */
static void
other_thread_stops(int signo)
{
	target_thread.proc_next = &other_thread;
	other_thread.proc = &target;
	other_thread.tid = 301;
	other_thread.state = THREAD_SLEEPING;
	other_thread.task = (struct task *)&other_thread;
	other_thread.stop_generation = 1;
	target.stop_generation = 1;
	target.stop_requested = 1;
	target.stop_signo = signo;
	target.stop_target_count = 2;
	target.stop_ack_count = 1;
}

/*
 * The thread that took the attach's SIGSTOP finishes a stop that another
 * thread began, with its tracer there or gone.  A live tracer is then shown
 * the attach's SIGSTOP as its own stop; if the tracer died during the open
 * stop, no untraced stop begins.  The mark is spent either way, so a
 * SIGSTOP of a process that comes later stops the target.
 */
static void
test_joined_stop(void)
{
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "joined, in a call" : "joined";
		for (case_at = 1;; case_at++) {
			world_init();
			attach(&debugger);

			other_thread_stops(SIGTSTP);
			death_countdown = case_at;
			lock_hook = debugger_dies;
			take_signals(in_call);
			lock_hook = NULL;
			if (death_countdown != 0)
				break;
			CHECK(untraced_stops == 0);

			/* The other thread leaves, and the next stop is this one's. */
			other_thread.exit_committed = 1;
			stops = 0;
			untraced_stops = 0;
			send_stop(SI_USER);
			take_signals(in_call);
			CHECK(stops == 1 && untraced_stops == 1);
		}

		/*
		 * The debugger was there to the end: the open stop ended first,
		 * and the attach signal was reported as a second stop.
		 */
		CHECK(stops == 2 && case_at > 1);
		CHECK(untraced_stops == 0);
	}
	death_countdown = 0;
	case_at = 0;
}

/*
 * What comes between the two halves of an attach, before its SIGSTOP is sent:
 * a SIGCONT, or a detach by another thread of the debugger.  With the debugger
 * gone the SIGSTOP stops nobody, taken or not.
 */
static void
test_between_halves(void)
{
	unsigned way;

	case_name = "between halves";
	for (way = 0; way < 3; way++) {
		world_init();
		CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
		if (way == 0)
			CHECK(process_trace_detach(&target, &debugger) == 0);
		else
			CHECK(signal_send_process(&target, SIGCONT) == 0);
		CHECK(signal_send_process(&target, SIGSTOP) == 0);
		if (way == 1) {
			process_trace_exit(&debugger);
			CHECK((target.signal_pending & STOP_BIT) == 0);
		} else if (way == 2) {
			death_countdown = 2;
			lock_hook = debugger_dies;
		}
		take_signals(1);
		lock_hook = NULL;
		CHECK(!target.traced && death_countdown == 0);
		CHECK(stops == 0);
		CHECK((target.signal_pending & STOP_BIT) == 0);
	}
}

/* The debugger ends, leaving the running thread marked until it takes back. */
static void
test_return_takes_back(void)
{
	case_name = "return to user";
	world_init();
	CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
	process_trace_exit(&debugger);
	CHECK(target_thread.trace_withdraw == 1U);
	CHECK(steps_taken_back == 0 && points_taken_back == 0);
	kernel_user_return_handler();
	CHECK(held == 0);
	CHECK(target_thread.trace_withdraw == 0U);
	CHECK(steps_taken_back == 1 && points_taken_back == 1);
}

/*
 * A step or a watched point of the debugger trapped, and the debugger ends at
 * every point of the delivery: the SIGTRAP is stopped for or discarded, and the
 * process is never ended by it.
 */
static void
test_trap_as_tracer_ends(void)
{
	static const int codes[] = { TRAP_TRACE, TRAP_HWBKPT };
	struct signal_info info;
	sigset_t trap;
	unsigned index;

	trap = (sigset_t)1 << ((unsigned)SIGTRAP - 1U);
	for (index = 0; index < 2; index++) {
		case_name = index ? "watched point" : "step";
		for (case_at = 1;; case_at++) {
			world_init();
			CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
			kern_memset(&info, 0, sizeof(info));
			info.code = codes[index];
			CHECK(signal_send_fault_info(&target_thread, SIGTRAP, &info) == 0);
			death_countdown = case_at;
			lock_hook = debugger_dies;
			signal_deliver_on_user_return();
			lock_hook = NULL;
			CHECK(held == 0);
			CHECK(target.state == PROCESS_RUNNING);
			CHECK((target_thread.signal_pending & trap) == 0);
			if (death_countdown != 0)
				break;
		}

		/* The delivery took the lock at more than one point. */
		CHECK(case_at > 2);
		death_countdown = 0;
	}
	case_at = 0;
}

/* Counts down to what comes while a thread takes a stop signal. */
static unsigned event_countdown;

/* A SIGCONT for the target comes. */
static void
sigcont_arrives(void)
{
	if (event_countdown == 0 || --event_countdown != 0)
		return;
	stop_must_end = 1;
	CHECK(signal_send_process(&target, SIGCONT) == 0);
}

/* The shell leaves its session, which orphans the target's group. */
static void
shell_leaves(void)
{
	if (event_countdown == 0 || --event_countdown != 0)
		return;
	stop_must_end = 1;
	CHECK(process_setsid(&shell) == shell.pid);
}

/*
 * A SIGCONT comes at every point of the way from taking a stop signal to the
 * stop: the process is never left stopped, and some of the points come before
 * the stop begins, which then does not begin.  A SIGSTOP is sent as kill sends
 * it, as one from the kernel is the attach's.
 */
static void
test_continue_comes(void)
{
	static const struct {
		int signo;
		const char *name;
		const char *in_call_name;
	} stopping[] = {
		{ SIGTSTP, "continued", "continued, in a call" },
		{ SIGSTOP, "continued SIGSTOP", "continued SIGSTOP, in a call" }
	};
	unsigned unstopped;
	unsigned index;
	int in_call;

	for (index = 0; index < 2; index++) {
		for (in_call = 0; in_call < 2; in_call++) {
			case_name = stopping[index].name;
			if (in_call)
				case_name = stopping[index].in_call_name;
			unstopped = 0;
			for (case_at = 1;; case_at++) {
				world_init();
				if (stopping[index].signo == SIGSTOP)
					send_stop(SI_USER);
				else
					CHECK(signal_send_process(&target, stopping[index].signo) == 0);
				event_countdown = case_at;
				lock_hook = sigcont_arrives;
				take_signals(in_call);
				lock_hook = NULL;
				if (event_countdown != 0)
					break;
				if (stops == 0)
					unstopped++;
			}

			/* It came before the stop began at more than one point. */
			CHECK(unstopped >= 2);
		}
	}
	event_countdown = 0;
	case_at = 0;
}

/*
 * The shell leaves its session at every point of the way from taking a stop
 * signal of the terminal to the stop: the target is never left stopped in the
 * group that no one can continue.  (SIGSTOP may stop it: it stops every
 * group.)  SIGHUP is ignored so that telling the job does not end the target.
 */
static void
test_orphaned_while_taken(void)
{
	static const int terminal_stops[3] = { SIGTSTP, SIGTTIN, SIGTTOU };
	unsigned index;
	int in_call;

	for (index = 0; index < 3; index++) {
		for (in_call = 0; in_call < 2; in_call++) {
			case_name = in_call ? "orphaned, in a call" : "orphaned";
			for (case_at = 1;; case_at++) {
				world_init();
				target.signal_actions[SIGHUP].handler = (uintptr_t)SIG_IGN;
				CHECK(signal_send_process(&target, terminal_stops[index]) == 0);
				event_countdown = case_at;
				lock_hook = shell_leaves;
				take_signals(in_call);
				lock_hook = NULL;
				if (event_countdown != 0)
					break;
			}

			/* The stop signal was taken at more than one point. */
			CHECK(case_at > 2);
		}
	}
	event_countdown = 0;
	case_at = 0;
}

/*
 * The target of an orphaned group is traced and takes a stop signal of the
 * terminal in a call: the debugger ends at every point of the way, and no stop
 * is left that the debugger is not there to end.
 */
static void
test_tracer_dies_orphaned(void)
{
	case_name = "orphaned tracer dies";
	for (case_at = 1;; case_at++) {
		world_init();
		CHECK(process_setsid(&shell) == shell.pid);
		CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
		CHECK(signal_send_process(&target, SIGTSTP) == 0);
		death_countdown = case_at;
		lock_hook = debugger_dies;
		take_signals(1);
		lock_hook = NULL;
		if (death_countdown != 0)
			break;
		CHECK(!target.traced);
		CHECK(untraced_stops == 0);
	}

	/* The debugger was there for the last run, and its stop happened. */
	CHECK(stops == 1 && case_at > 1);
	death_countdown = 0;
	case_at = 0;
}

/* SIGSTOP stops an orphaned group too, with no tracer. */
static void
test_orphaned_sigstop(void)
{
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "orphaned SIGSTOP, in a call" : "orphaned SIGSTOP";
		world_init();
		CHECK(process_setsid(&shell) == shell.pid);
		send_stop(SI_USER);
		take_signals(in_call);
		CHECK(stops == 1 && untraced_stops == 1);
	}
}

/* A stop signal of the terminal stops a traced process of an orphaned group, for its tracer. */
static void
test_orphaned_traced(void)
{
	case_name = "orphaned traced";
	world_init();
	CHECK(process_setsid(&shell) == shell.pid);
	CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
	CHECK(signal_send_process(&target, SIGTSTP) == 0);
	take_signals(1);
	CHECK(stops == 1 && untraced_stops == 0);
}

/*
 * A thread that takes a stop signal of the terminal in an orphaned group
 * drops it, and still joins the stop another thread began.
 */
static void
test_orphaned_joins_stop(void)
{
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "orphaned joins, in a call" : "orphaned joins";
		world_init();
		CHECK(process_setsid(&shell) == shell.pid);
		other_thread_stops(SIGSTOP);
		CHECK(signal_send_process(&target, SIGTSTP) == 0);
		take_signals(in_call);
		CHECK(stops == 1);
	}
}

/* Only a SIGCONT is counted, whichever way it is sent. */
static void
test_continue_counted(void)
{
	case_name = "counted";
	world_init();
	CHECK(signal_send_process(&target, SIGCONT) == 0);
	CHECK(target.continue_sequence == 1);
	CHECK(signal_send_thread(&target_thread, SIGCONT) == 0);
	CHECK(target.continue_sequence == 2);
	CHECK(signal_send_process(&target, SIGTSTP) == 0);
	CHECK(signal_send_thread(&target_thread, SIGTSTP) == 0);
	CHECK(signal_send_process(&target, SIGHUP) == 0);
	CHECK(signal_send_thread(&target_thread, SIGHUP) == 0);
	CHECK(target.continue_sequence == 2);
}

/* Sends a signal as sigqueue does, and reports the answer. */
static int
queue_signal(int signo)
{
	struct signal_info info;

	kern_memset(&info, 0, sizeof(info));
	info.code = SI_QUEUE;
	info.pid = shell.pid;
	return signal_send_process_info(&target, signo, &info);
}

/*
 * A signal refused because the queue is full changes nothing: a SIGCONT is not
 * counted and takes no stop signal away, and a stop signal takes no SIGCONT
 * away.  One that is ignored needs no entry and is not refused.
 */
static void
test_refused_when_full(void)
{
	unsigned index;

	case_name = "refused when full";
	world_init();
	target.signal_actions[SIGCONT].handler = (uintptr_t)0x1000U;
	target.signal_actions[SIGUSR1].handler = (uintptr_t)0x1000U;
	for (index = 0; index < SIGNAL_QUEUE_MAX; index++)
		CHECK(queue_signal(SIGUSR1) == 0);

	/* A SIGCONT, with a stop signal pending. */
	CHECK(signal_send_process(&target, SIGTSTP) == 0);
	CHECK(queue_signal(SIGCONT) == EAGAIN);
	CHECK(target.continue_sequence == 0);
	CHECK((target.signal_pending & PENDING_BIT(SIGTSTP)) != 0);
	CHECK((target.signal_pending & PENDING_BIT(SIGCONT)) == 0);
	CHECK(target.signal_queue_count == SIGNAL_QUEUE_MAX);

	/* A stop signal, with a SIGCONT pending, which kill() sends without an entry. */
	CHECK(signal_send_process(&target, SIGCONT) == 0);
	CHECK(target.continue_sequence == 1);
	CHECK((target.signal_pending & PENDING_BIT(SIGTSTP)) == 0);
	CHECK(queue_signal(SIGTSTP) == EAGAIN);
	CHECK((target.signal_pending & PENDING_BIT(SIGCONT)) != 0);
	CHECK((target.signal_pending & PENDING_BIT(SIGTSTP)) == 0);

	/* A SIGCONT with the default action takes no entry, and counts. */
	target.signal_actions[SIGCONT].handler = (uintptr_t)SIG_DFL;
	CHECK(queue_signal(SIGCONT) == 0);
	CHECK(target.continue_sequence == 2);
	CHECK(target.signal_queue_count == SIGNAL_QUEUE_MAX);
	CHECK(held == 0);
}

/*
 * A stop signal is sent and taken after a SIGCONT was counted and before its
 * sender ends what is stopped: the stop is newer, and stays.
 */
static void
test_late_continue(void)
{
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		/* A stop signal of the terminal, and one of a process. */
		case_name = in_call ? "late, in a call" : "late";
		world_init();
		CHECK(signal_send_process(&target, SIGCONT) == 0);
		CHECK(signal_send_process(&target, SIGTSTP) == 0);
		continue_is_late = 1;
		take_signals(in_call);
		CHECK(stops == 1);
		CHECK(late_stop_status == ((SIGTSTP << 8) | 0x7f));

		world_init();
		CHECK(signal_send_process(&target, SIGCONT) == 0);
		send_stop(SI_USER);
		continue_is_late = 1;
		take_signals(in_call);
		CHECK(stops == 1);

		/*
		 * It joins a stop that began before the SIGCONT, which has not
		 * been ended yet: the stop goes on for the newer signal.
		 */
		case_name = in_call ? "late, joined, in a call" : "late, joined";
		world_init();
		other_thread_stops(SIGTSTP);
		target.continue_sequence++;
		send_stop(SI_USER);
		continue_is_late = 1;
		take_signals(in_call);
		CHECK(stops == 1);

		/* The count of the SIGCONTs goes round. */
		case_name = in_call ? "late, round, in a call" : "late, round";
		world_init();
		target.continue_sequence = ~0U;
		CHECK(signal_send_process(&target, SIGCONT) == 0);
		CHECK(target.continue_sequence == 0);
		send_stop(SI_USER);
		continue_is_late = 1;
		take_signals(in_call);
		CHECK(stops == 1);
	}

	/* A stop signal that is dropped leaves the older stop to the late SIGCONT. */
	case_name = "late, dropped";
	world_init();
	other_thread_stops(SIGTSTP);
	target.continue_sequence++;
	CHECK(signal_send_process(&target, SIGTSTP) == 0);
	target.flags |= PROCESS_PGRP_ORPHANED;
	signal_deliver_on_user_return();
	CHECK(target.stop_continue_sequence != target.continue_sequence);

	/* A traced process stops for its tracer to be shown the SIGCONT itself. */
	case_name = "late, traced";
	world_init();
	CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
	target.signal_actions[SIGCONT].handler = (uintptr_t)0x1000U;
	CHECK(signal_send_process(&target, SIGCONT) == 0);
	continue_is_late = 1;
	signal_deliver_on_user_return();
	CHECK(held == 0);

	/* The SIGCONT that ended the stop is shown in one of its own. */
	CHECK(stops == 2);
	CHECK(late_stop_status == ((SIGCONT << 8) | 0x7f));
}

/* The tracer passes SIGTSTP on, without a SIGCONT having arrived. */
static void
tracer_pass_sigtstp(void)
{
	stop_action = NULL;
	target.trace_signal = SIGTSTP;
}

/* A SIGCONT arrives during the trace stop while the tracer passes SIGTSTP on. */
static void
tracer_pass_sigtstp_after_cont(void)
{
	stop_action = NULL;
	target.trace_signal = SIGTSTP;
	CHECK(signal_send_process(&target, SIGCONT) == 0);
}

/* The tracer replaces the attach stop with SIGTERM. */
static void
tracer_replace_sigterm(void)
{
	stop_action = NULL;
	target.trace_signal = SIGTERM;
}

/*
 * A traced process stopped in a system call receives SIGCONT before the
 * tracer passes SIGTSTP on: continue_sequence has moved on, so SIGTSTP does
 * not stop the process again.  Without SIGCONT it does stop again.  In every
 * outcome of an attach SIGSTOP, trace_attach_taken is cleared.
 */
static void
test_traced_in_call_pass_and_mark(void)
{
	/* SIGCONT during the trace stop suppresses a passed-on SIGTSTP. */
	case_name = "traced cont suppresses SIGTSTP";
	world_init();
	attach(&debugger);
	stop_action = tracer_pass_sigtstp_after_cont;
	CHECK(signal_stop_before_return(&target_thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(held == 0);
	CHECK(stops == 1);
	CHECK(untraced_stops == 0);
	CHECK(!target_thread.trace_attach_taken);
	CHECK(target_thread.signal_trace_signo == 0);

	/* Without SIGCONT, passing SIGTSTP on starts the second stop. */
	case_name = "traced passes SIGTSTP";
	world_init();
	attach(&debugger);
	stop_action = tracer_pass_sigtstp;
	CHECK(signal_stop_before_return(&target_thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(held == 0);
	CHECK(stops == 2);
	CHECK(untraced_stops == 0);
	CHECK(!target_thread.trace_attach_taken);
	CHECK(target_thread.signal_trace_signo == 0);

	/* Replacing an attach SIGSTOP with SIGTERM also clears the attach mark. */
	case_name = "traced replaces attach SIGSTOP";
	world_init();
	attach(&debugger);
	stop_action = tracer_replace_sigterm;
	CHECK(signal_stop_before_return(&target_thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(held == 0);
	CHECK(stops == 1);
	CHECK(untraced_stops == 0);
	CHECK(!target_thread.trace_attach_taken);
	CHECK(target_thread.signal_trace_signo == SIGTERM);
}

/* The second thread of the target, running. */
static void
add_second_thread(void)
{
	target_thread.proc_next = &other_thread;
	other_thread.proc = &target;
	other_thread.tid = 301;
	other_thread.state = THREAD_RUNNING;
	other_thread.task = (struct task *)&other_thread;
}

/*
 * The second thread takes a breakpoint trap: it records its stop for the
 * tracer, begins the stop and sleeps in it, not yet joined by the first.
 */
static void
other_thread_hits_breakpoint(void)
{
	add_second_thread();
	other_thread.state = THREAD_SLEEPING;
	target.stop_generation++;
	other_thread.stop_generation = target.stop_generation;
	target.stop_requested = 1;
	target.stop_signo = SIGTRAP;
	target.stop_target_count = 2;
	target.stop_ack_count = 1;
	target.trace_stop_kind = PTRACE_STOP_BREAKPOINT;
	target.trace_thread = 301;
	target.trace_signal = -1;
	target.trace_stopped = 1;
	kern_memset(&target.trace_siginfo, 0, sizeof(target.trace_siginfo));
	target.trace_siginfo.si_signo = SIGTRAP;
}

/* What the tracer is shown at each stop it is there for. */
static struct {
	int kind;
	int thread;
	int signo;
} reports[8];
static unsigned report_count;

/* Counts down to the breakpoint of the second thread. */
static unsigned race_countdown;
static int race_late;
static int race_began;

static void
race_begin(void)
{
	if (race_countdown == 0 || --race_countdown != 0)
		return;

	/* Past the first stop of the first thread there is nothing to meet. */
	if (stops != 0) {
		race_late = 1;
		return;
	}
	race_began = 1;
	other_thread_hits_breakpoint();
}

/* Reads the record as PT_GET_PROCESS_STATE and PT_GET_SIGINFO do. */
static void
read_report(void)
{
	CHECK(report_count < 8);
	reports[report_count].kind = target.trace_stop_kind;
	reports[report_count].thread = (int)target.trace_thread;
	reports[report_count].signo = target.trace_siginfo.si_signo;
	report_count++;
}

/*
 * The tracer answers a first stop of the second thread with SIGTERM, and every
 * other stop with zero.
 */
static void
answer_report(void)
{
	if (!target.traced)
		return;
	read_report();
	target.trace_signal = 0;
	if (report_count == 1 && reports[0].thread == 301)
		target.trace_signal = SIGTERM;
}

/* Starts a case in which the second thread's breakpoint meets a SIGSTOP. */
static void
race_init(unsigned at)
{
	world_init();
	CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
	send_stop(SI_USER);
	report_count = 0;
	race_late = 0;
	race_began = 0;
	race_countdown = at;
	lock_hook = race_begin;
	stop_action = answer_report;
}

/*
 * The other thread's stop begins before each lock on the way of a stop signal:
 * the tracer is shown that stop whole, then the signal's own stop, and the
 * signal does not take the answer given to the other.
 */
static void
test_stops_meet(void)
{
	unsigned met;
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "meet, in a call" : "meet";
		met = 0;
		for (case_at = 1;; case_at++) {
			race_init(case_at);
			take_signals(in_call);
			lock_hook = NULL;
			if (race_countdown != 0 || race_late)
				break;
			met++;
			CHECK(stops == 2 && report_count == 2);
			CHECK(reports[0].kind == PTRACE_STOP_BREAKPOINT);
			CHECK(reports[0].thread == 301);
			CHECK(reports[0].signo == SIGTRAP);
			CHECK(reports[1].kind == PTRACE_STOP_SIGNAL);
			CHECK(reports[1].thread == 300);
			CHECK(reports[1].signo == SIGSTOP);
			CHECK(target_thread.signal_trace_signo == 0);
			CHECK(target_thread.signal_pending == 0);
			CHECK(target.signal_pending == 0);
		}
		CHECK(met >= 2);
	}
	case_at = 0;
}

/* Another stop of the second thread begins while the first one's end is held. */
static void
breakpoint_again(void)
{
	sleep_action = NULL;
	target.trace_requests = 0;
	current_thread->state = THREAD_RUNNING;
	other_thread_hits_breakpoint();
}

/* A request of the tracer is still under way once the stop has ended. */
static void
hold_the_end(void)
{
	if (target.stop_requested)
		return;
	lock_hook = NULL;
	target.trace_requests = 1;
	sleep_action = breakpoint_again;
}

/* Answers the reports, and holds the end of the first. */
static void
answer_and_hold(void)
{
	answer_report();
	if (report_count == 1)
		lock_hook = hold_the_end;
}

/*
 * A further stop begins before the thread that waited is done with the first:
 * it too is shown whole before the thread's own.
 */
static void
test_further_stop(void)
{
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "further, in a call" : "further";
		race_init(1);
		stop_action = answer_and_hold;
		take_signals(in_call);
		lock_hook = NULL;
		CHECK(race_began);
		CHECK(stops == 3 && report_count == 3);
		CHECK(reports[0].thread == 301);
		CHECK(reports[1].thread == 301);
		CHECK(reports[1].kind == PTRACE_STOP_BREAKPOINT);
		CHECK(reports[2].thread == 300);
		CHECK(reports[2].signo == SIGSTOP);
	}
}

/* What happens in the first stop, for the cases that end the wait otherwise. */
static void
detach_in_first(void)
{
	if (!target.traced)
		return;
	read_report();
	CHECK(process_trace_detach(&target, &debugger) == 0);
}

static void
tracer_ends_in_first(void)
{
	if (!target.traced)
		return;
	read_report();
	process_trace_exit(&debugger);
}

static void
kill_in_first(void)
{
	read_report();
	target.signal_pending |= (sigset_t)1 << ((unsigned)SIGKILL - 1U);
}

static void
retire_in_first(void)
{
	read_report();
	target_thread.terminate_requested = 1;
}

/* The tracer lets go in the other's stop: the signal stops as an untraced one. */
static void
test_tracer_gone_after_wait(void)
{
	int in_call;

	for (in_call = 0; in_call < 2; in_call++) {
		case_name = in_call ? "gone after wait, in a call" : "gone after wait";
		for (case_at = 1;; case_at++) {
			race_init(case_at);
			stop_action = detach_in_first;
			take_signals(in_call);
			lock_hook = NULL;
			if (race_countdown != 0 || race_late)
				break;
			CHECK(!target.traced && report_count == 1);
			CHECK(stops == 2 && untraced_stops == 1);
			CHECK(target.trace_thread == 301);
			CHECK(target.trace_stop_kind == PTRACE_STOP_BREAKPOINT);
		}
		CHECK(case_at > 2);
	}
	case_at = 0;
}

/*
 * A step trapped, and its tracer ends while the thread waits for the other's
 * stop: the trap is discarded and ends nothing.
 */
static void
test_step_after_wait(void)
{
	struct signal_info info;
	sigset_t trap;

	trap = (sigset_t)1 << ((unsigned)SIGTRAP - 1U);
	case_name = "step after wait";
	for (case_at = 1;; case_at++) {
		world_init();
		CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
		kern_memset(&info, 0, sizeof(info));
		info.code = TRAP_TRACE;
		CHECK(signal_send_fault_info(&target_thread, SIGTRAP, &info) == 0);
		report_count = 0;
		race_late = 0;
		race_countdown = case_at;
		lock_hook = race_begin;
		stop_action = tracer_ends_in_first;
		signal_deliver_on_user_return();
		lock_hook = NULL;
		CHECK(held == 0);
		if (race_countdown != 0 || race_late)
			break;
		CHECK(!target.traced && report_count == 1);
		CHECK(stops == 1 && target.state == PROCESS_RUNNING);
		CHECK((target_thread.signal_pending & trap) == 0);
	}
	CHECK(case_at > 2);
	case_at = 0;
}

/*
 * A kill or a retirement comes in the other's stop: the thread records nothing
 * and begins no stop of its own.
 */
static void
test_ends_while_waiting(void)
{
	unsigned met;
	int in_call;
	int retired;

	for (retired = 0; retired < 2; retired++) {
		for (in_call = 0; in_call < 2; in_call++) {
			case_name = retired ? "retired while waiting" :
			    "killed while waiting";
			met = 0;
			for (case_at = 1;; case_at++) {
				race_init(case_at);
				stop_action = kill_in_first;
				if (retired)
					stop_action = retire_in_first;
				exit_expected = !retired;
				if (__builtin_setjmp(exit_jump) == 0) {
					if (in_call)
						CHECK(signal_stop_before_return(
						    &target_thread) ==
						    SIGNAL_STOP_RETURN_INTERRUPT);
					else
						signal_deliver_on_user_return();
				} else {
					held = 0;
				}
				lock_hook = NULL;
				CHECK(held == 0);
				if (race_countdown != 0 || race_late)
					break;
				met++;
				CHECK(report_count == 1);
				CHECK(stops == 1 && !target.stop_requested);
				CHECK(target.trace_thread == 301);
				CHECK(target.trace_stop_kind ==
				    PTRACE_STOP_BREAKPOINT);
			}
			CHECK(met >= 1);
		}
	}
	case_at = 0;
}

/*
 * The second thread begins a stop for the tracer and sleeps in it.  The first
 * is held in it, goes on when the tracer answers it, and begins the next stop
 * before the second has run again.  Each has its own answer.
 */
static unsigned answer_phase;
static int next_is_job_stop;
static int first_answer;

/* Continues the stop as PT_CONTINUE does. */
static void
tracer_continues(int signo)
{
	CHECK(process_trace_request_begin(&target, &debugger) == 0);
	target.trace_signal = signo;
	(void)process_continue(&target, 0);
	process_trace_request_end(&target);
}

static void
answers_sleep(void)
{
	answer_phase++;
	if (answer_phase == 1) {
		/* The second sleeps; the first joins its stop. */
		current_thread = &target_thread;
		if (next_is_job_stop) {
			process_stop_current(0);
			process_stop_for_signal(SIGTSTP,
			    process_continue_sequence(&target));
		} else {
			first_answer = process_trace_stop(PTRACE_STOP_SIGNAL,
			    SIGUSR2, NULL);
		}
		other_thread.state = THREAD_RUNNING;
		current_thread = &other_thread;
		return;
	}
	if (answer_phase == 2) {
		/* The first is held in the second's stop, which is whole. */
		read_report();
		tracer_continues(SIGTERM);
		return;
	}

	/* The second has not run; it is counted into the next stop. */
	CHECK(answer_phase == 3);
	target.stop_ack_count++;
	CHECK(target.stop_ack_count == target.stop_target_count);
	target.state = PROCESS_STOPPED;
	read_report();
	tracer_continues(SIGUSR1);
}

static void
test_answers_kept(void)
{
	int delivered;

	for (next_is_job_stop = 0; next_is_job_stop < 2; next_is_job_stop++) {
		case_name = next_is_job_stop ? "answers, job stop" :
		    "answers, trace stop";
		world_init();
		CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
		add_second_thread();
		answer_phase = 0;
		first_answer = -2;
		report_count = 0;
		sleep_action = answers_sleep;
		current_thread = &other_thread;
		delivered = process_trace_stop(PTRACE_STOP_BREAKPOINT, SIGTRAP,
		    NULL);
		CHECK(held == 0 && answer_phase == 3);
		CHECK(delivered == SIGTERM);
		CHECK(reports[0].thread == 301);
		CHECK(reports[0].kind == PTRACE_STOP_BREAKPOINT);
		if (next_is_job_stop) {
			CHECK(!target.trace_stopped);
		} else {
			CHECK(first_answer == SIGUSR1);
			CHECK(reports[1].thread == 300);
			CHECK(reports[1].signo == SIGUSR2);
		}
	}
}

/* What meets a tracer's request before it continues the process. */
static int request_way;

static void
request_sleep(void)
{
	sleep_action = NULL;
	CHECK(process_trace_request_begin(&target, &debugger) == 0);
	if (request_way == 1)
		CHECK(signal_send_process(&target, SIGCONT) == 0);
	if (request_way == 3)
		CHECK(process_trace_detach(&target, &debugger) == 0);
	target.trace_signal = SIGTERM;
	if (request_way == 2)
		CHECK(process_trace_detach(&target, &debugger) == 0);
	else
		(void)process_continue(&target, 0);
	process_trace_request_end(&target);
	current_thread->state = THREAD_RUNNING;
}

/*
 * A request's signal reaches the thread, also when a SIGCONT from elsewhere
 * ends the stop after the request began and before it gave the signal.  A
 * detach leaves the thread none, whether it comes before or after the request
 * stores the signal.
 */
static void
test_request_answer(void)
{
	static const char *const names[] = {
		"request", "request, SIGCONT", "request, detach",
		"request, detach, then store"
	};
	int delivered;

	for (request_way = 0; request_way < 4; request_way++) {
		case_name = names[request_way];
		world_init();
		CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
		sleep_action = request_sleep;
		delivered = process_trace_stop(PTRACE_STOP_BREAKPOINT, SIGTRAP,
		    NULL);
		CHECK(held == 0);
		if (request_way >= 2)
			CHECK(delivered == 0);
		else
			CHECK(delivered == SIGTERM);
	}
}

/* Exec retires the thread while it sleeps in its own stop. */
static void
retired_in_its_stop(void)
{
	sleep_action = NULL;
	target_thread.terminate_requested = 1;
	current_thread->state = THREAD_RUNNING;
}

/*
 * A thread that leaves its own stop before anyone continues it puts its record
 * away: the record is free for the next stop.
 */
static void
test_left_record(void)
{
	case_name = "left record";
	world_init();
	CHECK(process_trace_attach(&target, &debugger, NULL) == 0);
	sleep_action = retired_in_its_stop;
	CHECK(process_trace_stop(PTRACE_STOP_BREAKPOINT, SIGTRAP, NULL) == 0);
	CHECK(held == 0);
	CHECK(!target.trace_stopped && target.trace_signal == -1);
}

/*
 * Checks that when a tracer exits while holding init (pid 1) attached, either
 * with no original parent or after init's original parent exited, init is
 * reparented to process0 rather than to itself, with no waitpid cycle and one
 * entry in process0's child list.
 */
static void
test_init_traced_exit(void)
{
	static struct process init_proc;
	static struct thread init_thread;
	struct process *cursor;
	unsigned long tree_irq;
	unsigned count;

	/* Case (a): init has process0 as original parent; tracer exits without detaching. */
	case_name = "init traced exit (a)";
	world_init();
	kern_memset(&init_proc, 0, sizeof(init_proc));
	kern_memset(&init_thread, 0, sizeof(init_thread));
	kern_memset(&process0, 0, sizeof(process0));
	init_proc.pid = 1;
	init_proc.session = 1;
	init_proc.pgrp = 1;
	init_proc.state = PROCESS_RUNNING;
	init_proc.trace_signal = -1;
	refcount_init(&init_proc.refs, 1000);
	init_proc.threads = &init_thread;
	init_thread.proc = &init_proc;
	init_thread.tid = 100;
	init_thread.state = THREAD_RUNNING;
	init_thread.task = (struct task *)&init_thread;

	init_proc.parent = &process0;
	process0.children = &init_proc;
	target.all_next = &init_proc;
	process_test_set_registry(&shell);

	CHECK(process_trace_attach(&init_proc, &debugger, NULL) == 0);
	CHECK(init_proc.traced && init_proc.parent == &debugger);

	process_trace_exit(&debugger);
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_trace_orphan_locked(&debugger);
	reparent_children(&debugger);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	CHECK(!init_proc.traced);
	CHECK(init_proc.parent == &process0);
	CHECK(init_proc.children == NULL);
	CHECK(debugger.children == NULL);
	count = 0;
	for (cursor = process0.children; cursor != NULL; cursor = cursor->sibling) {
		if (cursor == &init_proc)
			count++;
		CHECK(count <= 1U);
	}
	CHECK(count == 1U);
	process0.children = NULL;

	/* Case (b): init's original parent exits while init is traced, then tracer exits. */
	case_name = "init traced exit (b)";
	world_init();
	kern_memset(&init_proc, 0, sizeof(init_proc));
	kern_memset(&init_thread, 0, sizeof(init_thread));
	kern_memset(&process0, 0, sizeof(process0));
	init_proc.pid = 1;
	init_proc.session = 1;
	init_proc.pgrp = 1;
	init_proc.state = PROCESS_RUNNING;
	init_proc.trace_signal = -1;
	refcount_init(&init_proc.refs, 1000);
	init_proc.threads = &init_thread;
	init_thread.proc = &init_proc;
	init_thread.tid = 100;
	init_thread.state = THREAD_RUNNING;
	init_thread.task = (struct task *)&init_thread;

	init_proc.parent = &shell;
	init_proc.sibling = shell.children;
	shell.children = &init_proc;
	target.all_next = &init_proc;
	process_test_set_registry(&shell);

	CHECK(process_trace_attach(&init_proc, &debugger, NULL) == 0);
	CHECK(init_proc.trace_parent == &shell);

	/* Original parent exits first while debugger holds init. */
	process_trace_exit(&shell);
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_trace_orphan_locked(&shell);
	reparent_children(&shell);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);
	CHECK(init_proc.trace_parent == NULL);

	/* Debugger exits without detaching init. */
	process_trace_exit(&debugger);
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_trace_orphan_locked(&debugger);
	reparent_children(&debugger);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	CHECK(!init_proc.traced);
	CHECK(init_proc.parent == &process0);
	CHECK(init_proc.children == &target);
	CHECK(target.parent == &init_proc);
	CHECK(target.sibling == NULL);
	count = 0;
	for (cursor = process0.children; cursor != NULL; cursor = cursor->sibling) {
		if (cursor == &init_proc)
			count++;
		CHECK(count <= 1U);
	}
	CHECK(count == 1U);
	process0.children = NULL;

	/* Case (c): reparent_children gives init to process0 and normal child to init. */
	case_name = "reparent mixed init and child";
	world_init();
	kern_memset(&init_proc, 0, sizeof(init_proc));
	kern_memset(&init_thread, 0, sizeof(init_thread));
	kern_memset(&process0, 0, sizeof(process0));
	init_proc.pid = 1;
	init_proc.session = 1;
	init_proc.pgrp = 1;
	init_proc.state = PROCESS_RUNNING;
	init_proc.trace_signal = -1;
	refcount_init(&init_proc.refs, 1000);
	init_proc.threads = &init_thread;
	init_thread.proc = &init_proc;
	init_thread.tid = 100;
	init_thread.state = THREAD_RUNNING;
	init_thread.task = (struct task *)&init_thread;

	shell.children = NULL;
	target.parent = &debugger;
	target.sibling = &init_proc;
	init_proc.parent = &debugger;
	debugger.children = &target;
	target.all_next = &init_proc;
	process_test_set_registry(&shell);

	tree_irq = spin_lock_irqsave(&process_tree_lock);
	reparent_children(&debugger);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	CHECK(init_proc.parent == &process0);
	CHECK(target.parent == &init_proc);
	CHECK(process0.children == &init_proc);
	CHECK(init_proc.children == &target);
	process0.children = NULL;
}

int
main(void)
{
	test_return_takes_back();
	test_trap_as_tracer_ends();
	test_tracer_dies();
	test_next_tracer();
	test_queued();
	test_sent_before();
	test_joined_stop();
	test_between_halves();
	test_continue_comes();
	test_orphaned_while_taken();
	test_tracer_dies_orphaned();
	test_orphaned_sigstop();
	test_orphaned_traced();
	test_orphaned_joins_stop();
	test_continue_counted();
	test_refused_when_full();
	test_late_continue();
	test_traced_in_call_pass_and_mark();
	test_stops_meet();
	test_further_stop();
	test_tracer_gone_after_wait();
	test_step_after_wait();
	test_ends_while_waiting();
	test_answers_kept();
	test_request_answer();
	test_left_record();
	test_init_traced_exit();
	printf("ptrace-attach-stop-host-test: PASS\n");
	return 0;
}
