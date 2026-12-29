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
 * Locks: the account's lock, then the store's, then mount->lock.  The
 * account's hooks run under the account's lock and take mount->lock, so
 * nothing that holds mount->lock may take the account's lock or call the
 * store.  No lock is held over the network, a hash, userfs_fill or an answer.
 */

#ifndef CLOUDSYNC_MOUNT_INTERNAL_H
#define CLOUDSYNC_MOUNT_INTERNAL_H

#include <pthread.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/mount.h"

struct cl_account;
struct cl_fetch;
struct userfs_session;

/*
 * The mount of one account.  It lives from cl_mount_new until cl_mount_free,
 * which follows the last serving thread.
 */
struct cl_mount {
	struct cl_account *account;
	struct userfs_session *session;	/* set by cl_mount_serving */
	struct cl_fetch *fetch;		/* set by cl_mount_serving; NULL: nothing is fetched */
	pthread_mutex_t lock;		/* guards opens and every content's users, ranges, written and released */
	pthread_cond_t left;		/* broadcast when a content leaves the table; counts on the monotonic clock */
	struct cl_open *opens;		/* the contents the kernel has, newest first */
};

struct cl_fetch_want;			/* one waiting request; fetch.c's */

/* mount-read.c, for the other files of the mount. */
int cl_mount_errno(int error);
struct cl_open *cl_mount_find_locked(struct cl_mount *mount, uint64_t content);
void cl_mount_content_record(struct cl_mount *mount, struct cl_open *open_content);	/* tells the store the parts that are there */
void cl_mount_content_finish(struct cl_mount *mount, struct cl_open *open_content);	/* released and no thread of fetch uses it: frees it */

/* fetch.c, for the mount.  The _locked ones are called with mount->lock held. */
int cl_fetch_want_locked(struct cl_fetch *fetch, struct cl_open *open_content, uint64_t offset, uint64_t length, void (*done)(void *context, int error), void *context);
struct cl_fetch_want *cl_fetch_release_locked(struct cl_fetch *fetch, struct cl_open *open_content);	/* cancels its transfer; the wants go to cl_fetch_fail */
void cl_fetch_fail(struct cl_fetch_want *wants, int error);	/* without the lock */
int cl_fetch_advanced_locked(const struct cl_open *open_content);	/* 1: parts came that the store may not know */
void cl_fetch_state_free(struct cl_open *open_content);

#endif
