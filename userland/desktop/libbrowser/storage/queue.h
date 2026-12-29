/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The storage thread of an instance (queue.c): the one thread that calls
 * the instance's backend, and the queue other threads hand it work by.
 *
 * Writes, removes and clears are queued and the caller goes on at once
 * (write-behind): the page's thread and the network threads never wait
 * for the disk.  Reads and lists are queued too and the caller waits for
 * the answer; because the queue runs in order within each class, a read
 * sees every write the same queue was given before it, by any thread.
 * Requests for cookies and localStorage run ahead of waiting HTTP cache
 * requests, without crossing a flush barrier, and keep separate room in
 * the queue so cache traffic cannot crowd them out.  Failed cookie and
 * localStorage writes and removes are retained on a retry list with
 * exponential backoff; due retries run ahead of waiting cache and other
 * requests, reads and lists observe that pending state, and closing tries
 * each remaining retry item once without waiting as soon as the user lane
 * is empty (ahead of remaining cache writes).  A queue without a backend
 * runs no thread: writes are dropped, reads find nothing.
 *
 * A write or a remove may also ask to be told when the backend has carried
 * it out (wb_storage_queue_write_then, wb_storage_queue_remove_then), for a
 * caller that queues the next one only after the earlier ones succeeded.
 *
 * Locking: the queue's lock is the innermost lock of the engine.  Under it
 * the queue takes no other lock and calls neither the backend nor the
 * engine; callers may hold their own locks (the loader's, the cookie
 * jar's) when they call a queue function that does not wait (write,
 * remove, clear, take_error, record_error), and must hold none when they
 * call one that waits (read, list, flush, close).
 */

#ifndef KEILAND_BROWSER_STORAGE_QUEUE_H
#define KEILAND_BROWSER_STORAGE_QUEUE_H

#include "base/base.h"

#include <browser/storage.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The most bytes of a single record and the normal total limit of queued
 * writes (64 MiB; IndexedDB's writes do not count the failed cookie and
 * localStorage blocks waiting to be tried again).  A write that would pass the applicable limit is refused
 * with EAGAIN rather than wait (the callers may hold the loader's or the
 * cookie jar's lock and must not wait for the disk).
 */
#define WB_STORAGE_QUEUE_LIMIT		(64UL * 1024UL * 1024UL)

/* The most bytes of queued HTTP cache writes not yet done (48 MiB). */
#define WB_STORAGE_QUEUE_CACHE_LIMIT	(48UL * 1024UL * 1024UL)

/*
 * The most total bytes of queued writes accepted for cookies and
 * localStorage even when the normal limit is full (128 MiB; IndexedDB's
 * waiting writes are not counted against it).
 */
#define WB_STORAGE_QUEUE_USER_LIMIT	(128UL * 1024UL * 1024UL)

/* The name of the storage thread (base/thread.h). */
#define WB_STORAGE_QUEUE_THREAD		"browser-storage"

/*
 * One instance's queue and thread.  wb_storage_queue_open creates it and
 * wb_storage_queue_close destroys it; between the two any thread may use
 * it.
 */
struct wb_storage_queue;

/*
 * Creates a queue over a backend and starts its thread.
 *
 * calls:   the backend's table, or NULL for no backend.  When not NULL its
 *          version must be 1 or BROWSER_STORAGE_VERSION and read, write,
 *          remove, list and clear set.  Borrowed until close.
 * context: the backend's context.
 * queue:   receives the queue, or NULL on failure.
 * Returns 0, EINVAL (queue NULL), ENOTSUP (another version or a member
 * missing), ENOMEM, EAGAIN (no thread could be started).  On failure the
 * backend's close is not called here (the caller, which owns the context
 * then, calls it).
 */
int wb_storage_queue_open(const struct browser_storage_calls *calls, void *context, struct wb_storage_queue **queue);

/*
 * Queues a write of a copy of bytes under space and key.
 *
 * key:   a valid key (wb_storage_key_valid), copied.
 * bytes: length bytes, copied; NULL only when length is 0.
 * Returns 0 (queued, or dropped by a queue without a backend), EINVAL
 * (NULL arguments or an invalid key), EFBIG (length above
 * WB_STORAGE_QUEUE_CACHE_LIMIT for HTTP cache or WB_STORAGE_QUEUE_LIMIT
 * otherwise), EAGAIN (the queue's byte or item limit would be exceeded),
 * ENOMEM.  Never waits.  The backend's error, if the write
 * later fails, and EAGAIN or ENOMEM on cookie and localStorage writes, are
 * kept for wb_storage_queue_take_error.
 * A later write of the same space and key may replace an earlier write
 * still waiting in the queue (only the last bytes reach the backend), but
 * only when no remove, clear, read, list or flush of that space (and key)
 * was queued after the earlier write; otherwise it is appended, so the
 * order of writes and removes the backend sees is the order they were
 * queued.
 */
int wb_storage_queue_write(struct wb_storage_queue *queue, unsigned space, const char *key, const void *bytes, size_t length);

/* Queues a remove; arguments and returns as wb_storage_queue_write (without bytes). */
int wb_storage_queue_remove(struct wb_storage_queue *queue, unsigned space, const char *key);

/*
 * Queues a write as wb_storage_queue_write does, and calls done(context,
 * error) once when the backend has carried it out (error 0) or failed it
 * (the backend's error).
 *
 * done:    called from the storage thread, holding no lock of the queue,
 *          after the write's bytes have left the queue's count, so it may
 *          queue more (also while the queue closes; what it queues is done
 *          before close returns).  It must not call a function that waits
 *          (read, list, flush, close).  Not NULL.
 * context: passed to done.
 *
 * Such a write neither takes the place of an earlier write nor is replaced
 * by a later one, and one that failed is not tried again (on a cookie or
 * localStorage key it still supersedes an earlier failed write of that key,
 * as any newer write does).
 *
 * Returns 0 (queued: done will be called), or the errors of
 * wb_storage_queue_write (EINVAL also for a NULL done), and then done is
 * not called.  A queue without a backend calls done with 0 before it
 * returns, on the calling thread.
 *
 * The caller holds no lock that done takes (a queue without a backend calls
 * done before this returns).  EAGAIN means the queue is full, maybe of
 * other callers' writes only; then no done of the caller's own arrives to
 * say when there is room, so it also tries again after a while (50 ms).
 */
int wb_storage_queue_write_then(struct wb_storage_queue *queue, unsigned space, const char *key, const void *bytes, size_t length, void (*done)(void *context, int error), void *context);

/* Queues a remove and reports its outcome as wb_storage_queue_write_then does (without bytes). */
int wb_storage_queue_remove_then(struct wb_storage_queue *queue, unsigned space, const char *key, void (*done)(void *context, int error), void *context);

/* Queues a clear of a whole space; returns 0, EINVAL (queue NULL), EAGAIN, ENOMEM. */
int wb_storage_queue_clear(struct wb_storage_queue *queue, unsigned space);

/*
 * Reads a record, waiting for the queue to reach it.
 *
 * out:   the record's bytes are appended (nothing when it is absent or the
 *        read fails).
 * found: receives 1 when the record exists and was read, 0 otherwise.
 * Returns 0 (found or not), EINVAL (NULL arguments, an invalid key), ENOMEM,
 * or the backend's error (found 0).  A queue without a backend finds 0.
 * Must not be called from the storage thread (from a backend's call).
 */
int wb_storage_queue_read(struct wb_storage_queue *queue, unsigned space, const char *key, struct wb_buffer *out, int *found);

/*
 * Lists a space's keys, waiting for the queue to reach the list.
 *
 * keys: receives the keys appended one after another, each followed by a
 *       NUL byte ("key\0key\0"); nothing for an empty space.
 * count: receives how many keys were appended.
 * Only valid keys (wb_storage_key_valid) are kept; others from the backend
 * are skipped.  Returns 0, EINVAL, ENOMEM, or the backend's error (keys and
 * count as before the call).
 */
int wb_storage_queue_list(struct wb_storage_queue *queue, unsigned space, struct wb_buffer *keys, size_t *count);

/* Waits until everything queued before the call has been attempted. */
void wb_storage_queue_flush(struct wb_storage_queue *queue);

/*
 * Asks the backend how many bytes its records may still grow by, waiting for
 * the queue to reach the question.
 *
 * free_bytes: receives them (0 on failure).
 * Returns 0, EINVAL (NULL arguments), ENOTSUP (no backend, a table without
 * space, or one of version 1), or the backend's error.  Waits as read does.
 */
int wb_storage_queue_space(struct wb_storage_queue *queue, uint64_t *free_bytes);

/*
 * Reports the first error a queued write, remove or clear met (or an
 * enqueue or save failure recorded for user storage) since the last call
 * (0 for none) and forgets it, for the engine to tell the page's console
 * once.  Does not wait.
 */
int wb_storage_queue_take_error(struct wb_storage_queue *queue);

/*
 * Records an error for wb_storage_queue_take_error when none is kept yet
 * (0 or NULL queue does nothing).  Does not wait.
 */
void wb_storage_queue_record_error(struct wb_storage_queue *queue, int error);

/*
 * Sets the initial and maximum retry backoff in milliseconds for failed
 * cookie and localStorage writes and removes (0 keeps the default: 5000 ms
 * initial and 60000 ms maximum).
 */
void wb_storage_queue_set_retry_delay(struct wb_storage_queue *queue, uint32_t initial_ms, uint32_t max_ms);

/*
 * Destroys a queue: does everything queued, tries pending failed cookie
 * and localStorage writes and removes once more without waiting, stops the
 * thread, then calls the backend's close (when the table has one) exactly
 * once.  NULL does nothing.  No other call on the queue may be in progress
 * or follow.
 */
void wb_storage_queue_close(struct wb_storage_queue *queue);

#endif
