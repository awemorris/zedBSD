/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs waitq_sleep() of the kernel on the host and checks WAITQ_KILLABLE: a
 * sleep that ends with EINTR only when the thread is sure to die or be
 * retired (signal_fatal_pending() is not SIGNAL_FATAL_NONE), and not for any
 * other signal.
 *
 * The kernel source src/kern/waitq.c is included into this file.  The
 * scheduler's sleep, the signal inspection and the spin lock are replaced by
 * functions that record the call.  The sleep stub does not sleep: it checks
 * the interrupt generation the way the scheduler does, and otherwise lets the
 * test play the wakeup through a hook.  The spin lock stub tracks whether the
 * condition lock is held, so a call that needs it free (the inspection takes
 * process->lock) or held (the sleep) is checked.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_CHECKPOINTS -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc \
 *      -Isrc tests/waitq-killable-host-test.c \
 *      -o build/tmp/waitq-killable-host-test
 *   build/tmp/waitq-killable-host-test
 *
 * The last line is "waitq-killable-host-test: PASS".
 */

#ifdef WAITQ_KILLABLE_TEST_SOURCE
#include WAITQ_KILLABLE_TEST_SOURCE
#else
#include "../src/kern/waitq.c"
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

static struct thread thread;
static struct wait_queue queue;
static struct spinlock lock;

/* Whether the condition lock is held, as the stubs see it. */
static int lock_held;

void
spin_lock(struct spinlock *l)
{
	CHECK(l == &lock);
	CHECK(!lock_held);
	lock_held = 1;
}

void
spin_unlock(struct spinlock *l)
{
	CHECK(l == &lock);
	CHECK(lock_held);
	lock_held = 0;
}

struct thread *
thread_current(void)
{
	return &thread;
}

/* The inspection of fatal requests: the answer and what it saw. */
static enum signal_fatal fatal_result;
static unsigned fatal_calls;
static unsigned fatal_with_lock;
static void (*fatal_hook)(unsigned call);

enum signal_fatal
signal_fatal_pending(const struct thread *t)
{
	CHECK(t == &thread);
	fatal_calls++;
	if (lock_held)
		fatal_with_lock++;
	if (fatal_hook != NULL)
		fatal_hook(fatal_calls);
	return fatal_result;
}

/* The ordinary inspections: a killable sleep must not use them. */
static int unblocked_result;
static unsigned unblocked_calls;
static unsigned stop_calls;

int
signal_pending_unblocked(const struct thread *t)
{
	CHECK(t == &thread);
	unblocked_calls++;
	return unblocked_result;
}

int
process_stop_requested(const struct thread *t)
{
	CHECK(t == &thread);
	stop_calls++;
	return 0;
}

uint64_t
sched_ticks(void)
{
	return 0;
}

void
sched_wakeup(struct thread *t)
{
	CHECK(t == &thread);
}

/* The sleep: what happened, and the wakeup the test plays. */
static unsigned plain_sleeps;
static unsigned interruptible_sleeps;
static unsigned immediate_returns;
static unsigned sleeps_without_lock;
static unsigned recorded_interruptible;
static void (*sleep_hook)(void);

void
sched_sleep_locked(uint64_t timeout_tick, struct spinlock *l)
{
	(void)timeout_tick;
	CHECK(l == &lock);
	if (!lock_held)
		sleeps_without_lock++;
	plain_sleeps++;
	recorded_interruptible = thread.wait_interruptible;
	if (sleep_hook != NULL)
		sleep_hook();
}

int
sched_sleep_locked_interruptible(uint64_t timeout_tick, struct spinlock *l,
    uint64_t observed_generation)
{
	(void)timeout_tick;
	CHECK(l == &lock);
	if (!lock_held)
		sleeps_without_lock++;

	/* An interrupt newer than the snapshot: no sleep. */
	if (thread.interrupt_generation != observed_generation) {
		immediate_returns++;
		return 1;
	}
	interruptible_sleeps++;
	recorded_interruptible = thread.wait_interruptible;
	if (sleep_hook != NULL)
		sleep_hook();
	return 0;
}

static void (*checkpoint_hook)(void);

void
kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{
	(void)object;
	if (id == KERN_TEST_WAIT_BEFORE_REGISTER && checkpoint_hook != NULL)
		checkpoint_hook();
}

/* Starts each case with nothing pending and the lock not held. */
static void
reset(void)
{
	memset(&thread, 0, sizeof(thread));
	waitq_init(&queue, "test");
	lock_held = 0;
	fatal_result = SIGNAL_FATAL_NONE;
	fatal_calls = 0;
	fatal_with_lock = 0;
	fatal_hook = NULL;
	unblocked_result = 0;
	unblocked_calls = 0;
	stop_calls = 0;
	plain_sleeps = 0;
	interruptible_sleeps = 0;
	immediate_returns = 0;
	sleeps_without_lock = 0;
	recorded_interruptible = 99;
	sleep_hook = NULL;
	checkpoint_hook = NULL;
}

/* Sleeps once the way a caller does and checks the shared invariants. */
/* How many times the scheduler's sleep ran, either kind. */
static unsigned
sleeps(void)
{
	return plain_sleeps + interruptible_sleeps;
}

static int
sleep_once(unsigned flags)
{
	uint64_t observed;
	int error;

	observed = waitq_sequence(&queue);
	lock_held = 1;
	error = waitq_sleep(&queue, &lock, observed, 0, flags);
	CHECK(lock_held);
	lock_held = 0;

	/* K7: the inspection never ran with the lock; the sleep always did. */
	CHECK(fatal_with_lock == 0);
	CHECK(sleeps_without_lock == 0);

	/* K10: nothing stays registered. */
	CHECK(thread.wait_token.queue == NULL);
	CHECK(queue.head == NULL);
	CHECK(queue.tail == NULL);
	return error;
}

static void
wake_hook(void)
{
	waitq_wake_all(&queue);
}

static void
kill_hook(void)
{
	fatal_result = SIGNAL_FATAL_KILL;
}

static void
generation_and_kill_hook(void)
{
	thread.interrupt_generation++;
	fatal_result = SIGNAL_FATAL_KILL;
}

static void
wake_on_check_hook(unsigned call)
{
	(void)call;
	waitq_wake_all(&queue);
}

int
main(void)
{
	/* K1: KILLABLE does not combine with the other two. */
	reset();
	CHECK(sleep_once(WAITQ_KILLABLE | WAITQ_INTERRUPTIBLE) == EINVAL);
	CHECK(sleep_once(WAITQ_KILLABLE | WAITQ_CANCELABLE) == EINVAL);
	CHECK(sleep_once(WAITQ_KILLABLE | WAITQ_INTERRUPTIBLE |
	    WAITQ_CANCELABLE) == EINVAL);
	CHECK(fatal_calls == 0);
	CHECK(interruptible_sleeps == 0);

	/* K2: a kill already pending: EINTR without a sleep. */
	reset();
	fatal_result = SIGNAL_FATAL_KILL;
	CHECK(sleep_once(WAITQ_KILLABLE) == EINTR);
	CHECK(interruptible_sleeps == 0);
	CHECK(plain_sleeps == 0);
	CHECK(fatal_calls == 1);
	reset();
	fatal_result = SIGNAL_FATAL_RETIRE;
	CHECK(sleep_once(WAITQ_KILLABLE) == EINTR);
	CHECK(interruptible_sleeps == 0);
	CHECK(plain_sleeps == 0);

	/*
	 * K3: a caught signal pending and nothing fatal: it sleeps, and a
	 * wakeup that changes nothing ends it with 0, not EINTR.
	 */
	reset();
	unblocked_result = 1;
	CHECK(sleep_once(WAITQ_KILLABLE) == 0);
	CHECK(sleeps() == 1);
	CHECK(unblocked_calls == 0);
	CHECK(stop_calls == 0);

	/* K4: a wakeup during the sleep reports 0, without another look. */
	reset();
	sleep_hook = wake_hook;
	CHECK(sleep_once(WAITQ_KILLABLE) == 0);
	CHECK(sleeps() == 1);
	CHECK(fatal_calls == 1);

	/*
	 * K5: a kill and an interrupt that arrive between the inspection and
	 * the sleep are not lost: the scheduler returns at once and the wait
	 * reports EINTR.
	 */
	reset();
	checkpoint_hook = generation_and_kill_hook;
	CHECK(sleep_once(WAITQ_KILLABLE) == EINTR);
	CHECK(immediate_returns == 1);
	CHECK(interruptible_sleeps == 0);
	CHECK(plain_sleeps == 0);

	/* K6: a kill that arrives during the sleep, with no wakeup. */
	reset();
	sleep_hook = kill_hook;
	CHECK(sleep_once(WAITQ_KILLABLE) == EINTR);
	CHECK(sleeps() == 1);
	CHECK(fatal_calls == 2);

	/* K8: a killable sleep is not recorded as one a signal can end. */
	reset();
	CHECK(sleep_once(WAITQ_KILLABLE) == 0);
	CHECK(recorded_interruptible == 0);

	/* K9: INTERRUPTIBLE still ends for any pending signal. */
	reset();
	unblocked_result = 1;
	CHECK(sleep_once(WAITQ_INTERRUPTIBLE) == EINTR);
	CHECK(fatal_calls == 0);
	CHECK(interruptible_sleeps == 0);
	/* Flags 0 neither looks at signals nor uses the interruptible sleep. */
	reset();
	unblocked_result = 1;
	sleep_hook = wake_hook;
	CHECK(sleep_once(0) == 0);
	CHECK(fatal_calls == 0);
	CHECK(unblocked_calls == 0);
	CHECK(stop_calls == 0);
	CHECK(plain_sleeps == 1);
	CHECK(interruptible_sleeps == 0);
	/* An interruptible sleep is recorded as one. */
	reset();
	CHECK(sleep_once(WAITQ_INTERRUPTIBLE) == 0);
	CHECK(recorded_interruptible == 1);

	/* K11: a wakeup while the inspection ran unlocked: EAGAIN. */
	reset();
	fatal_hook = wake_on_check_hook;
	CHECK(sleep_once(WAITQ_KILLABLE) == EAGAIN);
	CHECK(interruptible_sleeps == 0);

	printf("waitq-killable-host-test: PASS\n");
	return 0;
}
