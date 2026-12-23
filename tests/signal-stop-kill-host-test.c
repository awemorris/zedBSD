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
 * Both are run for a process of an orphaned group (O1 to O10): a terminal
 * stop signal it takes by default is dropped, whoever sent it, and SIGSTOP or
 * a stop for the tracer is not.
 *
 * The kernel source src/kern/proc/signal.c is included into this file.  The
 * spin locks are replaced by ones that record which lock is held,
 * process_stop_current() is replaced by a recorder that runs a hook of the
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
UNUSED_STUB(process_stop_requested);
UNUSED_STUB(process_timer_notification_complete);
/* Fails if run: only the return to user mode calls it, which no case here takes. */
UNUSED_STUB(process_trace_withdraw_current);
UNUSED_STUB(sched_accounting_kernel_enter);
UNUSED_STUB(sched_accounting_kernel_leave);
UNUSED_STUB(sched_interrupt);
UNUSED_STUB(sched_preempt_point);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_ticks);
UNUSED_STUB(thread_exit);

static struct process process;
static struct thread thread;

struct thread *
thread_current(void)
{
	return &thread;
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

/* What the stop stub saw, and what the test makes happen during the stop. */
static unsigned stop_calls;
static int stop_signo;
static void (*stop_hook)(void);

void
process_stop_current(int signo)
{
	CHECK(held_lock == NULL);
	stop_calls++;
	stop_signo = signo;
	if (stop_hook != NULL)
		stop_hook();
}

/* Whether the group of the process is orphaned, and how often that was asked. */
static int group_orphaned;
static unsigned orphan_asks;

int
process_pgrp_is_orphaned(const struct process *asked)
{
	/* The kernel takes the process tree lock, which ranks before a process's. */
	CHECK(held_lock == NULL);
	CHECK(asked == &process);
	orphan_asks++;
	return group_orphaned;
}

/* What the trace-stop stub saw, and what the test makes happen in it. */
static unsigned trace_calls;
static int trace_result;
static void (*trace_hook)(void);

int
process_trace_stop(int kind, int signo, const siginfo_t *info)
{
	(void)kind;
	(void)signo;
	(void)info;
	CHECK(held_lock == NULL);
	trace_calls++;
	if (trace_hook != NULL)
		trace_hook();
	return trace_result;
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
	process.state = PROCESS_RUNNING;
	process.threads = &thread;
	thread.proc = &process;
	held_lock = NULL;
	lock_takes = 0;
	lock_releases = 0;
	stop_calls = 0;
	stop_signo = 0;
	stop_hook = NULL;
	group_orphaned = 0;
	orphan_asks = 0;
	trace_calls = 0;
	trace_result = -1;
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

/* A terminal stop signal taken by default does not stop an orphaned group. */
static void
test_orphaned(int signo)
{
	/* O1: at the end of a call it is dropped, and the call goes on. */
	reset();
	group_orphaned = 1;
	send_process(signo);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 0);
	CHECK(orphan_asks == 1);
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK(held_lock == NULL);

	/* O2: a caught signal beside it still interrupts the call. */
	reset();
	group_orphaned = 1;
	send_process(signo);
	send_process(SIGINT);
	process.signal_actions[SIGINT].handler = 0x1000U;
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_INTERRUPT);
	CHECK(stop_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGINT)) != 0);

	/* O3: a caught one is left for its handler. */
	reset();
	group_orphaned = 1;
	send_process(signo);
	process.signal_actions[signo].handler = 0x1000U;
	CHECK(signal_stop_before_return(&thread) == SIGNAL_STOP_RETURN_NONE);
	CHECK(stop_calls == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) != 0);

	/* O4: a traced process stops for its tracer, which resumes it. */
	reset();
	group_orphaned = 1;
	process.traced = 1;
	send_process(signo);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == signo);

	/* O5: on the way to user mode it is dropped, and the mask of a wait is put back. */
	reset();
	group_orphaned = 1;
	send_process(signo);
	thread.signal_suspended = 1;
	thread.signal_suspend_mask = SIGNAL_BIT(SIGUSR1);
	signal_deliver_on_user_return();
	CHECK(stop_calls == 0);
	CHECK(exit_calls == 0);
	CHECK(frame_reads == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK(thread.signal_suspended == 0);
	CHECK(thread.signal_mask == SIGNAL_BIT(SIGUSR1));
	CHECK(held_lock == NULL);

	/* O6: the same for one sent to the thread, and the next signal is taken. */
	reset();
	group_orphaned = 1;
	thread.signal_pending = SIGNAL_BIT(signo);
	send_process(SIGXCPU);
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(stop_calls == 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK(exit_calls == 1);
	CHECK(exit_signo == SIGXCPU);

	/* O7: the tracer sees it, and passing it on does not stop the process again. */
	reset();
	group_orphaned = 1;
	process.traced = 1;
	send_process(signo);
	trace_result = signo;
	signal_deliver_on_user_return();
	CHECK(trace_calls == 1);
	CHECK(stop_calls == 0);
	CHECK(held_lock == NULL);

	/* O8: a blocked one is judged when it is unblocked, not when it is sent. */
	reset();
	group_orphaned = 1;
	send_process(signo);
	thread.signal_mask = SIGNAL_BIT(signo);
	signal_deliver_on_user_return();
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) != 0);
	group_orphaned = 0;
	thread.signal_mask = 0;
	signal_deliver_on_user_return();
	CHECK(stop_calls == 1);
	CHECK(stop_signo == signo);
	CHECK(held_lock == NULL);
}

/* SIGSTOP stops an orphaned group too. */
static void
test_orphaned_sigstop(void)
{
	/* O9: at the end of a call. */
	reset();
	group_orphaned = 1;
	send_process(SIGSTOP);
	CHECK(signal_stop_before_return(&thread) ==
	    SIGNAL_STOP_RETURN_REDISPATCH);
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);

	/* O10: on the way to user mode. */
	reset();
	group_orphaned = 1;
	send_process(SIGSTOP);
	signal_deliver_on_user_return();
	CHECK(stop_calls == 1);
	CHECK(stop_signo == SIGSTOP);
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

	/* O1 to O10: a process of an orphaned group. */
	for (index = 0; index < 3; index++)
		test_orphaned(terminal_stops[index]);
	test_orphaned_sigstop();

	printf("signal-stop-kill-host-test: PASS\n");
	return 0;
}
