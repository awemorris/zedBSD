/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pool of threads that does the window's slow readings (work.h).
 *
 * Jobs wait in one queue, and a thread takes the first one whose mount has
 * room: at most FM_WORK_ONE_MOUNT jobs of one mount and
 * FM_WORK_MOUNT_THREADS jobs on mounts run at once, so that a server that
 * does not answer leaves threads for the computer's own disks.  A thread
 * starts when more jobs wait than threads stand ready; one with nothing to
 * do stays only when no other one is waiting, and the rest end.  One lock
 * protects the pool and all of its jobs.
 */

#include "work.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The nanoseconds in a second and in a millisecond. */
#define WORK_SECOND_NS		1000000000L
#define WORK_MILLISECOND_NS	1000000L

/* Where a job is between its start and its end. */
enum work_state {
	WORK_QUEUED,
	WORK_RUNNING,
	WORK_DONE
};

/*
 * One reading asked for.  It lives from fm_work_start until it is dropped
 * (when it is queued or done) or until its run returns after it was
 * dropped; the caller holds it until the drop, the thread that runs it
 * until then.  next links it into the queue or the list of running jobs.
 */
struct fm_work {
	struct fm_work_pool *pool;
	struct fm_work *next;
	char *mount;
	enum work_state state;
	int dropped;
	void (*run)(struct fm_work *work, void *record);
	void (*release)(void *record);
	void *record;
};

/*
 * The jobs waiting and running and the threads that do them.  The window
 * holds it until fm_work_close; after that it lives until the last of its
 * threads ends.  lock protects every member and the members of every job.
 */
struct fm_work_pool {
	pthread_mutex_t lock;
	pthread_cond_t queued;
	pthread_cond_t done;
	struct fm_work *queue;
	struct fm_work *running;
	unsigned waiting;
	unsigned threads;
	unsigned idle;
	int closed;
	void (*wake)(void *context);
	void *context;
};

static int work_prepare_sync(struct fm_work_pool *pool);
static void work_free_pool(struct fm_work_pool *pool);
static void work_enqueue(struct fm_work_pool *pool, struct fm_work *work, int first);
static void work_dequeue(struct fm_work_pool *pool, struct fm_work *work);
static int work_start_thread(struct fm_work_pool *pool);
static void *work_thread(void *argument);
static struct fm_work *work_runnable(const struct fm_work_pool *pool);
static int work_has_room(const struct fm_work_pool *pool, const char *mount);
static void work_leave_running(struct fm_work_pool *pool, struct fm_work *work);
static void work_free(struct fm_work *work);

/*
 * Makes a pool with no threads; NULL when memory or the locks cannot be had.
 */
struct fm_work_pool *
fm_work_open(
	void)
{
	struct fm_work_pool *pool;
	int error;

	/* The pool, empty. */
	pool = calloc(1, sizeof(*pool));
	if (pool == NULL)
		return NULL;

	/* Its lock and conditions. */
	error = work_prepare_sync(pool);
	if (error != 0) {
		free(pool);
		return NULL;
	}

	/* Succeeded: the pool takes jobs. */
	return pool;
}

/*
 * Sets who is woken when a job has something for the window.
 */
void
fm_work_set_wake(
	struct fm_work_pool *pool,
	void (*wake)(void *context),
	void *context)
{
	/* Both change together, as the threads read them under the lock. */
	pthread_mutex_lock(&pool->lock);

	pool->wake = wake;
	pool->context = context;

	pthread_mutex_unlock(&pool->lock);
}

/*
 * Closes a pool without waiting for the jobs still running.
 *
 * Every job was dropped before.  wake is not called once this returns,
 * since it is only ever called under the lock that this takes.
 */
void
fm_work_close(
	struct fm_work_pool *pool)
{
	unsigned threads;

	/* No pool is nothing. */
	if (pool == NULL)
		return;

	/* The waiting threads are told to end; the running ones end after their job. */
	pthread_mutex_lock(&pool->lock);

	pool->closed = 1;
	pool->wake = NULL;
	pthread_cond_broadcast(&pool->queued);
	threads = pool->threads;

	pthread_mutex_unlock(&pool->lock);

	/* With no thread left nobody else holds the pool; otherwise the last thread lets it go. */
	if (threads == 0U)
		work_free_pool(pool);
}

/*
 * Starts a job: queues it and makes a thread when the standing ones are
 * too few.
 *
 * When no thread can be made at all, the job runs here before this
 * returns, as reading did without the pool.
 */
struct fm_work *
fm_work_start(
	struct fm_work_pool *pool,
	const char *mount,
	int first,
	void (*run)(struct fm_work *work, void *record),
	void (*release)(void *record),
	void *record)
{
	struct fm_work *work;
	int error;

	/* The job itself. */
	work = calloc(1, sizeof(*work));
	if (work == NULL) {
		release(record);
		return NULL;
	}

	/* The mount it reads, kept as its own copy. */
	work->mount = strdup(mount);
	if (work->mount == NULL) {
		free(work);
		release(record);
		return NULL;
	}

	/* What the job does. */
	work->pool = pool;
	work->run = run;
	work->release = release;
	work->record = record;
	work->state = WORK_QUEUED;

	/* Queues it, with one more thread when the standing ones are fewer than the jobs waiting. */
	pthread_mutex_lock(&pool->lock);

	work_enqueue(pool, work, first);
	error = 0;
	if (pool->waiting > pool->idle && pool->threads < FM_WORK_THREADS)
		error = work_start_thread(pool);

	/* With no thread at all the job runs here; wake is called as for any job's end. */
	if (error != 0 && pool->threads == 0U) {
		work_dequeue(pool, work);

		pthread_mutex_unlock(&pool->lock);

		work->run(work, work->record);

		pthread_mutex_lock(&pool->lock);

		work->state = WORK_DONE;
		if (pool->wake != NULL)
			pool->wake(pool->context);

		pthread_mutex_unlock(&pool->lock);

		/* Succeeded: the job is done already. */
		return work;
	}

	/* A waiting thread takes it, or one that becomes free. */
	pthread_cond_signal(&pool->queued);

	pthread_mutex_unlock(&pool->lock);

	/* Succeeded: the job is the caller's until it is dropped. */
	return work;
}

/*
 * Waits for a job to be done, at most for the milliseconds given.
 */
int
fm_work_wait(
	struct fm_work *work,
	unsigned milliseconds)
{
	struct fm_work_pool *pool;
	struct timespec until;
	int done;
	int error;

	/* The time the wait ends, on the clock the condition waits by. */
	pool = work->pool;
	clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_sec += (time_t)(milliseconds / 1000U);
	until.tv_nsec += (long)(milliseconds % 1000U) * WORK_MILLISECOND_NS;
	if (until.tv_nsec >= WORK_SECOND_NS) {
		until.tv_sec++;
		until.tv_nsec -= WORK_SECOND_NS;
	}

	/* Waits until the job is done or the time is over; a wait of no time only looks. */
	pthread_mutex_lock(&pool->lock);

	error = 0;
	while (milliseconds != 0U &&
	       work->state != WORK_DONE &&
	       error == 0)
		error = pthread_cond_timedwait(&pool->done, &pool->lock, &until);
	done = 0;
	if (work->state == WORK_DONE)
		done = 1;

	pthread_mutex_unlock(&pool->lock);

	/* Reports whether the job is done. */
	return done;
}

/*
 * Gives the job's record.
 */
void *
fm_work_record(
	struct fm_work *work)
{
	/* The record never moves; what it holds is shared under the lock while the job runs. */
	return work->record;
}

/*
 * Gives a job up without waiting for it.
 */
void
fm_work_drop(
	struct fm_work *work)
{
	struct fm_work_pool *pool;

	/* No job is nothing. */
	if (work == NULL)
		return;

	/* A running job is left to end: its thread lets it go.  A waiting one leaves the queue. */
	pool = work->pool;
	pthread_mutex_lock(&pool->lock);

	work->dropped = 1;
	if (work->state == WORK_RUNNING) {
		pthread_mutex_unlock(&pool->lock);
		return;
	}
	if (work->state == WORK_QUEUED)
		work_dequeue(pool, work);

	pthread_mutex_unlock(&pool->lock);

	/* Nobody else holds it now; its record is let go outside the lock. */
	work_free(work);
}

/*
 * Tells a job's run whether the job was given up.
 */
int
fm_work_dropped(
	struct fm_work *work)
{
	int dropped;

	/* Read under the lock, as the window's thread sets it. */
	pthread_mutex_lock(&work->pool->lock);

	dropped = work->dropped;

	pthread_mutex_unlock(&work->pool->lock);

	/* Reports whether it was dropped. */
	return dropped;
}

/*
 * Takes the lock under which a running job's record is shared.
 */
void
fm_work_lock(
	struct fm_work *work)
{
	/* The pool's one lock. */
	pthread_mutex_lock(&work->pool->lock);
}

/*
 * Gives back the lock of fm_work_lock.
 */
void
fm_work_unlock(
	struct fm_work *work)
{
	/* The pool's one lock. */
	pthread_mutex_unlock(&work->pool->lock);
}

/*
 * Wakes the window for what a running job has ready so far.
 */
void
fm_work_tell(
	struct fm_work *work)
{
	struct fm_work_pool *pool;

	/* A job given up, or a pool closed, wakes nobody. */
	pool = work->pool;
	pthread_mutex_lock(&pool->lock);

	if (work->dropped == 0 && pool->wake != NULL)
		pool->wake(pool->context);

	pthread_mutex_unlock(&pool->lock);
}

/* Makes a pool's lock and its conditions, which wait by the monotonic clock. */
static int
work_prepare_sync(
	struct fm_work_pool *pool)
{
	pthread_condattr_t attributes;
	int error;

	/* The attributes of both conditions. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error != 0) {
		pthread_condattr_destroy(&attributes);
		return error;
	}

	/* The lock. */
	error = pthread_mutex_init(&pool->lock, NULL);
	if (error != 0) {
		pthread_condattr_destroy(&attributes);
		return error;
	}

	/* The condition of a job waiting. */
	error = pthread_cond_init(&pool->queued, &attributes);
	if (error != 0) {
		pthread_mutex_destroy(&pool->lock);
		pthread_condattr_destroy(&attributes);
		return error;
	}

	/* The condition of a job done. */
	error = pthread_cond_init(&pool->done, &attributes);
	if (error != 0) {
		pthread_cond_destroy(&pool->queued);
		pthread_mutex_destroy(&pool->lock);
		pthread_condattr_destroy(&attributes);
		return error;
	}

	/* The attributes are no longer needed. */
	pthread_condattr_destroy(&attributes);

	/* Succeeded: the pool can be locked and waited on. */
	return 0;
}

/* Lets go of a pool that no thread holds. */
static void
work_free_pool(
	struct fm_work_pool *pool)
{
	/* Its conditions and lock, then itself. */
	pthread_cond_destroy(&pool->done);
	pthread_cond_destroy(&pool->queued);
	pthread_mutex_destroy(&pool->lock);
	free(pool);
}

/* Puts a job at the head or the tail of the queue; under the lock. */
static void
work_enqueue(
	struct fm_work_pool *pool,
	struct fm_work *work,
	int first)
{
	struct fm_work **link;

	/* The head, or the end after the jobs waiting. */
	link = &pool->queue;
	if (first == 0) {
		while (*link != NULL)
			link = &(*link)->next;
	}

	/* Links it in and counts it as waiting. */
	work->next = *link;
	*link = work;
	pool->waiting++;
}

/* Takes a queued job out of the queue; under the lock. */
static void
work_dequeue(
	struct fm_work_pool *pool,
	struct fm_work *work)
{
	struct fm_work **link;

	/* Finds the link that points to it. */
	link = &pool->queue;
	while (*link != NULL && *link != work)
		link = &(*link)->next;

	/* Unlinks it, one fewer waiting. */
	if (*link == work) {
		*link = work->next;
		work->next = NULL;
		pool->waiting--;
	}
}

/* Makes a detached thread of the pool; under the lock.  Returns 0 or an errno value. */
static int
work_start_thread(
	struct fm_work_pool *pool)
{
	pthread_t thread;
	int error;

	/* The thread; it waits for the lock before it looks at the pool. */
	error = pthread_create(&thread, NULL, work_thread, pool);
	if (error != 0)
		return error;

	/* Nobody joins it: it ends on its own. */
	pthread_detach(thread);
	pool->threads++;

	/* Succeeded: one more thread. */
	return 0;
}

/* Does the queued jobs until the pool is closed or another thread stands waiting. */
static void *
work_thread(
	void *argument)
{
	struct fm_work_pool *pool;
	struct fm_work *work;
	int last;

	/* Takes jobs as long as the pool is open. */
	pool = argument;
	pthread_mutex_lock(&pool->lock);

	while (pool->closed == 0) {
		/* With nothing to take, waits, unless another thread already does. */
		work = work_runnable(pool);
		if (work == NULL) {
			if (pool->idle != 0U)
				break;
			pool->idle++;
			pthread_cond_wait(&pool->queued, &pool->lock);
			pool->idle--;
			continue;
		}

		/* The job moves from the queue to the running ones. */
		work_dequeue(pool, work);
		work->state = WORK_RUNNING;
		work->next = pool->running;
		pool->running = work;

		/* Runs it without the lock. */
		pthread_mutex_unlock(&pool->lock);

		work->run(work, work->record);

		pthread_mutex_lock(&pool->lock);

		/* Its room on the mount is free again. */
		work_leave_running(pool, work);
		work->state = WORK_DONE;

		/* A dropped job is let go here, outside the lock. */
		if (work->dropped != 0) {
			pthread_mutex_unlock(&pool->lock);

			work_free(work);

			pthread_mutex_lock(&pool->lock);

			continue;
		}

		/* The window takes it: the waiting window is woken. */
		pthread_cond_broadcast(&pool->done);
		if (pool->wake != NULL)
			pool->wake(pool->context);
	}

	/* This thread ends; the last one of a closed pool lets the pool go. */
	pool->threads--;
	last = 0;
	if (pool->closed != 0 && pool->threads == 0U)
		last = 1;

	pthread_mutex_unlock(&pool->lock);

	/* Nobody else holds the pool any more. */
	if (last != 0)
		work_free_pool(pool);

	/* Nothing to give back. */
	return NULL;
}

/* Gives the first queued job whose mount has room, or NULL; under the lock. */
static struct fm_work *
work_runnable(
	const struct fm_work_pool *pool)
{
	struct fm_work *work;
	int room;

	/* The queue in order. */
	for (work = pool->queue; work != NULL; work = work->next) {
		room = work_has_room(pool, work->mount);
		if (room != 0)
			return work;
	}

	/* Nothing can run now. */
	return NULL;
}

/* Tells whether one more job of a mount may run; under the lock. */
static int
work_has_room(
	const struct fm_work_pool *pool,
	const char *mount)
{
	const struct fm_work *work;
	unsigned on_mounts;
	unsigned same;
	int match;

	/* The computer's own disks have no limit of their own. */
	if (mount[0] == '\0')
		return 1;

	/* Counts the running jobs on mounts and on this one. */
	on_mounts = 0U;
	same = 0U;
	for (work = pool->running; work != NULL; work = work->next) {
		if (work->mount[0] == '\0')
			continue;
		on_mounts++;
		match = strcmp(work->mount, mount);
		if (match == 0)
			same++;
	}

	/* Refuses when the mounts together hold their share of the threads. */
	if (on_mounts >= FM_WORK_MOUNT_THREADS)
		return 0;

	/* Refuses when this mount holds its own share. */
	if (same >= FM_WORK_ONE_MOUNT)
		return 0;

	/* Succeeded: there is room. */
	return 1;
}

/* Takes a job out of the list of running jobs; under the lock. */
static void
work_leave_running(
	struct fm_work_pool *pool,
	struct fm_work *work)
{
	struct fm_work **link;

	/* Finds the link that points to it. */
	link = &pool->running;
	while (*link != NULL && *link != work)
		link = &(*link)->next;

	/* Unlinks it. */
	if (*link == work) {
		*link = work->next;
		work->next = NULL;
	}
}

/* Lets go of a job and its record; never under the lock, as a record may be large. */
static void
work_free(
	struct fm_work *work)
{
	/* The record first, then the job. */
	work->release(work->record);
	free(work->mount);
	free(work);
}
