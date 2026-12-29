/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Jobs for the engine's parse threads.
 *
 * A job is work that touches nothing but what the job owns (never a heap
 * of a page); the owner queues it, and the threads of the process that run
 * jobs begin them in the order queued, so that a long one leaves the next
 * to another thread.  The owner later waits for it, which runs a job no thread
 * has taken yet on the owner's own thread (never behind other jobs), or
 * drops it.
 *
 * A job whose result something waits for now is hurried (wb_job_hurry): it
 * begins before the ones that are only work done ahead, and does not wait for
 * those that run to end.
 *
 * Only the job's owner waits for it and drops it, one call at a time: no two
 * threads wait for or drop the same job at once (a job dropped while another
 * thread runs it for its wait would never be freed).
 */

#ifndef KEILAND_BROWSER_BASE_JOB_H
#define KEILAND_BROWSER_BASE_JOB_H

/*
 * A job.  work runs the job's work on a parse thread or on the thread that
 * waits for it; free frees the job (called when a job is dropped).
 *
 * ended (NULL for none) tells the owner, given ended_context, that a parse
 * thread has done the job.  It is called on that thread with the queue's lock
 * held, so it may do no more than wake the owner's thread, and it is not
 * called once the job was dropped: what the context names may go after the
 * drop.  A job the owner did itself while it waited tells nobody.
 *
 * The links, stage and flags belong to job.c and are touched only under its
 * lock.
 */
struct wb_job {
	void (*work)(struct wb_job *job);
	void (*free)(struct wb_job *job);
	void (*ended)(void *context);
	void *ended_context;
	struct wb_job *next;
	struct wb_job *previous;
	int stage;
	int dropped;
	int hurried;
};

/*
 * The stack of a parse thread (smaller where the address space is).  It is
 * less than a script thread's, for no script runs on it: the most one parse
 * or one pass over a tree may use, counted from its start wherever it runs,
 * and as much again for what is not measured.
 */
#define WB_JOB_STACK_64		(4U * 1024U * 1024U)
#define WB_JOB_STACK_32		(1536U * 1024U)

/* A job wb_job_queue refused is in no queue: never wait for it or drop it (run or free it directly). */
int wb_job_queue(struct wb_job *job);
void wb_job_wait(struct wb_job *job);
void wb_job_drop(struct wb_job *job);

/*
 * Moves a queued job no thread took yet before the ones that are not hurried,
 * behind the hurried ones, and sees that a thread takes it even while the
 * others are all busy.  One that runs or is done stays as it is.
 */
void wb_job_hurry(struct wb_job *job);

/* Tells whether a queued job still waits for a thread, so that a wait for it would run it. */
int wb_job_queued(struct wb_job *job);

/* Tells whether a parse thread is free to take a job now, or none was started yet. */
int wb_job_thread_free(void);

/* Tells whether a queued job is done, so that a wait for it would return at once. */
int wb_job_done(struct wb_job *job);

/*
 * Whether the owner has dropped a running job.  Called from a job's work to
 * learn that its result is no longer wanted, so it may end early; returns
 * 0 until then.  The job is still freed after work returns, as before.
 */
int wb_job_dropped(struct wb_job *job);

#endif
