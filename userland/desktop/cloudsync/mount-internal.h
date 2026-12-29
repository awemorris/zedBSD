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

int cl_mount_errno(int error);
struct cl_open *cl_mount_find_locked(struct cl_mount *mount, uint64_t content);

#endif
