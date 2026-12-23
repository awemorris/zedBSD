/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs signal_send_thread_info() of the kernel on the host and checks that
 * a SIGKILL sent to one thread is recorded for the whole process, also
 * when that thread is already leaving, and that every other signal sent to
 * a thread stays on that thread.
 *
 * The kernel source src/kern/proc/signal.c is included into this file.  The
 * spin locks are replaced by ones that record which lock is held,
 * sched_interrupt() and process_continue() by recorders, and every other
 * symbol the file names, which these paths never call, is a trap.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_CHECKPOINTS -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc \
 *      -Isrc tests/signal-thread-kill-host-test.c \
 *      -o build/tmp/signal-thread-kill-host-test
 *   build/tmp/signal-thread-kill-host-test
 *
 * The last line is "signal-thread-kill-host-test: PASS".
 */

#ifdef SIGNAL_THREAD_KILL_TEST_SOURCE
#include SIGNAL_THREAD_KILL_TEST_SOURCE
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
UNUSED_STUB(exit1_signal);
UNUSED_STUB(hal_irq_disable);
UNUSED_STUB(hal_irq_enable);
UNUSED_STUB(hal_task_get_user_context);
UNUSED_STUB(hal_task_signal_discard);
UNUSED_STUB(hal_task_signal_enter);
UNUSED_STUB(kern_freeze_user_return);
UNUSED_STUB(kern_logf);
UNUSED_STUB(kern_thread_sleep_signal_locked);
UNUSED_STUB(process0);
UNUSED_STUB(process_find_next_ref);
UNUSED_STUB(process_pgrp_is_orphaned);
UNUSED_STUB(process_release);
UNUSED_STUB(process_stop_current);
UNUSED_STUB(process_stop_requested);
UNUSED_STUB(process_timer_notification_complete);
/* Fails if run: only the return to user mode calls it, which no case here takes. */
UNUSED_STUB(process_trace_withdraw_current);
UNUSED_STUB(process_trace_stop);
UNUSED_STUB(sched_accounting_kernel_enter);
UNUSED_STUB(sched_accounting_kernel_leave);
UNUSED_STUB(sched_preempt_point);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_ticks);
UNUSED_STUB(thread_current);
UNUSED_STUB(thread_exit);

static struct process process;
static struct thread thread_a;
static struct thread thread_b;

/* The threads sched_interrupt() was called on, in order. */
#define INTERRUPT_MAX 8
static struct thread *interrupted[INTERRUPT_MAX];
static unsigned interrupt_count;

/* The calls to process_continue(). */
static unsigned continue_calls;
static struct process *continue_process;
static int continue_report;

void
sched_interrupt(struct thread *thread)
{
	CHECK(interrupt_count < INTERRUPT_MAX);
	interrupted[interrupt_count++] = thread;
}

int
process_continue(struct process *target, int report_continued)
{
	CHECK(held_lock == NULL);
	continue_calls++;
	continue_process = target;
	continue_report = report_continued;
	return 0;
}

/* Starts each case from a live process with two threads and nothing pending. */
static void
reset(void)
{
	memset(&process, 0, sizeof(process));
	memset(&thread_a, 0, sizeof(thread_a));
	memset(&thread_b, 0, sizeof(thread_b));
	process.state = PROCESS_RUNNING;
	process.threads = &thread_a;
	thread_a.proc = &process;
	thread_a.proc_next = &thread_b;
	thread_a.state = THREAD_RUNNING;
	thread_b.proc = &process;
	thread_b.state = THREAD_RUNNING;
	held_lock = NULL;
	lock_takes = 0;
	lock_releases = 0;
	interrupt_count = 0;
	continue_calls = 0;
	continue_process = NULL;
	continue_report = -1;
}

/* Reports whether sched_interrupt() was called on a thread. */
static int
was_interrupted(const struct thread *thread)
{
	unsigned i;

	for (i = 0; i < interrupt_count; i++)
		if (interrupted[i] == thread)
			return 1;
	return 0;
}

/* Sends SIGKILL to thread_b from the kernel and checks it is the process's. */
static void
check_process_kill(void)
{
	struct signal_info info;

	memset(&info, 0, sizeof(info));
	info.code = SI_KERNEL;
	CHECK(signal_send_thread_info(&thread_b, SIGKILL, &info) == 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGKILL)) != 0);
	CHECK((process.signal_unqueued_pending & SIGNAL_BIT(SIGKILL)) != 0);
	CHECK((thread_b.signal_pending & SIGNAL_BIT(SIGKILL)) == 0);
	CHECK(was_interrupted(&thread_a));
	CHECK(continue_calls == 1);
	CHECK(continue_process == &process);
	CHECK(continue_report == 0);
	CHECK(held_lock == NULL);
	CHECK(lock_takes == lock_releases);
}

int
main(void)
{
	struct signal_info info;

	memset(&info, 0, sizeof(info));
	info.code = SI_KERNEL;

	/* K1: a kill sent to a thread that has committed its exit. */
	reset();
	thread_b.state = THREAD_EXITING;
	thread_b.exit_committed = 1;
	check_process_kill();

	/* K2: a kill sent to a zombie thread. */
	reset();
	thread_b.state = THREAD_ZOMBIE;
	thread_b.exit_committed = 1;
	check_process_kill();

	/* K3: a kill sent to a live thread is seen by its sibling. */
	reset();
	CHECK(!signal_kill_pending(&thread_a));
	CHECK(signal_send_thread_info(&thread_b, SIGKILL, &info) == 0);
	CHECK(signal_kill_pending(&thread_a));
	CHECK(signal_kill_pending(&thread_b));
	CHECK((thread_b.signal_pending & SIGNAL_BIT(SIGKILL)) == 0);
	CHECK(was_interrupted(&thread_a));
	CHECK(was_interrupted(&thread_b));
	CHECK(held_lock == NULL);

	/* K4: an ordinary signal stays on the thread it names. */
	reset();
	CHECK(signal_send_thread_info(&thread_b, SIGUSR1, &info) == 0);
	CHECK((thread_b.signal_pending & SIGNAL_BIT(SIGUSR1)) != 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGUSR1)) == 0);
	CHECK(was_interrupted(&thread_b));
	CHECK(!was_interrupted(&thread_a));
	CHECK(continue_calls == 0);
	CHECK(held_lock == NULL);

	/* K5: a stop signal stays on the thread it names too. */
	reset();
	CHECK(signal_send_thread_info(&thread_b, SIGSTOP, &info) == 0);
	CHECK((thread_b.signal_pending & SIGNAL_BIT(SIGSTOP)) != 0);
	CHECK((process.signal_pending & SIGNAL_BIT(SIGSTOP)) == 0);
	CHECK(!was_interrupted(&thread_a));
	CHECK(continue_calls == 0);
	CHECK(held_lock == NULL);

	printf("signal-thread-kill-host-test: PASS\n");
	return 0;
}
