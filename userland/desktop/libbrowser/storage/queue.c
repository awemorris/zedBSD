/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The storage thread of an instance and its queue.
 *
 * Active requests wait in two first-in first-out lists under the queue's
 * lock: one for cookie and localStorage spaces and one for HTTP cache,
 * other spaces and flush barriers.  Each request carries the flush epoch
 * current when it was queued; a flush barrier ends its epoch and advances
 * the counter, so cookie and localStorage requests run ahead of waiting
 * cache requests in the same epoch while never crossing a flush in either
 * direction.  The storage thread takes one request at a time and runs it
 * outside the lock, so a slow backend never holds the lock.
 *
 * IndexedDB records share the lane of the HTTP cache, so while a page keeps
 * writing localStorage they wait behind it.
 *
 * A request with a done function (write_then, remove_then) is never merged
 * or retried: the storage thread calls the function once, outside the lock,
 * after it has carried the request out and released its count.
 *
 * Failed writes and removes in the cookie and localStorage spaces (other
 * than permanent EINVAL and EFBIG errors) move onto a separate retry list
 * with exponential backoff (5 s doubling up to 60 s).  Due retries run
 * ahead of waiting other-lane requests (such as HTTP cache) once no
 * user-space request is eligible; reads and lists observe the retry list
 * so callers see their latest updates immediately, newer
 * writes/removes/clears drop superseded retry items, and closing tries
 * each remaining retry item once without sleeping as soon as the user
 * lane drains, ahead of remaining cache requests.
 */

#include "storage/queue.h"
#include "storage/records.h"
#include "base/base.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/thread.h"

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * The most waiting writes, removes and clears at once across all spaces
 * (including pending retry items).
 */
#define QUEUE_ITEM_LIMIT	65536U

/* The most waiting writes, removes and clears in the HTTP cache space at once. */
#define QUEUE_CACHE_ITEM_LIMIT	49152U

/* The most waiting requests looked at when a write searches for an earlier write to replace. */
#define QUEUE_MERGE_SCAN	256U

/* Default initial and maximum retry delays for failed user-space writes and removes, in milliseconds. */
#define QUEUE_RETRY_INITIAL_MS	5000U
#define QUEUE_RETRY_MAX_MS	60000U

/* Nanoseconds in one millisecond. */
#define QUEUE_NS_PER_MS		UINT64_C(1000000)

/* The synchronization objects of a queue are made in this order; the count says how many exist. */
#define QUEUE_SYNC_NONE		0
#define QUEUE_SYNC_LOCK		1
#define QUEUE_SYNC_WORK		2
#define QUEUE_SYNC_ALL		3

/* What a request asks the storage thread to do. */
enum request_kind {
	REQUEST_WRITE,
	REQUEST_REMOVE,
	REQUEST_CLEAR,
	REQUEST_READ,
	REQUEST_LIST,
	REQUEST_SPACE,
	REQUEST_FLUSH
};

/*
 * One request in the queue or on the retry list.
 *
 * A request with waiting 0 is a heap block (the request, then the key's
 * text, then the bytes) owned by the queue until the storage thread has
 * finished or dropped it.  A request with waiting 1 is on the stack of a
 * caller that stays in the queue's wait until done is 1, so it outlives
 * its time in the list.  epoch fixes its position relative to flush
 * barriers; retry_at_ns and retry_delay_ms govern backoff while on the
 * retry list.  then, when not NULL, is told the outcome of a write or remove
 * once, with then_context.
 */
struct wb_storage_request {
	struct wb_storage_request *next;
	struct wb_storage_request *prev;
	enum request_kind kind;
	unsigned space;
	const char *key;
	const void *bytes;
	size_t length;
	uint64_t epoch;
	uint64_t retry_at_ns;
	uint32_t retry_delay_ms;
	int waiting;
	int done;
	int error;
	int found;
	struct wb_buffer *buffer;
	size_t count;
	uint64_t free_bytes;
	void (*then)(void *context, int error);
	void *then_context;
};

/*
 * One instance's queue and thread.
 *
 * The lock protects the active lists (user_head/tail for cookie and
 * localStorage, other_head/tail for cache, other spaces and flushes), the
 * retry list (retry_head/tail), the flush epoch, the byte and item
 * counters, the retry bounds, the first error and the closing flag.  The
 * work condition wakes the thread when a request arrives, retry bounds
 * change or the queue closes; the done condition wakes callers waiting
 * for a synchronous request.  retry_bytes and retry_items are the part of
 * the pending counts that belongs to failed blocks, on the retry list or
 * being tried again; indexed_bytes and indexed_items are the part that
 * belongs to IndexedDB (BROWSER_STORAGE_INDEXED).
 */
struct wb_storage_queue {
	const struct browser_storage_calls *calls;
	void *context;
	struct wb_thread thread;
	int sync_ready;
	struct wb_mutex lock;
	struct wb_cond work;
	struct wb_cond done;
	struct wb_storage_request *user_head;
	struct wb_storage_request *user_tail;
	struct wb_storage_request *other_head;
	struct wb_storage_request *other_tail;
	struct wb_storage_request *retry_head;
	struct wb_storage_request *retry_tail;
	uint64_t flush_epoch;
	size_t user_waiters;
	size_t pending_bytes;
	size_t pending_items;
	size_t retry_bytes;
	size_t retry_items;
	size_t indexed_bytes;
	size_t indexed_items;
	size_t cache_bytes;
	size_t cache_items;
	uint32_t retry_initial_ms;
	uint32_t retry_max_ms;
	int first_error;
	int closing;
};

/*
 * One snapshotted entry from the retry list for merging into a list call.
 */
struct queue_retry_snap_item {
	enum request_kind kind;
	char *key;
};

/*
 * A snapshot of the retry entries of one space, taken under the queue's
 * lock before calling the backend's list outside the lock.
 */
struct queue_retry_snapshot {
	struct queue_retry_snap_item *items;
	size_t count;
};

/*
 * What a list collects while the backend calls back with its keys.
 */
struct queue_list_state {
	struct wb_buffer *keys;
	const struct queue_retry_snapshot *snapshot;
	size_t count;
	int error;
};

static int queue_is_user_space(unsigned space);
static int queue_is_cache_space(unsigned space);
static void queue_release_sync(struct wb_storage_queue *queue);
static int queue_table_complete(const struct browser_storage_calls *calls);
static int queue_check_key(const char *key);
static int queue_new_item(enum request_kind kind, unsigned space, const char *key, const void *bytes, size_t length, struct wb_storage_request **request);
static int queue_submit(struct wb_storage_queue *queue, enum request_kind kind, unsigned space, const char *key, const void *bytes, size_t length, void (*then)(void *context, int error), void *then_context);
static int queue_add(struct wb_storage_queue *queue, struct wb_storage_request *request);
static void queue_wait(struct wb_storage_queue *queue, struct wb_storage_request *request);
static void queue_link_tail(struct wb_storage_request **head, struct wb_storage_request **tail, struct wb_storage_request *request);
static void queue_unlink(struct wb_storage_request **head, struct wb_storage_request **tail, struct wb_storage_request *request);
static struct wb_storage_request *queue_find_merge(const struct wb_storage_queue *queue, const struct wb_storage_request *request);
static struct wb_storage_request *queue_find_retry(const struct wb_storage_queue *queue, unsigned space, const char *key);
static void queue_count_retry_drops(const struct wb_storage_queue *queue, const struct wb_storage_request *request, size_t *bytes_out, size_t *items_out);
static struct wb_storage_request *queue_detach_retry_for_key(struct wb_storage_queue *queue, unsigned space, const char *key);
static struct wb_storage_request *queue_detach_retry_for_space(struct wb_storage_queue *queue, unsigned space);
static void queue_free_chain(struct wb_storage_request *chain);
static void queue_uncount_retry(struct wb_storage_queue *queue, const struct wb_storage_request *item);
static struct wb_storage_request *queue_pop_user(struct wb_storage_queue *queue);
static struct wb_storage_request *queue_pop_due_retry(struct wb_storage_queue *queue, uint64_t now, uint64_t *earliest_ns);
static uint32_t queue_wait_milliseconds(uint64_t now, uint64_t deadline);
static int queue_has_superseding(const struct wb_storage_queue *queue, const struct wb_storage_request *request);
static int queue_should_retry(const struct wb_storage_queue *queue, const struct wb_storage_request *request);
static void queue_finish_mutation(struct wb_storage_queue *queue, struct wb_storage_request *request, int is_retry);
static void queue_run_final_retries(struct wb_storage_queue *queue, struct wb_storage_request *chain);
static int queue_snapshot_retries(const struct wb_storage_queue *queue, unsigned space, struct queue_retry_snapshot *snapshot);
static void queue_snapshot_release(struct queue_retry_snapshot *snapshot);
static int queue_snapshot_has_key(const struct queue_retry_snapshot *snapshot, const char *key);
static void queue_thread_main(void *argument);
static void queue_execute(struct wb_storage_queue *queue, struct wb_storage_request *request);
static void queue_execute_read(struct wb_storage_queue *queue, struct wb_storage_request *request);
static void queue_execute_read_retry(struct wb_storage_request *request, const struct wb_storage_request *retry_entry);
static void queue_execute_list(struct wb_storage_queue *queue, struct wb_storage_request *request, const struct queue_retry_snapshot *snapshot);
static int queue_list_each(void *each_context, const char *key);

/*
 * Creates a queue over a backend and starts its thread.
 */
int
wb_storage_queue_open(
	const struct browser_storage_calls *calls,
	void *context,
	struct wb_storage_queue **queue)
{
	struct wb_storage_queue *created;
	int error;
	int complete;

	/* Refuses a place to put the queue that is not there. */
	if (queue == NULL)
		return EINVAL;
	*queue = NULL;

	/* Refuses a table of another version or one with a member missing. */
	if (calls != NULL) {
		complete = queue_table_complete(calls);
		if (complete == 0)
			return ENOTSUP;
	}

	/* Allocates the queue. */
	created = malloc(sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Initializes the queue with nothing waiting, default retry bounds and no thread. */
	memset(created, 0, sizeof(*created));
	created->calls = calls;
	created->context = context;
	created->sync_ready = QUEUE_SYNC_NONE;
	created->retry_initial_ms = QUEUE_RETRY_INITIAL_MS;
	created->retry_max_ms = QUEUE_RETRY_MAX_MS;

	/* Makes the lock; every queue has one, a queue without a backend simply never contends on it. */
	error = wb_mutex_init(&created->lock);
	if (error != 0) {
		queue_release_sync(created);
		free(created);
		return error;
	}

	/* Records that the lock was made, so a failure later destroys it. */
	created->sync_ready = QUEUE_SYNC_LOCK;

	/* Makes the condition the thread sleeps on. */
	error = wb_cond_init(&created->work);
	if (error != 0) {
		queue_release_sync(created);
		free(created);
		return error;
	}

	/* Records that the work condition was made. */
	created->sync_ready = QUEUE_SYNC_WORK;

	/* Makes the condition the waiting callers sleep on. */
	error = wb_cond_init(&created->done);
	if (error != 0) {
		queue_release_sync(created);
		free(created);
		return error;
	}

	/* Records that every synchronization object was made. */
	created->sync_ready = QUEUE_SYNC_ALL;

	/* Starts the storage thread, unless there is no backend for it to call. */
	if (calls != NULL) {
		error = wb_thread_start(WB_STORAGE_QUEUE_THREAD, 0, queue_thread_main, created, &created->thread);
		if (error != 0) {
			queue_release_sync(created);
			free(created);
			return EAGAIN;
		}
	}

	/* Succeeded: the caller owns the queue until it closes it. */
	*queue = created;
	return 0;
}

/*
 * Queues a write of a copy of bytes under a space and key.
 */
int
wb_storage_queue_write(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	int error;

	/* Queues it with nothing to tell its outcome to. */
	error = queue_submit(queue, REQUEST_WRITE, space, key, bytes, length, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the storage thread will write it. */
	return 0;
}

/*
 * Queues a remove of a record.
 */
int
wb_storage_queue_remove(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	int error;

	/* Queues it with nothing to tell its outcome to. */
	error = queue_submit(queue, REQUEST_REMOVE, space, key, NULL, 0, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the storage thread will remove it. */
	return 0;
}

/*
 * Queues a write whose outcome done is told once.
 */
int
wb_storage_queue_write_then(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length,
	void (*done)(void *context, int error),
	void *context)
{
	int error;

	/* Refuses a write nobody would be told about. */
	if (done == NULL)
		return EINVAL;

	/* Queues it; done is called only when this succeeds. */
	error = queue_submit(queue, REQUEST_WRITE, space, key, bytes, length, done, context);
	if (error != 0)
		return error;

	/* Succeeded: done has been called, or will be. */
	return 0;
}

/*
 * Queues a remove whose outcome done is told once.
 */
int
wb_storage_queue_remove_then(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	void (*done)(void *context, int error),
	void *context)
{
	int error;

	/* Refuses a remove nobody would be told about. */
	if (done == NULL)
		return EINVAL;

	/* Queues it; done is called only when this succeeds. */
	error = queue_submit(queue, REQUEST_REMOVE, space, key, NULL, 0, done, context);
	if (error != 0)
		return error;

	/* Succeeded: done has been called, or will be. */
	return 0;
}

/*
 * Queues a clear of a whole space.
 */
int
wb_storage_queue_clear(
	struct wb_storage_queue *queue,
	unsigned space)
{
	struct wb_storage_request *request;
	int error;

	/* Refuses a queue that is not there. */
	if (queue == NULL)
		return EINVAL;

	/* A queue without a backend has nothing to clear. */
	if (queue->calls == NULL)
		return 0;

	/* Makes the request the storage thread will run; a clear names no key. */
	error = queue_new_item(REQUEST_CLEAR, space, "", NULL, 0, &request);
	if (error != 0)
		return error;

	/* Queues the request, or refuses it with EAGAIN when the queue is full. */
	error = queue_add(queue, request);
	if (error != 0) {
		free(request);
		return error;
	}

	/* Succeeded: the storage thread will clear the space. */
	return 0;
}

/*
 * Reads a record, waiting for the queue to reach it.
 */
int
wb_storage_queue_read(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	struct wb_buffer *out,
	int *found)
{
	struct wb_storage_request request;
	int error;

	/* Refuses arguments that cannot name a record or receive one. */
	if (queue == NULL)
		return EINVAL;
	if (out == NULL)
		return EINVAL;
	if (found == NULL)
		return EINVAL;
	error = queue_check_key(key);
	if (error != 0)
		return error;

	/* Nothing is found until the backend or retry list says so. */
	*found = 0;

	/* A queue without a backend finds nothing. */
	if (queue->calls == NULL)
		return 0;

	/* Describes the read on this thread's stack; the key stays valid while this thread waits. */
	memset(&request, 0, sizeof(request));
	request.kind = REQUEST_READ;
	request.space = space;
	request.key = key;
	request.buffer = out;
	request.waiting = 1;

	/* Waits for the storage thread to run the read. */
	queue_wait(queue, &request);

	/* Reports the backend's error; the buffer is as before the call. */
	if (request.error != 0)
		return request.error;

	/* Takes the answer the storage thread wrote. */
	*found = request.found;

	/* Succeeded: found says whether the record exists. */
	return 0;
}

/*
 * Lists a space's keys, waiting for the queue to reach the list.
 */
int
wb_storage_queue_list(
	struct wb_storage_queue *queue,
	unsigned space,
	struct wb_buffer *keys,
	size_t *count)
{
	struct wb_storage_request request;

	/* Refuses arguments that cannot receive the keys. */
	if (queue == NULL)
		return EINVAL;
	if (keys == NULL)
		return EINVAL;
	if (count == NULL)
		return EINVAL;

	/* A queue without a backend has no keys. */
	if (queue->calls == NULL) {
		*count = 0;
		return 0;
	}

	/* Describes the list on this thread's stack. */
	memset(&request, 0, sizeof(request));
	request.kind = REQUEST_LIST;
	request.space = space;
	request.key = "";
	request.buffer = keys;
	request.waiting = 1;

	/* Waits for the storage thread to run the list. */
	queue_wait(queue, &request);

	/* Reports the backend's error; keys and count are as before the call. */
	if (request.error != 0)
		return request.error;

	/* Takes the answer the storage thread wrote. */
	*count = request.count;

	/* Succeeded: the keys were appended and counted. */
	return 0;
}

/*
 * Waits until everything queued before the call has been attempted.
 */
void
wb_storage_queue_flush(
	struct wb_storage_queue *queue)
{
	struct wb_storage_request request;

	/* A queue that is not there, or has no backend, has nothing to wait for. */
	if (queue == NULL)
		return;
	if (queue->calls == NULL)
		return;

	/* Describes a barrier marker that ends the current epoch. */
	memset(&request, 0, sizeof(request));
	request.kind = REQUEST_FLUSH;
	request.key = "";
	request.waiting = 1;

	/* Waits for the marker, which runs after everything queued before it. */
	queue_wait(queue, &request);
}

/*
 * Asks the backend how many bytes its records may still grow by.
 */
int
wb_storage_queue_space(
	struct wb_storage_queue *queue,
	uint64_t *free_bytes)
{
	struct wb_storage_request request;

	/* Refuses arguments that cannot receive the answer. */
	if (queue == NULL)
		return EINVAL;
	if (free_bytes == NULL)
		return EINVAL;

	/* Nothing is free until the backend says so. */
	*free_bytes = 0;

	/* A queue without a backend, or a backend that cannot say, has no answer. */
	if (queue->calls == NULL)
		return ENOTSUP;
	if (queue->calls->version < 2)
		return ENOTSUP;
	if (queue->calls->space == NULL)
		return ENOTSUP;

	/* Describes the question on this thread's stack; it goes in the lane of the other spaces. */
	memset(&request, 0, sizeof(request));
	request.kind = REQUEST_SPACE;
	request.key = "";
	request.waiting = 1;

	/* Waits for the storage thread to ask. */
	queue_wait(queue, &request);

	/* Reports the backend's error. */
	if (request.error != 0)
		return request.error;

	/* Succeeded: the backend's answer. */
	*free_bytes = request.free_bytes;
	return 0;
}

/*
 * Reports the first error a queued write, remove or clear met, and forgets it.
 */
int
wb_storage_queue_take_error(
	struct wb_storage_queue *queue)
{
	int error;

	/* A queue that is not there has met no error. */
	if (queue == NULL)
		return 0;

	/* Takes the kept error so the next call starts afresh. */
	wb_mutex_lock(&queue->lock);

	error = queue->first_error;
	queue->first_error = 0;

	wb_mutex_unlock(&queue->lock);

	/* Reports the error that was kept, or 0 for none. */
	return error;
}

/*
 * Records an error for wb_storage_queue_take_error when none is kept yet.
 */
void
wb_storage_queue_record_error(
	struct wb_storage_queue *queue,
	int error)
{
	/* Ignores a missing queue or no error. */
	if (queue == NULL)
		return;
	if (error == 0)
		return;

	/* Keeps the first unconsumed error under the lock. */
	wb_mutex_lock(&queue->lock);

	if (queue->first_error == 0)
		queue->first_error = error;

	wb_mutex_unlock(&queue->lock);
}

/*
 * Sets the retry backoff bounds for failed cookie and localStorage writes
 * and removes, in milliseconds.
 */
void
wb_storage_queue_set_retry_delay(
	struct wb_storage_queue *queue,
	uint32_t initial_ms,
	uint32_t max_ms)
{
	struct wb_storage_request *item;
	uint64_t now;
	uint64_t cap_ns;
	uint32_t initial;
	uint32_t maximum;

	/* Ignores a missing queue. */
	if (queue == NULL)
		return;

	/* Resolves zero bounds to the production defaults and keeps max at least initial. */
	initial = initial_ms != 0U ? initial_ms : QUEUE_RETRY_INITIAL_MS;
	maximum = max_ms != 0U ? max_ms : QUEUE_RETRY_MAX_MS;
	if (maximum < initial)
		maximum = initial;

	/* Updates the bounds and pulls existing retry deadlines within the new cap. */
	now = wb_os_monotonic_ns();
	cap_ns = now + (uint64_t)maximum * QUEUE_NS_PER_MS;

	wb_mutex_lock(&queue->lock);

	queue->retry_initial_ms = initial;
	queue->retry_max_ms = maximum;
	for (item = queue->retry_head; item != NULL; item = item->next) {
		if (item->retry_delay_ms > maximum)
			item->retry_delay_ms = maximum;
		if (item->retry_at_ns > cap_ns)
			item->retry_at_ns = cap_ns;
	}
	wb_cond_signal(&queue->work);

	wb_mutex_unlock(&queue->lock);
}

/*
 * Destroys a queue after doing everything queued and trying pending retries once.
 */
void
wb_storage_queue_close(
	struct wb_storage_queue *queue)
{
	/* Closing nothing does nothing. */
	if (queue == NULL)
		return;

	/* Tells the thread to drain queued requests, run one final retry pass and stop. */
	if (queue->thread.handle != NULL) {
		wb_mutex_lock(&queue->lock);

		queue->closing = 1;
		wb_cond_broadcast(&queue->work);

		wb_mutex_unlock(&queue->lock);

		/* Waits for the storage thread to end. */
		wb_thread_join(&queue->thread);
	}

	/* The thread is gone, so the backend is called no more; closes it exactly once. */
	if (queue->calls != NULL) {
		if (queue->calls->close != NULL)
			queue->calls->close(queue->context);
	}

	/* Frees the queue. */
	queue_release_sync(queue);
	free(queue);
}

/* Reports whether space holds user data (cookies or localStorage). */
static int
queue_is_user_space(
	unsigned space)
{
	/* Cookies and localStorage are prioritized, overflow-buffered and retried. */
	if (space == BROWSER_STORAGE_COOKIES)
		return 1;
	if (space == BROWSER_STORAGE_LOCAL)
		return 1;

	/* Other spaces use the normal path. */
	return 0;
}

/* Reports whether space is the HTTP cache space. */
static int
queue_is_cache_space(
	unsigned space)
{
	/* Space 2 is the persistent HTTP cache. */
	if (space == BROWSER_STORAGE_CACHE)
		return 1;

	/* Not the HTTP cache. */
	return 0;
}

/*
 * Destroys the synchronization objects that were made.
 */
static void
queue_release_sync(
	struct wb_storage_queue *queue)
{
	/* Destroys them in the opposite order of their making. */
	if (queue->sync_ready >= QUEUE_SYNC_ALL)
		wb_cond_destroy(&queue->done);
	if (queue->sync_ready >= QUEUE_SYNC_WORK)
		wb_cond_destroy(&queue->work);
	if (queue->sync_ready >= QUEUE_SYNC_LOCK)
		wb_mutex_destroy(&queue->lock);
	queue->sync_ready = QUEUE_SYNC_NONE;
}

/*
 * Reports whether a backend's table has the right version and every member the queue calls.
 */
static int
queue_table_complete(
	const struct browser_storage_calls *calls)
{
	/* Refuses a version of the table that is neither this one nor the one before, which ends before space. */
	if (calls->version != BROWSER_STORAGE_VERSION && calls->version != 1)
		return 0;

	/* Refuses a table with a call missing. */
	if (calls->read == NULL)
		return 0;
	if (calls->write == NULL)
		return 0;
	if (calls->remove == NULL)
		return 0;
	if (calls->list == NULL)
		return 0;
	if (calls->clear == NULL)
		return 0;

	/* Succeeded: the close member is optional. */
	return 1;
}

/*
 * Checks a key argument: EINVAL for NULL or an invalid key.
 */
static int
queue_check_key(
	const char *key)
{
	int valid;

	/* Refuses a key that is not there. */
	if (key == NULL)
		return EINVAL;

	/* Only keys the engine makes may reach a backend. */
	valid = wb_storage_key_valid(key);
	if (valid == 0)
		return EINVAL;

	/* Succeeded: the key may be queued. */
	return 0;
}

/*
 * Makes a heap request holding copies of the key and the bytes.
 */
static int
queue_new_item(
	enum request_kind kind,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length,
	struct wb_storage_request **request)
{
	struct wb_storage_request *item;
	size_t key_size;
	char *key_copy;
	unsigned char *bytes_copy;

	/* Allocates the request, the key and the bytes in one block (length is at most the queue's limit). */
	key_size = strlen(key) + 1U;
	item = malloc(sizeof(*item) + key_size + length);
	if (item == NULL)
		return ENOMEM;

	/* Initializes the request. */
	memset(item, 0, sizeof(*item));
	item->kind = kind;
	item->space = space;
	item->length = length;
	item->waiting = 0;

	/* Copies the key after the request. */
	key_copy = (char *)(item + 1);
	memcpy(key_copy, key, key_size);
	item->key = key_copy;

	/* Copies the bytes after the key; a record of no bytes points at the end of the block. */
	bytes_copy = (unsigned char *)key_copy + key_size;
	if (length > 0)
		memcpy(bytes_copy, bytes, length);
	item->bytes = bytes_copy;

	/* Succeeded: the caller owns the request. */
	*request = item;
	return 0;
}

/*
 * Checks a write or remove and queues a copy of it, for the public write and
 * remove calls; then, when not NULL, is told the outcome once, and only when
 * this returns 0.
 */
static int
queue_submit(
	struct wb_storage_queue *queue,
	enum request_kind kind,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length,
	void (*then)(void *context, int error),
	void *then_context)
{
	struct wb_storage_request *request;
	size_t record_limit;
	int is_user;
	int is_cache;
	int error;

	/* Refuses arguments that cannot be a record. */
	if (queue == NULL)
		return EINVAL;
	error = queue_check_key(key);
	if (error != 0)
		return error;
	if (bytes == NULL && length > 0)
		return EINVAL;

	/* Refuses a record that could never fit in the queue for its space. */
	record_limit = WB_STORAGE_QUEUE_LIMIT;
	is_cache = queue_is_cache_space(space);
	if (is_cache != 0)
		record_limit = WB_STORAGE_QUEUE_CACHE_LIMIT;
	if (length > record_limit)
		return EFBIG;

	/* A queue without a backend drops the request, which has nothing to fail. */
	if (queue->calls == NULL) {
		if (then != NULL)
			then(then_context, 0);
		return 0;
	}

	/* Makes the copy the storage thread will run; records ENOMEM for user data. */
	is_user = queue_is_user_space(space);
	error = queue_new_item(kind, space, key, bytes, length, &request);
	if (error != 0) {
		if (is_user != 0)
			wb_storage_queue_record_error(queue, error);
		return error;
	}

	/* Keeps whom the outcome is told. */
	request->then = then;
	request->then_context = then_context;

	/* Queues the copy, or refuses it with EAGAIN when the queue is full. */
	error = queue_add(queue, request);
	if (error != 0) {
		free(request);
		return error;
	}

	/* Succeeded: the storage thread will run it. */
	return 0;
}

/*
 * Links a heap request into its lane, or lets it replace an earlier write.
 *
 * On a failure the request is not linked and still belongs to the caller.
 */
static int
queue_add(
	struct wb_storage_queue *queue,
	struct wb_storage_request *request)
{
	struct wb_storage_request *old;
	struct wb_storage_request *dropped_retries;
	struct wb_storage_request **head;
	struct wb_storage_request **tail;
	size_t drop_bytes;
	size_t drop_items;
	size_t bytes_after;
	size_t items_after;
	size_t checked_bytes;
	size_t checked_items;
	size_t byte_limit;
	size_t cache_bytes_after;
	size_t cache_items_after;
	size_t item_delta;
	int is_user;
	int is_cache;
	int user_mutation;
	int refused;

	/* Classifies the request's space before taking the lock. */
	is_user = queue_is_user_space(request->space);
	is_cache = queue_is_cache_space(request->space);
	user_mutation = 0;
	if (is_user != 0 && (request->kind == REQUEST_WRITE || request->kind == REQUEST_REMOVE))
		user_mutation = 1;

	/* Links the request under the lock, enforcing the split byte and item caps. */
	wb_mutex_lock(&queue->lock);

	request->epoch = queue->flush_epoch;
	old = NULL;
	if (request->kind == REQUEST_WRITE && request->then == NULL)
		old = queue_find_merge(queue, request);

	/*
	 * Computes retry bytes and items that this request can immediately drop.
	 * When a user-space read or list is waiting in the active queue, retry
	 * entries remain until this request is dequeued after that waiter.
	 */
	drop_bytes = 0;
	drop_items = 0;
	if (is_user != 0 && queue->user_waiters == 0 && queue->retry_head != NULL)
		queue_count_retry_drops(queue, request, &drop_bytes, &drop_items);

	/* Computes pending totals after replacement and immediate retry drops. */
	bytes_after = queue->pending_bytes;
	if (old != NULL)
		bytes_after -= old->length;
	bytes_after -= drop_bytes;

	items_after = queue->pending_items - drop_items;
	item_delta = 1U;
	if (old != NULL)
		item_delta = 0;

	/* Selects the total byte cap for this request class and checks total limits without underflow. */
	byte_limit = WB_STORAGE_QUEUE_LIMIT;
	if (user_mutation != 0)
		byte_limit = WB_STORAGE_QUEUE_USER_LIMIT;

	/*
	 * IndexedDB's writes do not count the failed cookie and localStorage blocks:
	 * while the disk stays full those only wait, and counting them would answer
	 * every IndexedDB write with EAGAIN for as long.  Cookie and localStorage
	 * writes in turn do not count IndexedDB's, so what they are accepted with
	 * does not depend on IndexedDB.
	 */
	checked_bytes = bytes_after;
	checked_items = items_after;
	if (request->space == BROWSER_STORAGE_INDEXED) {
		checked_bytes -= queue->retry_bytes;
		checked_items -= queue->retry_items;
	} else if (user_mutation != 0) {
		checked_bytes -= queue->indexed_bytes;
		checked_items -= queue->indexed_items;
	}

	refused = 0;
	if (checked_items + item_delta > QUEUE_ITEM_LIMIT) {
		refused = 1;
	} else if (request->length > 0 &&
	    (checked_bytes > byte_limit ||
	     request->length > byte_limit - checked_bytes)) {
		refused = 1;
	}

	/* Enforces the separate HTTP cache item and byte caps. */
	if (refused == 0 && is_cache != 0) {
		cache_bytes_after = queue->cache_bytes;
		if (old != NULL)
			cache_bytes_after -= old->length;
		cache_items_after = queue->cache_items;
		if (cache_items_after + item_delta > QUEUE_CACHE_ITEM_LIMIT) {
			refused = 1;
		} else if (request->length > 0 &&
		    (cache_bytes_after > WB_STORAGE_QUEUE_CACHE_LIMIT ||
		     request->length > WB_STORAGE_QUEUE_CACHE_LIMIT - cache_bytes_after)) {
			refused = 1;
		}
	}

	/* Reports queue full as EAGAIN; user-space rejections are also saved for take_error. */
	if (refused != 0) {
		if (user_mutation != 0 && queue->first_error == 0)
			queue->first_error = EAGAIN;
		wb_mutex_unlock(&queue->lock);
		return EAGAIN;
	}

	/* Detaches superseded retry entries when no user read/list waits ahead of this request. */
	dropped_retries = NULL;
	if (drop_items > 0) {
		if (request->kind == REQUEST_CLEAR)
			dropped_retries = queue_detach_retry_for_space(queue, request->space);
		else
			dropped_retries = queue_detach_retry_for_key(queue, request->space, request->key);
	}

	/* Selects the target lane for this request. */
	if (is_user != 0) {
		head = &queue->user_head;
		tail = &queue->user_tail;
	} else {
		head = &queue->other_head;
		tail = &queue->other_tail;
	}

	/* Replaces the earlier write in place or appends the request to its lane. */
	if (old != NULL) {
		request->epoch = old->epoch;
		request->prev = old->prev;
		request->next = old->next;
		if (old->prev != NULL)
			old->prev->next = request;
		else
			*head = request;
		if (old->next != NULL)
			old->next->prev = request;
		else
			*tail = request;
	} else {
		queue_link_tail(head, tail, request);
	}

	/* Updates total, retry, IndexedDB and cache accounting. */
	queue->pending_bytes = bytes_after + request->length;
	queue->pending_items = items_after + item_delta;
	queue->retry_bytes -= drop_bytes;
	queue->retry_items -= drop_items;

	/* IndexedDB's part of the totals, which cookie and localStorage writes leave out. */
	if (request->space == BROWSER_STORAGE_INDEXED) {
		if (old != NULL)
			queue->indexed_bytes -= old->length;
		queue->indexed_bytes += request->length;
		queue->indexed_items += item_delta;
	}

	/* The HTTP cache's part, for its own limit. */
	if (is_cache != 0) {
		if (old != NULL)
			queue->cache_bytes -= old->length;
		queue->cache_bytes += request->length;
		queue->cache_items += item_delta;
	}

	/* Wakes the storage thread to take the request. */
	wb_cond_signal(&queue->work);

	wb_mutex_unlock(&queue->lock);

	/* Frees any replaced write and detached retry entries outside the lock. */
	free(old);
	queue_free_chain(dropped_retries);

	/* Succeeded: the request is waiting. */
	return 0;
}

/*
 * Links a caller's synchronous request into its lane and waits until the thread has run it.
 */
static void
queue_wait(
	struct wb_storage_queue *queue,
	struct wb_storage_request *request)
{
	int is_user;

	/* Determines which lane owns this request. */
	is_user = 0;
	if (request->kind != REQUEST_FLUSH)
		is_user = queue_is_user_space(request->space);

	/* Links the request at the current epoch and sleeps until the thread marks it done. */
	wb_mutex_lock(&queue->lock);

	request->epoch = queue->flush_epoch;
	if (request->kind == REQUEST_FLUSH) {
		queue_link_tail(&queue->other_head, &queue->other_tail, request);
		queue->flush_epoch++;
	} else if (is_user != 0) {
		queue_link_tail(&queue->user_head, &queue->user_tail, request);
		queue->user_waiters++;
	} else {
		queue_link_tail(&queue->other_head, &queue->other_tail, request);
	}
	wb_cond_signal(&queue->work);

	/* Waits again after every wakeup that was not for this request. */
	while (request->done == 0)
		wb_cond_wait(&queue->done, &queue->lock);

	wb_mutex_unlock(&queue->lock);
}

/* Appends a request to the end of a doubly-linked list; the lock is held. */
static void
queue_link_tail(
	struct wb_storage_request **head,
	struct wb_storage_request **tail,
	struct wb_storage_request *request)
{
	/* Makes the request the new last node. */
	request->next = NULL;
	request->prev = *tail;
	if (*tail != NULL)
		(*tail)->next = request;
	else
		*head = request;
	*tail = request;
}

/* Removes a request from a doubly-linked list; the lock is held. */
static void
queue_unlink(
	struct wb_storage_request **head,
	struct wb_storage_request **tail,
	struct wb_storage_request *request)
{
	/* Patches neighbor pointers and updates head/tail. */
	if (request->prev != NULL)
		request->prev->next = request->next;
	else
		*head = request->next;
	if (request->next != NULL)
		request->next->prev = request->prev;
	else
		*tail = request->prev;
	request->next = NULL;
	request->prev = NULL;
}

/*
 * Finds a waiting write in the same lane and epoch that a new write may replace; the lock is held.
 *
 * Stops at an epoch boundary (a flush barrier), a clear or list of the
 * space, or a remove, a read or a reporting write of the key.
 */
static struct wb_storage_request *
queue_find_merge(
	const struct wb_storage_queue *queue,
	const struct wb_storage_request *request)
{
	struct wb_storage_request *candidate;
	unsigned scanned;
	int is_user;
	int same_key;
	int difference;

	/* Selects the tail of the lane matching request->space. */
	is_user = queue_is_user_space(request->space);
	if (is_user != 0)
		candidate = queue->user_tail;
	else
		candidate = queue->other_tail;

	/* Looks back through the most recent waiting requests in this lane. */
	scanned = 0;
	for (;
	     candidate != NULL && scanned < QUEUE_MERGE_SCAN;
	     candidate = candidate->prev) {
		scanned++;

		/* Never merges across a flush barrier (a different epoch). */
		if (candidate->epoch != request->epoch)
			return NULL;

		/* A flush promises what came before it was done as queued. */
		if (candidate->kind == REQUEST_FLUSH)
			return NULL;

		/* A request in another space cannot see this key. */
		if (candidate->space != request->space)
			continue;

		/* Says whether the request concerns the same key. */
		same_key = 0;
		difference = strcmp(candidate->key, request->key);
		if (difference == 0)
			same_key = 1;

		/* Decides what the request means for the key. */
		switch (candidate->kind) {
		case REQUEST_WRITE:
			/* A write of another key does not matter. */
			if (same_key == 0)
				break;

			/* A write that reports its outcome keeps its bytes and its place. */
			if (candidate->then != NULL)
				return NULL;

			/* An earlier plain write of the key may be replaced. */
			return candidate;
		case REQUEST_REMOVE:
		case REQUEST_READ:
			if (same_key != 0)
				return NULL;
			break;
		case REQUEST_CLEAR:
		case REQUEST_LIST:
		case REQUEST_FLUSH:
			return NULL;
		case REQUEST_SPACE:
			break;
		}
	}

	/* No earlier write may be replaced. */
	return NULL;
}

/* Finds the retry entry for (space, key), or NULL; the lock is held. */
static struct wb_storage_request *
queue_find_retry(
	const struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	struct wb_storage_request *item;
	int difference;

	/* Walks the retry list for an exact (space, key) match. */
	for (item = queue->retry_head; item != NULL; item = item->next) {
		if (item->space != space)
			continue;
		difference = strcmp(item->key, key);
		if (difference == 0)
			return item;
	}

	/* No pending retry exists for this key. */
	return NULL;
}

/* Counts bytes and items in the retry list that request would supersede; the lock is held. */
static void
queue_count_retry_drops(
	const struct wb_storage_queue *queue,
	const struct wb_storage_request *request,
	size_t *bytes_out,
	size_t *items_out)
{
	struct wb_storage_request *item;
	size_t bytes;
	size_t items;

	/* Sums every matching retry entry for a clear, or the single matching key for write/remove. */
	bytes = 0;
	items = 0;
	if (request->kind == REQUEST_CLEAR) {
		for (item = queue->retry_head; item != NULL; item = item->next) {
			if (item->space != request->space)
				continue;
			bytes += item->length;
			items++;
		}
	} else {
		item = queue_find_retry(queue, request->space, request->key);
		if (item != NULL) {
			bytes = item->length;
			items = 1U;
		}
	}
	*bytes_out = bytes;
	*items_out = items;
}

/* Unlinks any retry entry matching (space, key) and returns it as a single-node chain; the lock is held. */
static struct wb_storage_request *
queue_detach_retry_for_key(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	struct wb_storage_request *item;

	/* Looks up the unique retry entry for this (space, key). */
	item = queue_find_retry(queue, space, key);
	if (item == NULL)
		return NULL;

	/* Removes it from the retry list; caller updates counters or accounts for it. */
	queue_unlink(&queue->retry_head, &queue->retry_tail, item);
	return item;
}

/* Unlinks all retry entries in space and returns them as a singly-linked chain; the lock is held. */
static struct wb_storage_request *
queue_detach_retry_for_space(
	struct wb_storage_queue *queue,
	unsigned space)
{
	struct wb_storage_request *item;
	struct wb_storage_request *next;
	struct wb_storage_request *chain;

	/* Moves every retry entry of space onto a detached chain for freeing outside the lock. */
	chain = NULL;
	item = queue->retry_head;
	while (item != NULL) {
		next = item->next;
		if (item->space == space) {
			queue_unlink(&queue->retry_head, &queue->retry_tail, item);
			item->next = chain;
			chain = item;
		}
		item = next;
	}

	/* Returns the detached chain (NULL when none matched). */
	return chain;
}

/* Frees a detached chain of heap requests outside the lock. */
static void
queue_free_chain(
	struct wb_storage_request *chain)
{
	struct wb_storage_request *next;

	/* Walks the singly-linked chain and frees each block. */
	while (chain != NULL) {
		next = chain->next;
		free(chain);
		chain = next;
	}
}

/*
 * Releases the counts of a failed block that leaves the queue (superseded, or
 * tried for the last time); the lock is held.
 */
static void
queue_uncount_retry(
	struct wb_storage_queue *queue,
	const struct wb_storage_request *item)
{
	/* The block leaves both the totals and the failed part of them. */
	queue->pending_bytes -= item->length;
	queue->pending_items--;
	queue->retry_bytes -= item->length;
	queue->retry_items--;
}

/*
 * Takes the next user-space request when its epoch is not behind the other
 * lane's head (so it never crosses a flush barrier); the lock is held.
 */
static struct wb_storage_request *
queue_pop_user(
	struct wb_storage_queue *queue)
{
	struct wb_storage_request *request;

	/* No user-space request waiting. */
	if (queue->user_head == NULL)
		return NULL;

	/* Waits behind an earlier epoch in the other lane (such as a flush barrier). */
	if (queue->other_head != NULL && queue->user_head->epoch > queue->other_head->epoch)
		return NULL;

	/* Succeeded: takes the head of the user lane. */
	request = queue->user_head;
	queue_unlink(&queue->user_head, &queue->user_tail, request);
	return request;
}

/*
 * Pops the first retry item whose retry_at_ns <= now, or reports the earliest
 * deadline in *earliest_ns when none is due yet; the lock is held.
 */
static struct wb_storage_request *
queue_pop_due_retry(
	struct wb_storage_queue *queue,
	uint64_t now,
	uint64_t *earliest_ns)
{
	struct wb_storage_request *item;
	uint64_t earliest;
	int have_earliest;

	/* Walks in failure order, returning the first due item or tracking the earliest deadline. */
	earliest = 0;
	have_earliest = 0;
	for (item = queue->retry_head; item != NULL; item = item->next) {
		if (item->retry_at_ns <= now) {
			queue_unlink(&queue->retry_head, &queue->retry_tail, item);
			return item;
		}
		if (have_earliest == 0 || item->retry_at_ns < earliest) {
			earliest = item->retry_at_ns;
			have_earliest = 1;
		}
	}

	/* Reports the earliest future deadline so the thread knows how long to sleep. */
	*earliest_ns = earliest;
	return NULL;
}

/* Computes milliseconds to sleep until deadline (at least 1 ms when deadline > now). */
static uint32_t
queue_wait_milliseconds(
	uint64_t now,
	uint64_t deadline)
{
	uint64_t diff_ns;
	uint64_t ms;

	/* Already due. */
	if (deadline <= now)
		return 1U;

	/* Rounds up to whole milliseconds and clamps to uint32_t. */
	diff_ns = deadline - now;
	ms = (diff_ns + QUEUE_NS_PER_MS - 1U) / QUEUE_NS_PER_MS;
	if (ms == 0)
		ms = 1U;
	if (ms > (uint64_t)UINT32_MAX)
		ms = (uint64_t)UINT32_MAX;

	/* The sleep duration for wb_cond_wait_for. */
	return (uint32_t)ms;
}

/*
 * Reports whether a waiting write, remove or clear in the user lane already
 * supersedes request with no read or list of that key/space ahead of it;
 * the lock is held.
 */
static int
queue_has_superseding(
	const struct wb_storage_queue *queue,
	const struct wb_storage_request *request)
{
	struct wb_storage_request *item;
	int difference;

	/* Scans the user lane in execution order. */
	for (item = queue->user_head; item != NULL; item = item->next) {
		if (item->space != request->space)
			continue;
		if (item->kind == REQUEST_LIST)
			return 0;
		if (item->kind == REQUEST_CLEAR)
			return 1;
		difference = strcmp(item->key, request->key);
		if (difference != 0)
			continue;
		if (item->kind == REQUEST_READ)
			return 0;
		if (item->kind == REQUEST_WRITE || item->kind == REQUEST_REMOVE)
			return 1;
	}

	/* No waiting request supersedes this failed block. */
	return 0;
}

/* Reports whether a finished request should be retained on the retry list; the lock is held. */
static int
queue_should_retry(
	const struct wb_storage_queue *queue,
	const struct wb_storage_request *request)
{
	int is_user;
	int superseded;

	/* Only failed user-space writes and removes are retried, and none that reports its outcome. */
	if (request->error == 0)
		return 0;
	if (request->then != NULL)
		return 0;
	if (request->error == EINVAL || request->error == EFBIG)
		return 0;
	is_user = queue_is_user_space(request->space);
	if (is_user == 0)
		return 0;
	if (request->kind != REQUEST_WRITE && request->kind != REQUEST_REMOVE)
		return 0;

	/* Drops the failed block if a newer write, remove or clear already supersedes it. */
	superseded = queue_has_superseding(queue, request);
	if (superseded != 0)
		return 0;

	/* Retains the block on the retry list. */
	return 1;
}

/*
 * Finishes a non-waiting request after queue_execute: either parks it on the
 * retry list with exponential backoff or releases its accounting and memory,
 * and then tells its done function, when it has one, outside the lock.
 * Called with the lock held and returns with the lock held.
 */
static void
queue_finish_mutation(
	struct wb_storage_queue *queue,
	struct wb_storage_request *request,
	int is_retry)
{
	void (*then)(void *context, int error);
	void *then_context;
	uint32_t next_delay;
	int error;
	int retry;
	int is_cache;

	/* Records the first error seen by the backend for wb_storage_queue_take_error. */
	if (request->error != 0 && queue->first_error == 0)
		queue->first_error = request->error;

	/* Decides whether to keep the block on the retry list. */
	retry = queue_should_retry(queue, request);
	if (retry != 0) {
		if (is_retry == 0) {
			queue->retry_bytes += request->length;
			queue->retry_items++;
			next_delay = queue->retry_initial_ms;
		} else if (request->retry_delay_ms > queue->retry_max_ms / 2U) {
			next_delay = queue->retry_max_ms;
		} else {
			next_delay = request->retry_delay_ms * 2U;
			if (next_delay < queue->retry_initial_ms)
				next_delay = queue->retry_initial_ms;
			if (next_delay > queue->retry_max_ms)
				next_delay = queue->retry_max_ms;
		}
		request->retry_delay_ms = next_delay;
		request->retry_at_ns = wb_os_monotonic_ns() + (uint64_t)next_delay * QUEUE_NS_PER_MS;
		request->error = 0;
		queue_link_tail(&queue->retry_head, &queue->retry_tail, request);
		return;
	}

	/* Releases the request's byte and item accounting. */
	if (is_retry != 0) {
		queue_uncount_retry(queue, request);
	} else {
		queue->pending_bytes -= request->length;
		queue->pending_items--;
	}

	/* IndexedDB's and the HTTP cache's parts of the totals go with them. */
	if (request->space == BROWSER_STORAGE_INDEXED) {
		queue->indexed_bytes -= request->length;
		queue->indexed_items--;
	}
	is_cache = queue_is_cache_space(request->space);
	if (is_cache != 0) {
		queue->cache_bytes -= request->length;
		queue->cache_items--;
	}

	/* Keeps what the done function is told, as the block goes first. */
	then = request->then;
	then_context = request->then_context;
	error = request->error;

	wb_mutex_unlock(&queue->lock);

	/* Frees the finished block outside the lock, then reports, so done may queue more. */
	free(request);
	if (then != NULL)
		then(then_context, error);

	/* Reacquires the lock for the thread loop. */
	wb_mutex_lock(&queue->lock);
}

/*
 * Tries each remaining retry item once on queue close without waiting, then
 * releases its accounting and memory.  Called outside the lock.
 */
static void
queue_run_final_retries(
	struct wb_storage_queue *queue,
	struct wb_storage_request *chain)
{
	struct wb_storage_request *item;

	/* Runs every pending failed user-space write and remove once in failure order. */
	while (chain != NULL) {
		item = chain;
		chain = item->next;
		item->next = NULL;
		item->prev = NULL;
		item->error = 0;

		/* Attempts the backend call one last time. */
		queue_execute(queue, item);

		/* Updates accounting and first_error under the lock. */
		wb_mutex_lock(&queue->lock);

		queue_uncount_retry(queue, item);
		if (item->error != 0 && queue->first_error == 0)
			queue->first_error = item->error;

		wb_mutex_unlock(&queue->lock);

		/* Frees the block regardless of outcome; close never sleeps. */
		free(item);
	}
}

/*
 * Snapshots all retry items in space under the queue's lock for merging into
 * a list call outside the lock.  Returns 0 or ENOMEM.
 */
static int
queue_snapshot_retries(
	const struct wb_storage_queue *queue,
	unsigned space,
	struct queue_retry_snapshot *snapshot)
{
	struct wb_storage_request *item;
	struct queue_retry_snap_item *items;
	size_t count;
	size_t index;
	size_t key_size;

	/* Initializes an empty snapshot. */
	snapshot->items = NULL;
	snapshot->count = 0;

	/* Counts retry entries belonging to space. */
	count = 0;
	for (item = queue->retry_head; item != NULL; item = item->next) {
		if (item->space == space)
			count++;
	}
	if (count == 0)
		return 0;

	/* Allocates the snapshot array. */
	items = calloc(count, sizeof(*items));
	if (items == NULL)
		return ENOMEM;

	/* Copies each matching retry entry's kind and key. */
	index = 0;
	for (item = queue->retry_head; item != NULL; item = item->next) {
		if (item->space != space)
			continue;
		key_size = strlen(item->key) + 1U;
		items[index].key = malloc(key_size);
		if (items[index].key == NULL) {
			snapshot->items = items;
			snapshot->count = index;
			queue_snapshot_release(snapshot);
			return ENOMEM;
		}
		memcpy(items[index].key, item->key, key_size);
		items[index].kind = item->kind;
		index++;
	}

	/* Succeeded: caller releases snapshot with queue_snapshot_release. */
	snapshot->items = items;
	snapshot->count = count;
	return 0;
}

/* Frees a retry snapshot created by queue_snapshot_retries. */
static void
queue_snapshot_release(
	struct queue_retry_snapshot *snapshot)
{
	size_t index;

	/* Frees each copied key string, then the array. */
	if (snapshot->items == NULL)
		return;
	for (index = 0; index < snapshot->count; index++)
		free(snapshot->items[index].key);
	free(snapshot->items);
	snapshot->items = NULL;
	snapshot->count = 0;
}

/* Reports whether key appears anywhere in snapshot (write or remove). */
static int
queue_snapshot_has_key(
	const struct queue_retry_snapshot *snapshot,
	const char *key)
{
	size_t index;
	int difference;

	/* Linear scan over pending failed entries of this space. */
	for (index = 0; index < snapshot->count; index++) {
		difference = strcmp(snapshot->items[index].key, key);
		if (difference == 0)
			return 1;
	}

	/* Key is not on the retry list. */
	return 0;
}

/*
 * The body of the storage thread: runs prioritized active requests, retries
 * failed user-space mutations when idle, and runs one final retry pass on close.
 */
static void
queue_thread_main(
	void *argument)
{
	struct wb_storage_queue *queue;
	struct wb_storage_request *request;
	struct wb_storage_request *dropped;
	struct wb_storage_request *retry_item;
	struct wb_storage_request *final_retries;
	struct queue_retry_snapshot snapshot;
	uint64_t now;
	uint64_t earliest_ns;
	uint32_t wait_ms;
	int from_user;
	int snap_error;

	/* Takes the queue this thread serves. */
	queue = argument;

	/* Serves requests until the queue is closing and all active work is finished. */
	wb_mutex_lock(&queue->lock);

	for (;;) {
		/* Picks an eligible user-space request first, then closing retries or due retries ahead of other-lane work. */
		now = 0;
		earliest_ns = 0;
		from_user = 0;
		request = queue_pop_user(queue);
		if (request != NULL) {
			from_user = 1;
		} else if (queue->closing != 0 && queue->user_head == NULL && queue->retry_head != NULL) {
			/* Once the user lane is empty during close, tries each pending retry once ahead of remaining cache work. */
			final_retries = queue->retry_head;
			queue->retry_head = NULL;
			queue->retry_tail = NULL;

			wb_mutex_unlock(&queue->lock);

			queue_run_final_retries(queue, final_retries);

			wb_mutex_lock(&queue->lock);
			continue;
		} else {
			/* During normal operation, due retries run ahead of waiting HTTP cache and other-lane requests. */
			if (queue->closing == 0 && queue->retry_head != NULL) {
				now = wb_os_monotonic_ns();
				retry_item = queue_pop_due_retry(queue, now, &earliest_ns);
				if (retry_item != NULL) {
					wb_mutex_unlock(&queue->lock);

					queue_execute(queue, retry_item);

					wb_mutex_lock(&queue->lock);

					queue_finish_mutation(queue, retry_item, 1);
					continue;
				}
			}

			/* Otherwise takes the head of the other lane (cache, other spaces, or a flush barrier). */
			if (queue->other_head != NULL) {
				request = queue->other_head;
				queue_unlink(&queue->other_head, &queue->other_tail, request);
			}
		}

		if (request != NULL) {
			/* Tracks active user-space read/list waiters. */
			if (from_user != 0 && (request->kind == REQUEST_READ || request->kind == REQUEST_LIST))
				queue->user_waiters--;

			/* Drops superseded retry entries when a user write, remove or clear begins. */
			dropped = NULL;
			if (from_user != 0 && queue->retry_head != NULL) {
				if (request->kind == REQUEST_WRITE || request->kind == REQUEST_REMOVE) {
					dropped = queue_detach_retry_for_key(queue, request->space, request->key);
					if (dropped != NULL)
						queue_uncount_retry(queue, dropped);
				} else if (request->kind == REQUEST_CLEAR) {
					dropped = queue_detach_retry_for_space(queue, request->space);
					for (retry_item = dropped; retry_item != NULL; retry_item = retry_item->next)
						queue_uncount_retry(queue, retry_item);
				}
			}

			/* Serves a user-space read straight from the retry list when the key is pending there. */
			if (from_user != 0 && request->kind == REQUEST_READ && queue->retry_head != NULL) {
				retry_item = queue_find_retry(queue, request->space, request->key);
				if (retry_item != NULL) {
					queue_execute_read_retry(request, retry_item);
					request->done = 1;
					wb_cond_broadcast(&queue->done);
					continue;
				}
			}

			/* Serves a user-space list merged with a snapshot of that space's retry entries. */
			if (from_user != 0 && request->kind == REQUEST_LIST) {
				snap_error = queue_snapshot_retries(queue, request->space, &snapshot);

				wb_mutex_unlock(&queue->lock);

				if (snap_error != 0) {
					request->error = snap_error;
					request->count = 0;
				} else {
					queue_execute_list(queue, request, &snapshot);
					queue_snapshot_release(&snapshot);
				}

				wb_mutex_lock(&queue->lock);

				request->done = 1;
				wb_cond_broadcast(&queue->done);
				continue;
			}

			wb_mutex_unlock(&queue->lock);

			/* Frees any detached retry blocks and runs the request outside the lock. */
			queue_free_chain(dropped);
			queue_execute(queue, request);

			/* Publishes the outcome under the lock. */
			wb_mutex_lock(&queue->lock);

			if (request->waiting != 0) {
				request->done = 1;
				wb_cond_broadcast(&queue->done);
				continue;
			}

			/* Records errors, parks retryable failures, or frees finished mutations. */
			queue_finish_mutation(queue, request, 0);
			continue;
		}

		/* When closing with both active lanes and the retry list empty, exits the storage thread. */
		if (queue->closing != 0) {
			wb_mutex_unlock(&queue->lock);
			return;
		}

		/* Sleeps indefinitely when both active lanes and the retry list are empty. */
		if (queue->retry_head == NULL) {
			wb_cond_wait(&queue->work, &queue->lock);
			continue;
		}

		/* Waits until the next retry is due or new work arrives. */
		wait_ms = queue_wait_milliseconds(now, earliest_ns);
		(void)wb_cond_wait_for(&queue->work, &queue->lock, wait_ms);
	}
}

/*
 * Runs one request against the backend and records its outcome in the request.
 */
static void
queue_execute(
	struct wb_storage_queue *queue,
	struct wb_storage_request *request)
{
	const struct browser_storage_calls *calls;

	/* Takes the backend's calls. */
	calls = queue->calls;

	/* Calls the backend member the request asks for. */
	switch (request->kind) {
	case REQUEST_WRITE:
		request->error = calls->write(queue->context, request->space, request->key, request->bytes, request->length);
		break;
	case REQUEST_REMOVE:
		request->error = calls->remove(queue->context, request->space, request->key);
		break;
	case REQUEST_CLEAR:
		request->error = calls->clear(queue->context, request->space);
		break;
	case REQUEST_READ:
		queue_execute_read(queue, request);
		break;
	case REQUEST_LIST:
		queue_execute_list(queue, request, NULL);
		break;
	case REQUEST_SPACE:
		request->error = calls->space(queue->context, &request->free_bytes);
		break;
	case REQUEST_FLUSH:
		request->error = 0;
		break;
	}
}

/*
 * Answers a read from a pending retry entry without touching the backend; the lock is held.
 */
static void
queue_execute_read_retry(
	struct wb_storage_request *request,
	const struct wb_storage_request *retry_entry)
{
	struct wb_buffer *buffer;
	size_t start;
	int error;

	/* A pending remove reports the record as absent. */
	if (retry_entry->kind == REQUEST_REMOVE) {
		request->error = 0;
		request->found = 0;
		return;
	}

	/* Appends the pending write's bytes to the caller's buffer. */
	buffer = request->buffer;
	start = buffer->length;
	error = 0;
	if (retry_entry->length > 0)
		error = wb_buffer_append(buffer, retry_entry->bytes, retry_entry->length);

	/* Rolls back the buffer if the append ran out of memory. */
	if (error != 0) {
		buffer->length = start;
		if (buffer->data != NULL)
			buffer->data[start] = 0;
		request->error = error;
		request->found = 0;
		return;
	}

	/* Succeeded: the caller sees the pending bytes. */
	request->error = 0;
	request->found = 1;
}

/*
 * Runs a read: the record's bytes go to the caller's buffer, which is put back if the read fails.
 */
static void
queue_execute_read(
	struct wb_storage_queue *queue,
	struct wb_storage_request *request)
{
	struct browser_storage_sink sink;
	struct wb_buffer *buffer;
	size_t start;
	int found;
	int error;
	int sink_error;

	/* Takes the buffer the answer goes to and remembers where it started. */
	buffer = request->buffer;
	start = buffer->length;
	found = 0;

	/* Binds a sink to the caller's buffer, which the caller leaves alone while it waits. */
	wb_storage_sink_init(&sink, buffer);

	/* Asks the backend for the record. */
	error = queue->calls->read(queue->context, request->space, request->key, &sink, &found);

	/* A failed append fails the read even when the backend ignored it. */
	sink_error = wb_storage_sink_error(&sink);
	if (error == 0)
		error = sink_error;

	/* Takes back whatever was appended when nothing was found or the read failed. */
	if (error != 0 || found == 0) {
		buffer->length = start;
		if (buffer->data != NULL)
			buffer->data[start] = 0;
		found = 0;
	}

	/* Publishes the answer for the waiting caller. */
	request->error = error;
	request->found = 0;
	if (found != 0)
		request->found = 1;
}

/*
 * Runs a list: the valid keys go to the caller's buffer, merged with any
 * retry snapshot (adding pending writes and omitting pending removes), and
 * the buffer is put back if the list fails.
 */
static void
queue_execute_list(
	struct wb_storage_queue *queue,
	struct wb_storage_request *request,
	const struct queue_retry_snapshot *snapshot)
{
	struct queue_list_state state;
	struct wb_buffer *keys;
	size_t start;
	size_t index;
	int error;

	/* Takes the buffer the keys go to and remembers where it started. */
	keys = request->buffer;
	start = keys->length;

	/* Prepares the state the backend's callback fills. */
	state.keys = keys;
	state.snapshot = snapshot;
	state.count = 0;
	state.error = 0;

	/* Asks the backend for every key of the space. */
	error = queue->calls->list(queue->context, request->space, queue_list_each, &state);

	/* A key that could not be kept fails the list even when the backend ignored the stop. */
	if (error == 0)
		error = state.error;

	/* Appends every pending retry write key (duplicates from the backend were skipped in queue_list_each). */
	if (error == 0 && snapshot != NULL) {
		for (index = 0; index < snapshot->count; index++) {
			if (snapshot->items[index].kind != REQUEST_WRITE)
				continue;
			error = wb_buffer_append(keys, snapshot->items[index].key, strlen(snapshot->items[index].key) + 1U);
			if (error != 0)
				break;
			state.count++;
		}
	}

	/* Takes back the keys already appended when the list failed. */
	if (error != 0) {
		keys->length = start;
		if (keys->data != NULL)
			keys->data[start] = 0;
		state.count = 0;
	}

	/* Publishes the answer for the waiting caller. */
	request->error = error;
	request->count = state.count;
}

/*
 * Receives one key from the backend's list: keeps it when valid and not
 * overridden by a pending retry entry, skips it otherwise.
 */
static int
queue_list_each(
	void *each_context,
	const char *key)
{
	struct queue_list_state *state;
	int valid;
	int overridden;
	int error;

	/* Takes the state of the listing. */
	state = each_context;

	/* Stops as soon as one append failed. */
	if (state->error != 0)
		return state->error;

	/* Skips a key a backend should not have produced. */
	valid = wb_storage_key_valid(key);
	if (valid == 0)
		return 0;

	/* Skips keys overridden by a pending retry remove (excluded) or write (appended once after). */
	if (state->snapshot != NULL) {
		overridden = queue_snapshot_has_key(state->snapshot, key);
		if (overridden != 0)
			return 0;
	}

	/* Appends the key with its NUL. */
	error = wb_buffer_append(state->keys, key, strlen(key) + 1U);
	if (error != 0) {
		state->error = error;
		return error;
	}

	/* Counts the key as listed. */
	state->count++;

	/* Succeeded: asks the backend for the next key. */
	return 0;
}
