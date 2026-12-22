/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pool of threads that run the tasks of groups (base/forkjoin.h).
 *
 * A group lives on the stack of its caller.  The caller links it in the
 * pool's list, wakes (or makes) the threads the group can use and takes
 * tasks of it itself; a thread of the pool that has no task takes one from
 * the shallowest group that still has some, so the largest parts are handed
 * out first.  A task is claimed with one atomic add on the group's cursor;
 * everything else (the list, the counts of finished tasks, the sleep and
 * the wake) is under the pool's lock.
 *
 * A thread that took a task out of a group is counted in the group's
 * finished tasks only when it is through with all the tasks it took, and the
 * caller leaves only once every task of the group is counted, so the group
 * on the caller's stack is never touched by a thread after the caller left.
 */

#include "base/forkjoin.h"
#include "base/base.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The states of the pool: not configured, being configured, ready, configured without threads. */
#define FORK_UNCONFIGURED	0
#define FORK_CONFIGURING	1
#define FORK_READY		2
#define FORK_SERIAL		3

/* The states of the measure of the wake's cost: not made, being made, made. */
#define FORK_PROBE_NONE		0
#define FORK_PROBE_MAKING	1
#define FORK_PROBE_MADE		2

/*
 * How many empty groups the measure runs at most (the first one it runs only
 * starts the thread), how many samples make a measure worth keeping (half of
 * the groups that can give one), how long a probe task waits for another
 * thread, and how long the groups of the measure may take together, in
 * nanoseconds.
 */
#define FORK_PROBE_ROUNDS	8U
#define FORK_PROBE_ENOUGH	4U
#define FORK_PROBE_WAIT_NS	2000000ULL
#define FORK_PROBE_BUDGET_NS	4000000ULL

/* What the measure reports when no thread answered in time: the wait it gave up after. */
#define FORK_PROBE_LATE_NS	FORK_PROBE_WAIT_NS

/* How long after a measure that was not kept the next one may run, in nanoseconds. */
#define FORK_PROBE_RETRY_NS	100000000ULL

/*
 * How many measures that were not kept are made at most before the smallest sample seen is kept (when it is at most
 * FORK_PROBE_KEEP_NS: a larger one was made while the pool was busy, and is measured again after
 * FORK_PROBE_REMEASURE_NS), so the callers stop paying for the measure.  A measure that saw no sample at all is made
 * again after a wait that doubles from FORK_PROBE_RETRY_NS up to FORK_PROBE_RETRY_MAX_NS.
 */
#define FORK_PROBE_MISSES_MAX	4U
#define FORK_PROBE_KEEP_NS	1000000ULL
#define FORK_PROBE_REMEASURE_NS	10000000000ULL
#define FORK_PROBE_RETRY_MAX_NS	1600000000ULL

/* How long an idle thread polls for a group before it sleeps, when the polling is on, in nanoseconds. */
#define FORK_SPIN_NS		100000ULL

/*
 * One group of tasks, on the stack of its caller.
 *
 * Set before the group is linked and read-only afterwards: count, order,
 * task, context and depth (the number of groups the caller's thread runs a
 * task of, so that the outermost group is the shallowest).  cursor (the next
 * slot to claim) and stopped (a task failed) are atomic.  Under the pool's
 * lock: the list links, finished (the slots whose task ran or was passed
 * over) and the error of the failed task of the lowest index.
 */
struct fork_group {
	struct fork_group *next;
	struct fork_group *previous;
	size_t count;
	const uint32_t *order;
	wb_fork_task task;
	void *context;
	unsigned depth;
	size_t cursor;
	int stopped;
	size_t finished;
	int error;
	size_t error_index;
};

/* A thread of the pool: its handle and its lane (its place in the pool's array, plus one). */
struct fork_worker {
	struct wb_thread thread;
	unsigned lane;
};

/*
 * The pool of the process.
 *
 * state is atomic: a configured pool is read-only in the fields set at
 * configuration (most, stack, enter, workers).  Under lock: the list of the
 * groups (first, last), the threads made (started, whether making one
 * failed), the threads asleep (idle) and the wakes sent that no thread took
 * yet (pending), the threads that poll (spinning) and the ones of them a
 * group counted on (spin_taken), the threads to be made (start_want) and
 * whether a caller is making them (starting), ending, and the measure of the
 * wake's cost (and the time before which a measure that was not kept is not
 * made again, and how many measures were not kept).  work is signalled to
 * wake a sleeping thread, joined is
 * broadcast when a group is finished and when the measure is.  lanes is
 * atomic: 1 plus the threads there may be.  registered is the number of
 * groups in the list, atomic so that a task reads it without the lock.
 * generation is atomic and counts the groups linked, so that a polling
 * thread sees a new one without the lock.
 */
struct fork_pool {
	int state;
	struct wb_mutex lock;
	struct wb_cond work;
	struct wb_cond joined;
	struct fork_worker *workers;
	unsigned most;
	size_t stack;
	void (*enter)(void);
	unsigned lanes;
	struct fork_group *first;
	struct fork_group *last;
	unsigned started;
	int start_failed;
	unsigned idle;
	unsigned pending;
	unsigned spinning;
	unsigned spin_taken;
	unsigned start_want;
	int starting;
	int ending;
	int probe_state;
	uint64_t wake_ns;
	uint64_t probe_retry_ns;
	unsigned probe_misses;
	/* The smallest of the measures' middle samples that were not kept (0: none), and the wait before the next measure when none had a sample. */
	uint64_t probe_best_ns;
	uint64_t probe_backoff_ns;
	unsigned registered;
	unsigned generation;
};

/* The process's pool, all zero (not configured) until wb_fork_configure. */
static struct fork_pool fork_pool;

/* Whether idle threads poll before they sleep (wb_fork_spin); atomic, and kept across a shutdown. */
static int fork_spin;

/*
 * How many groups the running thread is inside a task of, which is the depth
 * of the group it runs next.  A thread that runs no task has 0.
 */
static PORTABLE_THREAD_LOCAL unsigned fork_depth;

/* The state of one measure of the wake's cost: when the group was handed over and what a pool thread saw. */
struct fork_probe {
	uint64_t handed_ns;
	uint64_t woke_ns;
	int woke;
};

static size_t fork_work(struct fork_group *group, size_t slot, unsigned lane);
static void fork_fail(struct fork_group *group, size_t index, int error);
static struct fork_group *fork_pick(struct fork_pool *pool, size_t *slot);
static int fork_publish(struct fork_pool *pool, struct fork_group *group);
static void fork_start_workers(struct fork_pool *pool);
static void fork_worker_main(void *argument);
static void fork_poll(struct fork_pool *pool, unsigned seen);
static void fork_unlink(struct fork_pool *pool, struct fork_group *group);
static int fork_probe_task(void *context, size_t index, unsigned lane);
static uint64_t fork_probe_measure(int *enough, unsigned *samples);
static unsigned fork_started(struct fork_pool *pool);

/*
 * Configures the process's pool, once: the first call wins and a later one
 * reports EBUSY.  A pool with no thread allowed runs every group on its
 * caller.  Reports 0, ENOTSUP when the program gave no threads yet (a later
 * call may configure), ENOMEM or EBUSY.
 */
int
wb_fork_configure(
	size_t stack_size,
	unsigned most,
	void (*enter)(void))
{
	struct fork_pool *pool;
	int expected;
	int claimed;
	int ready;
	int error;

	/* Claims the right to configure: the first caller does it. */
	pool = &fork_pool;
	expected = FORK_UNCONFIGURED;
	claimed = portable_atomic_compare_exchange(&pool->state, &expected, FORK_CONFIGURING, 0, PORTABLE_ACQ_REL, PORTABLE_ACQUIRE);
	if (!claimed)
		return EBUSY;

	/* The program's threads are needed for a lock, so a call before them leaves the pool free for a later one. */
	ready = wb_threads_ready();
	if (!ready) {
		portable_atomic_store(&pool->state, FORK_UNCONFIGURED, PORTABLE_RELEASE);
		return ENOTSUP;
	}

	/* A pool that may make no thread has nothing to keep. */
	pool->lanes = 1U;
	if (most == 0U) {
		portable_atomic_store(&pool->state, FORK_SERIAL, PORTABLE_RELEASE);
		return 0;
	}

	/* The lock and the conditions, and the table of the threads that may be made. */
	error = wb_mutex_init(&pool->lock);
	if (error == 0)
		error = wb_cond_init(&pool->work);
	if (error == 0)
		error = wb_cond_init(&pool->joined);
	if (error == 0) {
		pool->workers = calloc(most, sizeof(*pool->workers));
		if (pool->workers == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		wb_cond_destroy(&pool->joined);
		wb_cond_destroy(&pool->work);
		wb_mutex_destroy(&pool->lock);
		portable_atomic_store(&pool->state, FORK_UNCONFIGURED, PORTABLE_RELEASE);
		return error;
	}

	/* What the threads are made with, then the pool is open to every thread. */
	pool->most = most;
	pool->stack = stack_size;
	pool->enter = enter;
	portable_atomic_store(&pool->lanes, 1U + most, PORTABLE_RELEASE);
	portable_atomic_store(&pool->state, FORK_READY, PORTABLE_RELEASE);

	/* Succeeded: groups may use the threads. */
	return 0;
}

/*
 * Reports how many lanes a task may run on at most (never grows).
 */
unsigned
wb_fork_lanes(void)
{
	int state;

	/* A pool that is not open runs on its caller only. */
	state = portable_atomic_load(&fork_pool.state, PORTABLE_ACQUIRE);
	if (state != FORK_READY)
		return 1U;

	/* The caller and the threads that may be made. */
	return portable_atomic_load(&fork_pool.lanes, PORTABLE_ACQUIRE);
}

/*
 * Runs the tasks of a group on the caller and on the pool's threads, and
 * returns once all ended or were passed over.  A group of one task, a pool
 * that is not open and a pool that can make no thread run the tasks on the
 * caller, in order, without taking the lock.
 */
int
wb_fork_run(
	size_t count,
	const uint32_t *order,
	wb_fork_task task,
	void *context,
	unsigned caller_lane)
{
	struct fork_pool *pool;
	struct fork_group group;
	size_t handled;
	size_t slot;
	unsigned lanes;
	int start;
	int state;
	int error;

	/* Nothing to run. */
	if (count == 0U)
		return 0;

	/* The group, on this stack, one level deeper than the task this thread is in. */
	memset(&group, 0, sizeof(group));
	group.count = count;
	group.order = order;
	group.task = task;
	group.context = context;
	group.depth = fork_depth;
	pool = &fork_pool;

	/* A group the pool's threads cannot help with: one task, no open pool, or no thread. */
	state = portable_atomic_load(&pool->state, PORTABLE_ACQUIRE);
	lanes = 1U;
	if (state == FORK_READY)
		lanes = portable_atomic_load(&pool->lanes, PORTABLE_ACQUIRE);
	if (count == 1U || state != FORK_READY || lanes <= 1U) {
		slot = portable_atomic_fetch_add(&group.cursor, 1U, PORTABLE_RELAXED);
		(void)fork_work(&group, slot, caller_lane);
		return group.error;
	}

	/* Links the group and wakes or makes the threads it can use. */
	wb_mutex_lock(&pool->lock);

	start = fork_publish(pool, &group);

	wb_mutex_unlock(&pool->lock);

	/* The threads the group has no thread for, made outside the lock. */
	if (start)
		fork_start_workers(pool);

	/* Takes tasks of the group, like the threads do. */
	slot = portable_atomic_fetch_add(&group.cursor, 1U, PORTABLE_RELAXED);
	handled = fork_work(&group, slot, caller_lane);

	/* Counts the tasks done here, then waits until the threads that took tasks are through. */
	wb_mutex_lock(&pool->lock);

	group.finished += handled;
	while (group.finished < group.count)
		wb_cond_wait(&pool->joined, &pool->lock);
	fork_unlink(pool, &group);
	error = group.error;

	wb_mutex_unlock(&pool->lock);

	/* The error of the failed task of the lowest index, or none. */
	return error;
}

/*
 * Reports how many threads could take a task of a new group now.
 */
unsigned
wb_fork_idle(void)
{
	struct fork_pool *pool;
	unsigned waiting;
	unsigned more;
	int state;

	/* A pool that is not open has no thread. */
	pool = &fork_pool;
	state = portable_atomic_load(&pool->state, PORTABLE_ACQUIRE);
	if (state != FORK_READY)
		return 0U;

	/* The sleeping and the polling threads that nothing was sent to, and the threads that may still be made. */
	wb_mutex_lock(&pool->lock);

	waiting = 0U;
	if (pool->idle > pool->pending)
		waiting = pool->idle - pool->pending;
	waiting += pool->spinning - pool->spin_taken;
	more = 0U;
	if (!pool->start_failed)
		more = pool->most - pool->started;

	wb_mutex_unlock(&pool->lock);

	/* Both can run a task at once. */
	return waiting + more;
}

/*
 * Reports the nanoseconds a hand-over of a group takes until a pool thread
 * runs a task, measured on the first call.
 */
uint64_t
wb_fork_wake_cost(void)
{
	struct fork_pool *pool;
	uint64_t cost;
	uint64_t now;
	unsigned lanes;
	unsigned samples;
	int waited;
	int enough;
	int state;

	/* A pool without threads has no wake. */
	pool = &fork_pool;
	lanes = wb_fork_lanes();
	if (lanes <= 1U)
		return 0U;
	state = portable_atomic_load(&pool->state, PORTABLE_ACQUIRE);
	if (state != FORK_READY)
		return 0U;

	/* The first caller measures; the others wait for it, or read what it kept. */
	wb_mutex_lock(&pool->lock);

	waited = 0;
	while (pool->probe_state == FORK_PROBE_MAKING) {
		wb_cond_wait(&pool->joined, &pool->lock);
		waited = 1;
	}
	if (pool->probe_state == FORK_PROBE_MADE || waited) {
		cost = pool->wake_ns;
		wb_mutex_unlock(&pool->lock);
		return cost;
	}

	/* A measure that was not kept is not made again at once: the cost it found is given until the retry time. */
	now = wb_os_monotonic_ns();
	if (now < pool->probe_retry_ns) {
		cost = pool->wake_ns;
		wb_mutex_unlock(&pool->lock);
		return cost;
	}
	pool->probe_state = FORK_PROBE_MAKING;

	wb_mutex_unlock(&pool->lock);

	/* The measure runs outside the lock, with groups of its own. */
	enough = 0;
	samples = 0U;
	cost = fork_probe_measure(&enough, &samples);

	/*
	 * Keeps a measure that had enough samples for every later call, drops one made while the pool was busy; the fourth
	 * one that was dropped keeps the smallest sample seen when that is small (a larger one is used and measured again
	 * later, and a measure without a sample is made again after a longer and longer wait), and tells the ones that waited.
	 */
	wb_mutex_lock(&pool->lock);

	pool->wake_ns = cost;
	pool->probe_state = FORK_PROBE_NONE;
	if (samples != 0U && (pool->probe_best_ns == 0U || cost < pool->probe_best_ns))
		pool->probe_best_ns = cost;
	if (enough) {
		pool->probe_state = FORK_PROBE_MADE;
	} else {
		pool->probe_misses++;
		now = wb_os_monotonic_ns();
		if (pool->probe_misses < FORK_PROBE_MISSES_MAX) {
			pool->probe_retry_ns = now + FORK_PROBE_RETRY_NS;
		} else if (pool->probe_best_ns != 0U && pool->probe_best_ns <= FORK_PROBE_KEEP_NS) {
			pool->wake_ns = pool->probe_best_ns;
			pool->probe_state = FORK_PROBE_MADE;
		} else if (pool->probe_best_ns != 0U) {
			pool->wake_ns = pool->probe_best_ns;
			pool->probe_retry_ns = now + FORK_PROBE_REMEASURE_NS;
		} else {
			if (pool->probe_backoff_ns == 0U)
				pool->probe_backoff_ns = FORK_PROBE_RETRY_NS;
			else
				pool->probe_backoff_ns = pool->probe_backoff_ns * 2U;
			if (pool->probe_backoff_ns > FORK_PROBE_RETRY_MAX_NS)
				pool->probe_backoff_ns = FORK_PROBE_RETRY_MAX_NS;
			pool->probe_retry_ns = now + pool->probe_backoff_ns;
			pool->wake_ns = FORK_PROBE_LATE_NS;
		}
	}
	wb_cond_broadcast(&pool->joined);

	wb_mutex_unlock(&pool->lock);

	/* The cost. */
	return cost;
}

/*
 * Turns the polling of the idle threads on or off.
 */
void
wb_fork_spin(
	int on)
{
	int value;

	/* One or zero for the threads to read. */
	value = 0;
	if (on != 0)
		value = 1;
	portable_atomic_store(&fork_spin, value, PORTABLE_RELAXED);
}

/*
 * Ends the pool's threads and forgets the configuration.
 */
void
wb_fork_shutdown(void)
{
	struct fork_pool *pool;
	unsigned index;
	unsigned started;
	int state;

	/* A pool that never was open has no thread to end. */
	pool = &fork_pool;
	state = portable_atomic_load(&pool->state, PORTABLE_ACQUIRE);
	if (state == FORK_SERIAL || state == FORK_UNCONFIGURED) {
		memset(pool, 0, sizeof(*pool));
		return;
	}
	if (state != FORK_READY)
		return;

	/* Tells the sleeping threads to end. */
	wb_mutex_lock(&pool->lock);

	pool->ending = 1;
	started = pool->started;
	wb_cond_broadcast(&pool->work);

	wb_mutex_unlock(&pool->lock);

	/* Waits for every thread that was made. */
	for (index = 0U; index < started; index++)
		wb_thread_join(&pool->workers[index].thread);

	/* Gives the pool's storage back and leaves it free to be configured again. */
	free(pool->workers);
	wb_cond_destroy(&pool->joined);
	wb_cond_destroy(&pool->work);
	wb_mutex_destroy(&pool->lock);
	memset(pool, 0, sizeof(*pool));
}

/*
 * Runs the tasks of a group, starting with the slot the caller claimed and
 * going on while the cursor gives slots, on a thread of the given lane.  A
 * task is passed over (counted, not run) once a task of the group failed.
 * Returns how many slots it handled.
 */
static size_t
fork_work(
	struct fork_group *group,
	size_t slot,
	unsigned lane)
{
	unsigned saved_depth;
	size_t handled;
	size_t index;
	int stopped;
	int error;

	/* The tasks run one group deeper than their caller. */
	saved_depth = fork_depth;
	fork_depth = group->depth + 1U;

	/* Slot after slot, until the cursor is past the end. */
	handled = 0U;
	while (slot < group->count) {
		handled++;

		/* A task is run unless one failed. */
		stopped = portable_atomic_load(&group->stopped, PORTABLE_ACQUIRE);
		if (!stopped) {
			index = slot;
			if (group->order != NULL)
				index = group->order[slot];
			error = group->task(group->context, index, lane);
			if (error != 0)
				fork_fail(group, index, error);
		}

		/* The next slot. */
		slot = portable_atomic_fetch_add(&group->cursor, 1U, PORTABLE_RELAXED);
	}

	/* The thread leaves the group's depth. */
	fork_depth = saved_depth;
	return handled;
}

/*
 * Records the failure of a task: the error of the lowest index is kept, and
 * the tasks of the group that did not begin are passed over from now on.
 */
static void
fork_fail(
	struct fork_group *group,
	size_t index,
	int error)
{
	struct fork_pool *pool;
	unsigned registered;

	/* A group that runs on its caller alone has no other thread to tell. */
	pool = &fork_pool;
	registered = portable_atomic_load(&pool->registered, PORTABLE_ACQUIRE);
	if (registered == 0U) {
		if (group->error == 0 || index < group->error_index) {
			group->error = error;
			group->error_index = index;
		}
		portable_atomic_store(&group->stopped, 1, PORTABLE_RELEASE);
		return;
	}

	/* The error, under the lock the group's other threads count under. */
	wb_mutex_lock(&pool->lock);

	if (group->error == 0 || index < group->error_index) {
		group->error = error;
		group->error_index = index;
	}

	wb_mutex_unlock(&pool->lock);

	/* The tasks not begun are passed over. */
	portable_atomic_store(&group->stopped, 1, PORTABLE_RELEASE);
}

/*
 * Takes a slot of the shallowest group that has one (under the lock):
 * returns the group and the slot claimed, or NULL when no group has a task
 * left.  A thread that holds a slot keeps the group alive until it counts
 * the slot.
 */
static struct fork_group *
fork_pick(
	struct fork_pool *pool,
	size_t *slot)
{
	struct fork_group *group;
	struct fork_group *best;
	size_t cursor;
	size_t claimed;

	/* Looks again when the best group's tasks were all taken meanwhile. */
	for (;;) {
		/* The shallowest group with a slot left, the first linked among equals. */
		best = NULL;
		for (group = pool->first; group != NULL; group = group->next) {
			cursor = portable_atomic_load(&group->cursor, PORTABLE_RELAXED);
			if (cursor >= group->count)
				continue;
			if (best == NULL || group->depth < best->depth)
				best = group;
		}

		/* No group has a task left. */
		if (best == NULL)
			return NULL;

		/* Claims the slot; another thread may have taken the last one just before. */
		claimed = portable_atomic_fetch_add(&best->cursor, 1U, PORTABLE_RELAXED);
		if (claimed < best->count) {
			*slot = claimed;
			return best;
		}
	}
}

/*
 * Links a group in the pool's list and sends it help (under the lock): the
 * polling threads and then the sleeping threads are counted on (the sleeping
 * ones are woken), one for each task the caller will not take itself, and
 * the tasks that still have no thread are added to the threads to be made.
 * Reports whether the caller is to make them (once the lock is let go).
 */
static int
fork_publish(
	struct fork_pool *pool,
	struct fork_group *group)
{
	size_t remaining;
	size_t wakes;
	unsigned waiting;
	unsigned polling;

	/* The group goes last in the list, and the polling threads see a new one. */
	group->previous = pool->last;
	group->next = NULL;
	if (pool->last != NULL)
		pool->last->next = group;
	else
		pool->first = group;
	pool->last = group;
	portable_atomic_add_fetch(&pool->registered, 1U, PORTABLE_RELEASE);
	portable_atomic_add_fetch(&pool->generation, 1U, PORTABLE_RELEASE);

	/* The caller takes one task, the others may go to threads. */
	remaining = group->count - 1U;

	/* The threads that poll take a task without a wake, each counted on once. */
	polling = pool->spinning - pool->spin_taken;
	wakes = remaining;
	if (wakes > polling)
		wakes = polling;
	pool->spin_taken += (unsigned)wakes;
	remaining -= wakes;

	/* A wake for each sleeping thread that has none yet, up to the tasks left. */
	waiting = 0U;
	if (pool->idle > pool->pending)
		waiting = pool->idle - pool->pending;
	wakes = remaining;
	if (wakes > waiting)
		wakes = waiting;
	remaining -= wakes;
	while (wakes > 0U) {
		pool->pending++;
		wb_cond_signal(&pool->work);
		wakes--;
	}

	/* A thread more for each task that no thread was counted on; one caller makes them all. */
	if (remaining == 0U || pool->start_failed || pool->started >= pool->most)
		return 0;
	pool->start_want += (unsigned)remaining;
	if (pool->starting)
		return 0;
	pool->starting = 1;
	return 1;
}

/*
 * Makes the threads the groups asked for, as many as the pool may have, one
 * after the other and outside the lock (only one caller does it at a time,
 * which keeps the lanes without a hole).  A thread that cannot be made ends
 * the making for good: the pool keeps the threads it has.
 */
static void
fork_start_workers(
	struct fork_pool *pool)
{
	struct fork_worker *worker;
	int error;

	/* One thread at a time, while there are tasks without one. */
	wb_mutex_lock(&pool->lock);

	while (pool->start_want > 0U && pool->started < pool->most && !pool->start_failed) {
		pool->start_want--;
		worker = &pool->workers[pool->started];
		worker->lane = pool->started + 1U;

		wb_mutex_unlock(&pool->lock);

		error = wb_thread_start("browser-fork", pool->stack, fork_worker_main, worker, &worker->thread);

		wb_mutex_lock(&pool->lock);

		if (error != 0) {
			/* The lanes the groups may use are the threads there are. */
			pool->start_failed = 1;
			portable_atomic_store(&pool->lanes, 1U + pool->started, PORTABLE_RELEASE);
			break;
		}
		pool->started++;
	}
	pool->start_want = 0U;
	pool->starting = 0;

	wb_mutex_unlock(&pool->lock);
}

/*
 * The loop of a thread of the pool: takes a task of the shallowest group
 * that has one and runs the tasks of that group while it can, polls for a
 * new group once and sleeps when no group has a task, and ends when the pool
 * ends.
 */
static void
fork_worker_main(
	void *argument)
{
	struct fork_worker *worker;
	struct fork_group *group;
	struct fork_pool *pool;
	size_t handled;
	size_t slot;
	unsigned seen;
	int spin;
	int polled;

	/* The pool and the call the pool asked each thread to make first. */
	worker = argument;
	pool = &fork_pool;
	if (pool->enter != NULL)
		pool->enter();

	/* Group after group, until the pool ends. */
	polled = 0;
	wb_mutex_lock(&pool->lock);
	for (;;) {
		/* The end. */
		if (pool->ending)
			break;

		/* A task to run, outside the lock, and the tasks done counted under it. */
		slot = 0U;
		group = fork_pick(pool, &slot);
		if (group != NULL) {
			polled = 0;

			wb_mutex_unlock(&pool->lock);

			handled = fork_work(group, slot, worker->lane);

			wb_mutex_lock(&pool->lock);

			group->finished += handled;
			if (group->finished >= group->count)
				wb_cond_broadcast(&pool->joined);
			continue;
		}

		/* No task: first a short poll for a new group when it is on, once, then the sleep. */
		spin = portable_atomic_load(&fork_spin, PORTABLE_RELAXED);
		if (!polled && spin != 0) {
			polled = 1;
			seen = portable_atomic_load(&pool->generation, PORTABLE_RELAXED);
			pool->spinning++;

			wb_mutex_unlock(&pool->lock);

			fork_poll(pool, seen);

			wb_mutex_lock(&pool->lock);

			pool->spinning--;
			if (pool->spin_taken > 0U)
				pool->spin_taken--;
			continue;
		}
		pool->idle++;
		wb_cond_wait(&pool->work, &pool->lock);
		pool->idle--;
		if (pool->pending > 0U)
			pool->pending--;
		polled = 0;
	}
	wb_mutex_unlock(&pool->lock);
}

/*
 * Polls a little while for a group to be linked after the one the pool had
 * when the thread began (the lock is not held).
 */
static void
fork_poll(
	struct fork_pool *pool,
	unsigned seen)
{
	uint64_t started;
	uint64_t now;
	unsigned generation;

	/* Until a group is linked or the time is up. */
	started = wb_os_monotonic_ns();
	for (;;) {
		generation = portable_atomic_load(&pool->generation, PORTABLE_ACQUIRE);
		if (generation != seen)
			return;
		now = wb_os_monotonic_ns();
		if (now - started >= FORK_SPIN_NS)
			return;
	}
}

/*
 * Takes a group out of the pool's list (under the lock).
 */
static void
fork_unlink(
	struct fork_pool *pool,
	struct fork_group *group)
{
	/* The neighbours point past the group. */
	if (group->previous != NULL)
		group->previous->next = group->next;
	else
		pool->first = group->next;
	if (group->next != NULL)
		group->next->previous = group->previous;
	else
		pool->last = group->previous;
	group->next = NULL;
	group->previous = NULL;
	portable_atomic_sub_fetch(&pool->registered, 1U, PORTABLE_RELEASE);
}

/*
 * The task of the measure: a task that a pool thread runs notes when it
 * began; the one the caller runs waits (a short while) until it did, so
 * that the caller cannot take both tasks of the group.
 */
static int
fork_probe_task(
	void *context,
	size_t index,
	unsigned lane)
{
	struct fork_probe *probe;
	uint64_t started;
	uint64_t now;
	int woke;

	UNUSED_PARAMETER(index);

	/* A pool thread says how long after the hand-over it began. */
	probe = context;
	now = wb_os_monotonic_ns();
	if (lane != 0U) {
		probe->woke_ns = now - probe->handed_ns;
		portable_atomic_store(&probe->woke, 1, PORTABLE_RELEASE);
		return 0;
	}

	/* The caller waits for it, and gives up after a while. */
	started = now;
	for (;;) {
		woke = portable_atomic_load(&probe->woke, PORTABLE_ACQUIRE);
		if (woke != 0)
			return 0;
		now = wb_os_monotonic_ns();
		if (now - started >= FORK_PROBE_WAIT_NS)
			return 0;
	}
}

/*
 * Measures the wake's cost: the median of the times a pool thread took to
 * begin a task of an empty group of two, over several groups (the first one
 * run only makes the thread).  A group is not run when no thread is free for
 * it, and the groups stop once they took too long together.  Sets enough
 * when there were samples enough to keep the answer; reports the wait the
 * measure gives up after when no thread answered at all.
 */
static uint64_t
fork_probe_measure(
	int *enough,
	unsigned *samples_made)
{
	struct fork_probe probe;
	uint64_t samples[FORK_PROBE_ROUNDS];
	uint64_t begun;
	uint64_t spent;
	uint64_t held;
	unsigned count;
	unsigned round;
	unsigned made;
	unsigned left;
	unsigned right;
	unsigned free_threads;
	unsigned started_before;
	unsigned started_after;
	int woke;

	/* Group after group; each answered one gives a sample. */
	count = 0U;
	made = 0U;
	spent = 0U;
	*enough = 0;
	for (round = 0U; round < FORK_PROBE_ROUNDS; round++) {
		/* A group no thread is free for would only wait out its time. */
		free_threads = wb_fork_idle();
		if (free_threads == 0U)
			continue;

		/* How many threads the pool had made before the group, to tell whether the group made one. */
		started_before = fork_started(&fork_pool);

		memset(&probe, 0, sizeof(probe));
		probe.handed_ns = wb_os_monotonic_ns();
		begun = probe.handed_ns;
		(void)wb_fork_run(2U, NULL, fork_probe_task, &probe, 0U);
		made++;

		/* The first group run makes the thread and is not a sample. */
		if (made == 1U)
			continue;

		/* The groups together may take only so long. */
		spent += wb_os_monotonic_ns() - begun;

		/* A group that made a thread took the time to start it, which is not the wake's cost: it is not a sample. */
		started_after = fork_started(&fork_pool);
		if (started_after != started_before) {
			if (spent >= FORK_PROBE_BUDGET_NS)
				break;
			continue;
		}
		woke = portable_atomic_load(&probe.woke, PORTABLE_ACQUIRE);
		if (woke != 0) {
			samples[count] = probe.woke_ns;
			count++;
		}
		if (spent >= FORK_PROBE_BUDGET_NS)
			break;
	}

	/* No answer in time. */
	*samples_made = count;
	if (count == 0U)
		return FORK_PROBE_LATE_NS;
	if (count >= FORK_PROBE_ENOUGH)
		*enough = 1;

	/* The samples in order (a few, so by insertion), and the middle one. */
	for (left = 1U; left < count; left++) {
		held = samples[left];
		for (right = left; right > 0U && samples[right - 1U] > held; right--)
			samples[right] = samples[right - 1U];
		samples[right] = held;
	}
	return samples[count / 2U];
}

/* Reports how many threads the pool has made so far. */
static unsigned
fork_started(
	struct fork_pool *pool)
{
	unsigned started;

	/* The count is kept under the pool's lock. */
	wb_mutex_lock(&pool->lock);

	started = pool->started;

	wb_mutex_unlock(&pool->lock);

	/* The threads made. */
	return started;
}
