/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mount of one account: the kernel's requests answered from the visible
 * tree and the local store (mount-read.c), the writing requests and the
 * settling of writes (mount-write.c), and the callbacks the store needs from
 * the change queue.
 */

#ifndef CLOUDSYNC_MOUNT_H
#define CLOUDSYNC_MOUNT_H

#include <stdint.h>

#include "userland/desktop/cloudsync/ranges.h"

struct cl_account;
struct cl_fetch;
struct cl_fetch_state;
struct cl_mount;
struct cl_numbers;
struct cl_store_options;
struct cl_write;
struct userfs_operations;
struct userfs_session;

/*
 * One content the kernel has, from the answer to OPEN until its RELEASE.
 */
struct cl_open {
	uint64_t node;
	uint64_t content;
	uint64_t file;			/* its number in cache/ or edit/; 0: a link's bytes, in a file without a name */
	char *object;			/* what it is now: rewritten when a new thing gets its id, or a conflict makes it another thing */
	char *version;			/* as they were when it was opened, with the four below */
	char sha256[65];
	char *parent;
	char *name;
	int64_t modified;
	int read_only;			/* the tree showed it without a write bit */
	int source;			/* a descriptor of payload/<uuid> while bytes are still taken from there, or -1 */
	int descriptor;
	uint64_t size;
	struct cl_ranges ranges;
	int written;			/* k/w may say this file: it is to be settled at RELEASE */
	int unused;			/* emptied by an OPEN that truncated; stays 1 only when no program had it */
	int unsound;			/* the bytes did not have the version's hash */
	int gone;			/* a request to this mount took its name away; the writing part sets it */
	unsigned users;			/* threads of fetch that work with it; freed when 0 and released */
	int released;
	struct cl_fetch_state *fetching;	/* fetch.c's; NULL until the first FETCH */
	struct cl_open *next;
};

int cl_mount_new(struct cl_account *account, struct cl_mount **mount);	/* after cl_account_open, before cl_account_attach: sets the account's hooks */
void cl_mount_free(struct cl_mount *mount);					/* before cl_store_close: it ends the thread that settles writes */
void cl_mount_hold(struct cl_mount *mount, int on);				/* 1: writing requests answer EROFS and no write is settled on the mount's thread; set with no request under way */
const struct userfs_operations *cl_mount_operations(void);		/* their context is the cl_mount */
void cl_mount_serving(struct cl_mount *mount, struct userfs_session *session, struct cl_fetch *fetch);	/* before the first userfs_session_serve */
void cl_mount_numbers(struct cl_mount *mount, struct cl_numbers *numbers);	/* the folders' numbers are noted there; before the first request, and closed after cl_mount_free */
void cl_mount_store_options(struct cl_account *account, struct cl_store_options *options);	/* hash, lock, unlock, last, add, context; the rest is the caller's */
int cl_mount_settle(struct cl_mount *mount, uint64_t file);		/* the one way to finish a write: 0 done or nothing to do, EBUSY open, else why it failed */
void cl_mount_write_state(struct cl_mount *mount, uint64_t file, int *open, int *error);	/* whether the kernel holds a write's file, and the errno of the last try to finish it; 0 and 0 when neither is known */
int cl_mount_choose(struct cl_mount *mount, int milliseconds);	/* before the account's lock: no OPEN takes a file until cl_mount_chosen; EBUSY after milliseconds, -1: waits */
void cl_mount_chosen(struct cl_mount *mount);
void cl_mount_settle_all(struct cl_mount *mount);			/* what recover found and what failed before, on the mount's own thread */
int cl_mount_restored(void *context, const struct cl_write *write, char fresh[64], char name[256]);	/* for cl_store_recover, the context the cl_mount: the new thing a write the power cut goes on as */
int cl_mount_remove(struct cl_mount *mount, const char *object, int tree);	/* under the account's lock; tree: a folder with what is in it */
int cl_mount_rename(struct cl_mount *mount, const char *object, const char *parent, const char *name, int noreplace, uint64_t *replaced);	/* under the account's lock; what RENAME does, also for the daemon's own command */

#endif
