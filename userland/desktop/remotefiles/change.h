/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changed files of one mount on their way to the server
 * (docs/architecture/remote-files.md, "Writing").  A change begins when a
 * program is about to write (MODIFY) or opens to truncate, is kept on the disk
 * by edit.h, and ends when the server has it.  Threads of its own send it, a
 * changed unit of 64 KiB at a time, and try again as the trouble allows.  It
 * knows nothing of the mount: a node is only a number here.
 *
 * A change that the server refused, or that the server's file no longer
 * matches, stays on the disk until an fsync or a further change asks again.
 * After a failure of the disk here that may have lost bytes of a change, it is
 * never sent, and its fsyncs fail with EIO, until the file is saved again from
 * empty.
 * Changes left by an earlier run are not sent; they are only counted as
 * waiting.
 *
 * An fsync that answers 0 after its wait says that the bytes are on this disk
 * and their sending goes on, not that the server has them; what stops it
 * after that is told by troubled and listed by rf_changes_list.
 */

#ifndef REMOTEFILES_CHANGE_H
#define REMOTEFILES_CHANGE_H

#include <stdint.h>
#include <time.h>

#include "userland/desktop/remotefiles/cache.h"
#include "userland/desktop/remotefiles/edit.h"
#include "userland/desktop/remotefiles/server.h"

/* A change the server does not have, for the user. */
struct rf_change_state {
	uint64_t node;
	const char *path;
	int error;			/* why it is not tried again until it is saved or synced once more (ESTALE: the server's file is another's); 0: it goes on */
	int partial;			/* the server's file has a part of it: neither what it was nor what it is to be */
	int doubtful;			/* this disk failed and may have lost a part of it: only saving it from the start again helps */
};

/* What the changes work with, and whom they tell.  The functions are called from a sender, without a lock. */
struct rf_changes_options {
	struct rf_server *server;
	struct rf_edits *edits;
	/*
	 * The server's file is info now, by our own writing; programs go on seeing
	 * these times.  Must not call rf_changes_modify or rf_changes_begin_empty.
	 */
	void (*stored)(void *context, uint64_t node, const struct rf_info *info, const struct timespec *modified, const struct timespec *changed);
	void (*ended)(void *context, uint64_t node);	/* the change is gone; once for every begin that returned 0 */
	/*
	 * The change is stuck, or stuck otherwise than told before; all 0: no
	 * more.  state and its path are good during the call only, which may call
	 * rf_changes_list but nothing else of the changes.  May be NULL.
	 */
	void (*troubled)(void *context, const struct rf_change_state *state);
	void *context;
	unsigned senders;		/* threads; 2 */
	int64_t patience_ms;		/* of one write; 20000 */
	int64_t hash_ms;		/* what a MODIFY may spend on the hashes; 10000 */
	int64_t sync_ms;		/* what an fsync waits; 45000 */
	int64_t still_ms;		/* without a byte for this long the sending does not count as going on; 15000 */
	int64_t retry_ms;		/* the first wait after a failure that passes, doubled up to 30 times itself; 1000 */
	int64_t grow_ms;		/* how often a file that stays open and grows is sent; 10000, 0: never */
};

struct rf_changes;
struct rf_change;		/* one changed file, from the MODIFY until the server has it */

/* How a content that used a change ended. */
enum rf_change_end {
	RF_CHANGE_SAME,			/* it did not change it */
	RF_CHANGE_CHANGED,
	RF_CHANGE_UNUSED		/* a truncating open that nobody used; thrown away only while nothing of it was sent */
};

void rf_changes_defaults(struct rf_changes_options *options);	/* the numbers above; the rest zero */
int rf_changes_open(const struct rf_changes_options *options, struct rf_changes **changes);
void rf_changes_halt(struct rf_changes *changes);	/* every fsync is answered with ECANCELED, the calls are given up, what is released is made durable */
void rf_changes_close(struct rf_changes *changes);	/* after rf_changes_halt and rf_server_stop; the files stay */

/*
 * MODIFY of a copy in use, all of it there.  0: durable, and the caller uses
 * the change.  Waits for the disk.  ENOSPC or EIO, or EROFS from a read-only
 * server, or one that tells neither a time nor a count of changes (a truncating
 * open answers the same).  A copy whose number is 0 after a failure has left
 * the cache for the directory of the changes: the caller reads on with its
 * descriptor and does not give the copy back.  EBUSY: a change of the same
 * path is there on another node.
 */
int rf_changes_begin(struct rf_changes *changes, uint64_t node, struct rf_copy *copy, struct rf_change **change);
/*
 * A truncating OPEN.  A change of the node that was there is held back, and
 * lives on when this one ends unused.  *descriptor: O_RDWR, the caller's.
 * EBUSY: a change of the same path is there on another node.
 */
int rf_changes_begin_empty(struct rf_changes *changes, uint64_t node, const char *path, const struct rf_version *seen, struct rf_change **change, int *descriptor);
/* Another OPEN of a node: ENOENT when it has no change.  0: the caller uses it; *descriptor: O_RDWR, the caller's. */
int rf_changes_join(struct rf_changes *changes, uint64_t node, struct rf_change **change, struct rf_info *info, int *descriptor);
int rf_changes_modify(struct rf_changes *changes, struct rf_change *change);	/* MODIFY after rf_changes_join; durable at 0 */
/* The caller uses it no more.  The times are those of the RELEASE; NULL unless RF_CHANGE_CHANGED.  Does not wait. */
void rf_changes_leave(struct rf_changes *changes, struct rf_change *change, enum rf_change_end end, const struct timespec *modified, const struct timespec *changed);

/*
 * fsync: done is called once, with 0 or an errno, maybe before this returns.
 * Does not wait.  0 after sync_ms may be of bytes still on their way (see the
 * top of this file).
 */
void rf_changes_sync(struct rf_changes *changes, struct rf_change *change, void (*done)(void *context, int error), void *context);
int rf_changes_shown(struct rf_changes *changes, uint64_t node, struct rf_info *info);	/* 1: the node has a change, and looks like this */
void rf_changes_count(struct rf_changes *changes, unsigned *waiting, unsigned *blocked);
/*
 * Every change of this run that is not on the server, each once; each is
 * called without a lock, and what it returns but 0 ends the list.  0, ENOMEM,
 * or what each returned.
 */
int rf_changes_list(struct rf_changes *changes, int (*each)(void *context, const struct rf_change_state *state), void *context);

#endif
