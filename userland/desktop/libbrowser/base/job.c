/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue of jobs and the threads that run them (base/job.h).
 *
 * The threads are started the first time a job is queued and run for the rest
 * of the process.  A job is queued, running or done; a job dropped while it
 * runs is freed by the thread that ran it, and its work can see the drop
 * (wb_job_dropped) and end early.
 */

#include "base/job.h"
#include "base/thread.h"
#include "base/base.h"
#include "base/os-system.h"

#include <errno.h>
#include <stddef.h>

/* The threads that run jobs: a script's parse may take one for a long time, and the sheets that come meanwhile go to the other. */
#define JOB_THREADS	2U

/* Where a job is: waiting for a thread, running, or done. */
enum job_stage {
	JOB_QUEUED,
	JOB_RUNNING,
	JOB_DONE
};

/* The queue (first to last), its lock, the wake of the threads and the wake of the waiters, and whether a thread was started. */
static struct wb_static_mutex job_lock = WB_STATIC_MUTEX_INIT;
static struct wb_cond job_wake;
static struct wb_cond job_done;
static struct wb_job *job_first;
static struct wb_job *job_last;
static int job_started;

static int job_start_threads(void);
static void job_thread(void *argument);

/*
 * Queues a job for the parse threads, which are started by the first one.
 * Returns 0 when it is queued, or an error (ENOTSUP without the program's
 * threads) when it is not: its owner then does the work itself.
 */
int
wb_job_queue(
	struct wb_job *job)
{
	int error;

	error = wb_static_mutex_lock(&job_lock);
	if (error != 0)
		return error;
	if (job_wake.handle == NULL)
		error = wb_cond_init(&job_wake);
	if (error == 0 && job_done.handle == NULL)
		error = wb_cond_init(&job_done);
	if (error == 0 && !job_started)
		error = job_start_threads();
	if (error != 0) {
		wb_static_mutex_unlock(&job_lock);
		return error;
	}

	/* Queued last, and a thread woken. */
	job->stage = JOB_QUEUED;
	job->dropped = 0;
	job->next = NULL;
	job->previous = job_last;
	if (job_last != NULL)
		job_last->next = job;
	else
		job_first = job;
	job_last = job;
	wb_cond_signal(&job_wake);
	wb_static_mutex_unlock(&job_lock);
	return 0;
}

/*
 * Starts the parse threads (under the lock).  One is enough to run every
 * job, so only the failure of the first is an error; fewer threads than
 * asked for are not tried for again.
 *
 * On one processor there is only one thread: two would only slow each other,
 * and the job that is waited for with them.
 */
static int
job_start_threads(void)
{
	struct wb_thread thread;
	size_t stack;
	unsigned processors;
	unsigned threads;
	unsigned index;
	int error;

	/* How many: one where the system says there is one processor. */
	threads = JOB_THREADS;
	error = wb_os_processor_usable(&processors);
	if (error == 0 && processors == 1U)
		threads = 1U;

	/* The stack of each. */
	stack = WB_JOB_STACK_64;
	if (sizeof(void *) < 8U)
		stack = WB_JOB_STACK_32;

	/* The first, without which nothing can be queued. */
	error = wb_thread_start("browser-parse", stack, job_thread, NULL, &thread);
	if (error != 0)
		return error;
	job_started = 1;

	/* The others, as many as the system gives. */
	for (index = 1; index < threads; index++) {
		error = wb_thread_start("browser-parse", stack, job_thread, NULL, &thread);
		if (error != 0)
			break;
	}

	/* Succeeded: at least one thread takes the jobs. */
	return 0;
}

/* Takes a job out of the queue (under the lock). */
static void
job_remove(
	struct wb_job *job)
{
	if (job->previous != NULL)
		job->previous->next = job->next;
	else
		job_first = job->next;
	if (job->next != NULL)
		job->next->previous = job->previous;
	else
		job_last = job->previous;
	job->next = NULL;
	job->previous = NULL;
}

/*
 * Waits for a job: one no thread took yet is taken out of the queue and run
 * here, one that runs is waited for.  Returns with the job done.
 */
void
wb_job_wait(
	struct wb_job *job)
{
	/* The lock exists, for the job was queued. */
	(void)wb_static_mutex_lock(&job_lock);
	if (job->stage == JOB_QUEUED) {
		job_remove(job);
		job->stage = JOB_RUNNING;
		wb_static_mutex_unlock(&job_lock);
		job->work(job);
		(void)wb_static_mutex_lock(&job_lock);
		job->stage = JOB_DONE;
		wb_cond_broadcast(&job_done);
		wb_static_mutex_unlock(&job_lock);
		return;
	}
	while (job->stage != JOB_DONE)
		wb_cond_wait(&job_done, &job_lock.mutex);
	wb_static_mutex_unlock(&job_lock);
}

/*
 * Lets a job go: one that waits or is done is freed now, one that runs is
 * freed by the thread that runs it once it ends.
 */
void
wb_job_drop(
	struct wb_job *job)
{
	(void)wb_static_mutex_lock(&job_lock);
	if (job->stage == JOB_RUNNING) {
		job->dropped = 1;
		wb_static_mutex_unlock(&job_lock);
		return;
	}
	if (job->stage == JOB_QUEUED)
		job_remove(job);
	wb_static_mutex_unlock(&job_lock);
	job->free(job);
}

/* Tells whether a queued job is done (its stage is read under the lock). */
int
wb_job_done(
	struct wb_job *job)
{
	int done;

	/* A job is done for good. */
	(void)wb_static_mutex_lock(&job_lock);
	done = job->stage == JOB_DONE;
	wb_static_mutex_unlock(&job_lock);

	/* Reports what was read. */
	return done;
}

/* Whether a running job has been dropped (the flag is read under the lock). */
int
wb_job_dropped(
	struct wb_job *job)
{
	int dropped;

	(void)wb_static_mutex_lock(&job_lock);
	dropped = job->dropped;
	wb_static_mutex_unlock(&job_lock);
	return dropped;
}

/*
 * A parse thread: takes the queue's jobs in order and runs each outside
 * the lock; a job dropped meanwhile is freed, any other is done and its
 * waiter woken.  Runs for the rest of the process.
 */
static void
job_thread(
	void *argument)
{
	struct wb_job *job;

	UNUSED_PARAMETER(argument);

	/* The lock, which the thread that started it holds until it waits. */
	if (wb_static_mutex_lock(&job_lock) != 0)
		return;
	for (;;) {
		while (job_first == NULL)
			wb_cond_wait(&job_wake, &job_lock.mutex);
		job = job_first;
		job_remove(job);
		job->stage = JOB_RUNNING;
		wb_static_mutex_unlock(&job_lock);

		job->work(job);

		(void)wb_static_mutex_lock(&job_lock);
		if (job->dropped) {
			wb_static_mutex_unlock(&job_lock);
			job->free(job);
			(void)wb_static_mutex_lock(&job_lock);
			continue;
		}
		job->stage = JOB_DONE;
		wb_cond_broadcast(&job_done);

		/* The owner is told under the lock, which its drop takes, so that what is told cannot go meanwhile. */
		if (job->ended != NULL)
			job->ended(job->ended_context);
	}
}
