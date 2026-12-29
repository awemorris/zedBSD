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

#ifdef PTRACE_ATTACH_STOP_TEST_SOURCE
#include PTRACE_ATTACH_STOP_TEST_SOURCE
#else
#include "../src/kern/proc/process.c"
#endif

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

/* How often a step and the debug points were taken back, and the IRQ state. */
static unsigned steps_taken_back;
static unsigned points_taken_back;
static int irq_on;

struct thread *thread_current(void) { return current_thread; }
void sched_interrupt(struct thread *thread) { (void)thread; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
void tty_detach_process(struct process *process) { (void)process; }
int
hal_task_set_single_step(hal_task_t task, int enable)
{
	CHECK(task == (hal_task_t)&target_thread);
	if (!enable)
		steps_taken_back++;
	return 0;
}

int
hal_task_set_debug_points(hal_task_t task,
    const struct hal_debug_point *points, unsigned count)
{
	CHECK(task == (hal_task_t)&target_thread);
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
 * thread began, with its tracer there or gone.  In a call, a live tracer is
 * then shown the attach's SIGSTOP as its own stop; if the tracer died during
 * the open stop, no untraced stop begins.  The mark is spent either way, so a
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
		 * The debugger was there to the end: on user return the open
		 * stop was joined, and in a call it ended first so the attach
		 * signal was reported as a second stop.
		 */
		CHECK(stops == (in_call ? 2U : 1U) && case_at > 1);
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
	test_late_continue();
	test_traced_in_call_pass_and_mark();
	printf("ptrace-attach-stop-host-test: PASS\n");
	return 0;
}
