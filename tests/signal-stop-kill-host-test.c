/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs signal_stop_before_return() of the kernel on the host and checks
 * how a pending SIGKILL, or a kill that arrives while the process is
 * stopped, interacts with a pending stop signal: a kill ends the call
 * without taking the stop, and one that comes during the stop turns the
 * result into an interrupt.  The ordinary stop cases are checked too.
 *
 * signal_deliver_on_user_return() is run too, for a thread that exec retires
 * (D1, D2): it takes no signal but a kill, also when the retirement comes
 * while the thread is stopped (D3) or in a stop of the tracer (D4).
 *
 * A caught stop signal of the terminal is taken by the thread for its handler
 * (O3).
 *
 * A signal sent to the process that ends a system call becomes the calling
 * thread's: one thread alone is interrupted by it (T1), each instance of a
 * queued signal goes to one thread (T2), and a timer notification is completed
 * once (T4, T6).  It stays with the process when its action is the default
 * (T3), when the thread has the same signal already (T5) or retires (T7,
 * T10).  A stop taken in the same call comes first: the signal is looked at
 * again after it (T6, T8, T9), and one that came only during the stop is left
 * to the redispatched call (T11).  A signal another thread waits for with
 * sigtimedwait() is left to it (T12), and a sigtimedwait() ended by another
 * signal is noted as told of one (T13).
 *
 * What the two give process_stop_for_signal() is checked (C1): the SIGCONTs
 * counted when the signal was taken, read with the process lock held.  The
 * mask of a sigsuspend() stays in force until the stop is over (C2), so that
 * a signal it blocks is still taken after it (C3).  Whether a stop is begun
 * at all is checked in tests/ptrace-attach-stop-host-test.c.
 *
 * signal_job_stop_current() is run too (J1-J17): a stop signal taken inside a
 * system call of a traced process is reported to the tracer, and what the
 * tracer chooses decides what happens, as it does at the return to user mode.
 *
 * The kernel source src/kern/proc/signal.c is included into this file.  The
 * spin locks are replaced by ones that record which lock is held,
 * process_stop_for_signal(), process_stop_current(), process_stop_requested()
 * and process_trace_stop() are replaced by recorders that run hooks of the
 * test, and every other symbol the file names, which these paths never
 * call, is a trap.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_CHECKPOINTS -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc \
 *      -Isrc tests/signal-stop-kill-host-test.c \
 *      -o build/tmp/signal-stop-kill-host-test
 *   build/tmp/signal-stop-kill-host-test
 *
 * The last line is "signal-stop-kill-host-test: PASS".
 */

#ifdef SIGNAL_STOP_KILL_TEST_SOURCE
#include SIGNAL_STOP_KILL_TEST_SOURCE
#else
#include "../src/kern/proc/signal.c"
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

/* The lock this test sees held, and how many times it was taken. */
static struct spinlock *held_lock;
static unsigned lock_takes;
static unsigned lock_releases;

/* Set for a case where another CPU sends a SIGCONT just after a lock is let go. */
static int continue_after_unlock;

static struct process process;
static struct thread thread;

/* A second thread of the process, for the cases where two take signals. */
static struct thread other;

/* The thread that runs: what curthread answers. */
static struct thread *current = &thread;

/* The timer completions made, and what the last one named. */
static unsigned timer_calls;
static unsigned timer_slot;
static uint32_t timer_generation;

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	CHECK(held_lock == NULL);
	held_lock = lock;
	lock_takes++;
	return 0x5aUL;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	CHECK(held_lock == lock);
	CHECK(irq == 0x5aUL);
	held_lock = NULL;
	lock_releases++;
	if (continue_after_unlock)
		process.continue_sequence++;
}

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* Symbols signal.c names that these paths never call. */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(copyin);
UNUSED_STUB(copyout);
UNUSED_STUB(cred_is_superuser);
UNUSED_STUB(cred_process_ref);
UNUSED_STUB(cred_release);
UNUSED_STUB(hal_irq_disable);
UNUSED_STUB(hal_irq_enable);
UNUSED_STUB(hal_task_signal_discard);
UNUSED_STUB(hal_task_signal_enter);
UNUSED_STUB(kern_freeze_user_return);
UNUSED_STUB(kern_logf);
UNUSED_STUB(kern_thread_sleep_signal_locked);
UNUSED_STUB(process0);
UNUSED_STUB(process_continue);
UNUSED_STUB(process_find_next_ref);
UNUSED_STUB(process_release);
/* Fails if run: only the return to user mode calls it, which no case here takes. */
UNUSED_STUB(process_trace_withdraw_current);
UNUSED_STUB(sched_accounting_kernel_enter);
UNUSED_STUB(sched_accounting_kernel_leave);
UNUSED_STUB(sched_interrupt);
UNUSED_STUB(sched_preempt_point);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_ticks);
UNUSED_STUB(thread_exit);

struct thread *
thread_current(void)
{
	return current;
}

/* Records a completion, which the kernel makes without the process lock. */
void
process_timer_notification_complete(
	struct process *notified,
	unsigned slot,
	uint32_t generation)
{
	CHECK(notified == &process);
	CHECK(held_lock == NULL);
	timer_calls++;
	timer_slot = slot;
	timer_generation = generation;
}

/* A frame is never built for a retired thread. */
static unsigned frame_reads;

int
hal_task_get_user_context(uintptr_t *pc, uintptr_t *sp, intptr_t *retval)
{
	(void)pc;
	(void)sp;
	(void)retval;
	frame_reads++;
	CHECK(0);
	return -1;
}

/* A fatal signal ends the call; the test resumes where it set the jump. */
static void *exit_jump[5];
static unsigned exit_calls;
static int exit_signo;

void
exit1_signal(int signo)
{
	exit_calls++;
	exit_signo = signo;
	__builtin_longjmp(exit_jump, 1);
}

/*
 * The order in which the stop stubs were called: a stop records its signal
 * (zero for the end of an open stop), and a trace stop records EVENT_TRACE.
 */
#define EVENT_TRACE (-100)
#define EVENT_MAX 16
static int events[EVENT_MAX];
static unsigned event_count;

static void
event_add(int event)
{
	CHECK(event_count < EVENT_MAX);
	events[event_count++] = event;
}

/* Whether a stop is open, and what process_stop_current() records. */
static int stop_open;
static unsigned open_stop_calls;
static void (*open_stop_hook)(void);

int
process_stop_requested(const struct thread *t)
{
	(void)t;
	CHECK(held_lock == NULL);
	return stop_open;
}

void
process_stop_current(int signo)
{
	CHECK(held_lock == NULL);
	open_stop_calls++;
	event_add(signo);
	if (open_stop_hook != NULL)
		open_stop_hook();
}

/* What the stop stub saw, and what the test makes happen during the stop. */
static unsigned stop_calls;
static int stop_signo;
static unsigned stop_sequence;
static void (*stop_hook)(void);

void
process_stop_for_signal(int signo, unsigned continue_sequence)
{
	/* The kernel takes the process tree lock, which ranks before a process's. */
	CHECK(held_lock == NULL);
	stop_calls++;
	stop_signo = signo;
	stop_sequence = continue_sequence;
	event_add(signo);
	if (stop_hook != NULL)
		stop_hook();
}

/* What the trace-stop stub saw, and what the test makes happen in it. */
static unsigned trace_calls;
static int trace_result;
static int trace_kind;
static int trace_signo;
static siginfo_t trace_info;
static void (*trace_hook)(void);

int
process_trace_stop(int kind, int signo, const siginfo_t *info)
{
	CHECK(held_lock == NULL);
	trace_calls++;
	trace_kind = kind;
	trace_signo = signo;
	if (info != NULL)
		trace_info = *info;
	event_add(EVENT_TRACE);
	if (trace_hook != NULL)
		trace_hook();
	return trace_result;
}

/* A SIGCONT arrives while the process is stopped for its tracer. */
static void
hook_trace_continue(void)
{
	process.continue_sequence++;
}

/* A kill sent to the process while it is stopped. */
static void
hook_process_kill(void)
{
	process.signal_pending |= SIGNAL_BIT(SIGKILL);
}

/* An exec asks the thread to retire while the process is stopped. */
static void
hook_retire(void)
{
	thread.terminate_requested = 1;
}

/* A retirement and a kill come together. */
static void
hook_retire_and_kill(void)
{
	thread.terminate_requested = 1;
	process.signal_pending |= SIGNAL_BIT(SIGKILL);
}

/* Starts each case from a live process with nothing pending. */
static void
reset(void)
{
	memset(&process, 0, sizeof(process));
	memset(&thread, 0, sizeof(thread));
	memset(&other, 0, sizeof(other));
	current = &thread;
	timer_calls = 0;
	timer_slot = 0;
	timer_generation = 0;
	process.state = PROCESS_RUNNING;
	process.threads = &thread;
	thread.proc = &process;
	held_lock = NULL;
	lock_takes = 0;
	lock_releases = 0;
	stop_calls = 0;
	stop_signo = 0;
	stop_sequence = 0;
	stop_hook = NULL;
	stop_open = 0;
	open_stop_calls = 0;
	open_stop_hook = NULL;
	event_count = 0;
	continue_after_unlock = 0;
	trace_calls = 0;
	trace_result = -1;
	trace_kind = -1;
	trace_signo = 0;
	memset(&trace_info, 0, sizeof(trace_info));
	trace_hook = NULL;
	frame_reads = 0;
	exit_calls = 0;
	exit_signo = 0;
}

/* Marks a signal pending for the process, as the sender does. */
static void
send_process(int signo)
{
	process.signal_pending |= SIGNAL_BIT(signo);
	process.signal_unqueued_pending |= SIGNAL_BIT(signo);
}

/* The stop signals of a terminal. */
static const int terminal_stops[3] = { SIGTSTP, SIGTTIN, SIGTTOU };

/* A caught stop signal of the terminal is taken for its handler. */
static void
test_caught(int signo)
{
	/* O3. */
	reset();
	send_process(signo);
	process.signal_actions[signo].handler = 0x1000U;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK(thread.signal_pending == SIGNAL_BIT(signo));
}

/* Marks a caught signal pending for the process. */
static void
send_caught(int signo)
{
	send_process(signo);
	process.signal_actions[signo].handler = 0x1000U;
}

/* Puts the second thread in the process. */
static void
add_other(void)
{
	thread.proc_next = &other;
	other.proc = &process;
}

/* Runs the end of a call of one thread. */
static enum signal_stop_return_result
end_call(struct thread *caller)
{
	enum signal_stop_return_result result;

	current = caller;
	result = signal_stop_before_return(caller);
	current = &thread;
	CHECK(held_lock == NULL);

	/* Reports what the call is told. */
	return result;
}

/* A SIGCONT during the stop discards the pending stop signals. */
static void
hook_continue(void)
{
	process.signal_pending &= ~SIGNAL_BIT(SIGTSTP);
	process.signal_unqueued_pending &= ~SIGNAL_BIT(SIGTSTP);
	process.continue_sequence++;
}

/* The signal is still the process's during the stop, and no timer is done. */
static void
hook_look(void)
{
	CHECK((process.signal_pending & SIGNAL_BIT(SIGUSR1)) != 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(SIGUSR1)) == 0);
	CHECK(timer_calls == 0);
}

/* Another thread takes the signal while the process is stopped. */
static void
hook_taken(void)
{
	hook_look();
	process.signal_pending &= ~SIGNAL_BIT(SIGUSR1);
	process.signal_unqueued_pending &= ~SIGNAL_BIT(SIGUSR1);
}

/* A signal is sent while the process is stopped. */
static void
hook_send(void)
{
	send_process(SIGUSR1);
}

/* A signal of the process that ends a call goes to one thread alone. */
static void
test_claim_one(void)
{
	/* T1: two threads, one SIGUSR1. */
	reset();
	add_other();
	send_caught(SIGUSR1);
	process.signal_info[SIGUSR1].pid = 77;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_pending == SIGNAL_BIT(SIGUSR1));
	CHECK(thread.signal_info[SIGUSR1].pid == 77);
	CHECK(process.signal_pending == 0);
	CHECK(end_call(&other) == SIGNAL_STOP_RETURN_NONE);
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);

	/* T2: two instances of a queued signal, one for each thread. */
	reset();
	add_other();
	process.signal_actions[SIGRTMIN].handler = 0x1000U;
	process.signal_pending = SIGNAL_BIT(SIGRTMIN);
	process.signal_queue_count = 2;
	process.signal_queue[0].signo = SIGRTMIN;
	process.signal_queue[0].info.value = 1U;
	process.signal_queue[1].signo = SIGRTMIN;
	process.signal_queue[1].info.value = 2U;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGRTMIN));
	CHECK(end_call(&other) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_info[SIGRTMIN].value == 1U);
	CHECK(other.signal_info[SIGRTMIN].value == 2U);
	CHECK(process.signal_pending == 0);
	CHECK(process.signal_queue_count == 0);

	/* T3: a default action stays with the process. */
	reset();
	send_process(SIGTERM);
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGTERM));
	CHECK(thread.signal_pending == 0);

	/* T4: a timer notification is completed once, and not again. */
	reset();
	send_caught(SIGUSR1);
	process.signal_info[SIGUSR1].code = SI_TIMER;
	process.signal_info[SIGUSR1].timer_slot = 3;
	process.signal_info[SIGUSR1].timer_generation = 9;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(timer_calls == 1);
	CHECK(timer_slot == 3);
	CHECK(timer_generation == 9);
	CHECK(thread.signal_info[SIGUSR1].code == SI_TIMER);
	CHECK(thread.signal_info[SIGUSR1].timer_generation == 0);

	/* T5: the thread has the signal already; neither record moves. */
	reset();
	send_caught(SIGUSR1);
	process.signal_info[SIGUSR1].pid = 5;
	thread.signal_pending = SIGNAL_BIT(SIGUSR1);
	thread.signal_info[SIGUSR1].pid = 6;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_info[SIGUSR1].pid == 6);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGUSR1));
	CHECK(process.signal_info[SIGUSR1].pid == 5);

	/* T7: a thread that exec retires leaves the signal. */
	reset();
	send_caught(SIGUSR1);
	thread.terminate_requested = 1;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGUSR1));
	CHECK(thread.signal_pending == 0);
}

/* A stop taken in the same call comes before the signal is taken. */
static void
test_claim_after_stop(void)
{
	/* T6: the signal is taken after the stop, and completed once. */
	reset();
	send_process(SIGSTOP);
	send_caught(SIGUSR1);
	process.signal_info[SIGUSR1].code = SI_TIMER;
	process.signal_info[SIGUSR1].timer_generation = 9;
	stop_hook = hook_look;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 1);
	CHECK(timer_calls == 1);
	CHECK(thread.signal_pending == SIGNAL_BIT(SIGUSR1));
	CHECK(process.signal_pending == 0);

	/* T8: a SIGCONT discards the other stop signal during the stop. */
	reset();
	send_process(SIGSTOP);
	send_caught(SIGTSTP);
	stop_hook = hook_continue;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
	CHECK(thread.signal_pending == 0);

	/* T9: another thread takes the signal during the stop. */
	reset();
	send_process(SIGSTOP);
	send_caught(SIGUSR1);
	stop_hook = hook_taken;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(thread.signal_pending == 0);

	/* T10: a retirement during the stop leaves the signal. */
	reset();
	send_process(SIGSTOP);
	send_caught(SIGUSR1);
	stop_hook = hook_retire;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGUSR1));
	CHECK(thread.signal_pending == 0);

	/* T11: a signal that comes only during the stop is left. */
	reset();
	send_process(SIGSTOP);
	process.signal_actions[SIGUSR1].handler = 0x1000U;
	stop_hook = hook_send;
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGUSR1));
	CHECK(thread.signal_pending == 0);
}

/* The signals sigtimedwait() waits for, and a wait another signal ends. */
static void
test_claim_waits(void)
{
	struct signal_info info;
	int signo;

	/* T12: another thread waits for the signal. */
	reset();
	add_other();
	send_caught(SIGUSR1);
	other.signal_waiting = 1;
	other.signal_wait_set = SIGNAL_BIT(SIGUSR1);
	CHECK(end_call(&thread) == SIGNAL_STOP_RETURN_NONE);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGUSR1));

	/* T13: a wait for SIGUSR2 ends for SIGUSR1, and notes it. */
	reset();
	send_caught(SIGUSR1);
	CHECK(signal_timedwait(&thread, SIGNAL_BIT(SIGUSR2), 0, 0, &info,
	    &signo) == EINTR);
	CHECK(thread.signal_interrupted == 1);
	CHECK(held_lock == NULL);
}

/*
 * The stop is asked for with the SIGCONTs counted when the signal was taken,
 * not with one that comes after.
 */
static void
test_stop_given(void)
{
	/* C1: at the end of a call. */
	reset();
	process.continue_sequence = 7;
	continue_after_unlock = 1;
	send_process(SIGTSTP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGTSTP);
	CHECK(stop_sequence == 7);
	CHECK(held_lock == NULL);

	/* C1: on the way to user mode. */
	reset();
	process.continue_sequence = 7;
	continue_after_unlock = 1;
	send_process(SIGTSTP);
	signal_deliver_on_user_return();
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGTSTP);
	CHECK(stop_sequence == 7);
	CHECK(held_lock == NULL);
}

/* The mask of a sigsuspend() stays in force until the stop is over. */
static void
test_suspended_stop(void)
{
	/* C2: the mask of the wait is put back once nothing is pending. */
	reset();
	thread.signal_suspended = 1;
	thread.signal_suspend_mask = SIGNAL_BIT(SIGUSR1);
	send_process(SIGTSTP);
	signal_deliver_on_user_return();
	CHECK(stop_calls == 1);
	CHECK(exit_calls == 0);
	CHECK(thread.signal_suspended == 0);
	CHECK(thread.signal_mask == SIGNAL_BIT(SIGUSR1));
	CHECK(held_lock == NULL);

	/* C3: a signal the mask of the wait blocks is taken after the stop. */
	reset();
	thread.signal_suspended = 1;
	thread.signal_suspend_mask = SIGNAL_BIT(SIGXCPU);
	send_process(SIGTSTP);
	send_process(SIGXCPU);
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(stop_calls == 1);
	CHECK(exit_calls == 1);
	CHECK(exit_signo == SIGXCPU);
	CHECK(held_lock == NULL);
}

/*
 * A stop signal taken inside a system call of a traced process is reported to
 * the tracer, and what the tracer chooses decides what happens next.
 */
static void
test_job_stop_traced(void)
{
	/*
	 * J1: a stop signal taken inside a system call of a traced process is
	 * reported to the tracer with what the sender described, and the
	 * tracer's zero drops it: no stop, and the call is redispatched.
	 */
	reset();
	process.traced = 1;
	send_process(SIGSTOP);
	process.signal_info[SIGSTOP].pid = 77;
	process.signal_info[SIGSTOP].code = SI_USER;
	trace_result = 0;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(trace_calls == 1);
	CHECK(trace_kind == PTRACE_STOP_SIGNAL);
	CHECK(trace_signo == SIGSTOP);
	CHECK(trace_info.si_signo == SIGSTOP);
	CHECK(trace_info.si_pid == 77);
	CHECK(trace_info.si_code == SI_USER);
	CHECK(stop_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGSTOP)) == 0);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(held_lock == NULL);

	/*
	 * J2: the tracer passes the same stop signal on: process_stop_for_signal()
	 * runs after the report with the saved SIGCONT count, and the call is
	 * redispatched.
	 */
	reset();
	process.traced = 1;
	process.continue_sequence = 5;
	send_process(SIGSTOP);
	trace_result = SIGSTOP;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(trace_calls == 1);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
	CHECK(stop_sequence == 5);
	CHECK(event_count == 2);
	CHECK(events[0] == EVENT_TRACE);
	CHECK(events[1] == SIGSTOP);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(held_lock == NULL);

	/*
	 * J3: the tracer puts a fatal signal in place of the stop: the call
	 * is interrupted, and the return to user mode delivers it without a
	 * second report or a second timer completion.
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	process.signal_info[SIGTSTP].pid = 78;
	process.signal_info[SIGTSTP].code = SI_TIMER;
	process.signal_info[SIGTSTP].timer_slot = 4;
	process.signal_info[SIGTSTP].timer_generation = 11;
	trace_result = SIGTERM;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(trace_calls == 1);
	CHECK(stop_calls == 0);
	CHECK(timer_calls == 1);
	CHECK(thread.signal_trace_signo == SIGTERM);
	CHECK(thread.signal_trace_info.pid == 78);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGTERM)) == 0);
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(exit_calls == 1);
	CHECK(exit_signo == SIGTERM);
	CHECK(trace_calls == 1);
	CHECK(timer_calls == 1);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(held_lock == NULL);

	/*
	 * J3b: when a tracer replaces the stop, signal_stop_before_return()
	 * returns INTERRUPT at once without claiming another pending caught
	 * signal from the process.
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	send_caught(SIGUSR1);
	trace_result = SIGTERM;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_trace_signo == SIGTERM);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGUSR1)) != 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(SIGUSR1)) == 0);
	CHECK(held_lock == NULL);

	/* J4: the tracer chooses a signal the process ignores: it is dropped. */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	process.signal_actions[SIGUSR1].handler = (uintptr_t)SIG_IGN;
	trace_result = SIGUSR1;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(thread.signal_trace_signo == 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(SIGUSR1)) == 0);
	CHECK(stop_calls == 0);
	CHECK(held_lock == NULL);

	/* J5: the tracer chooses a signal the thread blocks: it stays pending. */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	process.signal_info[SIGTSTP].pid = 79;
	process.signal_info[SIGTSTP].code = SI_TIMER;
	process.signal_info[SIGTSTP].timer_generation = 12;
	thread.signal_mask = SIGNAL_BIT(SIGUSR1);
	trace_result = SIGUSR1;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(thread.signal_trace_signo == 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(SIGUSR1)) != 0);
	CHECK(thread.signal_info[SIGUSR1].pid == 79);
	CHECK(thread.signal_info[SIGUSR1].timer_generation == 0);
	CHECK(stop_calls == 0);
	CHECK(held_lock == NULL);

	/*
	 * J6: a signal the tracer already chose waits for user mode: no
	 * second stop is taken, so the first is not overwritten.
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	thread.signal_trace_signo = SIGUSR1;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(trace_calls == 0);
	CHECK(stop_calls == 0);
	CHECK(thread.signal_trace_signo == SIGUSR1);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGTSTP)) != 0);
	CHECK(held_lock == NULL);

	/* J7: a kill that comes during the report ends the call, leaving no signal. */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	trace_result = SIGTERM;
	trace_hook = hook_process_kill;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(stop_calls == 0);
	CHECK(held_lock == NULL);

	/* J7b: a retirement that comes during the report leaves no signal either. */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	trace_result = SIGTERM;
	trace_hook = hook_retire;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(stop_calls == 0);
	CHECK(held_lock == NULL);

	/*
	 * J8: a stop that is still open is left to process_trace_stop(), which
	 * ends it before the report under the lock the report is made under.
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	stop_open = 1;
	trace_result = 0;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(open_stop_calls == 0);
	CHECK(event_count == 1);
	CHECK(events[0] == EVENT_TRACE);
	CHECK(held_lock == NULL);

	/* J9: a kill outranks the signal the tracer chose. */
	reset();
	send_process(SIGKILL);
	thread.signal_trace_signo = SIGUSR1;
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(exit_calls == 1);
	CHECK(exit_signo == SIGKILL);
	CHECK(held_lock == NULL);

	/* J10: a process nobody traces stops without a report, as before. */
	reset();
	send_process(SIGSTOP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(trace_calls == 0);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
	CHECK(event_count == 1);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(held_lock == NULL);

	/* J11: a tracer that went away before the report leaves an ordinary stop. */
	reset();
	process.traced = 1;
	process.continue_sequence = 9;
	send_process(SIGTSTP);
	trace_result = -1;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(trace_calls == 1);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGTSTP);
	CHECK(stop_sequence == 9);
	CHECK(held_lock == NULL);

	/*
	 * J12: the tracer chooses a signal the process handles: the call is
	 * interrupted, and the signal waits for the return to user mode.
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	process.signal_actions[SIGUSR1].handler = (uintptr_t)0x1000U;
	trace_result = SIGUSR1;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(thread.signal_trace_signo == SIGUSR1);
	CHECK(trace_calls == 1);
	CHECK(held_lock == NULL);

	/* J12b: signal_exec() clears any waiting replacement signal. */
	signal_exec(&process);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(thread.signal_trace_info.pid == 0);
	CHECK(held_lock == NULL);

	/* J13: the tracer replaces SIGSTOP by another default stop signal. */
	reset();
	process.traced = 1;
	send_process(SIGSTOP);
	trace_result = SIGTSTP;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGTSTP);
	CHECK(held_lock == NULL);

	/*
	 * J14: when SIGCONT advances continue_sequence during the trace stop,
	 * a default stop signal the tracer passes on still receives the saved
	 * sequence so process_stop_for_signal() suppresses it.
	 */
	reset();
	process.traced = 1;
	process.continue_sequence = 12;
	send_process(SIGSTOP);
	trace_hook = hook_trace_continue;
	trace_result = SIGTSTP;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(process.continue_sequence == 13);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGTSTP);
	CHECK(stop_sequence == 12);
	CHECK(held_lock == NULL);

	/*
	 * J15: replacing a stop with SIGTRAP does not offer SIGTRAP to the
	 * tracer a second time on return to user mode (even though an
	 * ordinary SIGTRAP is always offered before its disposition is read).
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	trace_result = SIGTRAP;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(trace_calls == 1);
	CHECK(thread.signal_trace_signo == SIGTRAP);
	process.signal_actions[SIGTRAP].handler = (uintptr_t)SIG_IGN;
	signal_deliver_on_user_return();
	CHECK(trace_calls == 1);
	CHECK(thread.signal_trace_signo == 0);
	CHECK(held_lock == NULL);

	/*
	 * J16: the tracer passes on a stop signal the process handles: no stop
	 * begins, and the signal waits for the handler.
	 */
	reset();
	process.traced = 1;
	send_process(SIGSTOP);
	process.signal_actions[SIGTSTP].handler = (uintptr_t)0x1000U;
	trace_result = SIGTSTP;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 0);
	CHECK(thread.signal_trace_signo == SIGTSTP);
	CHECK(held_lock == NULL);

	/*
	 * J17: the blocked signal the tracer chose is pending on the thread
	 * already: the record of the one pending is kept.
	 */
	reset();
	process.traced = 1;
	send_process(SIGTSTP);
	process.signal_info[SIGTSTP].pid = 79;
	thread.signal_mask = SIGNAL_BIT(SIGUSR1);
	thread.signal_pending = SIGNAL_BIT(SIGUSR1);
	thread.signal_info[SIGUSR1].pid = 6;
	trace_result = SIGUSR1;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK((thread.signal_pending & SIGNAL_BIT(SIGUSR1)) != 0);
	CHECK(thread.signal_info[SIGUSR1].pid == 6);
	CHECK(held_lock == NULL);
}

int
main(void)
{
	unsigned index;

	/* S-a: a kill for the process wins over a stop; no stop is taken. */
	reset();
	send_process(SIGKILL);
	send_process(SIGSTOP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGSTOP)) != 0);
	CHECK(held_lock == NULL);

	/* S-a2: the same for a kill and a stop sent to the thread. */
	reset();
	thread.signal_pending = SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(SIGSTOP)) != 0);
	CHECK(held_lock == NULL);

	/* S-b: a kill that comes during the stop ends the call. */
	reset();
	send_process(SIGSTOP);
	stop_hook = hook_process_kill;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGSTOP)) == 0);
	CHECK(held_lock == NULL);

	/* S-b2: a retirement that comes during the stop ends the call. */
	reset();
	send_process(SIGSTOP);
	stop_hook = hook_retire;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 1);
	CHECK(held_lock == NULL);

	/* S-c: a plain stop lets the syscall be redispatched. */
	reset();
	send_process(SIGSTOP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
	CHECK(held_lock == NULL);

	/* S-d: a caught signal beside the stop interrupts the call. */
	reset();
	send_process(SIGSTOP);
	send_process(SIGINT);
	process.signal_actions[SIGINT].handler = 0x1000U;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 1);
	CHECK(held_lock == NULL);

	/* S-e: nothing pending returns without stopping. */
	reset();
	CHECK(signal_stop_before_return(&thread) == SIGNAL_STOP_RETURN_NONE);
	CHECK(stop_calls == 0);
	CHECK(held_lock == NULL);

	/* S-f: a default stop signal other than SIGSTOP stops too. */
	reset();
	send_process(SIGTSTP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGTSTP);
	CHECK(held_lock == NULL);

	/*
	 * D1: a thread that exec retires takes no signal but a kill; a
	 * handled signal stays pending for the new image.
	 */
	reset();
	send_process(SIGINT);
	process.signal_actions[SIGINT].handler = 0x1000U;
	thread.terminate_requested = 1;
	signal_deliver_on_user_return();
	CHECK(frame_reads == 0);
	CHECK(exit_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGINT)) != 0);
	CHECK(held_lock == NULL);

	/* D2: a kill is still taken by a thread that exec retires. */
	reset();
	send_process(SIGKILL);
	send_process(SIGINT);
	process.signal_actions[SIGINT].handler = 0x1000U;
	thread.terminate_requested = 1;
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(exit_calls == 1);
	CHECK(exit_signo == SIGKILL);
	CHECK(frame_reads == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGINT)) != 0);
	CHECK(held_lock == NULL);

	/*
	 * D3: the retirement comes during a default stop, which the delivery
	 * took first.  The stop is taken, the handled signal after it is
	 * not, and no frame is built.  (SIGXCPU numbers above SIGSTOP; a
	 * lower signal such as SIGINT would be taken before the stop.)
	 */
	reset();
	send_process(SIGSTOP);
	send_process(SIGXCPU);
	process.signal_actions[SIGXCPU].handler = 0x1000U;
	stop_hook = hook_retire;
	signal_deliver_on_user_return();
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
	CHECK(frame_reads == 0);
	CHECK(exit_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGSTOP)) == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGXCPU)) != 0);
	CHECK(thread.terminate_requested == 1);
	CHECK(held_lock == NULL);

	/*
	 * D4: the retirement comes during the stop of the tracer, which
	 * asks for no signal to be delivered; the delivery starts again and
	 * takes nothing but a kill.
	 */
	reset();
	process.traced = 1;
	send_process(SIGINT);
	send_process(SIGXCPU);
	process.signal_actions[SIGINT].handler = 0x1000U;
	process.signal_actions[SIGXCPU].handler = 0x1000U;
	trace_result = 0;
	trace_hook = hook_retire;
	signal_deliver_on_user_return();
	CHECK(trace_calls == 1);
	CHECK(stop_calls == 0);
	CHECK(frame_reads == 0);
	CHECK(exit_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGXCPU)) != 0);
	CHECK(held_lock == NULL);

	/* D5: a kill that comes during the stop of the tracer is still taken. */
	reset();
	process.traced = 1;
	send_process(SIGINT);
	process.signal_actions[SIGINT].handler = 0x1000U;
	trace_result = 0;
	trace_hook = hook_retire_and_kill;
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(exit_calls == 1);
	CHECK(exit_signo == SIGKILL);
	CHECK(frame_reads == 0);
	CHECK(held_lock == NULL);

	/* O3: a caught stop signal of the terminal. */
	for (index = 0; index < 3; index++)
		test_caught(terminal_stops[index]);

	/* C1 to C3: what the stop is asked for, and the mask of a wait. */
	test_stop_given();
	test_suspended_stop();

	/* T1 to T13: who takes a signal of the process that ends a call. */
	test_claim_one();
	test_claim_after_stop();
	test_claim_waits();

	/* J1 to J17: traced stops inside a system call. */
	test_job_stop_traced();

	printf("signal-stop-kill-host-test: PASS\n");
	return 0;
}
