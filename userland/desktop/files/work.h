/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Work done away from the window's thread: readings of folders and files
 * that may take seconds on a served file system.
 *
 * A job never touches the window's data.  It works on a record of its own,
 * which the window's thread reads once the job is done.  A system call
 * cannot be taken back, so a job the window no longer wants is dropped: it
 * ends when its call returns, and its record is let go then.
 */
#ifndef FM_WORK_H
#define FM_WORK_H

/* The threads at most, those at most on mounts, and those at most on one mount. */
#define FM_WORK_THREADS		8
#define FM_WORK_MOUNT_THREADS	6
#define FM_WORK_ONE_MOUNT	2

struct fm_work;
struct fm_work_pool;

struct fm_work_pool *fm_work_open(void);
void fm_work_set_wake(struct fm_work_pool *pool, void (*wake)(void *context), void *context);
void fm_work_close(struct fm_work_pool *pool);
struct fm_work *fm_work_start(struct fm_work_pool *pool, const char *mount, int first, void (*run)(struct fm_work *work, void *record), void (*release)(void *record), void *record);
int fm_work_wait(struct fm_work *work, unsigned milliseconds);
void *fm_work_record(struct fm_work *work);
void fm_work_drop(struct fm_work *work);
int fm_work_dropped(struct fm_work *work);
void fm_work_lock(struct fm_work *work);
void fm_work_unlock(struct fm_work *work);
void fm_work_tell(struct fm_work *work);

#endif
