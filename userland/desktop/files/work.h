/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Work done away from the window's thread: readings of folders and files
 * that may take seconds on a file system served by another machine.
 *
 * A job never touches the window's data.  It works on a record of its own,
 * which the window's thread reads once the job is done.  A system call
 * cannot be taken back, so a job the window no longer wants is dropped: it
 * ends when its call returns, and its record is let go then.
 *
 * Only the window's thread starts, waits for and drops jobs.
 */
#ifndef FM_WORK_H
#define FM_WORK_H

/* The most threads at once, the most of them on mounts, and the most on one mount. */
#define FM_WORK_THREADS		8U
#define FM_WORK_MOUNT_THREADS	6U
#define FM_WORK_ONE_MOUNT	2U

struct fm_work;
struct fm_work_pool;

/* Makes a pool without threads (they start with the jobs); NULL when memory runs out. */
struct fm_work_pool *fm_work_open(void);

/* Has wake called, from any thread and under the pool's lock, whenever there is something to take; it must not call the pool. */
void fm_work_set_wake(struct fm_work_pool *pool, void (*wake)(void *context), void *context);

/* Lets the pool go without waiting: wake is not called once this returns.  Every job was dropped before.  NULL is nothing. */
void fm_work_close(struct fm_work_pool *pool);

/*
 * Starts a job on the mount named ("" for the computer's own disks), ahead
 * of the jobs waiting when first is not zero.  The record is the job's from
 * here: release lets it go, on either thread, when the job was dropped.
 * Returns NULL when memory runs out, with the record already let go.
 */
struct fm_work *fm_work_start(struct fm_work_pool *pool, const char *mount, int first, void (*run)(struct fm_work *work, void *record), void (*release)(void *record), void *record);

/* Waits for a job at most that long; reports 1 when it is done, 0 when it is not. */
int fm_work_wait(struct fm_work *work, unsigned milliseconds);

/* The job's record: the window's once the job is done, else only between lock and unlock. */
void *fm_work_record(struct fm_work *work);

/* Gives a job up, done or not, without waiting; the job is gone for the caller.  NULL is nothing. */
void fm_work_drop(struct fm_work *work);

/* For a job's run: whether it was dropped, the lock its record is shared under, and a call of wake for what is ready so far. */
int fm_work_dropped(struct fm_work *work);
void fm_work_lock(struct fm_work *work);
void fm_work_unlock(struct fm_work *work);
void fm_work_tell(struct fm_work *work);

#endif
