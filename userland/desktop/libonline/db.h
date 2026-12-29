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
 * flushes each commit before returning 0.  Readers open the same file without
 * writing, advance from the last valid frame on refresh, and reopen if a
 * compaction or repair replaced the file.  All operations on a handle are
 * safe across multiple threads.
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
#define OL_DB_FILE_MAX		(2ULL * 1024ULL * 1024ULL * 1024ULL)

struct ol_db;		/* safe for several threads */
struct ol_batch;

int ol_db_open(const char *path, unsigned flags, struct ol_db **db, unsigned *damaged);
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

#endif
