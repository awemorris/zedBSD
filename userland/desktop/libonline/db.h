/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Append-only durable key-value store for per-account offline state.
 *
 * One writer appends length-prefixed, CRC-protected transaction frames and
 * flushes each commit before returning 0.  Writer open flushes both the file
 * and its directory before returning, keeps a persistent "<path>.damaged"
 * marker across reopens until ol_db_damage_done is called, and refuses files
 * created by a newer format version with ENOTSUP without modifying anything.
 * Readers open the same file without writing, advance from the last valid
 * frame on refresh, and reopen if a compaction or repair replaced the file.
 * Watchers on the writer handle collect committed keys without callbacks or
 * disk waits.  All operations on a handle are safe across multiple threads.
 */

#ifndef LIBONLINE_DB_H
#define LIBONLINE_DB_H

#include <stddef.h>
#include <stdint.h>

/* Open flag requesting read-write access (the single writer process). */
#define OL_DB_WRITE 1U

/* Limits enforced on keys, values, transaction payloads and table growth. */
#define OL_DB_KEY_MAX		512U
#define OL_DB_VALUE_MAX		(1024U * 1024U)
#define OL_DB_PAYLOAD_MAX	(16U * 1024U * 1024U)
#define OL_DB_ENTRIES_MAX	1000000U
#ifndef OL_DB_FILE_MAX
#define OL_DB_FILE_MAX		(2ULL * 1024ULL * 1024ULL * 1024ULL)
#endif

struct ol_db;		/* safe for several threads */
struct ol_batch;
struct ol_db_watch;	/* the keys committed since the last take; safe for several threads */

/*
 * Keys committed since the previous ol_db_watch_take.
 *
 * Each modified key appears once, in no particular order.  When all is
 * nonzero (initial take, queue limits exceeded, or allocation failure while
 * recording), keys is NULL and count is 0 and the caller must rescan the
 * whole table.  serial is the serial of the last commit reflected.  If the
 * caller fails after ol_db_watch_take returns, rescanning everything next
 * time is the caller's responsibility.
 */
struct ol_db_changes {
	char **keys;
	size_t count;
	int all;
	uint64_t serial;
};

int ol_db_open(const char *path, unsigned flags, struct ol_db **db, unsigned *damaged);	/* ENOTSUP: written by a newer version, and left as it is. damaged stays 1, open after open, until ol_db_damage_done. EBADMSG, a reader's: nothing of the table can be read; try again once the writer has mended it */
int ol_db_damage_done(struct ol_db *db);	/* all that follows from the damage is saved: forget it. 0 when there was none; the writer's, else EROFS */
void ol_db_close(struct ol_db *db);
int ol_db_refresh(struct ol_db *db, unsigned *changed);				/* a reader's: what the writer added */
int ol_db_get(struct ol_db *db, const char *key, void **value, size_t *length);	/* ENOENT; malloc'd, a NUL after it */
int ol_db_next(struct ol_db *db, const char *prefix, const char *after, char *key, size_t room);	/* ENOENT at the end; after NULL: the first */
size_t ol_db_count(struct ol_db *db, const char *prefix);
uint64_t ol_db_serial(struct ol_db *db);
int ol_batch_new(struct ol_batch **batch);
int ol_batch_put(struct ol_batch *batch, const char *key, const void *value, size_t length);
int ol_batch_delete(struct ol_batch *batch, const char *key);			/* a key not there is no error */
void ol_batch_free(struct ol_batch *batch);
int ol_db_commit(struct ol_db *db, const struct ol_batch *batch);

int ol_db_watch_open(struct ol_db *db, struct ol_db_watch **watch);	/* the writer's handle, else EROFS; the first take says all */
int ol_db_watch_take(struct ol_db_watch *watch, struct ol_db_changes *changes);	/* 1: something, the caller's now; 0: nothing. Never waits for the disk. On failure after take, caller must rescan everything */
int ol_db_watch_wait(struct ol_db_watch *watch, int64_t milliseconds);	/* 0: something to take; ETIMEDOUT; ECANCELED after stop; EIO if the handle is broken (no further changes arrive when operations return EIO; do not wait without a limit (-1)); -1: no limit */
void ol_db_watch_stop(struct ol_db_watch *watch);	/* every wait ends, now and later */
void ol_db_watch_close(struct ol_db_watch *watch);	/* after the threads that use it are done, and before ol_db_close */
void ol_db_changes_clear(struct ol_db_changes *changes);

#endif
