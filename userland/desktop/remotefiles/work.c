/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worker threads of work.h.  One lock guards the two queues and the flag
 * that ends the workers; no job is run with it held.
 */

#include "userland/desktop/remotefiles/work.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

/* The number of queues, one of each lane. */
#define WORK_LANES		2

/* The jobs of one lane that wait, the oldest first; guarded by the work's lock. */
struct work_queue {
	struct rf_job *first;
	struct rf_job *last;
};

/* One thread and what it takes. */
struct work_thread {
	struct rf_work *work;
	int names_only;		/* 1: never takes the long lane */
	pthread_t thread;
};

/*
 * The workers of one mount.  lock guards the queues and closing; wake is
 * broadcast when a job arrives and when closing is set.
 */
struct rf_work {
	pthread_mutex_t lock;
	pthread_cond_t wake;
	struct work_queue queues[WORK_LANES];
	int closing;		/* set once: the queues are run dry and nothing is added */
	unsigned count;		/* how many threads were started */
	struct work_thread *threads;
};

static int work_make_wake(pthread_cond_t *wake);
static void *work_main(void *argument);
static struct rf_job *work_take(struct rf_work *work, int names_only);
static struct rf_job *work_take_from(struct work_queue *queue);
static void work_stop_threads(struct rf_work *work);

/*
 * Starts the workers: `threads` of them, `names_only` of which take only the
 * short lane.
 */
int
rf_work_open(
	unsigned threads,
	unsigned names_only,
	struct rf_work **work)
{
	struct rf_work *made;
	unsigned index;
	int error;

	/* A long job needs a thread that may take it, or it would never run. */
	if (threads == 0 || names_only >= threads)
		return EINVAL;

	/* Makes the empty work. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Makes the places of the threads. */
	made->threads = calloc(threads, sizeof(*made->threads));
	if (made->threads == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Makes the lock of the queues. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made->threads);
		free(made);
		return error;
	}

	/* Makes the condition the workers sleep on. */
	error = work_make_wake(&made->wake);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made->threads);
		free(made);
		return error;
	}

	/* Starts the workers, the short-lane ones first. */
	for (index = 0; index < threads; index++) {
		made->threads[index].work = made;
		made->threads[index].names_only = 0;
		if (index < names_only)
			made->threads[index].names_only = 1;

		/* Starts one worker; a failure ends the ones already running. */
		error = pthread_create(&made->threads[index].thread, NULL, work_main, &made->threads[index]);
		if (error != 0) {
			work_stop_threads(made);
			(void)pthread_cond_destroy(&made->wake);
			(void)pthread_mutex_destroy(&made->lock);
			free(made->threads);
			free(made);
			return error;
		}

		made->count++;
	}

	*work = made;

	/* Succeeded: the workers wait for jobs. */
	return 0;
}

/*
 * Puts a job at the end of its lane.
 */
int
rf_work_add(
	struct rf_work *work,
	struct rf_job *job)
{
	struct work_queue *queue;

	job->next = NULL;

	/* Queues the job unless the workers are ending. */
	(void)pthread_mutex_lock(&work->lock);

	if (work->closing != 0) {
		(void)pthread_mutex_unlock(&work->lock);
		return ECANCELED;
	}

	/* Puts the job behind the newest one of its lane. */
	queue = &work->queues[job->lane];
	if (queue->last == NULL)
		queue->first = job;
	else
		queue->last->next = job;

	/* It is the newest now. */
	queue->last = job;

	/* A short-lane worker would not do for a long job, so all are woken. */
	(void)pthread_cond_broadcast(&work->wake);

	(void)pthread_mutex_unlock(&work->lock);

	/* Succeeded: a worker will run the job. */
	return 0;
}

/*
 * Runs what waits, ends the workers and frees the work.
 */
void
rf_work_close(
	struct rf_work *work)
{
	/* Ends the workers once both lanes are dry. */
	work_stop_threads(work);

	/* Frees what the workers used. */
	(void)pthread_cond_destroy(&work->wake);
	(void)pthread_mutex_destroy(&work->lock);
	free(work->threads);
	free(work);
}

/* Makes a condition that waits on the monotonic clock. */
static int
work_make_wake(
	pthread_cond_t *wake)
{
	pthread_condattr_t attributes;
	int error;

	/* Makes the attributes that choose the clock. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;

	/* Chooses the clock that never jumps, then makes the condition. */
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(wake, &attributes);

	/* The condition keeps nothing of the attributes. */
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the condition is ready. */
	return 0;
}

/* Runs the jobs of the lanes this thread takes until closing and dry. */
static void *
work_main(
	void *argument)
{
	struct work_thread *self;
	struct rf_work *work;
	struct rf_job *job;

	self = argument;
	work = self->work;

	/* Takes jobs and runs them without the lock. */
	(void)pthread_mutex_lock(&work->lock);

	for (;;) {
		job = work_take(work, self->names_only);
		if (job == NULL) {
			/* With nothing left to take and the end asked for, the thread is done. */
			if (work->closing != 0)
				break;

			(void)pthread_cond_wait(&work->wake, &work->lock);
			continue;
		}

		(void)pthread_mutex_unlock(&work->lock);

		/* The job may free itself; nothing of it is read after. */
		job->run(job);

		(void)pthread_mutex_lock(&work->lock);
	}

	(void)pthread_mutex_unlock(&work->lock);

	/* The thread has nothing to report. */
	return NULL;
}

/* Takes the oldest job a thread may run, a short one before a long one; the lock is held. */
static struct rf_job *
work_take(
	struct rf_work *work,
	int names_only)
{
	struct rf_job *job;

	/* The short lane goes first. */
	job = work_take_from(&work->queues[RF_LANE_NAME]);
	if (job != NULL)
		return job;

	/* A short-lane thread stops here. */
	if (names_only != 0)
		return NULL;

	job = work_take_from(&work->queues[RF_LANE_BULK]);

	/* Succeeded: the oldest long job, or NULL when there is none. */
	return job;
}

/* Takes the first job off one queue, NULL when it is empty. */
static struct rf_job *
work_take_from(
	struct work_queue *queue)
{
	struct rf_job *job;

	/* An empty queue gives nothing. */
	job = queue->first;
	if (job == NULL)
		return NULL;

	/* Takes it off the queue. */
	queue->first = job->next;
	if (queue->first == NULL)
		queue->last = NULL;

	/* It is in no queue. */
	job->next = NULL;

	/* Succeeded: the job is the caller's to run. */
	return job;
}

/* Asks the workers to end and waits for every one that was started. */
static void
work_stop_threads(
	struct rf_work *work)
{
	unsigned index;

	/* Sets the end and wakes every worker to see it. */
	(void)pthread_mutex_lock(&work->lock);

	work->closing = 1;
	(void)pthread_cond_broadcast(&work->wake);

	(void)pthread_mutex_unlock(&work->lock);

	/* Waits for each worker to run the queues dry and return. */
	for (index = 0; index < work->count; index++)
		(void)pthread_join(work->threads[index].thread, NULL);
}
