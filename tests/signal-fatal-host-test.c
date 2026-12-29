/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs signal_fatal_pending() of the kernel on the host and checks which
 * pending states make a thread sure to leave without returning to user
 * mode: a SIGKILL for the thread or its process (whatever the signal mask
 * says), an exiting process, and an exec's request to retire the thread.
 * Other signals must not count.  It also checks signal_pending_unblocked(),
 * which tty_background() asks for a signal to deliver: handlers, masks,
 * ignored dispositions and the signals another thread's sigtimedwait()
 * claims.  A signal it reports to the thread that asks about itself is noted
 * on that thread (signal_interrupted); a question about another thread notes
 * nothing.
 *
 * It also runs signal_deliver_on_user_return() for a handled signal whose
 * frame the copy to user memory cannot write for a while for lack of memory,
 * and signal_copy_again(), which tells whether such a copy is made again.
 *
 * It also checks the lines written for a thread a fault killed: the registers
 * for every process, and the words of the user stack, which are read from its
 * memory, only for a process that is not init.
 *
 * The kernel source src/kern/proc/signal.c is included into this file.  The
 * spin locks are replaced by ones that record which lock is held, the user
 * context, the log and the copy from user memory by ones that count, and every
 * other symbol the file names, which these paths never call, is a trap.
 *
 * Build and run from the top of the tree:
 *   sh tests/signal-fatal-host-test.sh
 *
 * The last line is "signal-fatal-host-test: PASS".
 */

#ifdef SIGNAL_FATAL_TEST_SOURCE
#include SIGNAL_FATAL_TEST_SOURCE
#else
#include "../src/kern/proc/signal.c"
#endif

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			exit(1);					\
		}							\
	} while (0)

/* The lock this test sees held, and how many times it was taken. */
static struct spinlock *held_lock;
static unsigned lock_takes;
static unsigned lock_releases;

/* A pending set whose kill another thread takes at the next unlock. */
static sigset_t *take_kill_from;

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
	if (take_kill_from != NULL) {
		*take_kill_from &= ~SIGNAL_BIT(SIGKILL);
		take_kill_from = NULL;
	}
}

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	exit(1);
}

/* Symbols signal.c names that these paths never call. */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(cred_is_superuser);
UNUSED_STUB(cred_process_ref);
UNUSED_STUB(cred_release);
UNUSED_STUB(hal_irq_disable);
UNUSED_STUB(hal_irq_enable);
UNUSED_STUB(hal_task_signal_discard);
UNUSED_STUB(kern_freeze_user_return);
UNUSED_STUB(kern_thread_sleep_signal_locked);
UNUSED_STUB(process0);
UNUSED_STUB(process_continue);
UNUSED_STUB(process_find_next_ref);
UNUSED_STUB(process_stop_for_signal);
UNUSED_STUB(process_release);
UNUSED_STUB(process_stop_current);
UNUSED_STUB(process_stop_requested);
UNUSED_STUB(process_timer_notification_complete);
/* Fails if run: only the return to user mode calls it, which no case here takes. */
UNUSED_STUB(process_trace_withdraw_current);
UNUSED_STUB(process_trace_stop);
UNUSED_STUB(sched_accounting_kernel_enter);
UNUSED_STUB(sched_accounting_kernel_leave);
UNUSED_STUB(sched_interrupt);
UNUSED_STUB(sched_preempt_point);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_ticks);
UNUSED_STUB(thread_exit);

static struct process process;
static struct thread thread;
static struct thread other;

/* How many lines were logged, and how often user memory was read. */
static unsigned log_lines;
static unsigned copyins;

int
hal_task_get_user_context(uintptr_t *pc, uintptr_t *stack_pointer,
    intptr_t *return_value)
{
	*pc = 0x1000U;
	*stack_pointer = 0x2000U;
	*return_value = 3;
	return 0;
}

void
kern_logf(const char *format, ...)
{
	(void)format;
	log_lines++;
}

/* What the copy of a signal frame answers, call by call, and what happens. */
#define COPY_ANSWERS 4
static int copy_answers[COPY_ANSWERS];
static unsigned copy_calls;
static void (*copy_hook)(void);
static unsigned handler_entries;
static int exit_signal_seen;
static void *exit_jump[5];

/*
 * A copy that stands for the kernel's wait for memory: it sleeps in steps of
 * 10 ms until the memory is back, and is refused once the sleeps counted for
 * the thread come to 10 seconds, after one sleep at least.
 */
#define SHORTAGE_STEP_MS 10U
#define SHORTAGE_LIMIT_MS 10000U
static uint64_t shortage_left;
static unsigned shortage_refusals;

int
copyout(const void *source, uintptr_t destination, size_t size)
{
	int answer;

	(void)source;
	(void)destination;
	(void)size;
	CHECK(held_lock == NULL);
	if (shortage_left != 0) {
		do {
			thread.vm_shortage_slept += SHORTAGE_STEP_MS;
			shortage_left -= SHORTAGE_STEP_MS;
		} while (shortage_left != 0 &&
		    thread.vm_shortage_slept < SHORTAGE_LIMIT_MS);
		if (shortage_left == 0)
			return 0;
		shortage_refusals++;
		return ENOMEM;
	}
	CHECK(copy_calls < COPY_ANSWERS);
	answer = copy_answers[copy_calls];
	copy_calls++;
	if (copy_hook != NULL)
		copy_hook();
	return answer;
}

/* A thread that exits here does not come back. */
void
exit1_signal(int signo)
{
	exit_signal_seen = signo;
	__builtin_longjmp(exit_jump, 1);
}

int
hal_task_signal_enter(uintptr_t handler, uintptr_t stack_pointer, int signo,
    uintptr_t info_pointer, uintptr_t context_pointer, uintptr_t restorer,
    uint32_t token)
{
	(void)handler;
	(void)stack_pointer;
	(void)signo;
	(void)info_pointer;
	(void)context_pointer;
	(void)restorer;
	(void)token;
	handler_entries++;
	return 0;
}

int
copyin(uintptr_t source, void *destination, size_t size)
{
	CHECK(source == 0x2000U);
	memset(destination, 0, size);
	copyins++;
	return 0;
}

/* The thread that runs is the one the cases ask about. */
struct thread *
thread_current(void)
{
	return &thread;
}

/* Starts each case from a live process with nothing pending. */
static void
reset(void)
{
	memset(&process, 0, sizeof(process));
	memset(&thread, 0, sizeof(thread));
	memset(&other, 0, sizeof(other));
	process.state = PROCESS_RUNNING;
	thread.proc = &process;
	held_lock = NULL;
	lock_takes = 0;
	lock_releases = 0;
	take_kill_from = NULL;
}

static void
hook_kill_arrives(void)
{
	thread.signal_pending |= SIGNAL_BIT(SIGKILL);
}

static void
hook_kill_taken(void)
{
	process.signal_pending |= SIGNAL_BIT(SIGKILL);
	take_kill_from = &process.signal_pending;
}

static void
hook_retire_arrives(void)
{
	thread.terminate_requested = 1;
}

/*
 * Delivers SIGUSR1 to a handler with the copy of the frame answering as given,
 * and reports whether the thread exited.
 */
static int
deliver(int first, int second, int third, void (*hook)(void))
{
	reset();
	process.signal_actions[SIGUSR1].handler = 0x3000U;
	thread.signal_pending = SIGNAL_BIT(SIGUSR1);
	copy_answers[0] = first;
	copy_answers[1] = second;
	copy_answers[2] = third;
	copy_answers[3] = 0;
	copy_calls = 0;
	copy_hook = hook;
	handler_entries = 0;
	exit_signal_seen = 0;
	if (__builtin_setjmp(exit_jump) != 0)
		return 1;
	signal_deliver_on_user_return();
	return 0;
}

/*
 * Delivers SIGUSR1 while the memory comes back after the given time, in a
 * thread whose system call before this has slept as given.
 */
static void
deliver_short(uint64_t memory_back_ms, uint64_t slept_before)
{
	reset();
	process.signal_actions[SIGUSR1].handler = 0x3000U;
	thread.signal_pending = SIGNAL_BIT(SIGUSR1);
	thread.vm_shortage_slept = slept_before;
	shortage_left = memory_back_ms;
	shortage_refusals = 0;
	copy_hook = NULL;
	handler_entries = 0;
	exit_signal_seen = 0;
	if (__builtin_setjmp(exit_jump) != 0)
		return;
	signal_deliver_on_user_return();
}

int
main(void)
{
	enum signal_fatal fatal;

	/* S1: nothing pending. */
	reset();
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_NONE);

	/* S2: a SIGKILL for the thread. */
	reset();
	thread.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_KILL);

	/* S3: a SIGKILL for the process. */
	reset();
	process.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_KILL);

	/* S4: the signal mask does not hide a SIGKILL. */
	reset();
	thread.signal_mask = SIGNAL_BIT(SIGKILL);
	process.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_KILL);

	/* S5: a retirement request alone. */
	reset();
	thread.terminate_requested = 1;
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_RETIRE);

	/* S6: a kill wins over a retirement. */
	reset();
	thread.terminate_requested = 1;
	process.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_KILL);

	/* S7: an exiting process, with no SIGKILL pending. */
	reset();
	process.state = PROCESS_EXITING;
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_KILL);

	/* S8: the other signals do not count. */
	reset();
	thread.signal_pending = SIGNAL_BIT(SIGTERM) | SIGNAL_BIT(SIGSTOP) |
	    SIGNAL_BIT(SIGCHLD) | SIGNAL_BIT(SIGINT);
	process.signal_pending = SIGNAL_BIT(SIGTERM) | SIGNAL_BIT(SIGINT) |
	    SIGNAL_BIT(SIGCHLD);
	process.signal_actions[SIGINT].handler = 0x1000U;
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_NONE);

	/* S9: the process lock is taken once and is not held on return. */
	reset();
	process.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_KILL);
	CHECK(lock_takes == 1);
	CHECK(lock_releases == 1);
	CHECK(held_lock == NULL);

	/* S10: no thread or no process. */
	reset();
	CHECK(signal_fatal_pending(NULL) == SIGNAL_FATAL_NONE);
	thread.proc = NULL;
	thread.signal_pending = SIGNAL_BIT(SIGKILL);
	thread.terminate_requested = 1;
	CHECK(signal_fatal_pending(&thread) == SIGNAL_FATAL_NONE);
	CHECK(lock_takes == 0);

	/* S11: a signal with a handler is deliverable until it is blocked. */
	reset();
	process.signal_actions[SIGINT].handler = 0x1000U;
	process.signal_pending = SIGNAL_BIT(SIGINT);
	CHECK(signal_pending_unblocked(&thread) == 1);
	thread.signal_mask = SIGNAL_BIT(SIGINT);
	CHECK(signal_pending_unblocked(&thread) == 0);

	/* S12: an ignored signal and an ignored-by-default one do not count. */
	reset();
	process.signal_actions[SIGINT].handler = (uintptr_t)SIG_IGN;
	process.signal_pending = SIGNAL_BIT(SIGINT) | SIGNAL_BIT(SIGCHLD);
	CHECK(signal_pending_unblocked(&thread) == 0);

	/* S13: a handler makes SIGCONT deliverable; the default does not. */
	reset();
	process.signal_pending = SIGNAL_BIT(SIGCONT);
	CHECK(signal_pending_unblocked(&thread) == 0);
	process.signal_actions[SIGCONT].handler = 0x1000U;
	CHECK(signal_pending_unblocked(&thread) == 1);

	/* S14: a default action that ends the process is deliverable. */
	reset();
	thread.signal_pending = SIGNAL_BIT(SIGTERM);
	CHECK(signal_pending_unblocked(&thread) == 1);

	/* S15: a process signal a sigtimedwait() of another thread claims is not. */
	reset();
	process.signal_actions[SIGUSR1].handler = 0x1000U;
	process.signal_pending = SIGNAL_BIT(SIGUSR1);
	process.threads = &other;
	other.proc_next = &thread;
	thread.proc_next = NULL;
	other.proc = &process;
	other.signal_waiting = 1;
	other.signal_wait_set = SIGNAL_BIT(SIGUSR1);
	CHECK(signal_pending_unblocked(&thread) == 0);
	other.signal_waiting = 0;
	CHECK(signal_pending_unblocked(&thread) == 1);

	/* S16: the lock is taken once and released; no thread or process. */
	reset();
	process.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_pending_unblocked(&thread) == 1);
	CHECK(lock_takes == 1);
	CHECK(lock_releases == 1);
	CHECK(held_lock == NULL);
	reset();
	CHECK(signal_pending_unblocked(NULL) == 0);
	thread.proc = NULL;
	thread.signal_pending = SIGNAL_BIT(SIGKILL);
	CHECK(signal_pending_unblocked(&thread) == 0);
	CHECK(lock_takes == 0);

	/* S17: nothing deliverable notes nothing. */
	reset();
	CHECK(signal_pending_unblocked(&thread) == 0);
	CHECK(thread.signal_interrupted == 0);

	/* S18: a question about another thread notes nothing on either. */
	reset();
	other.proc = &process;
	process.signal_actions[SIGUSR1].handler = 0x1000U;
	process.signal_pending = SIGNAL_BIT(SIGUSR1);
	CHECK(signal_pending_unblocked(&other) == 1);
	CHECK(thread.signal_interrupted == 0);
	CHECK(other.signal_interrupted == 0);

	/* S19: the thread that asks about itself is told of the signal. */
	reset();
	process.signal_actions[SIGUSR1].handler = 0x1000U;
	process.signal_pending = SIGNAL_BIT(SIGUSR1);
	CHECK(signal_pending_unblocked(&thread) == 1);
	CHECK(thread.signal_interrupted == 1);

	/* S20: init's stack is not read; its registers are logged. */
	reset();
	process.pid = 1;
	log_lines = 0;
	copyins = 0;
	signal_log_fault_context(&process, &thread);
	CHECK(log_lines == 1);
	CHECK(copyins == 0);

	/* S21: any other process has its stack read and written, two lines. */
	reset();
	process.pid = 2;
	log_lines = 0;
	copyins = 0;
	signal_log_fault_context(&process, &thread);
	CHECK(log_lines == 3);
	CHECK(copyins == 1);

	/* S22: a frame that runs short of memory twice is written the third time. */
	CHECK(deliver(ENOMEM, ENOMEM, 0, NULL) == 0);
	CHECK(copy_calls == 3);
	CHECK(handler_entries == 1);

	/*
	 * S22a: a frame whose copy waits 25 seconds, after a system call that
	 * used all of its 10 seconds, is refused once each 10 seconds of them.
	 */
	deliver_short(25000U, SHORTAGE_LIMIT_MS);
	CHECK(exit_signal_seen == 0);
	CHECK(handler_entries == 1);
	CHECK(shortage_refusals == 2);

	/* S23: a kill that comes while it runs short ends the process by it. */
	CHECK(deliver(ENOMEM, 0, 0, hook_kill_arrives) == 1);
	CHECK(copy_calls == 1);
	CHECK(exit_signal_seen == SIGKILL);
	CHECK(handler_entries == 0);

	/*
	 * S23a: a kill of the process that another thread takes right after
	 * the one judgment still ends the process by it.
	 */
	CHECK(deliver(ENOMEM, 0, 0, hook_kill_taken) == 1);
	CHECK(copy_calls == 1);
	CHECK(exit_signal_seen == SIGKILL);
	CHECK(handler_entries == 0);

	/* S24: a retiring thread returns without entering the handler. */
	CHECK(deliver(ENOMEM, 0, 0, hook_retire_arrives) == 0);
	CHECK(copy_calls == 1);
	CHECK(exit_signal_seen == 0);
	CHECK(handler_entries == 0);

	/* S25: a frame that cannot be written is fatal at once. */
	CHECK(deliver(EFAULT, 0, 0, NULL) == 1);
	CHECK(copy_calls == 1);
	CHECK(exit_signal_seen == SIGSEGV);

	/* S26: which failed copies are made again. */
	reset();
	fatal = SIGNAL_FATAL_KILL;
	CHECK(signal_copy_again(0, &fatal) == 0);
	CHECK(fatal == SIGNAL_FATAL_NONE);
	fatal = SIGNAL_FATAL_KILL;
	CHECK(signal_copy_again(EFAULT, &fatal) == 0);
	CHECK(fatal == SIGNAL_FATAL_NONE);
	thread.vm_shortage_slept = SHORTAGE_LIMIT_MS;
	CHECK(signal_copy_again(ENOMEM, &fatal) == 1);
	CHECK(fatal == SIGNAL_FATAL_NONE);
	CHECK(thread.vm_shortage_slept == 0);
	thread.signal_pending = SIGNAL_BIT(SIGKILL);
	thread.vm_shortage_slept = SHORTAGE_LIMIT_MS;
	CHECK(signal_copy_again(ENOMEM, &fatal) == 0);
	CHECK(fatal == SIGNAL_FATAL_KILL);
	CHECK(thread.vm_shortage_slept == SHORTAGE_LIMIT_MS);
	reset();
	thread.terminate_requested = 1;
	CHECK(signal_copy_again(ENOMEM, &fatal) == 0);
	CHECK(fatal == SIGNAL_FATAL_RETIRE);

	printf("signal-fatal-host-test: PASS\n");
	return 0;
}
