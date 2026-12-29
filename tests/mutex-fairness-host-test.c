/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that a mutex marked with mutex_set_fair() is handed to a waiter
 * that keeps losing it, and that nothing else changes.
 *
 * The real src/kern/lock.c and src/kern/waitq.c are linked in.  The file is
 * compiled twice: once as it is, against the kernel headers, to hold the
 * kernel-side stubs (the current thread, the scheduler's sleep and wakeup,
 * signals, the clock), and once with MF_HOST_SIDE, against the host's
 * headers, to run threads and the scenarios.
 *
 * Parts:
 *  S  deterministic scenarios, on one CPU and on several: one host thread
 *     drives, the sleepers are host threads that run only when resumed, and
 *     the clock is a number the scenario sets.
 *  T  eleven threads on four CPUs that hold the mutex for 5 ms and take it
 *     again at once: the longest wait and the spread of turns are checked.
 *  I  the same with half the threads interruptible and a signal stand-in
 *     sent 2000 times a second: the mutex is never held twice, and ends free.
 *  V  speed of uncontended and contended use, printed, not judged.
 *
 * With --unfair only T runs, without mutex_set_fair(), and is expected to
 * fail.
 *
 * Build and run: sh tests/mutex-fairness-host-test.sh
 */

/* The host side needs the GNU calls for CPU affinity, before any header. */
#if defined(MF_HOST_SIDE)
#define _GNU_SOURCE
#endif

#include <stdint.h>

/* How many thread slots one process of the test may use. */
#define MF_THREADS 512

/* How many mutexes the scenarios may take, one each. */
#define MF_MUTEXES 64

/* The result of a lock that a worker never finished. */
#define MF_PENDING (-1)

/* What an interruptible lock reports for an interrupted wait. */
#define MF_INTERRUPTED 1

/* The kernel side, called by the host side. */
void mfk_setup(int multi, int real_time);
void mfk_new_mutex(int fair);
void mfk_thread_reset(int thread);
void mfk_become(int thread);
void mfk_lock(void);
int mfk_lock_interruptible(void);
int mfk_trylock(void);
int mfk_unlock(void);
int mfk_wait_condition(void);
void mfk_wake_condition(void);
void mfk_interrupt(int thread, int terminate);
void mfk_clear_interrupt(int thread);
int mfk_interrupted(int thread);
void mfk_advance_ms(uint64_t ms);
unsigned mfk_word(void);
int mfk_heir(void);
unsigned mfk_starved(void);
int mfk_owner(void);
int mfk_queued(int thread);
int mfk_queue_empty(void);
unsigned mfk_wakeups(void);
unsigned mfk_clock_reads(void);

/* The host side, called by the kernel side. */
void mfh_sleep(int thread);
void mfh_sleep_prepare(int thread);
void mfh_wakeup(int thread);
uint64_t mfh_now_us(void);
void mfh_yield(void);

#ifndef MF_HOST_SIDE

#include <kern/clock.h>
#include <kern/lock.h>
#include <kern/sched.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/waitq.h>
#include <hal/hal.h>
#include <uapi/errno.h>

/* The threads the test plays, one per slot; thread_current() picks one. */
static struct thread mfk_threads[MF_THREADS];

/* The mutexes, one per scenario, so that abandoned sleepers touch no later one. */
static struct mutex mfk_mutexes[MF_MUTEXES];

/* The mutex the calls act on, and how many have been made. */
static struct mutex *mfk_mutex;
static unsigned mfk_mutex_count;

/* The condition mutex_wait() sleeps on. */
static struct wait_queue mfk_condition;

/* The CPUs hal_cpu_count() reports, and whether the clock is the host's. */
static unsigned mfk_cpus = 1U;
static int mfk_real_time;

/* The fake clock in milliseconds, and how often it was read. */
static uint64_t mfk_fake_ms = 1000U;
static unsigned mfk_clock_calls;

/* How often sched_wakeup() was called. */
static unsigned mfk_wakeup_calls;

/* The thread this host thread plays, and its interrupt flag. */
static __thread struct thread *mfk_current;
static __thread int mfk_irq_off;

/* The signal stand-in of each thread. */
static int mfk_signal[MF_THREADS];

static int mfk_index(const struct thread *thread);

/*
 * Chooses one CPU or four, and the fake clock or the host's.
 */
void
mfk_setup(
	int multi,
	int real_time)
{
	mfk_real_time = real_time;

	/* Makes the locks use atomics, which cannot be undone. */
	if (multi) {
		mfk_cpus = 4U;
		lock_cpus_start();
	}
}

/*
 * Makes a new mutex, fair when asked, and the condition that goes with it.
 */
void
mfk_new_mutex(
	int fair)
{
	mfk_mutex = &mfk_mutexes[mfk_mutex_count % MF_MUTEXES];
	mfk_mutex_count++;
	(void)mutex_init(mfk_mutex, LOCK_RANK_INODE_IO, "fairness test");
	if (fair)
		mutex_set_fair(mfk_mutex);
	waitq_init(&mfk_condition, "condition");
}

/*
 * Clears one thread slot.
 */
void
mfk_thread_reset(
	int thread)
{
	__builtin_memset(&mfk_threads[thread], 0, sizeof(mfk_threads[thread]));
	__atomic_store_n(&mfk_signal[thread], 0, __ATOMIC_SEQ_CST);
}

/*
 * Makes the calling host thread play the given thread.
 */
void
mfk_become(
	int thread)
{
	mfk_current = &mfk_threads[thread];
}

/*
 * Takes the mutex.
 */
void
mfk_lock(
	void)
{
	mutex_lock(mfk_mutex);
}

/*
 * Takes the mutex interruptibly; reports 0 or MF_INTERRUPTED.
 */
int
mfk_lock_interruptible(
	void)
{
	int error;

	/* The kernel's error numbers are not the host's. */
	error = mutex_lock_interruptible(mfk_mutex);
	if (error == EINTR)
		return MF_INTERRUPTED;
	return error;
}

/*
 * Tries to take the mutex.
 */
int
mfk_trylock(
	void)
{
	int taken;

	taken = mutex_trylock(mfk_mutex);
	return taken;
}

/*
 * Releases the mutex when the current thread owns it; reports whether it did.
 */
int
mfk_unlock(
	void)
{
	if (!mutex_owned(mfk_mutex))
		return 0;
	mutex_unlock(mfk_mutex);
	return 1;
}

/*
 * Waits on the condition while yielding the mutex the thread holds.
 */
int
mfk_wait_condition(
	void)
{
	uint64_t observed;
	int error;

	observed = waitq_sequence(&mfk_condition);
	error = mutex_wait(mfk_mutex, &mfk_condition, observed, 0, 0);
	return error;
}

/*
 * Wakes the condition; the caller holds the mutex.
 */
void
mfk_wake_condition(
	void)
{
	waitq_wake_one(&mfk_condition);
}

/*
 * Sends a signal stand-in, or a termination request, to a thread.
 */
void
mfk_interrupt(
	int thread,
	int terminate)
{
	if (terminate)
		__atomic_store_n(&mfk_threads[thread].terminate_requested, 1U, __ATOMIC_SEQ_CST);
	else
		__atomic_store_n(&mfk_signal[thread], 1, __ATOMIC_SEQ_CST);
	(void)__atomic_fetch_add(&mfk_threads[thread].interrupt_generation, 1U, __ATOMIC_SEQ_CST);
}

/*
 * Forgets a thread's signal and termination request.
 */
void
mfk_clear_interrupt(
	int thread)
{
	__atomic_store_n(&mfk_threads[thread].terminate_requested, 0U, __ATOMIC_SEQ_CST);
	__atomic_store_n(&mfk_signal[thread], 0, __ATOMIC_SEQ_CST);
}

/*
 * Tests whether a thread has a signal or a termination request.
 */
int
mfk_interrupted(
	int thread)
{
	int pending;

	pending = __atomic_load_n(&mfk_signal[thread], __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&mfk_threads[thread].terminate_requested, __ATOMIC_SEQ_CST) != 0U)
		pending = 1;
	return pending;
}

/*
 * Moves the fake clock.
 */
void
mfk_advance_ms(
	uint64_t ms)
{
	mfk_fake_ms += ms;
}

/*
 * Reads the mutex's locked word.
 */
unsigned
mfk_word(
	void)
{
	return __atomic_load_n(&mfk_mutex->locked, __ATOMIC_SEQ_CST);
}

/*
 * Reads the mutex's heir as a slot, or -1.
 */
int
mfk_heir(
	void)
{
	struct thread *heir;
	int index;

	heir = __atomic_load_n(&mfk_mutex->heir, __ATOMIC_SEQ_CST);
	index = mfk_index(heir);
	return index;
}

/*
 * Reads whether releases hand the mutex over.
 */
unsigned
mfk_starved(
	void)
{
	return __atomic_load_n(&mfk_mutex->starved, __ATOMIC_SEQ_CST);
}

/*
 * Reads the mutex's owner as a slot, or -1.
 */
int
mfk_owner(
	void)
{
	int index;

	index = mfk_index(__atomic_load_n(&mfk_mutex->owner, __ATOMIC_SEQ_CST));
	return index;
}

/*
 * Tests whether a thread sleeps on the mutex's waiters.
 */
int
mfk_queued(
	int thread)
{
	return mfk_threads[thread].wait_token.queue == &mfk_mutex->waiters;
}

/*
 * Tests whether nobody sleeps on the mutex's waiters.
 */
int
mfk_queue_empty(
	void)
{
	return mfk_mutex->waiters.head == NULL;
}

/*
 * Counts the wakeups so far.
 */
unsigned
mfk_wakeups(
	void)
{
	return __atomic_load_n(&mfk_wakeup_calls, __ATOMIC_SEQ_CST);
}

/*
 * Counts the reads of the clock so far.
 */
unsigned
mfk_clock_reads(
	void)
{
	return __atomic_load_n(&mfk_clock_calls, __ATOMIC_SEQ_CST);
}

/* The kernel's side of what lock.c and waitq.c call. */

struct thread *
thread_current(
	void)
{
	return mfk_current;
}

bool
hal_irq_disable(
	void)
{
	bool was_enabled;

	was_enabled = mfk_irq_off == 0;
	mfk_irq_off = 1;
	return was_enabled;
}

void
hal_irq_enable(
	void)
{
	mfk_irq_off = 0;
}

unsigned
hal_cpu_current(
	void)
{
	/* A value unique to each thread, so no other thread looks recursive. */
	return (unsigned)mfk_index(mfk_current);
}

unsigned
hal_cpu_count(
	void)
{
	return mfk_cpus;
}

void
sched_lockup_spinning(
	const struct spinlock *lock)
{
	(void)lock;

	/* A guard holder may be preempted on the host; let it run. */
	mfh_yield();
}

void
sched_lockup_spun(
	void)
{
}

uint64_t
clock_ticks(
	void)
{
	(void)__atomic_fetch_add(&mfk_clock_calls, 1U, __ATOMIC_SEQ_CST);
	if (mfk_real_time)
		return mfh_now_us();
	return mfk_fake_ms;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	/* A tick is a microsecond of the host's clock, or a fake millisecond. */
	if (mfk_real_time)
		return ticks / 1000U;
	return ticks;
}

uint64_t
sched_ticks(
	void)
{
	return 0;
}

void
sched_wakeup(
	struct thread *thread)
{
	(void)__atomic_fetch_add(&mfk_wakeup_calls, 1U, __ATOMIC_SEQ_CST);
	mfh_wakeup(mfk_index(thread));
}

void
sched_sleep_locked(
	uint64_t timeout_tick,
	struct spinlock *condition_lock)
{
	int index;

	(void)timeout_tick;
	index = mfk_index(mfk_current);
	mfh_sleep_prepare(index);
	spin_unlock(condition_lock);
	mfh_sleep(index);
	spin_lock(condition_lock);
}

int
sched_sleep_locked_interruptible(
	uint64_t timeout_tick,
	struct spinlock *condition_lock,
	uint64_t observed_generation)
{
	int index;

	(void)timeout_tick;
	index = mfk_index(mfk_current);
	mfh_sleep_prepare(index);

	/* An interrupt newer than the snapshot: no sleep, the lock is kept. */
	if (__atomic_load_n(&mfk_current->interrupt_generation, __ATOMIC_SEQ_CST) !=
	    observed_generation)
		return 1;

	spin_unlock(condition_lock);
	mfh_sleep(index);
	spin_lock(condition_lock);
	return 0;
}

int
signal_pending_unblocked(
	const struct thread *thread)
{
	int pending;

	pending = __atomic_load_n(&mfk_signal[mfk_index(thread)], __ATOMIC_SEQ_CST);
	return pending;
}

int
process_stop_requested(
	const struct thread *thread)
{
	(void)thread;
	return 0;
}

enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	(void)thread;
	return SIGNAL_FATAL_NONE;
}

/* The slot of a thread, or -1. */
static int
mfk_index(
	const struct thread *thread)
{
	if (thread == NULL)
		return -1;
	return (int)(thread - mfk_threads);
}

#else /* MF_HOST_SIDE */

#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* The words of the mutex, as src/kern/lock.c names them. */
#define MF_FREE      0U
#define MF_HELD      1U
#define MF_CONTENDED 2U
#define MF_HANDOFF   3U

/* What a scenario worker does. */
enum mf_op {
	MF_OP_LOCK,
	MF_OP_LOCK_INTERRUPTIBLE,
	MF_OP_WAIT
};

/* What a scenario worker is doing. */
enum mf_state {
	MF_RUNNING,
	MF_ASLEEP,
	MF_DONE
};

/* The host side of one thread slot: how it is parked and woken. */
struct mf_slot {
	atomic_int go;
	atomic_int state;
	atomic_int woken;
	int result;
	int op;
	int thread;
	pthread_t handle;
};

/* The statistics one measured thread gathers. */
struct mf_runner {
	pthread_t handle;
	int thread;
	int interruptible;
	uint64_t turns;
	uint64_t max_wait_us;
	uint64_t interrupted;
	uint64_t taken_with_request;
};

/* The slots, indexed like the kernel side's threads. */
static struct mf_slot mf_slots[MF_THREADS];

/* The next unused slot; each scenario and run takes fresh ones. */
static int mf_next_slot;

/* Nonzero while the sleepers run only when the scenario resumes them. */
static int mf_stepped = 1;

/* The settings of a measured run, read by its threads. */
static uint64_t mf_deadline_us;
static unsigned mf_hold_us;
static unsigned mf_think_us;
static int mf_hold_sleeps;

/* The threads that hold the mutex now, which must never pass one. */
static atomic_int mf_inside;
static atomic_int mf_double_holds;

/* Failures and checks, across the whole run. */
static int mf_failures;
static unsigned mf_checks;
static const char *mf_case_name;

static void mf_futex_wait(atomic_int *word, int value);
static void mf_futex_wake(atomic_int *word);
static int mf_check(int condition, const char *what, int line);
static int mf_new_thread(void);
static void mf_wait_settled(int thread);
static void *mf_worker(void *argument);
static int mf_start(int thread, enum mf_op op);
static int mf_resume(int thread);
static int mf_asleep(int thread);
static int mf_done(int thread);
static int mf_woken(int thread);
static void mf_unwoken(int thread);
static void mf_scenario_unfair(void);
static void mf_scenario_short_wait(void);
static void mf_scenario_hand_over(void);
static void mf_scenario_empty_queue(void);
static void mf_scenario_interrupted_heir(void);
static void mf_scenario_other_interrupted(void);
static void mf_scenario_wait_hands_over(void);
static void mf_scenario_wait_yields(void);
static void mf_scenarios(int multi);
static void mf_spin_us(unsigned us);
static void *mf_runner_main(void *argument);
static void *mf_interrupter_main(void *argument);
static int mf_pin(void);
static void mf_run(struct mf_runner *runners, unsigned count, unsigned seconds_ms, int interrupt_half);
static void mf_part_t(int fair);
static void mf_part_i(void);
static void mf_part_v(void);

#define CHECK(condition) \
	do { \
		if (!mf_check((condition), #condition, __LINE__)) \
			return; \
	} while (0)

/*
 * Runs the parts and reports.
 */
int
main(
	int argc,
	char **argv)
{
	int unfair;
	int speed;
	int i;

	unfair = 0;
	speed = 0;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--unfair") == 0)
			unfair = 1;
		else if (strcmp(argv[i], "--speed") == 0)
			speed = 1;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The speed measurement runs alone, so nothing else competes. */
	if (speed) {
		mf_stepped = 0;
		mfk_setup(1, 1);
		mf_part_v();
		return 0;
	}

	/* One CPU first: the change to several cannot be undone. */
	if (!unfair) {
		mfk_setup(0, 0);
		mf_scenarios(0);
		mfk_setup(1, 0);
		mf_scenarios(1);
	}

	/* Real threads and the host's clock. */
	mf_stepped = 0;
	mfk_setup(1, 1);
	mf_part_t(!unfair);
	if (!unfair)
		mf_part_i();

	if (mf_failures != 0) {
		printf("mutex-fairness-host-test: FAIL (%d failed, %u checks)\n",
		       mf_failures, mf_checks);
		return 1;
	}
	printf("mutex-fairness-host-test: PASS (%u checks)\n", mf_checks);
	return 0;
}

/*
 * Makes a sleep start: a wakeup from here on must end it.
 */
void
mfh_sleep_prepare(
	int thread)
{
	atomic_store(&mf_slots[thread].woken, 0);
	if (!mf_stepped)
		atomic_store(&mf_slots[thread].go, 0);
}

/*
 * Sleeps until a wakeup (real threads) or a resume (scenarios).
 */
void
mfh_sleep(
	int thread)
{
	struct mf_slot *slot;

	slot = &mf_slots[thread];
	if (mf_stepped) {
		atomic_store(&slot->state, MF_ASLEEP);
		mf_futex_wake(&slot->state);
	}
	while (atomic_load(&slot->go) == 0)
		mf_futex_wait(&slot->go, 0);
	atomic_store(&slot->go, 0);
}

/*
 * A wakeup of a thread.  A scenario's sleeper only notes it.
 */
void
mfh_wakeup(
	int thread)
{
	atomic_store(&mf_slots[thread].woken, 1);
	if (mf_stepped)
		return;
	atomic_store(&mf_slots[thread].go, 1);
	mf_futex_wake(&mf_slots[thread].go);
}

/*
 * The host's monotonic clock in microseconds.
 */
uint64_t
mfh_now_us(
	void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}

/*
 * Lets another host thread run.
 */
void
mfh_yield(
	void)
{
	sched_yield();
}

/* Sleeps while a word keeps a value. */
static void
mf_futex_wait(
	atomic_int *word,
	int value)
{
	syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, value, NULL, NULL, 0);
}

/* Wakes whoever sleeps on a word. */
static void
mf_futex_wake(
	atomic_int *word)
{
	syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 64, NULL, NULL, 0);
}

/* Counts a check and reports a failed one. */
static int
mf_check(
	int condition,
	const char *what,
	int line)
{
	mf_checks++;
	if (!condition) {
		printf("FAIL %s (line %d): %s\n", mf_case_name, line, what);
		mf_failures++;
	}
	return condition;
}

/* Takes a fresh thread slot. */
static int
mf_new_thread(
	void)
{
	int thread;

	thread = mf_next_slot;
	mf_next_slot++;
	if (thread >= MF_THREADS) {
		printf("out of thread slots\n");
		exit(2);
	}
	mfk_thread_reset(thread);
	memset(&mf_slots[thread], 0, sizeof(mf_slots[thread]));
	mf_slots[thread].thread = thread;
	mf_slots[thread].result = MF_PENDING;
	return thread;
}

/* Waits until a scenario worker sleeps or ends. */
static void
mf_wait_settled(
	int thread)
{
	while (atomic_load(&mf_slots[thread].state) == MF_RUNNING)
		mf_futex_wait(&mf_slots[thread].state, MF_RUNNING);
}

/* The body of a scenario worker: one lock or one condition wait. */
static void *
mf_worker(
	void *argument)
{
	struct mf_slot *slot;

	slot = argument;
	mfk_become(slot->thread);
	switch (slot->op) {
	case MF_OP_LOCK:
		mfk_lock();
		slot->result = 0;
		break;
	case MF_OP_LOCK_INTERRUPTIBLE:
		slot->result = mfk_lock_interruptible();
		break;
	default:
		slot->result = mfk_wait_condition();
		break;
	}
	atomic_store(&slot->state, MF_DONE);
	mf_futex_wake(&slot->state);
	return NULL;
}

/* Runs one operation as a thread until it sleeps or ends. */
static int
mf_start(
	int thread,
	enum mf_op op)
{
	int error;

	mf_slots[thread].op = op;
	atomic_store(&mf_slots[thread].state, MF_RUNNING);
	error = pthread_create(&mf_slots[thread].handle, NULL, mf_worker, &mf_slots[thread]);
	if (error != 0) {
		printf("pthread_create failed\n");
		exit(2);
	}
	pthread_detach(mf_slots[thread].handle);
	mf_wait_settled(thread);
	return 1;
}

/* Runs a sleeping worker until it sleeps again or ends. */
static int
mf_resume(
	int thread)
{
	struct mf_slot *slot;

	slot = &mf_slots[thread];
	if (atomic_load(&slot->state) != MF_ASLEEP)
		return 0;
	atomic_store(&slot->state, MF_RUNNING);
	atomic_store(&slot->go, 1);
	mf_futex_wake(&slot->go);
	mf_wait_settled(thread);
	return 1;
}

/* Tests whether a worker sleeps. */
static int
mf_asleep(
	int thread)
{
	return atomic_load(&mf_slots[thread].state) == MF_ASLEEP;
}

/* Tests whether a worker's operation ended. */
static int
mf_done(
	int thread)
{
	return atomic_load(&mf_slots[thread].state) == MF_DONE;
}

/* Tests whether a wakeup reached a worker since it last slept. */
static int
mf_woken(
	int thread)
{
	return atomic_load(&mf_slots[thread].woken);
}

/* Forgets a wakeup already seen. */
static void
mf_unwoken(
	int thread)
{
	atomic_store(&mf_slots[thread].woken, 0);
}

/* An unmarked mutex never hands over, however long a waiter loses. */
static void
mf_scenario_unfair(
	void)
{
	int a;
	int b;
	int i;
	unsigned clock_before;

	mf_case_name = "unfair mutex";
	mfk_new_mutex(0);
	a = mf_new_thread();
	b = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	clock_before = mfk_clock_reads();
	mf_start(b, MF_OP_LOCK);
	CHECK(mf_asleep(b));

	/* B loses again and again, long after 10 ms. */
	for (i = 0; i < 5; i++) {
		mfk_advance_ms(50);
		mfk_become(a);
		CHECK(mfk_unlock());
		CHECK(mf_woken(b));
		CHECK(mfk_trylock());
		CHECK(mf_resume(b));
		CHECK(mf_asleep(b));
		CHECK(mfk_starved() == 0U);
		CHECK(mfk_heir() == -1);
		CHECK(mfk_word() == MF_CONTENDED);
	}
	CHECK(mfk_clock_reads() == clock_before);

	/* A release without a retake lets B take it. */
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_word() == MF_FREE);
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
	CHECK(mfk_owner() == b);
	CHECK(mfk_word() == MF_CONTENDED);
}

/* A marked mutex does not hand over before the wait reaches 10 ms. */
static void
mf_scenario_short_wait(
	void)
{
	int a;
	int b;

	mf_case_name = "short wait";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK);
	CHECK(mf_asleep(b));

	/* Lost at 5 ms and at 9 ms: no hand-over. */
	mfk_advance_ms(5);
	CHECK(mfk_unlock());
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mfk_starved() == 0U);
	mfk_advance_ms(4);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_heir() == -1);
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mfk_starved() == 0U);

	/* A plain release frees the mutex. */
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_word() == MF_FREE);
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
}

/* A waiter that loses at 10 ms is handed the mutex, and nobody else takes it. */
static void
mf_scenario_hand_over(
	void)
{
	int a;
	int b;
	int c;
	int d;

	mf_case_name = "hand over";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	c = mf_new_thread();
	d = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK);

	/* B loses exactly 10 ms after it first slept. */
	mfk_advance_ms(10);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mf_asleep(b));
	CHECK(mfk_starved() == 1U);
	CHECK(mfk_queued(b));

	/* The next release gives the mutex to B. */
	mfk_become(a);
	mf_unwoken(b);
	CHECK(mfk_unlock());
	CHECK(mfk_heir() == b);
	CHECK(mfk_word() == MF_HANDOFF);
	CHECK(mf_woken(b));
	CHECK(!mfk_queued(b));

	/* Nobody else takes it meanwhile: not a trylock, not a new sleeper. */
	CHECK(!mfk_trylock());
	mfk_become(d);
	CHECK(!mfk_trylock());
	mf_start(c, MF_OP_LOCK);
	CHECK(mf_asleep(c));
	CHECK(mfk_word() == MF_HANDOFF);
	CHECK(mfk_heir() == b);
	CHECK(mfk_queued(c));

	/* A sleeper that returns without a wakeup does not take it either. */
	CHECK(mf_resume(c));
	CHECK(mf_asleep(c));
	CHECK(mfk_word() == MF_HANDOFF);
	CHECK(mfk_heir() == b);

	/* B takes it, contended; its wait was long and C waits, so it stays. */
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
	CHECK(mfk_owner() == b);
	CHECK(mfk_word() == MF_CONTENDED);
	CHECK(mfk_heir() == -1);
	CHECK(mfk_starved() == 1U);

	/* C, which has not waited 10 ms, is given it and ends the hand-overs. */
	mfk_become(b);
	mf_unwoken(c);
	CHECK(mfk_unlock());
	CHECK(mfk_heir() == c);
	CHECK(mf_woken(c));
	CHECK(mf_resume(c));
	CHECK(mf_done(c));
	CHECK(mfk_owner() == c);
	CHECK(mfk_starved() == 0U);
	mfk_become(c);
	CHECK(mfk_unlock());
	CHECK(mfk_word() == MF_FREE);
}

/* An heir with nobody behind it ends the hand-overs, as does an empty queue. */
static void
mf_scenario_empty_queue(
	void)
{
	int a;
	int b;

	mf_case_name = "heir alone";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK);
	mfk_advance_ms(20);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mfk_starved() == 1U);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_heir() == b);
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
	CHECK(mfk_starved() == 0U);
	CHECK(mfk_queue_empty());

	/* The starved mutex whose waiter left: the release frees it. */
	mf_case_name = "starved, queue empty";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK_INTERRUPTIBLE);
	mfk_advance_ms(20);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mfk_starved() == 1U);
	mfk_interrupt(b, 1);
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
	CHECK(mf_slots[b].result == MF_INTERRUPTED);
	CHECK(mfk_queue_empty());
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_starved() == 0U);
	CHECK(mfk_word() == MF_FREE);
	CHECK(mfk_heir() == -1);
}

/* An heir that is also asked to end takes the mutex and reports success. */
static void
mf_scenario_interrupted_heir(
	void)
{
	int a;
	int b;
	int terminate;

	for (terminate = 0; terminate < 2; terminate++) {
		mf_case_name = terminate ? "heir terminated" : "heir signalled";
		mfk_new_mutex(1);
		a = mf_new_thread();
		b = mf_new_thread();
		mfk_become(a);
		CHECK(mfk_trylock());
		mf_start(b, MF_OP_LOCK_INTERRUPTIBLE);
		mfk_advance_ms(20);
		mfk_become(a);
		CHECK(mfk_unlock());
		CHECK(mfk_trylock());
		CHECK(mf_resume(b));
		CHECK(mfk_starved() == 1U);
		mfk_become(a);
		CHECK(mfk_unlock());
		CHECK(mfk_heir() == b);
		mfk_interrupt(b, terminate);
		CHECK(mf_resume(b));
		CHECK(mf_done(b));
		CHECK(mf_slots[b].result == 0);
		CHECK(mfk_owner() == b);
		CHECK(mfk_heir() == -1);
		mfk_become(b);
		CHECK(mfk_unlock());
		CHECK(mfk_word() == MF_FREE);
	}
}

/* A sleeper that is not the heir ends with EINTR and wakes nobody. */
static void
mf_scenario_other_interrupted(
	void)
{
	int a;
	int b;
	int c;
	int d;
	unsigned wakeups;

	mf_case_name = "non-heir EINTR";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	c = mf_new_thread();
	d = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK);
	mf_start(c, MF_OP_LOCK);
	mf_start(d, MF_OP_LOCK_INTERRUPTIBLE);

	/* B loses after 20 ms and re-joins behind D; C is at the head. */
	mfk_advance_ms(20);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mfk_starved() == 1U);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_heir() == c);

	/* D is not the heir: it ends with EINTR and wakes nobody. */
	mf_unwoken(b);
	wakeups = mfk_wakeups();
	mfk_interrupt(d, 1);
	CHECK(mf_resume(d));
	CHECK(mf_done(d));
	CHECK(mf_slots[d].result == MF_INTERRUPTED);
	CHECK(mfk_wakeups() == wakeups);
	CHECK(!mf_woken(b));
	CHECK(mfk_word() == MF_HANDOFF);
	CHECK(mfk_heir() == c);
	CHECK(mfk_queued(b));
	CHECK(mf_resume(c));
	CHECK(mf_done(c));
	CHECK(mfk_owner() == c);
}

/* mutex_wait() hands a starved mutex to the head of the queue. */
static void
mf_scenario_wait_hands_over(
	void)
{
	int a;
	int b;

	mf_case_name = "mutex_wait hands over";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK);
	mfk_advance_ms(20);
	mfk_become(a);
	CHECK(mfk_unlock());
	CHECK(mfk_trylock());
	CHECK(mf_resume(b));
	CHECK(mfk_starved() == 1U);

	/* A sleeps on the condition: the mutex goes to B. */
	mf_unwoken(b);
	mf_start(a, MF_OP_WAIT);
	CHECK(mf_asleep(a));
	CHECK(mfk_heir() == b);
	CHECK(mfk_word() == MF_HANDOFF);
	CHECK(mf_woken(b));
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
	CHECK(mfk_owner() == b);
	mfk_become(b);
	mfk_wake_condition();
	CHECK(mfk_unlock());
	CHECK(mf_resume(a));
	CHECK(mf_done(a));
	CHECK(mf_slots[a].result == 0);
	CHECK(mfk_owner() == a);
}

/* Without starvation mutex_wait() leaves the mutex to whoever holds the guard. */
static void
mf_scenario_wait_yields(
	void)
{
	int a;
	int b;
	int d;

	mf_case_name = "mutex_wait yields";
	mfk_new_mutex(1);
	a = mf_new_thread();
	b = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(b, MF_OP_LOCK);
	mf_start(a, MF_OP_WAIT);
	CHECK(mf_asleep(a));
	CHECK(mfk_heir() == -1);
	CHECK(mfk_word() == MF_HANDOFF);
	CHECK(mf_resume(b));
	CHECK(mf_done(b));
	mfk_become(b);
	mfk_wake_condition();
	CHECK(mfk_unlock());
	CHECK(mf_resume(a));
	CHECK(mf_done(a));

	/* Nobody waits for the mutex: a trylock takes the yielded one. */
	mfk_new_mutex(1);
	a = mf_new_thread();
	d = mf_new_thread();
	mfk_become(a);
	CHECK(mfk_trylock());
	mf_start(a, MF_OP_WAIT);
	CHECK(mf_asleep(a));
	CHECK(mfk_heir() == -1);
	mfk_become(d);
	CHECK(mfk_trylock());
	mfk_wake_condition();
	CHECK(mfk_unlock());
	CHECK(mf_resume(a));
	CHECK(mf_done(a));
}

/* Runs every scenario on the CPU count in effect. */
static void
mf_scenarios(
	int multi)
{
	int before;

	before = mf_failures;
	mf_scenario_unfair();
	mf_scenario_short_wait();
	mf_scenario_hand_over();
	mf_scenario_empty_queue();
	mf_scenario_interrupted_heir();
	mf_scenario_other_interrupted();
	mf_scenario_wait_hands_over();
	mf_scenario_wait_yields();
	printf("S %s: %d failed\n", multi ? "four CPUs" : "one CPU", mf_failures - before);
}

/* Keeps the CPU busy for a time. */
static void
mf_spin_us(
	unsigned us)
{
	uint64_t end;

	if (us == 0U)
		return;
	end = mfh_now_us() + us;
	while (mfh_now_us() < end)
		;
}

/* One measured thread: take, hold, release, think, until the deadline. */
static void *
mf_runner_main(
	void *argument)
{
	struct mf_runner *runner;
	uint64_t start;
	uint64_t wait;
	int error;
	int i;

	runner = argument;
	mfk_become(runner->thread);
	while (mfh_now_us() < mf_deadline_us) {
		start = mfh_now_us();
		error = 0;
		if (runner->interruptible)
			error = mfk_lock_interruptible();
		else
			mfk_lock();
		if (error != 0) {
			runner->interrupted++;
			mfk_clear_interrupt(runner->thread);
			continue;
		}
		wait = mfh_now_us() - start;
		if (wait > runner->max_wait_us)
			runner->max_wait_us = wait;
		if (runner->interruptible && mfk_interrupted(runner->thread))
			runner->taken_with_request++;

		if (atomic_fetch_add(&mf_inside, 1) != 0)
			atomic_fetch_add(&mf_double_holds, 1);
		runner->turns++;
		if (mf_hold_sleeps) {
			usleep(mf_hold_us);
		} else if (mf_hold_us != 0U) {
			mf_spin_us(mf_hold_us);
		} else {
			/* About 0.2 us of holding. */
			for (i = 0; i < 8; i++)
				__asm__ volatile("pause");
		}
		atomic_fetch_sub(&mf_inside, 1);
		(void)mfk_unlock();
		if (runner->interruptible)
			mfk_clear_interrupt(runner->thread);
		mf_spin_us(mf_think_us);
	}
	return NULL;
}

/* Sends a signal stand-in to a random interruptible thread 2000 times a second. */
static void *
mf_interrupter_main(
	void *argument)
{
	struct mf_runner *runners;
	unsigned seed;
	unsigned pick;
	int thread;

	runners = argument;
	seed = 1U;
	while (mfh_now_us() < mf_deadline_us) {
		usleep(500);
		seed = seed * 1103515245U + 12345U;
		pick = (seed >> 16) % 5U;
		thread = runners[pick * 2U + 1U].thread;
		mfk_interrupt(thread, (int)((seed >> 8) & 1U));
		atomic_store(&mf_slots[thread].go, 1);
		mf_futex_wake(&mf_slots[thread].go);
	}
	return NULL;
}

/* Restricts the process to four CPUs, so that the threads contend. */
static int
mf_pin(
	void)
{
	cpu_set_t allowed;
	cpu_set_t chosen;
	int cpu;
	int count;

	if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0)
		return 0;
	CPU_ZERO(&chosen);
	count = 0;
	for (cpu = 0; cpu < CPU_SETSIZE && count < 4; cpu++) {
		if (CPU_ISSET(cpu, &allowed)) {
			CPU_SET(cpu, &chosen);
			count++;
		}
	}
	return sched_setaffinity(0, sizeof(chosen), &chosen) == 0;
}

/* Runs a set of threads on a new mutex (made by the caller) for a time. */
static void
mf_run(
	struct mf_runner *runners,
	unsigned count,
	unsigned milliseconds,
	int interrupt_half)
{
	pthread_t interrupter;
	unsigned i;

	atomic_store(&mf_inside, 0);
	for (i = 0; i < count; i++) {
		memset(&runners[i], 0, sizeof(runners[i]));
		runners[i].thread = mf_new_thread();
		runners[i].interruptible = interrupt_half && (i % 2U) == 1U;
	}
	mf_deadline_us = mfh_now_us() + (uint64_t)milliseconds * 1000U;
	for (i = 0; i < count; i++) {
		if (pthread_create(&runners[i].handle, NULL, mf_runner_main, &runners[i]) != 0) {
			printf("pthread_create failed\n");
			exit(2);
		}
	}
	if (interrupt_half &&
	    pthread_create(&interrupter, NULL, mf_interrupter_main, runners) != 0) {
		printf("pthread_create failed\n");
		exit(2);
	}
	for (i = 0; i < count; i++)
		pthread_join(runners[i].handle, NULL);
	if (interrupt_half)
		pthread_join(interrupter, NULL);
}

/* No thread waits long and the turns are spread evenly. */
static void
mf_part_t(
	int fair)
{
	static const unsigned think[2] = { 0U, 5U };
	struct mf_runner runners[11];
	uint64_t longest;
	uint64_t least;
	uint64_t most;
	unsigned i;
	unsigned k;

	mf_case_name = "T";
	(void)mf_pin();
	mf_hold_us = 5000U;
	mf_hold_sleeps = 1;
	for (k = 0; k < 2U; k++) {
		mf_think_us = think[k];
		mfk_new_mutex(fair);
		mf_run(runners, 11U, 5000U, 0);
		longest = 0;
		least = UINT64_MAX;
		most = 0;
		for (i = 0; i < 11U; i++) {
			if (runners[i].max_wait_us > longest)
				longest = runners[i].max_wait_us;
			if (runners[i].turns < least)
				least = runners[i].turns;
			if (runners[i].turns > most)
				most = runners[i].turns;
		}
		printf("T think %u us: turns %llu..%llu, longest wait %llu us\n",
		       think[k], (unsigned long long)least,
		       (unsigned long long)most, (unsigned long long)longest);
		(void)mf_check(longest <= 400000U, "longest wait at most 400 ms", __LINE__);
		(void)mf_check(most <= 2U * least, "most turns at most twice the least", __LINE__);
		(void)mf_check(atomic_load(&mf_double_holds) == 0, "never two holders", __LINE__);
	}
}

/* Interrupts never leave the mutex held by nobody or by two. */
static void
mf_part_i(
	void)
{
	struct mf_runner runners[11];
	uint64_t turns;
	uint64_t interrupted;
	uint64_t taken;
	unsigned i;

	mf_case_name = "I";
	mf_hold_us = 2000U;
	mf_hold_sleeps = 1;
	mf_think_us = 0U;
	mfk_new_mutex(1);
	mf_run(runners, 11U, 6000U, 1);
	turns = 0;
	interrupted = 0;
	taken = 0;
	for (i = 0; i < 11U; i++) {
		turns += runners[i].turns;
		interrupted += runners[i].interrupted;
		taken += runners[i].taken_with_request;
	}
	printf("I: turns %llu, interrupted %llu, taken with a request pending %llu\n",
	       (unsigned long long)turns, (unsigned long long)interrupted,
	       (unsigned long long)taken);
	(void)mf_check(atomic_load(&mf_double_holds) == 0, "never two holders", __LINE__);
	(void)mf_check(interrupted != 0U, "some waits were interrupted", __LINE__);
	(void)mf_check(mfk_word() == MF_FREE, "the word ends free", __LINE__);
	(void)mf_check(mfk_heir() == -1, "no heir at the end", __LINE__);
	(void)mf_check(mfk_queue_empty(), "nobody left asleep", __LINE__);
}

/* Prints the speed of three patterns, with and without the mark. */
static void
mf_part_v(
	void)
{
	static const struct {
		unsigned threads;
		unsigned hold_us;
		unsigned think_us;
		const char *name;
	} shape[3] = {
		{ 1U, 0U, 0U, "1 thread, lock and unlock" },
		{ 4U, 0U, 0U, "4 threads, 0.2 us" },
		{ 11U, 50U, 1U, "11 threads, 50 us, think 1 us" },
	};
	struct mf_runner runners[11];
	uint64_t turns;
	uint64_t longest;
	unsigned k;
	unsigned run;
	unsigned i;
	int fair;

	mf_case_name = "V";
	(void)mf_pin();
	mf_hold_sleeps = 0;
	for (k = 0; k < 3U; k++) {
		mf_hold_us = shape[k].hold_us;
		mf_think_us = shape[k].think_us;
		for (run = 0; run < 5U; run++) {
			for (fair = 0; fair < 2; fair++) {
				mfk_new_mutex(fair);
				mf_run(runners, shape[k].threads, 1000U, 0);
				turns = 0;
				longest = 0;
				for (i = 0; i < shape[k].threads; i++) {
					turns += runners[i].turns;
					if (runners[i].max_wait_us > longest)
						longest = runners[i].max_wait_us;
				}
				printf("V %s | %s | turns/s %llu | longest wait %llu us\n",
				       shape[k].name, fair ? "fair" : "unmarked",
				       (unsigned long long)turns,
				       (unsigned long long)longest);
			}
		}
	}
}

#endif /* MF_HOST_SIDE */
