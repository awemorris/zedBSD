/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the sending and the delivery of signals of the kernel on the host and
 * checks what init (PID 1) is spared: every signal it does not handle whose
 * default action would end or stop it, whether a program or the kernel sends
 * it, and a kill or a stop that a program sends.  A signal that init handles
 * or blocks, a fault, the kernel's own kill and stop, and every signal of any
 * other process must go on as they do.
 *
 * The kernel source src/kern/proc/signal.c is included into this file.  No
 * signal is sent to a process of the host: what the kernel would do is
 * recorded by stubs, and every other symbol the file names is a trap.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_CHECKPOINTS -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc \
 *      -Isrc tests/signal-init-host-test.c \
 *      -o build/tmp/signal-init-host-test
 *   build/tmp/signal-init-host-test
 *
 * The last line is "signal-init-host-test: PASS".
 */

#ifdef SIGNAL_INIT_TEST_SOURCE
#include SIGNAL_INIT_TEST_SOURCE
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
UNUSED_STUB(hal_irq_disable);
UNUSED_STUB(hal_irq_enable);
UNUSED_STUB(hal_task_signal_discard);
UNUSED_STUB(hal_task_signal_enter);
UNUSED_STUB(kern_freeze_user_return);
UNUSED_STUB(kern_thread_sleep_signal_locked);
UNUSED_STUB(process0);
UNUSED_STUB(process_stop_for_signal);
UNUSED_STUB(process_stop_current);
UNUSED_STUB(process_stop_requested);
UNUSED_STUB(process_trace_withdraw_current);
UNUSED_STUB(sched_accounting_kernel_enter);
UNUSED_STUB(sched_accounting_kernel_leave);
UNUSED_STUB(sched_preempt_point);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_ticks);
UNUSED_STUB(thread_exit);

static struct process process;
static struct thread thread;
static struct thread other;

/* The process that calls kill(), and whether its credential permits it. */
static struct process sender;
static struct ucred sender_cred;
static struct ucred target_cred;
static int superuser;

/* What the stubs were asked to do. */
static unsigned interrupt_count;
static unsigned continue_calls;
static unsigned timer_calls;
static unsigned trace_calls;

/* The signal a tracer lets through, or -1 when there is no tracer. */
static int trace_result;

/* A fatal signal ends the call; the test resumes where it set the jump. */
static void *exit_jump[5];
static int exit_signo;

struct thread *
thread_current(void)
{
	return &thread;
}

void
sched_interrupt(struct thread *target)
{
	(void)target;
	interrupt_count++;
}

int
process_continue(struct process *target, int report_continued)
{
	(void)report_continued;
	CHECK(target == &process);
	CHECK(held_lock == NULL);
	continue_calls++;
	return 0;
}

void
process_timer_notification_complete(
	struct process *notified,
	unsigned slot,
	uint32_t generation)
{
	CHECK(notified == &process);
	CHECK(slot == 3U);
	CHECK(generation == 9U);
	CHECK(held_lock == NULL);
	timer_calls++;
}

int
process_trace_stop(int kind, int signo, const siginfo_t *info)
{
	(void)kind;
	(void)signo;
	(void)info;
	CHECK(held_lock == NULL);
	trace_calls++;
	return trace_result;
}

void
exit1_signal(int signo)
{
	CHECK(held_lock == NULL);
	exit_signo = signo;
	__builtin_longjmp(exit_jump, 1);
}

/* The line of a fault has no context to add. */
int
hal_task_get_user_context(uintptr_t *pc, uintptr_t *sp, intptr_t *retval)
{
	(void)pc;
	(void)sp;
	(void)retval;
	return -1;
}

void
kern_logf(const char *format, ...)
{
	(void)format;
}

/* The process table holds the process of the case alone. */
struct process *
process_find_next_ref(pid_t cursor)
{
	if (cursor < process.pid)
		return &process;
	return NULL;
}

void
process_release(struct process *released)
{
	CHECK(released == &process);
}

struct ucred *
cred_process_ref(struct process *owner)
{
	if (owner == &sender)
		return &sender_cred;
	return &target_cred;
}

void
cred_release(struct ucred *cred)
{
	(void)cred;
}

int
cred_is_superuser(const struct ucred *cred)
{
	return cred == &sender_cred && superuser;
}

/* Starts each case from a live process of two threads with nothing pending. */
static void
reset(pid_t pid)
{
	memset(&process, 0, sizeof(process));
	memset(&thread, 0, sizeof(thread));
	memset(&other, 0, sizeof(other));
	memset(&sender, 0, sizeof(sender));
	memset(&sender_cred, 0, sizeof(sender_cred));
	memset(&target_cred, 0, sizeof(target_cred));
	process.pid = pid;
	process.state = PROCESS_RUNNING;
	process.threads = &thread;
	thread.proc = &process;
	thread.proc_next = &other;
	other.proc = &process;
	sender.pid = 40;
	sender_cred.ruid = 1000;
	sender_cred.euid = 1000;
	superuser = 1;
	held_lock = NULL;
	lock_takes = 0;
	lock_releases = 0;
	interrupt_count = 0;
	continue_calls = 0;
	timer_calls = 0;
	trace_calls = 0;
	trace_result = -1;
	exit_signo = 0;
}

/* Sends a signal with a code to the process. */
static int
send_code(int signo, int code)
{
	struct signal_info info;

	memset(&info, 0, sizeof(info));
	info.code = code;
	info.timer_slot = 3U;
	info.timer_generation = 9U;
	return signal_send_process_info(&process, signo, &info);
}

/* Checks that nothing is left of a signal and nobody was woken for it. */
static void
check_dropped(int signo)
{
	CHECK((process.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK((process.signal_unqueued_pending & SIGNAL_BIT(signo)) == 0);
	CHECK(process.signal_queue_count == 0);
	CHECK((thread.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK((other.signal_pending & SIGNAL_BIT(signo)) == 0);
	CHECK(interrupt_count == 0);
	CHECK(continue_calls == 0);
	CHECK(held_lock == NULL);
	CHECK(lock_takes == lock_releases);
}

/* Runs the return to user mode and reports the signal that ended the process. */
static int
deliver(void)
{
	if (__builtin_setjmp(exit_jump) == 0)
		signal_deliver_on_user_return();
	CHECK(held_lock == NULL);
	return exit_signo;
}

/* Signals whose default action ends or stops a process. */
static const int fatal_signals[] = {
	SIGHUP, SIGINT, SIGQUIT, SIGABRT, SIGSEGV, SIGBUS, SIGPIPE, SIGALRM,
	SIGTERM, SIGUSR1, SIGUSR2, SIGXCPU, SIGTSTP, SIGTTIN, SIGTTOU, SIGRTMIN
};

/* What is sent to init is dropped, and to any other process is not. */
static void
test_sent(void)
{
	static const int codes[] = {
		SI_USER, SI_QUEUE, SI_MESGQ, SI_ASYNCIO, SI_KERNEL
	};
	unsigned i;
	unsigned j;
	int signo;

	for (i = 0; i < sizeof(fatal_signals) / sizeof(fatal_signals[0]); i++) {
		signo = fatal_signals[i];
		for (j = 0; j < sizeof(codes) / sizeof(codes[0]); j++) {
			/* N1: init has no handler. */
			reset(1);
			CHECK(send_code(signo, codes[j]) == 0);
			check_dropped(signo);

			/* N2: init has one. */
			reset(1);
			process.signal_actions[signo].handler = 0x1000U;
			CHECK(send_code(signo, codes[j]) == 0);
			CHECK((process.signal_pending & SIGNAL_BIT(signo)) != 0);
			CHECK(interrupt_count == 2);

			/* N3: another process. */
			reset(2);
			CHECK(send_code(signo, codes[j]) == 0);
			CHECK((process.signal_pending & SIGNAL_BIT(signo)) != 0);
			CHECK(interrupt_count == 2);
		}
	}

	/* N4: a timer whose signal is dropped is told so, or it stays busy. */
	reset(1);
	CHECK(send_code(SIGALRM, SI_TIMER) == 0);
	check_dropped(SIGALRM);
	CHECK(timer_calls == 1);

	/* N5: a signal sent to one thread, such as that of a broken pipe. */
	reset(1);
	CHECK(signal_send_thread(&thread, SIGPIPE) == 0);
	check_dropped(SIGPIPE);
	reset(2);
	CHECK(signal_send_thread(&thread, SIGPIPE) == 0);
	CHECK(thread.signal_pending == SIGNAL_BIT(SIGPIPE));

	/* N6: a SIGCONT still continues init. */
	reset(1);
	CHECK(send_code(SIGCONT, SI_USER) == 0);
	CHECK(continue_calls == 1);
}

/* A kill and a stop: a program's are dropped, the kernel's are not. */
static void
test_unmaskable(void)
{
	static const int signals[] = { SIGKILL, SIGSTOP };
	unsigned i;
	int signo;

	for (i = 0; i < 2U; i++) {
		signo = signals[i];

		/* U1: from kill() and from sigqueue(). */
		reset(1);
		CHECK(send_code(signo, SI_USER) == 0);
		check_dropped(signo);
		CHECK(send_code(signo, SI_QUEUE) == 0);
		check_dropped(signo);

		/* U2: a mask cannot keep it. */
		reset(1);
		thread.signal_mask = SIGNAL_BIT(signo);
		CHECK(send_code(signo, SI_USER) == 0);
		check_dropped(signo);

		/* U3: from the kernel, for a limit or a tracer. */
		reset(1);
		CHECK(signal_send_process(&process, signo) == 0);
		CHECK((process.signal_pending & SIGNAL_BIT(signo)) != 0);

		/* U4: another process. */
		reset(2);
		CHECK(send_code(signo, SI_USER) == 0);
		CHECK((process.signal_pending & SIGNAL_BIT(signo)) != 0);
	}

	/* U5: the kernel's kill ends init on the way to user mode. */
	reset(1);
	CHECK(signal_send_process(&process, SIGKILL) == 0);
	CHECK(deliver() == SIGKILL);

	/* U6: so does the kill of an init that is exiting. */
	reset(1);
	signal_kill_thread_locked(&thread);
	CHECK(deliver() == SIGKILL);
}

/* The signal of a fault ends init, for its instruction would fault again. */
static void
test_fault(void)
{
	static const struct {
		int signo;
		int code;
	} faults[] = {
		{ SIGSEGV, SEGV_MAPERR }, { SIGSEGV, SEGV_ACCERR },
		{ SIGBUS, BUS_ADRALN }, { SIGBUS, BUS_ADRERR },
		{ SIGILL, ILL_ILLOPC },
		{ SIGFPE, FPE_INTDIV }, { SIGFPE, FPE_FLTSUB },
		{ SIGTRAP, TRAP_BRKPT }, { SIGTRAP, TRAP_TRACE },
		{ SIGTRAP, TRAP_HWBKPT }
	};
	struct signal_info info;
	unsigned i;
	int signo;

	for (i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
		signo = faults[i].signo;

		/* F1: every code of a fault, the first and the last included. */
		reset(1);
		memset(&info, 0, sizeof(info));
		info.code = faults[i].code;
		CHECK(signal_send_fault_info(&thread, signo, &info) == 0);
		CHECK(thread.signal_pending == SIGNAL_BIT(signo));
		CHECK(deliver() == signo);

		/* F2: the same signal sent by a program is dropped. */
		reset(1);
		CHECK(send_code(signo, SI_USER) == 0);
		check_dropped(signo);
	}
}

/* A signal init blocks waits for it, and is dropped when it is unblocked. */
static void
test_blocked(void)
{
	struct signal_action action;
	struct signal_info info;
	int signo;

	/* B1: sigwait() takes it. */
	reset(1);
	thread.signal_mask = SIGNAL_BIT(SIGTERM);
	other.signal_mask = SIGNAL_BIT(SIGTERM);
	CHECK(send_code(SIGTERM, SI_USER) == 0);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGTERM));
	CHECK(signal_timedwait(&thread, SIGNAL_BIT(SIGTERM), 0, 0, &info,
	    &signo) == 0);
	CHECK(signo == SIGTERM);

	/* B2: blocked by the second thread alone. */
	reset(1);
	other.signal_mask = SIGNAL_BIT(SIGTERM);
	CHECK(send_code(SIGTERM, SI_USER) == 0);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGTERM));
	CHECK(deliver() == 0);
	CHECK(process.signal_pending == 0);

	/* B3: unblocked with the default action. */
	reset(1);
	thread.signal_mask = SIGNAL_BIT(SIGTERM);
	CHECK(send_code(SIGTERM, SI_USER) == 0);
	CHECK(deliver() == 0);
	CHECK(process.signal_pending == SIGNAL_BIT(SIGTERM));
	thread.signal_mask = 0;
	CHECK(deliver() == 0);
	CHECK(process.signal_pending == 0);

	/* B4: any other process ends. */
	reset(2);
	thread.signal_mask = SIGNAL_BIT(SIGTERM);
	CHECK(send_code(SIGTERM, SI_USER) == 0);
	thread.signal_mask = 0;
	CHECK(deliver() == SIGTERM);

	/* B5: the handler is taken away while the signal is pending. */
	reset(1);
	thread.signal_mask = SIGNAL_BIT(SIGUSR1);
	process.signal_actions[SIGUSR1].handler = 0x1000U;
	CHECK(send_code(SIGUSR1, SI_USER) == 0);
	memset(&action, 0, sizeof(action));
	CHECK(signal_action_set(&process, SIGUSR1, &action, NULL) == 0);
	thread.signal_mask = 0;
	CHECK(deliver() == 0);
	CHECK(process.signal_pending == 0);

	/* B6: an exec takes the handler away. */
	reset(1);
	thread.signal_mask = SIGNAL_BIT(SIGUSR1);
	process.signal_actions[SIGUSR1].handler = 0x1000U;
	CHECK(send_code(SIGUSR1, SI_USER) == 0);
	signal_exec(&process);
	thread.signal_mask = 0;
	CHECK(deliver() == 0);
	CHECK(process.signal_pending == 0);
}

/* What a tracer lets through is judged as what was sent, but for a kill. */
static void
test_traced(void)
{
	/* T1: a fatal signal is dropped after the tracer has seen it. */
	reset(1);
	process.traced = 1;
	thread.signal_mask = SIGNAL_BIT(SIGTERM);
	CHECK(send_code(SIGTERM, SI_USER) == 0);
	thread.signal_mask = 0;
	trace_result = SIGTERM;
	CHECK(deliver() == 0);
	CHECK(trace_calls == 1);

	/* T2: a kill the tracer puts in its place ends init. */
	reset(1);
	process.traced = 1;
	thread.signal_mask = SIGNAL_BIT(SIGTERM);
	CHECK(send_code(SIGTERM, SI_USER) == 0);
	thread.signal_mask = 0;
	trace_result = SIGKILL;
	CHECK(deliver() == SIGKILL);
}

/* kill() reports what it did for any other signal that is ignored. */
static void
test_kill_result(void)
{
	/* R1: the superuser's kill succeeds and does nothing. */
	reset(1);
	CHECK(signal_kill(&sender, 1, SIGKILL) == 0);
	check_dropped(SIGKILL);
	CHECK(signal_kill(&sender, 1, SIGUSR1) == 0);
	check_dropped(SIGUSR1);

	/* R2: a sender without the permission is still told so. */
	reset(1);
	superuser = 0;
	CHECK(signal_kill(&sender, 1, SIGUSR1) == EPERM);
}

int
main(void)
{
	test_sent();
	test_unmaskable();
	test_fault();
	test_blocked();
	test_traced();
	test_kill_result();

	printf("signal-init-host-test: PASS\n");
	return 0;
}
