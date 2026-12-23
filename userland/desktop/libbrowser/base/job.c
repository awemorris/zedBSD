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
 *
 * One more thread, the spare, takes only hurried jobs.  It is started the first
 * time one finds the others busy, for they may be so for seconds with work
 * that nothing uses in the end.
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

/* The queue (first to last, the hurried ones before the others), its lock, the wake of the threads and the wake of the waiters. */
static struct wb_static_mutex job_lock = WB_STATIC_MUTEX_INIT;
static struct wb_cond job_wake;
static struct wb_cond job_done;
static struct wb_job *job_first;
static struct wb_job *job_last;

/* How many threads take any job, and how many of them run one now (both under the lock). */
static unsigned job_threads;
static unsigned job_threads_busy;

/* The wake of the spare thread, and whether it was asked for: one that could not be started is not tried for again. */
static struct wb_cond job_spare_wake;
static int job_spare_asked;

static int job_start_threads(void);
static size_t job_stack(void);
static void job_start_spare(void);
static void job_insert(struct wb_job *job, struct wb_job *next);
static void job_thread(void *argument);
static void job_spare_thread(void *argument);
static void job_run(struct wb_job *job);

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
	if (error == 0 && job_threads == 0)
		error = job_start_threads();
	if (error != 0) {
		wb_static_mutex_unlock(&job_lock);
		return error;
	}

	/* Queued last, and a thread woken. */
	job->stage = JOB_QUEUED;
	job->dropped = 0;
	job->hurried = 0;
	job_insert(job, NULL);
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
	unsigned processors;
	unsigned threads;
	unsigned index;
	int error;

	/* How many: one where the system says there is one processor. */
	threads = JOB_THREADS;
	error = wb_os_processor_usable(&processors);
	if (error == 0 && processors == 1U)
		threads = 1U;

	/* The first, without which nothing can be queued. */
	error = wb_thread_start("browser-parse", job_stack(), job_thread, NULL, &thread);
	if (error != 0)
		return error;
	job_threads = 1;

	/* The others, as many as the system gives. */
	for (index = 1; index < threads; index++) {
		error = wb_thread_start("browser-parse", job_stack(), job_thread, NULL, &thread);
		if (error != 0)
			break;
		job_threads++;
	}

	/* Succeeded: at least one thread takes the jobs. */
	return 0;
}

/* The stack of a parse thread. */
static size_t
job_stack(void)
{
	/* Less where the address space is small. */
	if (sizeof(void *) < 8U)
		return WB_JOB_STACK_32;

	/* A 64-bit one. */
	return WB_JOB_STACK_64;
}

/*
 * Starts the thread that takes only hurried jobs (under the lock), once.
 * Without it a hurried job waits for the first thread that ends its own.
 */
static void
job_start_spare(void)
{
	struct wb_thread thread;
	int error;

	/* It was asked for before. */
	if (job_spare_asked)
		return;
	job_spare_asked = 1;

	/* Its wake, and the thread. */
	error = wb_cond_init(&job_spare_wake);
	if (error != 0)
		return;
	(void)wb_thread_start("browser-parse", job_stack(), job_spare_thread, NULL, &thread);
}

/* Puts a job in the queue before another (under the lock), or last (next is NULL). */
static void
job_insert(
	struct wb_job *job,
	struct wb_job *next)
{
	/* Its own links. */
	job->next = next;
	job->previous = job_last;
	if (next != NULL)
		job->previous = next->previous;

	/* The links to it. */
	if (job->previous != NULL)
		job->previous->next = job;
	else
		job_first = job;
	if (next != NULL)
		next->previous = job;
	else
		job_last = job;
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

/*
 * Moves a job no thread took yet behind the hurried ones and before the
 * others, and wakes a thread for it: the spare one too, for the others may all
 * be busy.
 */
void
wb_job_hurry(
	struct wb_job *job)
{
	struct wb_job *next;

	/* One that was taken needs nothing, and one hurried before has its place. */
	(void)wb_static_mutex_lock(&job_lock);
	if (job->stage != JOB_QUEUED || job->hurried) {
		wb_static_mutex_unlock(&job_lock);
		return;
	}

	/* Its place: before the first that is not hurried. */
	job_remove(job);
	next = job_first;
	while (next != NULL && next->hurried)
		next = next->next;
	job->hurried = 1;
	job_insert(job, next);

	/* A thread for it. */
	if (job_threads_busy == job_threads)
		job_start_spare();
	wb_cond_signal(&job_wake);
	if (job_spare_wake.handle != NULL)
		wb_cond_signal(&job_spare_wake);
	wb_static_mutex_unlock(&job_lock);
}

/* Tells whether a queued job still waits for a thread (its stage is read under the lock). */
int
wb_job_queued(
	struct wb_job *job)
{
	int queued;

	/* It may be taken as soon as the lock goes. */
	(void)wb_static_mutex_lock(&job_lock);
	queued = job->stage == JOB_QUEUED;
	wb_static_mutex_unlock(&job_lock);

	/* Reports what was read. */
	return queued;
}

/*
 * Tells whether one of the threads that take any job runs none now.  With no
 * thread started yet the answer is yes, for the next job starts them.
 */
int
wb_job_thread_free(void)
{
	int is_free;
	int error;

	/* Without the lock there are no threads. */
	error = wb_static_mutex_lock(&job_lock);
	if (error != 0)
		return 0;
	is_free = job_threads == 0 || job_threads_busy < job_threads;
	wb_static_mutex_unlock(&job_lock);

	/* Reports what was read. */
	return is_free;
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
 * A parse thread: takes the queue's jobs in order and runs each.  Runs for the
 * rest of the process.
 */
static void
job_thread(
	void *argument)
{
	UNUSED_PARAMETER(argument);

	/* The lock, which the thread that started it holds until it waits. */
	if (wb_static_mutex_lock(&job_lock) != 0)
		return;
	for (;;) {
		while (job_first == NULL)
			wb_cond_wait(&job_wake, &job_lock.mutex);
		job_threads_busy++;
		job_run(job_first);
		job_threads_busy--;
	}
}

/*
 * The spare parse thread: takes only the hurried jobs, which are first in the
 * queue.  Runs for the rest of the process.
 */
static void
job_spare_thread(
	void *argument)
{
	UNUSED_PARAMETER(argument);

	/* The lock, which the thread that started it holds until it waits. */
	if (wb_static_mutex_lock(&job_lock) != 0)
		return;
	for (;;) {
		while (job_first == NULL || !job_first->hurried)
			wb_cond_wait(&job_spare_wake, &job_lock.mutex);
		job_run(job_first);
	}
}

/*
 * Takes a job out of the queue and runs it outside the lock, which the caller
 * holds and has again at the end; a job dropped meanwhile is freed, any other
 * is done and its waiter woken.
 */
static void
job_run(
	struct wb_job *job)
{
	/* Its work. */
	job_remove(job);
	job->stage = JOB_RUNNING;
	wb_static_mutex_unlock(&job_lock);
	job->work(job);
	(void)wb_static_mutex_lock(&job_lock);

	/* One nothing wants any more. */
	if (job->dropped) {
		wb_static_mutex_unlock(&job_lock);
		job->free(job);
		(void)wb_static_mutex_lock(&job_lock);
		return;
	}

	/* Done. */
	job->stage = JOB_DONE;
	wb_cond_broadcast(&job_done);

	/* The owner is told under the lock, which its drop takes, so that what is told cannot go meanwhile. */
	if (job->ended != NULL)
		job->ended(job->ended_context);
}
