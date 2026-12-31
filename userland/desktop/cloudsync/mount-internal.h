/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mount's own state, shared by the files of the mount (mount.h is what
 * others see).
 *
 * Locks: mount->choosing, then the account's lock, then the store's, then
 * mount->lock.  The account's hooks run under the account's lock and take
 * mount->lock, so nothing that holds mount->lock may take the account's lock
 * or call the store.  choosing is held while a file is chosen for a content,
 * so that two contents never choose one file, and while a settle claims a file
 * that no content holds.  Neither mount->lock nor the account's lock is held
 * over the network, a hash, userfs_fill or an answer.
 */

#ifndef CLOUDSYNC_MOUNT_INTERNAL_H
#define CLOUDSYNC_MOUNT_INTERNAL_H

#include <pthread.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/mount.h"

struct cl_account;
struct cl_write;
struct cl_fetch;
struct cl_numbers;
struct cl_settle;			/* one write to be settled; mount-write.c's */
struct userfs_attr;
struct userfs_call;
struct userfs_session;

/*
 * The mount of one account.  It lives from cl_mount_new until cl_mount_free,
 * which follows the last serving thread.
 */
struct cl_mount {
	struct cl_account *account;
	struct userfs_session *session;	/* set by cl_mount_serving */
	struct cl_fetch *fetch;		/* set by cl_mount_serving; NULL: nothing is fetched */
	pthread_mutex_t lock;		/* guards opens, jobs and every content's users, ranges, written and released */
	pthread_cond_t left;		/* broadcast when a content leaves a list or a thread lets one go; counts on the monotonic clock */
	pthread_mutex_t choosing;
	struct cl_open *opens;		/* the contents the kernel has, newest first */
	struct cl_open *jobs;		/* files fetched for the user that the kernel does not have (content 0) */
	int held;			/* the account's writes are stopped: every writing request answers EROFS */
	struct cl_numbers *numbers;	/* set by cl_mount_numbers; NULL: the folders' numbers are not noted */
	struct cl_settle *settles;	/* guarded by lock, as is everything below */
	uint64_t settling;		/* the file the settling thread works on, or 0 */
	int closing;
	pthread_cond_t settle_work;	/* the settling thread waits on it; on the monotonic clock */
	pthread_t settler;
	/* Guarded by the account's lock, between the store's last() and its unlock: */
	char *standing_object;		/* a write being settled that stands for */
	char *standing_target;		/* this thing, which takes */
	uint64_t standing_node;		/* the write's number; 0: nothing to pass */
};

struct cl_fetch_want;			/* one waiting request; fetch.c's */

/* mount-read.c, for the other files of the mount. */
int cl_mount_errno(int error);
struct cl_open *cl_mount_find_locked(struct cl_mount *mount, uint64_t content);
struct cl_open *cl_mount_content_of_node_locked(struct cl_mount *mount, uint64_t node);	/* of opens, else of jobs */
int cl_mount_content_prepare(struct cl_mount *mount, uint64_t node, struct cl_open **result);	/* chooses and holds its file; choosing held */
void cl_mount_content_record(struct cl_mount *mount, struct cl_open *open_content);	/* tells the store the parts that are there */
void cl_mount_content_finish(struct cl_mount *mount, struct cl_open *open_content);	/* released and no thread of fetch uses it: frees it */
void cl_mount_job_stop(struct cl_mount *mount, uint64_t node);			/* the node's job, its transfer cancelled, is finished; without a lock */
int cl_mount_node_answer(struct cl_mount *mount, uint64_t node, struct userfs_attr *attr);	/* GETATTR's attributes; ESTALE */

/* mount-write.c, for mount-read.c. */
void cl_mount_standing_note(struct cl_account *account, const struct cl_write *write);	/* a settle is to put a write into the thing it stands for; with the account lock held */
void cl_mount_standing_unlock(struct cl_account *account);	/* the store gives the account lock back; with it held */
int cl_mount_write_start(struct cl_mount *mount);
void cl_mount_write_stop(struct cl_mount *mount);
int cl_mount_setattr(void *context, struct userfs_call *call, uint64_t node, uint32_t flags, const struct userfs_attr *attr);
int cl_mount_modify(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
int cl_mount_create(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode);
int cl_mount_mkdir(void *context, struct userfs_call *call, uint64_t directory, const char *name, uint32_t mode);
int cl_mount_unlink(void *context, struct userfs_call *call, uint64_t directory, const char *name);
int cl_mount_rmdir(void *context, struct userfs_call *call, uint64_t directory, const char *name);
int cl_mount_rename_call(void *context, struct userfs_call *call, uint64_t from, const char *name, uint64_t to, const char *new_name, uint32_t flags);
int cl_mount_truncate_ready(struct cl_mount *mount, uint64_t node);		/* before choosing, with no content of the node */
int cl_mount_truncate(struct cl_mount *mount, struct cl_open *open_content);	/* choosing held: an empty file of its own */
void cl_mount_write_closed(struct cl_mount *mount, uint64_t file, int64_t modified);	/* the RELEASE's time */
void cl_mount_settle_queue(struct cl_mount *mount, uint64_t file, int unused, int64_t delay);
int cl_mount_settle_open(struct cl_mount *mount, uint64_t file, int *again);	/* choosing held, before an OPEN takes a write's file */
int cl_mount_settle_held(struct cl_mount *mount, uint64_t file);		/* choosing held */
int cl_mount_settle_unused(struct cl_mount *mount, uint64_t file);		/* 1: the write says nothing of the file */

/* fetch.c, for the mount.  The _locked ones are called with mount->lock held. */
int cl_fetch_want_locked(struct cl_fetch *fetch, struct cl_open *open_content, uint64_t offset, uint64_t length, void (*done)(void *context, int error), void *context);
int cl_fetch_whole_locked(struct cl_fetch *fetch, struct cl_open *open_content, void (*done)(void *context, int error), void *context);
struct cl_fetch_want *cl_fetch_release_locked(struct cl_fetch *fetch, struct cl_open *open_content, int *job);	/* the wants go to cl_fetch_fail; *job: keep it as a job */
void cl_fetch_adopt_locked(struct cl_fetch *fetch, struct cl_open *open_content);	/* an OPEN takes a job over */
void cl_fetch_adopted_locked(struct cl_fetch *fetch, struct cl_open *open_content);	/* ... and it is in a list again */
int cl_fetch_waiting_locked(const struct cl_open *open_content);	/* 1: someone waits for its bytes */
void cl_fetch_fail(struct cl_fetch_want *wants, int error);	/* without the lock */
int cl_fetch_advanced_locked(const struct cl_open *open_content);	/* 1: parts came that the store may not know */
void cl_fetch_state_free(struct cl_open *open_content);

#endif
