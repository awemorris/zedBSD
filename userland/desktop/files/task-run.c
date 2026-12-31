/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Carries a task of files (task.c) out on a thread of the operations' pool
 * (work.h), so that the window's thread asks no file system, which may not
 * answer, while a copy, a move or a removal runs.
 *
 * While its job runs, only the job touches the task.  The window reads how
 * far it is from what the job copies out under the job's lock, and asks it
 * to stop under that lock too; the job stops between the slices of its work,
 * once the call it is in has returned.  The job is let go only once it has
 * ended, so it never touches a task the window freed.  Without a pool the
 * task moves on in the caller, a slice at a time.
 */

#include "ops.h"
#include "work.h"

#include <errno.h>
#include <stddef.h>

/* How long one slice of a job's work is, and how often the job wakes the window, in milliseconds. */
#define TASK_RUN_SLICE_MS	50U
#define TASK_RUN_TELL_MS	150U

/* How long one wait for a job's end lasts before the next, in milliseconds. */
#define TASK_RUN_WAIT_MS	1000U

static void task_run_job(struct fm_work *work, void *record);
static void task_run_release(void *record);
static void task_run_note(const struct fm_task *task, struct fm_task_progress *progress);

/*
 * Starts carrying a task out on a thread of the pool; without a pool nothing
 * starts.  When no thread can be made at all, the pool carries it out before
 * this returns.
 *
 * Returns 0, EINVAL without a pool, or ENOMEM.
 */
int
fm_task_begin(
	struct fm_task *task,
	struct fm_work_pool *pool)
{
	struct fm_work *work;

	/* Nowhere else to run it. */
	if (pool == NULL)
		return EINVAL;

	/* What the window is told until the job tells more. */
	task_run_note(task, &task->progress);
	task->stop = 0;

	/* The job; the record is the task, which the window frees once the job ended. */
	work = fm_work_start(pool, "", 0, task_run_job, task_run_release, task);
	if (work == NULL)
		return ENOMEM;
	task->work = work;

	/* Succeeded: the job carries the task out. */
	return 0;
}

/*
 * Moves a task on: takes the end of its job, or without a job works on it for
 * about a budget of milliseconds.
 *
 * Returns 1 while there is more to do, 0 once the task is finished (done or
 * cancelled) and the window's again.
 */
int
fm_task_go_on(
	struct fm_task *task,
	uint64_t budget_ms)
{
	int done;
	int more;

	/* A job is looked at, and let go once it ended. */
	if (task->work != NULL) {
		done = fm_work_wait(task->work, 0U);
		if (done == 0)
			return 1;
		fm_work_drop(task->work);
		task->work = NULL;
		return 0;
	}

	/* Without one, a slice of the task here. */
	more = fm_task_step(task, budget_ms);
	task_run_note(task, &task->progress);

	/* Reports whether more is to do. */
	return more;
}

/*
 * Stops a task: at once without a job, else when the call its job is in
 * returns (the job then cancels it).
 */
void
fm_task_stop(
	struct fm_task *task)
{
	/* No job: stopped here. */
	if (task->work == NULL) {
		fm_task_cancel(task);
		return;
	}

	/* The job is asked, under its lock. */
	fm_work_lock(task->work);

	task->stop = 1;

	fm_work_unlock(task->work);
}

/*
 * Waits, without a limit, until the task's job has ended, and lets the job
 * go.  Without a job it returns once a cancelled task has deleted the old
 * item it still had to, else at once.
 */
void
fm_task_wait(
	struct fm_task *task)
{
	int done;

	/* No job to wait for; a cancelled task still deleting an old item does so here. */
	if (task->work == NULL) {
		while (task->clearing != 0 && fm_task_step(task, TASK_RUN_SLICE_MS) != 0)
			continue;
		return;
	}

	/* Until it ends: a call a file system does not answer ends when the system gives it up. */
	do {
		done = fm_work_wait(task->work, TASK_RUN_WAIT_MS);
	} while (done == 0);

	/* Nobody else holds the task now. */
	fm_work_drop(task->work);
	task->work = NULL;
}

/*
 * Copies how far a task is: what its job told last, or without a job the
 * task itself.
 */
void
fm_task_told(
	const struct fm_task *task,
	struct fm_task_progress *progress)
{
	/* The window's own task. */
	if (task->work == NULL) {
		task_run_note(task, progress);
		return;
	}

	/* What the job copied out. */
	fm_work_lock(task->work);

	*progress = task->progress;

	fm_work_unlock(task->work);
}

/* Carries the task out, slice by slice, telling how far it is, until it ends or is asked to stop. */
static void
task_run_job(
	struct fm_work *work,
	void *record)
{
	struct fm_task *task;
	uint64_t told;
	uint64_t now;
	int stop;
	int more;

	/* The task, this job's until it returns. */
	task = record;
	told = fm_ops_clock();

	/* Slices until the end. */
	for (;;) {
		/* A stop asked for takes effect between the slices. */
		fm_work_lock(work);

		stop = task->stop;

		fm_work_unlock(work);

		if (stop != 0) {
			fm_task_cancel(task);

			/* An old item still to be deleted keeps the task running. */
			if (task->state == FM_TASK_CANCELLED)
				break;
		}

		/* A slice of the work. */
		more = fm_task_step(task, TASK_RUN_SLICE_MS);

		/* How far it is, for the window. */
		fm_work_lock(work);

		task_run_note(task, &task->progress);

		fm_work_unlock(work);

		if (more == 0)
			break;

		/* The window is woken now and then to draw it. */
		now = fm_ops_clock();
		if (now - told >= TASK_RUN_TELL_MS) {
			fm_work_tell(work);
			told = now;
		}
	}

	/* The end, as the window reads it until it takes the job. */
	fm_work_lock(work);

	task_run_note(task, &task->progress);

	fm_work_unlock(work);
}

/* Lets go of nothing: the record is the task, which the window frees. */
static void
task_run_release(
	void *record)
{
	/* The job is dropped only after its end, so the task is left to its owner. */
	(void)record;
}

/* Writes how far a task is; read by the thread that has the task. */
static void
task_run_note(
	const struct fm_task *task,
	struct fm_task_progress *progress)
{
	/* The figures the window draws. */
	progress->kind = task->kind;
	progress->state = task->state;
	progress->files_total = task->files_total;
	progress->files_done = task->files_done;
	progress->bytes_total = task->bytes_total;
	progress->bytes_done = task->bytes_done;
	progress->has_away = task->has_away;
	progress->cloud_fetching = task->cloud_fetching;
}
