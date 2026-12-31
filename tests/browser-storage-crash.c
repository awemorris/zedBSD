/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reusable fault-injecting and crash-simulating storage backend for host
 * tests (tests/browser-storage-crash.h).
 *
 * Records live in a chained hash table keyed by (space, key) under the
 * store's mutex.  For a power cut that keeps a part of the unflushed changes,
 * each of them is also noted with the record before and after it.  Sleeps and condition waits never hold the mutex across
 * real time delays, so the test thread can inspect counters or change fault
 * controls concurrently without data races.
 */

#include "tests/browser-storage-crash.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Number of hash buckets in the in-memory record table. */
#define CRASH_BUCKETS		1024U

/* Maximum number of calls kept in the execution log when logging is enabled. */
#define CRASH_LOG_CAPACITY	8192U

/* The most keys that can have a read fault at once. */
#define CRASH_FAULTS		128U

/*
 * One stored record in a bucket chain of struct wb_crash_store.
 */
struct crash_record {
	struct crash_record *next;
	unsigned space;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned char *bytes;
	size_t length;
};

/*
 * One recorded backend call in execution order.
 */
struct crash_log_item {
	char kind;
	unsigned space;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
};

/*
 * One change not yet flushed: the record before it and after it (absent when
 * not present).  Owned by the store's journal.
 */
struct crash_change {
	unsigned space;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	int before_present;
	unsigned char *before;
	size_t before_length;
	int after_present;
	unsigned char *after;
	size_t after_length;
};

/*
 * One key whose reads go wrong: how (error) and how many reads are left
 * (forever when times_forever).  A slot of an empty key is free.
 */
struct crash_fault {
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	int error;
	size_t times;
	int times_forever;
};

/*
 * State of a reusable fault-injecting storage backend.
 */
struct wb_crash_store {
	pthread_mutex_t lock;
	pthread_cond_t changed;
	struct crash_record *buckets[CRASH_BUCKETS];
	size_t record_count;
	struct crash_log_item *log;
	size_t log_count;
	int log_enabled;
	unsigned delay_us;
	uint64_t space_free;
	int space_error;
	int gated;
	size_t entered_calls;
	int inside;
	int max_inside;
	size_t mutation_attempts;
	size_t mutation_completed;
	size_t fail_start;
	size_t fail_count;
	size_t fail_emitted;
	int fail_at_error;
	unsigned fail_percent;
	uint64_t fail_rng;
	int fail_rate_error;
	int fail_always_error;
	int fail_read_error;
	int fail_writes_error;
	char unread_key[BROWSER_STORAGE_KEY_MAX + 1];
	int unread_error;
	size_t placed_call;
	int placed_error;
	struct crash_fault faults[CRASH_FAULTS];
	int stop_enabled;
	size_t stop_at;
	int stopped;
	int closed;
	int cut_enabled;
	int cut_done;
	unsigned flushed_spaces;
	uint64_t cut_rng;
	struct crash_change *changes;
	size_t change_count;
	size_t change_capacity;
	size_t cut_unflushed;
	uint64_t cut_kept;
};

static int crash_read(void *context, unsigned space, const char *key, struct browser_storage_sink *sink, int *found);
static int crash_write(void *context, unsigned space, const char *key, const void *bytes, size_t length);
static int crash_remove(void *context, unsigned space, const char *key);
static int crash_list(void *context, unsigned space, int (*each)(void *each_context, const char *key), void *each_context);
static int crash_clear(void *context, unsigned space);
static void crash_close(void *context);
static int crash_space(void *context, uint64_t *free_bytes);

/*
 * Constant table of storage callbacks backed by struct wb_crash_store.
 */
static const struct browser_storage_calls crash_store_table = {
	BROWSER_STORAGE_VERSION,
	crash_read,
	crash_write,
	crash_remove,
	crash_list,
	crash_clear,
	crash_close,
	crash_space
};

static unsigned crash_hash(unsigned space, const char *key);
static struct crash_record *crash_find_locked(struct wb_crash_store *store, unsigned space, const char *key, struct crash_record ***prev_out);
static int crash_set_locked(struct wb_crash_store *store, unsigned space, const char *key, int present, const unsigned char *bytes, size_t length);
static int crash_note_locked(struct wb_crash_store *store, unsigned space, const char *key, int present, const unsigned char *bytes, size_t length);
static int crash_apply_change_locked(struct wb_crash_store *store, unsigned space, const char *key, int present, const unsigned char *bytes, size_t length, int unflushed);
static void crash_forget_changes_locked(struct wb_crash_store *store, unsigned space, const char *key);
static int crash_take_fault_locked(struct wb_crash_store *store, const char *key);
static void crash_unread_locked(struct wb_crash_store *store, const char *key);
static void crash_flush_locked(struct wb_crash_store *store, unsigned space);
static void crash_cut_locked(struct wb_crash_store *store);
static void crash_drop_changes_locked(struct wb_crash_store *store);
static void crash_enter(struct wb_crash_store *store, char kind, unsigned space, const char *key, unsigned *delay_out);
static void crash_leave(struct wb_crash_store *store);
static void crash_sleep_us(unsigned delay_us);
static int crash_should_fail_locked(struct wb_crash_store *store, int count_rate, int *stopped_out, int *placed_out);
static uint64_t crash_next_rand(uint64_t *state);
static void crash_deadline_from_ms(unsigned timeout_ms, struct timespec *deadline);

/*
 * Returns the constant browser_storage_calls table for this backend.
 */
const struct browser_storage_calls *
wb_crash_store_calls(void)
{
	/* The shared constant table. */
	return &crash_store_table;
}

/*
 * Creates an empty fault-injecting storage backend.
 */
int
wb_crash_store_create(
	struct wb_crash_store **store)
{
	struct wb_crash_store *created;
	pthread_condattr_t attr;
	int error;

	/* Refuses a missing output slot. */
	if (store == NULL)
		return EINVAL;
	*store = NULL;

	/* Allocates the zeroed store. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Initializes the mutex protecting records and fault controls. */
	error = pthread_mutex_init(&created->lock, NULL);
	if (error != 0) {
		free(created);
		return error;
	}

	/* Initializes the condition variable using the monotonic clock for timed waits. */
	error = pthread_condattr_init(&attr);
	if (error != 0) {
		pthread_mutex_destroy(&created->lock);
		free(created);
		return error;
	}
	(void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	error = pthread_cond_init(&created->changed, &attr);
	pthread_condattr_destroy(&attr);
	if (error != 0) {
		pthread_mutex_destroy(&created->lock);
		free(created);
		return error;
	}

	/* A new store cannot say its free space. */
	created->space_error = ENOTSUP;

	/* Succeeded: the caller owns the store. */
	*store = created;
	return 0;
}

/*
 * Destroys a store and frees every record it holds.
 */
void
wb_crash_store_destroy(
	struct wb_crash_store *store)
{
	struct crash_record *record;
	struct crash_record *next;
	unsigned bucket;

	/* Destroying nothing does nothing. */
	if (store == NULL)
		return;

	/* Frees every record in every bucket. */
	for (bucket = 0; bucket < CRASH_BUCKETS; bucket++) {
		record = store->buckets[bucket];
		while (record != NULL) {
			next = record->next;
			free(record->bytes);
			free(record);
			record = next;
		}
	}

	/* Frees the unflushed changes, the execution log, and the synchronization objects. */
	crash_drop_changes_locked(store);
	free(store->changes);
	free(store->log);
	pthread_cond_destroy(&store->changed);
	pthread_mutex_destroy(&store->lock);
	free(store);
}

/*
 * Clears all delay, gate, failure, and stop controls while preserving stored records.
 */
void
wb_crash_store_reset_controls(
	struct wb_crash_store *store)
{
	/* Updates every control under the lock and wakes any gated waiter. */
	pthread_mutex_lock(&store->lock);

	store->delay_us = 0;
	store->gated = 0;
	store->fail_start = 0;
	store->fail_count = 0;
	store->fail_emitted = 0;
	store->fail_at_error = 0;
	store->fail_percent = 0;
	store->fail_rate_error = 0;
	store->fail_always_error = 0;
	store->fail_read_error = 0;
	store->fail_writes_error = 0;
	store->unread_key[0] = '\0';
	store->unread_error = 0;
	store->placed_call = 0;
	store->placed_error = 0;
	memset(store->faults, 0, sizeof(store->faults));
	store->stop_enabled = 0;
	store->stop_at = 0;
	store->stopped = 0;
	store->cut_enabled = 0;
	store->cut_done = 0;
	crash_drop_changes_locked(store);
	pthread_cond_broadcast(&store->changed);

	pthread_mutex_unlock(&store->lock);
}

/*
 * Sets a delay in microseconds on every mutation call.
 */
void
wb_crash_store_set_delay(
	struct wb_crash_store *store,
	unsigned delay_us)
{
	/* Updates the delay under the lock. */
	pthread_mutex_lock(&store->lock);

	store->delay_us = delay_us;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Sets whether incoming backend calls pause at the gate.
 */
void
wb_crash_store_set_gate(
	struct wb_crash_store *store,
	int gated)
{
	/* Updates the gate and wakes the backend thread when releasing. */
	pthread_mutex_lock(&store->lock);

	store->gated = gated != 0 ? 1 : 0;
	pthread_cond_broadcast(&store->changed);

	pthread_mutex_unlock(&store->lock);
}

/*
 * Waits until at least count backend calls have entered the store.
 */
void
wb_crash_store_wait_entered(
	struct wb_crash_store *store,
	size_t count)
{
	/* Sleeps on the state condition until entered_calls reaches count. */
	pthread_mutex_lock(&store->lock);

	while (store->entered_calls < count)
		pthread_cond_wait(&store->changed, &store->lock);

	pthread_mutex_unlock(&store->lock);
}

/*
 * Waits until at least count mutation calls have completed successfully.
 */
void
wb_crash_store_wait_completed(
	struct wb_crash_store *store,
	size_t count,
	unsigned timeout_ms)
{
	struct timespec deadline;
	int status;

	/* Computes the monotonic deadline before waiting. */
	crash_deadline_from_ms(timeout_ms, &deadline);

	/* Waits until completed mutations reach count or the deadline passes. */
	pthread_mutex_lock(&store->lock);

	status = 0;
	while (store->mutation_completed < count && status != ETIMEDOUT)
		status = pthread_cond_timedwait(&store->changed, &store->lock, &deadline);

	pthread_mutex_unlock(&store->lock);
}

/*
 * Configures a burst of fail_count consecutive mutation failures starting at start_call.
 */
void
wb_crash_store_fail_at(
	struct wb_crash_store *store,
	size_t start_call,
	size_t fail_count,
	int error_code)
{
	/* Records the failure window under the lock. */
	pthread_mutex_lock(&store->lock);

	store->fail_start = start_call;
	store->fail_count = fail_count;
	store->fail_emitted = 0;
	store->fail_at_error = error_code;
	pthread_cond_broadcast(&store->changed);

	pthread_mutex_unlock(&store->lock);
}

/*
 * Waits until the configured fail_at burst has finished failing.
 */
int
wb_crash_store_wait_fail_done(
	struct wb_crash_store *store,
	unsigned timeout_ms)
{
	struct timespec deadline;
	int status;
	int finished;

	/* Computes the monotonic deadline before waiting. */
	crash_deadline_from_ms(timeout_ms, &deadline);

	/* Waits until all scheduled failures have been emitted and a subsequent attempt succeeded, or timeout. */
	pthread_mutex_lock(&store->lock);

	status = 0;
	while (store->fail_count > 0 &&
	       store->fail_emitted < store->fail_count &&
	       status != ETIMEDOUT) {
		status = pthread_cond_timedwait(&store->changed, &store->lock, &deadline);
	}
	finished = 0;
	if (store->fail_count == 0 || store->fail_emitted >= store->fail_count)
		finished = 1;

	pthread_mutex_unlock(&store->lock);

	/* Reports whether the burst finished before the timeout. */
	return finished;
}

/*
 * Configures probabilistic mutation failures at percent (0..100) with a fixed seed.
 */
void
wb_crash_store_fail_rate(
	struct wb_crash_store *store,
	unsigned percent,
	uint64_t seed,
	int error_code)
{
	/* Records the failure percentage and generator seed under the lock. */
	pthread_mutex_lock(&store->lock);

	store->fail_percent = percent;
	store->fail_rng = seed != 0 ? seed : UINT64_C(0x9e3779b97f4a7c15);
	store->fail_rate_error = error_code;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Configures persistent mutation failure with error_code (0 disables).
 */
void
wb_crash_store_fail_always(
	struct wb_crash_store *store,
	int error_code)
{
	/* Records the persistent mutation error under the lock. */
	pthread_mutex_lock(&store->lock);

	store->fail_always_error = error_code;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Configures persistent read failure with error_code (0 disables).
 */
void
wb_crash_store_fail_reads(
	struct wb_crash_store *store,
	int error_code)
{
	/* Records the persistent read error under the lock. */
	pthread_mutex_lock(&store->lock);

	store->fail_read_error = error_code;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Configures the mutation attempt that is placed yet reported as failed.
 */
void
wb_crash_store_fail_placed(
	struct wb_crash_store *store,
	size_t call,
	int error_code)
{
	/* Records the attempt and its error under the lock. */
	pthread_mutex_lock(&store->lock);

	store->placed_call = call;
	store->placed_error = error_code;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Fails every write and no remove.
 */
void
wb_crash_store_fail_writes(
	struct wb_crash_store *store,
	int error_code)
{
	/* Read by the backend thread under the same lock. */
	pthread_mutex_lock(&store->lock);

	store->fail_writes_error = error_code;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Makes a key unreadable from the moment a change of it is reported failed.
 */
void
wb_crash_store_unread_after_failure(
	struct wb_crash_store *store,
	const char *key,
	int error_code)
{
	/* Read by the backend thread under the same lock. */
	pthread_mutex_lock(&store->lock);

	store->unread_key[0] = '\0';
	store->unread_error = 0;
	if (key != NULL && strlen(key) <= BROWSER_STORAGE_KEY_MAX) {
		strcpy(store->unread_key, key);
		store->unread_error = error_code;
	}

	pthread_mutex_unlock(&store->lock);
}

/*
 * Gives the reads of a key a fault.
 */
int
wb_crash_store_read_fault(
	struct wb_crash_store *store,
	const char *key,
	int error_code,
	size_t times)
{
	struct crash_fault *fault;
	struct crash_fault *slot;
	size_t key_length;
	unsigned index;
	int difference;

	/* Refuses a fault without a key or an error. */
	if (key == NULL)
		return EINVAL;
	if (error_code == 0)
		return EINVAL;
	key_length = strlen(key);
	if (key_length == 0 || key_length > BROWSER_STORAGE_KEY_MAX)
		return EINVAL;

	/* Finds the slot of the key, or else the first free one. */
	pthread_mutex_lock(&store->lock);

	slot = NULL;
	for (index = 0; index < CRASH_FAULTS; index++) {
		fault = &store->faults[index];
		if (fault->key[0] == '\0') {
			if (slot == NULL)
				slot = fault;
			continue;
		}
		difference = strcmp(fault->key, key);
		if (difference == 0) {
			slot = fault;
			break;
		}
	}
	if (slot == NULL) {
		pthread_mutex_unlock(&store->lock);
		return ENOSPC;
	}

	/* Fills the slot. */
	memcpy(slot->key, key, key_length + 1U);
	slot->error = error_code;
	slot->times = times;
	slot->times_forever = 0;
	if (times == 0)
		slot->times_forever = 1;

	pthread_mutex_unlock(&store->lock);

	/* Succeeded: the fault is set. */
	return 0;
}

/*
 * Sets what the store answers about its free space.
 */
void
wb_crash_store_set_space(
	struct wb_crash_store *store,
	uint64_t free_bytes,
	int error)
{
	/* Read by the backend thread under the same lock. */
	pthread_mutex_lock(&store->lock);

	store->space_free = free_bytes;
	store->space_error = error;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Forgets every read fault.
 */
void
wb_crash_store_read_faults_clear(
	struct wb_crash_store *store)
{
	/* Frees every slot under the lock. */
	pthread_mutex_lock(&store->lock);

	memset(store->faults, 0, sizeof(store->faults));

	pthread_mutex_unlock(&store->lock);
}

/*
 * Puts a record directly, as a flushed one.
 */
int
wb_crash_store_put(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	int error;

	/* Refuses a record without a key or its bytes. */
	if (key == NULL)
		return EINVAL;
	if (bytes == NULL && length > 0)
		return EINVAL;

	/* Stores it and forgets what was noted of the key. */
	pthread_mutex_lock(&store->lock);

	crash_forget_changes_locked(store, space, key);
	error = crash_set_locked(store, space, key, 1, bytes, length);

	pthread_mutex_unlock(&store->lock);

	/* Reports why it could not be stored. */
	if (error != 0)
		return error;

	/* Succeeded: the record is stored. */
	return 0;
}

/*
 * Takes a record out directly.
 */
void
wb_crash_store_take(
	struct wb_crash_store *store,
	unsigned space,
	const char *key)
{
	/* Removes it and forgets what was noted of the key. */
	pthread_mutex_lock(&store->lock);

	crash_forget_changes_locked(store, space, key);
	(void)crash_set_locked(store, space, key, 0, NULL, 0);

	pthread_mutex_unlock(&store->lock);
}

/*
 * Configures abrupt power loss at the stop_call-th mutation attempt.
 */
void
wb_crash_store_stop_at(
	struct wb_crash_store *store,
	size_t stop_call)
{
	/* Records the power-loss threshold under the lock. */
	pthread_mutex_lock(&store->lock);

	store->stop_enabled = 1;
	store->stop_at = stop_call;
	store->stopped = 0;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Makes the power cut keep a part of the unflushed changes, chosen by seed.
 */
void
wb_crash_store_cut_any(
	struct wb_crash_store *store,
	unsigned flushed_spaces,
	uint64_t seed)
{
	/* Starts noting changes; what is stored now counts as flushed. */
	pthread_mutex_lock(&store->lock);

	crash_drop_changes_locked(store);
	store->cut_enabled = 1;
	store->cut_done = 0;
	store->flushed_spaces = flushed_spaces;
	store->cut_rng = seed != 0 ? seed : UINT64_C(0x9e3779b97f4a7c15);
	store->cut_unflushed = 0;
	store->cut_kept = 0;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Cuts the power now, unless it was cut at the stop point already.
 */
void
wb_crash_store_cut_now(
	struct wb_crash_store *store)
{
	/* Applies the cut once, and ignores every later mutation. */
	pthread_mutex_lock(&store->lock);

	if (store->cut_enabled != 0 && store->cut_done == 0)
		crash_cut_locked(store);
	store->stop_enabled = 1;
	store->stop_at = 0;
	store->stopped = 1;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Reports what the power cut had unflushed and what it kept.
 */
void
wb_crash_store_cut_result(
	struct wb_crash_store *store,
	size_t *unflushed,
	uint64_t *kept)
{
	/* Reads both under the lock. */
	pthread_mutex_lock(&store->lock);

	*unflushed = store->cut_unflushed;
	*kept = store->cut_kept;

	pthread_mutex_unlock(&store->lock);
}

/*
 * Reports whether the store has already hit its configured stop point.
 */
int
wb_crash_store_stopped(
	struct wb_crash_store *store)
{
	int stopped;

	/* Reads the stopped flag under the lock. */
	pthread_mutex_lock(&store->lock);

	stopped = store->stopped;

	pthread_mutex_unlock(&store->lock);

	/* Reports whether mutations are now ignored due to power loss. */
	return stopped;
}

/*
 * Enables or disables recording of backend calls in execution order.
 */
void
wb_crash_store_enable_log(
	struct wb_crash_store *store,
	int enabled)
{
	struct crash_log_item *allocated;

	/* Allocates the log buffer outside the lock when first needed. */
	allocated = NULL;
	if (enabled != 0) {
		allocated = calloc(CRASH_LOG_CAPACITY, sizeof(*allocated));
		if (allocated == NULL)
			return;
	}

	/* Installs or disables the log under the lock. */
	pthread_mutex_lock(&store->lock);

	if (enabled != 0) {
		if (store->log == NULL) {
			store->log = allocated;
			allocated = NULL;
		}
		store->log_count = 0;
		store->log_enabled = 1;
	} else {
		store->log_enabled = 0;
	}

	pthread_mutex_unlock(&store->lock);

	/* Releases any spare buffer if one was already present. */
	free(allocated);
}

/*
 * Reports the number of calls recorded in the execution log.
 */
size_t
wb_crash_store_log_count(
	struct wb_crash_store *store)
{
	size_t count;

	/* Reads the count under the lock. */
	pthread_mutex_lock(&store->lock);

	count = store->log_count;

	pthread_mutex_unlock(&store->lock);

	/* Reports how many log entries were captured. */
	return count;
}

/*
 * Copies one entry of the execution log.
 */
int
wb_crash_store_log_entry(
	struct wb_crash_store *store,
	size_t index,
	char *kind,
	unsigned *space,
	char *key,
	size_t key_size)
{
	size_t key_length;

	/* Reads the entry under the lock when index is within bounds. */
	pthread_mutex_lock(&store->lock);

	if (store->log == NULL || index >= store->log_count) {
		pthread_mutex_unlock(&store->lock);
		return 0;
	}
	if (kind != NULL)
		*kind = store->log[index].kind;
	if (space != NULL)
		*space = store->log[index].space;
	if (key != NULL && key_size > 0) {
		key_length = strlen(store->log[index].key);
		if (key_length >= key_size)
			key_length = key_size - 1U;
		memcpy(key, store->log[index].key, key_length);
		key[key_length] = '\0';
	}

	pthread_mutex_unlock(&store->lock);

	/* Succeeded: the caller received the log entry. */
	return 1;
}

/*
 * Reports total mutation attempts seen by the backend.
 */
size_t
wb_crash_store_attempts(
	struct wb_crash_store *store)
{
	size_t attempts;

	/* Reads the counter under the lock. */
	pthread_mutex_lock(&store->lock);

	attempts = store->mutation_attempts;

	pthread_mutex_unlock(&store->lock);

	/* Reports total mutation attempts. */
	return attempts;
}

/*
 * Reports how many mutation calls succeeded and updated the store.
 */
size_t
wb_crash_store_completed(
	struct wb_crash_store *store)
{
	size_t completed;

	/* Reads the counter under the lock. */
	pthread_mutex_lock(&store->lock);

	completed = store->mutation_completed;

	pthread_mutex_unlock(&store->lock);

	/* Reports completed mutations. */
	return completed;
}

/*
 * Reports how many records exist in space (or all spaces when space is 0).
 */
size_t
wb_crash_store_record_count(
	struct wb_crash_store *store,
	unsigned space)
{
	struct crash_record *record;
	size_t count;
	unsigned bucket;

	/* Counts matching records under the lock. */
	pthread_mutex_lock(&store->lock);

	if (space == 0) {
		count = store->record_count;
	} else {
		count = 0;
		for (bucket = 0; bucket < CRASH_BUCKETS; bucket++) {
			for (record = store->buckets[bucket]; record != NULL; record = record->next) {
				if (record->space == space)
					count++;
			}
		}
	}

	pthread_mutex_unlock(&store->lock);

	/* Reports the number of matching records. */
	return count;
}

/*
 * Reads a copy of one stored record for test inspection.
 */
int
wb_crash_store_get(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	unsigned char **bytes,
	size_t *length,
	int *found)
{
	struct crash_record *record;
	unsigned char *copy;

	/* Initializes outputs to absent. */
	if (bytes != NULL)
		*bytes = NULL;
	if (length != NULL)
		*length = 0;
	if (found != NULL)
		*found = 0;

	/* Looks up the record under the lock and copies its payload. */
	pthread_mutex_lock(&store->lock);

	record = crash_find_locked(store, space, key, NULL);
	if (record == NULL) {
		pthread_mutex_unlock(&store->lock);
		return 0;
	}
	copy = NULL;
	if (bytes != NULL) {
		copy = malloc(record->length + 1U);
		if (copy == NULL) {
			pthread_mutex_unlock(&store->lock);
			return ENOMEM;
		}
		if (record->length > 0)
			memcpy(copy, record->bytes, record->length);
		copy[record->length] = 0;
		*bytes = copy;
	}
	if (length != NULL)
		*length = record->length;
	if (found != NULL)
		*found = 1;

	pthread_mutex_unlock(&store->lock);

	/* Succeeded: the caller holds a copy of the record. */
	return 0;
}

/*
 * Calls callback for every stored record in space (or all spaces when space is 0).
 */
int
wb_crash_store_foreach(
	struct wb_crash_store *store,
	unsigned space,
	int (*callback)(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length),
	void *context)
{
	struct crash_record *record;
	unsigned bucket;
	int status;

	/* Walks every bucket under the lock; callers use this after the queue stops or on an idle store. */
	pthread_mutex_lock(&store->lock);

	status = 0;
	for (bucket = 0; bucket < CRASH_BUCKETS && status == 0; bucket++) {
		for (record = store->buckets[bucket]; record != NULL && status == 0; record = record->next) {
			if (space != 0 && record->space != space)
				continue;
			status = callback(context, record->space, record->key, record->bytes, record->length);
		}
	}

	pthread_mutex_unlock(&store->lock);

	/* Reports the callback's stop status, or 0 when all records were visited. */
	return status;
}

/*
 * Compares two stores for identical keys and byte contents in space (or all spaces when space is 0).
 */
int
wb_crash_store_equal(
	struct wb_crash_store *left,
	struct wb_crash_store *right,
	unsigned space)
{
	struct crash_record *record;
	struct crash_record *other;
	size_t left_count;
	size_t right_count;
	unsigned bucket;
	int different;

	/* Quickly rejects stores with different record counts in the requested space. */
	left_count = wb_crash_store_record_count(left, space);
	right_count = wb_crash_store_record_count(right, space);
	if (left_count != right_count)
		return 0;

	/* Checks that every record in left exists in right with identical length and bytes. */
	for (bucket = 0; bucket < CRASH_BUCKETS; bucket++) {
		for (record = left->buckets[bucket]; record != NULL; record = record->next) {
			if (space != 0 && record->space != space)
				continue;
			other = crash_find_locked(right, record->space, record->key, NULL);
			if (other == NULL)
				return 0;
			if (other->length != record->length)
				return 0;
			if (record->length > 0) {
				different = memcmp(record->bytes, other->bytes, record->length);
				if (different != 0)
					return 0;
			}
		}
	}

	/* Succeeded: both stores match exactly. */
	return 1;
}

/*
 * Reports how many times the backend's close callback was invoked.
 */
int
wb_crash_store_closed(
	struct wb_crash_store *store)
{
	int closed;

	/* Reads the close counter under the lock. */
	pthread_mutex_lock(&store->lock);

	closed = store->closed;

	pthread_mutex_unlock(&store->lock);

	/* Reports the close count. */
	return closed;
}

/*
 * Reports the maximum concurrency observed inside backend callbacks.
 */
int
wb_crash_store_max_inside(
	struct wb_crash_store *store)
{
	int max_inside;

	/* Reads the maximum concurrency counter under the lock. */
	pthread_mutex_lock(&store->lock);

	max_inside = store->max_inside;

	pthread_mutex_unlock(&store->lock);

	/* Reports the peak simultaneous backend call count. */
	return max_inside;
}

/* Computes a bucket index for (space, key) using 32-bit FNV-1a. */
static unsigned
crash_hash(
	unsigned space,
	const char *key)
{
	uint32_t hash;
	const unsigned char *cursor;

	/* Mixes the space number, then each byte of the key. */
	hash = UINT32_C(2166136261) ^ (uint32_t)space;
	hash *= UINT32_C(16777619);
	for (cursor = (const unsigned char *)key; *cursor != '\0'; cursor++) {
		hash ^= (uint32_t)*cursor;
		hash *= UINT32_C(16777619);
	}

	/* Maps the hash into the bucket table. */
	return (unsigned)(hash & (CRASH_BUCKETS - 1U));
}

/* Finds a record in a bucket chain; the lock is held. */
static struct crash_record *
crash_find_locked(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	struct crash_record ***prev_out)
{
	struct crash_record **link;
	struct crash_record *record;
	unsigned bucket;
	int difference;

	/* Walks the bucket chain for an exact (space, key) match. */
	bucket = crash_hash(space, key);
	for (link = &store->buckets[bucket]; *link != NULL; link = &(*link)->next) {
		record = *link;
		if (record->space != space)
			continue;
		difference = strcmp(record->key, key);
		if (difference == 0) {
			if (prev_out != NULL)
				*prev_out = link;
			return record;
		}
	}

	/* No matching record exists. */
	return NULL;
}

/* Sets a record to these bytes, or removes it when not present; the lock is held. */
static int
crash_set_locked(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	int present,
	const unsigned char *bytes,
	size_t length)
{
	struct crash_record *record;
	struct crash_record **prev;
	unsigned char *copy;
	unsigned bucket;

	/* Removes the record when the new state is absence. */
	prev = NULL;
	record = crash_find_locked(store, space, key, &prev);
	if (present == 0) {
		if (record != NULL) {
			*prev = record->next;
			store->record_count--;
			free(record->bytes);
			free(record);
		}
		return 0;
	}

	/* Copies the payload before touching the table. */
	copy = NULL;
	if (length > 0) {
		copy = malloc(length);
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, bytes, length);
	}

	/* Replaces an existing record's payload. */
	if (record != NULL) {
		free(record->bytes);
		record->bytes = copy;
		record->length = length;
		return 0;
	}

	/* Adds a new record at the head of its bucket. */
	record = calloc(1, sizeof(*record));
	if (record == NULL) {
		free(copy);
		return ENOMEM;
	}
	record->space = space;
	strcpy(record->key, key);
	record->bytes = copy;
	record->length = length;
	bucket = crash_hash(space, key);
	record->next = store->buckets[bucket];
	store->buckets[bucket] = record;
	store->record_count++;

	/* Succeeded: the record is stored. */
	return 0;
}

/* Notes an unflushed change with the record before and after it; the lock is held. */
static int
crash_note_locked(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	int present,
	const unsigned char *bytes,
	size_t length)
{
	struct crash_change *changes;
	struct crash_change *change;
	struct crash_record *record;
	size_t capacity;

	/* Grows the journal. */
	if (store->change_count == store->change_capacity) {
		capacity = store->change_capacity == 0 ? 16U : store->change_capacity * 2U;
		changes = realloc(store->changes, capacity * sizeof(*changes));
		if (changes == NULL)
			return ENOMEM;
		store->changes = changes;
		store->change_capacity = capacity;
	}

	/* Copies the record as it is now and as the change makes it. */
	change = &store->changes[store->change_count];
	memset(change, 0, sizeof(*change));
	change->space = space;
	strcpy(change->key, key);
	record = crash_find_locked(store, space, key, NULL);
	if (record != NULL) {
		change->before_present = 1;
		change->before_length = record->length;
		change->before = malloc(record->length + 1U);
		if (change->before == NULL)
			return ENOMEM;
		if (record->length > 0)
			memcpy(change->before, record->bytes, record->length);
	}
	change->after_present = present;
	if (present != 0) {
		change->after_length = length;
		change->after = malloc(length + 1U);
		if (change->after == NULL) {
			free(change->before);
			return ENOMEM;
		}
		if (length > 0)
			memcpy(change->after, bytes, length);
	}
	store->change_count++;

	/* Succeeded: the change is noted. */
	return 0;
}

/*
 * Applies a change: noted as unflushed, or flushed with all of its space; with
 * unflushed, noted even where a write would flush.
 */
static int
crash_apply_change_locked(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	int present,
	const unsigned char *bytes,
	size_t length,
	int unflushed)
{
	int flushes;
	int error;

	/* A write to a flushed space covers itself and the space's earlier changes. */
	flushes = 0;
	if (present != 0 && space < 32U && (store->flushed_spaces & (1U << space)) != 0)
		flushes = 1;
	if (unflushed != 0)
		flushes = 0;

	/* Notes a change the power cut may still lose. */
	if (store->cut_enabled != 0 && store->cut_done == 0 && flushes == 0) {
		error = crash_note_locked(store, space, key, present, bytes, length);
		if (error != 0)
			return error;
	}

	/* Changes the record, then forgets what the flush made durable. */
	error = crash_set_locked(store, space, key, present, bytes, length);
	if (error != 0)
		return error;
	if (flushes != 0)
		crash_flush_locked(store, space);

	/* Succeeded: the change is applied. */
	return 0;
}

/* Drops the noted changes of a space; they are durable now. */
static void
crash_flush_locked(
	struct wb_crash_store *store,
	unsigned space)
{
	size_t index;
	size_t kept;

	/* Keeps the other spaces' changes in their order. */
	kept = 0;
	for (index = 0; index < store->change_count; index++) {
		if (store->changes[index].space == space) {
			free(store->changes[index].before);
			free(store->changes[index].after);
			continue;
		}
		store->changes[kept++] = store->changes[index];
	}
	store->change_count = kept;
}

/* Forgets the noted changes of one record; the lock is held. */
static void
crash_forget_changes_locked(
	struct wb_crash_store *store,
	unsigned space,
	const char *key)
{
	size_t index;
	size_t kept;
	int difference;

	/* Keeps every other change in its order. */
	kept = 0;
	for (index = 0; index < store->change_count; index++) {
		difference = strcmp(store->changes[index].key, key);
		if (store->changes[index].space == space && difference == 0) {
			free(store->changes[index].before);
			free(store->changes[index].after);
			continue;
		}
		store->changes[kept++] = store->changes[index];
	}
	store->change_count = kept;
}

/* Gives the error the next read of key meets, 0 for none, and counts it; the lock is held. */
static int
crash_take_fault_locked(
	struct wb_crash_store *store,
	const char *key)
{
	struct crash_fault *fault;
	unsigned index;
	int difference;
	int error;

	/* Finds the fault of the key. */
	for (index = 0; index < CRASH_FAULTS; index++) {
		fault = &store->faults[index];
		if (fault->key[0] == '\0')
			continue;
		difference = strcmp(fault->key, key);
		if (difference != 0)
			continue;

		/* A fault of a number of reads is used up by them. */
		error = fault->error;
		if (fault->times_forever == 0) {
			fault->times--;
			if (fault->times == 0)
				fault->key[0] = '\0';
		}
		return error;
	}

	/* The key has no fault. */
	return 0;
}

/* Gives the reads of the key that goes unreadable after a failed change their fault; the lock is held. */
static void
crash_unread_locked(
	struct wb_crash_store *store,
	const char *key)
{
	struct crash_fault *fault;
	unsigned index;
	int difference;

	/* Only the key set, once. */
	if (store->unread_error == 0)
		return;
	difference = strcmp(store->unread_key, key);
	if (difference != 0)
		return;

	/* The first free slot takes it for good. */
	for (index = 0; index < CRASH_FAULTS; index++) {
		fault = &store->faults[index];
		if (fault->key[0] != '\0')
			continue;
		strcpy(fault->key, store->unread_key);
		fault->error = store->unread_error;
		fault->times = 0;
		fault->times_forever = 1;
		break;
	}
	store->unread_error = 0;
}

/* Cuts the power: each unflushed change is kept or lost as a whole. */
static void
crash_cut_locked(
	struct wb_crash_store *store)
{
	struct crash_change *change;
	uint64_t sample;
	size_t index;
	int kept;

	/* Takes every change back, newest first, to what was durable. */
	for (index = store->change_count; index > 0; index--) {
		change = &store->changes[index - 1U];
		(void)crash_set_locked(store, change->space, change->key, change->before_present, change->before, change->before_length);
	}

	/* Applies again, in order, the ones the seed keeps. */
	store->cut_kept = 0;
	for (index = 0; index < store->change_count; index++) {
		change = &store->changes[index];
		sample = crash_next_rand(&store->cut_rng);
		kept = (sample >> 63) != 0;
		if (kept == 0)
			continue;
		if (index < 64U)
			store->cut_kept |= UINT64_C(1) << index;

		/* Applying in order leaves each record at its last kept change. */
		(void)crash_set_locked(store, change->space, change->key, change->after_present, change->after, change->after_length);
	}

	/* The journal is used up; later mutations are ignored by the stop. */
	store->cut_unflushed = store->change_count;
	store->cut_done = 1;
	crash_drop_changes_locked(store);
}

/* Frees the noted changes. */
static void
crash_drop_changes_locked(
	struct wb_crash_store *store)
{
	size_t index;

	/* Each change owns its two copies. */
	for (index = 0; index < store->change_count; index++) {
		free(store->changes[index].before);
		free(store->changes[index].after);
	}
	store->change_count = 0;
}

/* Marks entry into a backend call, logs it, waits on any gate, and samples delay_us. */
static void
crash_enter(
	struct wb_crash_store *store,
	char kind,
	unsigned space,
	const char *key,
	unsigned *delay_out)
{
	size_t key_length;

	/* Records call entry and waits while the gate is closed. */
	pthread_mutex_lock(&store->lock);

	store->inside++;
	if (store->inside > store->max_inside)
		store->max_inside = store->inside;
	store->entered_calls++;
	if (store->log_enabled != 0 && store->log != NULL && store->log_count < CRASH_LOG_CAPACITY) {
		store->log[store->log_count].kind = kind;
		store->log[store->log_count].space = space;
		key_length = key != NULL ? strlen(key) : 0U;
		if (key_length > BROWSER_STORAGE_KEY_MAX)
			key_length = BROWSER_STORAGE_KEY_MAX;
		if (key_length > 0)
			memcpy(store->log[store->log_count].key, key, key_length);
		store->log[store->log_count].key[key_length] = '\0';
		store->log_count++;
	}
	pthread_cond_broadcast(&store->changed);
	while (store->gated != 0)
		pthread_cond_wait(&store->changed, &store->lock);
	if (delay_out != NULL)
		*delay_out = store->delay_us;

	pthread_mutex_unlock(&store->lock);
}

/* Marks exit from a backend call. */
static void
crash_leave(
	struct wb_crash_store *store)
{
	/* Decrements the active-call counter under the lock. */
	pthread_mutex_lock(&store->lock);

	store->inside--;

	pthread_mutex_unlock(&store->lock);
}

/* Sleeps for delay_us microseconds outside any lock. */
static void
crash_sleep_us(
	unsigned delay_us)
{
	struct timespec duration;

	/* Skips sleeping when no delay is configured. */
	if (delay_us == 0)
		return;

	/* Converts microseconds to seconds and nanoseconds. */
	duration.tv_sec = (time_t)(delay_us / 1000000U);
	duration.tv_nsec = (long)((delay_us % 1000000U) * 1000U);
	(void)nanosleep(&duration, NULL);
}

/* Advances a deterministic 64-bit xorshift generator. */
static uint64_t
crash_next_rand(
	uint64_t *state)
{
	uint64_t value;

	/* Xorshift64* mixing step. */
	value = *state;
	value ^= value >> 12;
	value ^= value << 25;
	value ^= value >> 27;
	*state = value;
	return value * UINT64_C(2685821657736338717);
}

/* Computes a CLOCK_MONOTONIC deadline timeout_ms milliseconds from now. */
static void
crash_deadline_from_ms(
	unsigned timeout_ms,
	struct timespec *deadline)
{
	long extra_ns;

	/* Samples the current monotonic clock and adds the timeout. */
	(void)clock_gettime(CLOCK_MONOTONIC, deadline);
	deadline->tv_sec += (time_t)(timeout_ms / 1000U);
	extra_ns = (long)((timeout_ms % 1000U) * 1000000U);
	deadline->tv_nsec += extra_ns;
	if (deadline->tv_nsec >= 1000000000L) {
		deadline->tv_sec++;
		deadline->tv_nsec -= 1000000000L;
	}
}

/*
 * Decides whether a mutation attempt stops (power loss) or fails; the lock is held.
 * Increments mutation_attempts and notifies waiters.
 */
static int
crash_should_fail_locked(
	struct wb_crash_store *store,
	int count_rate,
	int *stopped_out,
	int *placed_out)
{
	size_t attempt;
	uint64_t sample;

	/* Assigns the 0-based attempt index. */
	*stopped_out = 0;
	*placed_out = 0;
	attempt = store->mutation_attempts;
	store->mutation_attempts++;

	/* Simulates abrupt power loss once stop_at is reached: nothing persists afterwards. */
	if (store->stop_enabled != 0 && attempt >= store->stop_at) {
		store->stopped = 1;
		*stopped_out = 1;
		pthread_cond_broadcast(&store->changed);
		return 0;
	}

	/* Applies the change that is placed and still reported as failed. */
	if (store->placed_error != 0 && attempt == store->placed_call) {
		*placed_out = 1;
		pthread_cond_broadcast(&store->changed);
		return store->placed_error;
	}

	/* Applies persistent mutation failure when enabled. */
	if (store->fail_always_error != 0) {
		pthread_cond_broadcast(&store->changed);
		return store->fail_always_error;
	}

	/* Applies the scheduled fail_at burst window when enabled. */
	if (store->fail_count > 0 &&
	    attempt >= store->fail_start &&
	    store->fail_emitted < store->fail_count) {
		store->fail_emitted++;
		pthread_cond_broadcast(&store->changed);
		return store->fail_at_error;
	}

	/* Applies probabilistic failure when enabled for write and remove calls. */
	if (count_rate != 0 && store->fail_percent > 0) {
		sample = crash_next_rand(&store->fail_rng) % 100U;
		if (sample < store->fail_percent) {
			pthread_cond_broadcast(&store->changed);
			return store->fail_rate_error;
		}
	}

	/* Succeeded: this mutation proceeds. */
	return 0;
}

/* Reads a record into the engine's sink (struct browser_storage_calls). */
static int
crash_read(
	void *context,
	unsigned space,
	const char *key,
	struct browser_storage_sink *sink,
	int *found)
{
	struct wb_crash_store *store;
	struct crash_record *record;
	unsigned char *copy;
	size_t length;
	int read_error;
	int present;
	int fault_error;
	int damaged;
	int absent;
	int error;

	/* Marks entry and waits at any gate. */
	store = context;
	*found = 0;
	crash_enter(store, 'R', space, key, NULL);

	/* Snapshots the record under the lock so sink append runs outside the lock. */
	pthread_mutex_lock(&store->lock);

	read_error = store->fail_read_error;
	damaged = 0;
	absent = 0;
	if (read_error == 0) {
		fault_error = crash_take_fault_locked(store, key);
		if (fault_error == ENOENT)
			absent = 1;
		else if (fault_error == EINVAL)
			damaged = 1;
		else
			read_error = fault_error;
	}
	copy = NULL;
	length = 0;
	present = 0;
	if (read_error == 0 && absent == 0) {
		record = crash_find_locked(store, space, key, NULL);
		if (record != NULL) {
			present = 1;
			length = record->length;
			if (length > 0) {
				copy = malloc(length);
				if (copy == NULL)
					read_error = ENOMEM;
				else
					memcpy(copy, record->bytes, length);
			}
		}
	}
	if (damaged != 0 && copy != NULL)
		copy[length - 1U] ^= 1;

	pthread_mutex_unlock(&store->lock);

	/* Delivers the bytes to the sink outside the lock. */
	error = read_error;
	if (error == 0 && present != 0) {
		if (length > 0)
			error = browser_storage_sink_append(sink, copy, length);
		if (error == 0)
			*found = 1;
	}
	free(copy);
	crash_leave(store);

	/* Reports a failed read. */
	if (error != 0)
		return error;

	/* Succeeded: found tells whether the record existed. */
	return 0;
}

/* Writes or replaces a record (struct browser_storage_calls). */
static int
crash_write(
	void *context,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	struct wb_crash_store *store;
	unsigned char *copy;
	unsigned delay_us;
	int stopped;
	int placed;
	int error;

	/* Marks entry and sleeps if a slow backend is simulated. */
	store = context;
	delay_us = 0;
	crash_enter(store, 'W', space, key, &delay_us);
	crash_sleep_us(delay_us);

	/* Allocates the payload copy outside the lock. */
	copy = NULL;
	if (length > 0) {
		copy = malloc(length);
		if (copy == NULL) {
			crash_leave(store);
			return ENOMEM;
		}
		memcpy(copy, bytes, length);
	}

	/* Checks fault/crash injection and applies the write under the lock. */
	pthread_mutex_lock(&store->lock);

	error = crash_should_fail_locked(store, 1, &stopped, &placed);
	if (error == 0 && stopped == 0 && store->fail_writes_error != 0)
		error = store->fail_writes_error;
	if (error != 0)
		crash_unread_locked(store, key);
	if (stopped != 0 && store->cut_enabled != 0 && store->cut_done == 0) {
		/* The change in flight may or may not reach the disk. */
		error = crash_note_locked(store, space, key, 1, copy, length);
		if (error == 0)
			crash_cut_locked(store);
	}
	if (placed != 0) {
		(void)crash_apply_change_locked(store, space, key, 1, copy, length, 1);
		pthread_cond_broadcast(&store->changed);
	}
	if (error != 0 || stopped != 0) {
		pthread_mutex_unlock(&store->lock);
		free(copy);
		crash_leave(store);
		return error;
	}

	error = crash_apply_change_locked(store, space, key, 1, copy, length, 0);
	if (error != 0) {
		pthread_mutex_unlock(&store->lock);
		free(copy);
		crash_leave(store);
		return error;
	}
	store->mutation_completed++;
	pthread_cond_broadcast(&store->changed);

	pthread_mutex_unlock(&store->lock);
	free(copy);
	crash_leave(store);

	/* Succeeded: the record is stored. */
	return 0;
}

/* Removes a record (struct browser_storage_calls). */
static int
crash_remove(
	void *context,
	unsigned space,
	const char *key)
{
	struct wb_crash_store *store;
	unsigned delay_us;
	int stopped;
	int placed;
	int error;

	/* Marks entry and sleeps if a slow backend is simulated. */
	store = context;
	delay_us = 0;
	crash_enter(store, 'X', space, key, &delay_us);
	crash_sleep_us(delay_us);

	/* Checks fault/crash injection and removes the record under the lock. */
	pthread_mutex_lock(&store->lock);

	error = crash_should_fail_locked(store, 1, &stopped, &placed);
	if (error != 0)
		crash_unread_locked(store, key);
	if (stopped != 0 && store->cut_enabled != 0 && store->cut_done == 0) {
		/* The removal in flight may or may not reach the disk. */
		error = crash_note_locked(store, space, key, 0, NULL, 0);
		if (error == 0)
			crash_cut_locked(store);
	}
	if (placed != 0) {
		(void)crash_apply_change_locked(store, space, key, 0, NULL, 0, 1);
		pthread_cond_broadcast(&store->changed);
	}
	if (error != 0 || stopped != 0) {
		pthread_mutex_unlock(&store->lock);
		crash_leave(store);
		return error;
	}

	error = crash_apply_change_locked(store, space, key, 0, NULL, 0, 0);
	if (error != 0) {
		pthread_mutex_unlock(&store->lock);
		crash_leave(store);
		return error;
	}
	store->mutation_completed++;
	pthread_cond_broadcast(&store->changed);

	pthread_mutex_unlock(&store->lock);
	crash_leave(store);

	/* Succeeded: the record is gone. */
	return 0;
}

/* Lists every key stored in a space (struct browser_storage_calls). */
static int
crash_list(
	void *context,
	unsigned space,
	int (*each)(void *each_context, const char *key),
	void *each_context)
{
	struct wb_crash_store *store;
	struct crash_record *record;
	char **keys;
	size_t count;
	size_t index;
	unsigned bucket;
	int error;

	/* Marks entry and waits at any gate. */
	store = context;
	crash_enter(store, 'L', space, "", NULL);

	/* Snapshots the matching keys under the lock. */
	pthread_mutex_lock(&store->lock);

	count = 0;
	for (bucket = 0; bucket < CRASH_BUCKETS; bucket++) {
		for (record = store->buckets[bucket]; record != NULL; record = record->next) {
			if (record->space == space)
				count++;
		}
	}
	keys = NULL;
	error = 0;
	if (count > 0) {
		keys = calloc(count, sizeof(*keys));
		if (keys == NULL) {
			error = ENOMEM;
		} else {
			index = 0;
			for (bucket = 0; bucket < CRASH_BUCKETS && error == 0; bucket++) {
				for (record = store->buckets[bucket]; record != NULL && error == 0; record = record->next) {
					if (record->space != space)
						continue;
					keys[index] = strdup(record->key);
					if (keys[index] == NULL)
						error = ENOMEM;
					else
						index++;
				}
			}
		}
	}

	pthread_mutex_unlock(&store->lock);

	/* Calls each outside the lock and frees the snapshot. */
	for (index = 0; index < count && error == 0; index++)
		error = each(each_context, keys[index]);
	if (keys != NULL) {
		for (index = 0; index < count; index++)
			free(keys[index]);
		free(keys);
	}
	crash_leave(store);

	/* Reports a callback stop or allocation failure. */
	if (error != 0)
		return error;

	/* Succeeded: every key in the space was reported. */
	return 0;
}

/* Clears every record in a space (struct browser_storage_calls). */
static int
crash_clear(
	void *context,
	unsigned space)
{
	struct wb_crash_store *store;
	struct crash_record **link;
	struct crash_record *record;
	struct crash_record *removed;
	unsigned delay_us;
	unsigned bucket;
	int stopped;
	int placed;
	int error;

	/* Marks entry and sleeps if a slow backend is simulated. */
	store = context;
	delay_us = 0;
	crash_enter(store, 'C', space, "", &delay_us);
	crash_sleep_us(delay_us);

	/* Checks fault/crash injection and unlinks matching records under the lock. */
	pthread_mutex_lock(&store->lock);

	error = crash_should_fail_locked(store, 0, &stopped, &placed);
	if (error != 0 || stopped != 0) {
		pthread_mutex_unlock(&store->lock);
		crash_leave(store);
		return error;
	}

	/* A clear is unflushed removals, one of each record of the space. */
	if (store->cut_enabled != 0 && store->cut_done == 0) {
		for (bucket = 0; bucket < CRASH_BUCKETS && error == 0; bucket++) {
			for (record = store->buckets[bucket]; record != NULL && error == 0; record = record->next) {
				if (record->space == space)
					error = crash_note_locked(store, space, record->key, 0, NULL, 0);
			}
		}
		if (error != 0) {
			pthread_mutex_unlock(&store->lock);
			crash_leave(store);
			return error;
		}
	}

	removed = NULL;
	for (bucket = 0; bucket < CRASH_BUCKETS; bucket++) {
		link = &store->buckets[bucket];
		while (*link != NULL) {
			record = *link;
			if (record->space == space) {
				*link = record->next;
				record->next = removed;
				removed = record;
				store->record_count--;
			} else {
				link = &record->next;
			}
		}
	}
	store->mutation_completed++;
	pthread_cond_broadcast(&store->changed);

	pthread_mutex_unlock(&store->lock);

	/* Frees the unlinked records outside the lock. */
	while (removed != NULL) {
		record = removed;
		removed = record->next;
		free(record->bytes);
		free(record);
	}
	crash_leave(store);

	/* Succeeded: the space is empty. */
	return 0;
}

/* Answers the free space the test set. */
static int
crash_space(
	void *context,
	uint64_t *free_bytes)
{
	struct wb_crash_store *store;
	int error;

	/* Marks entry and logs the question. */
	store = context;
	crash_enter(store, 'S', 0, "", NULL);

	pthread_mutex_lock(&store->lock);

	error = store->space_error;
	*free_bytes = store->space_free;

	pthread_mutex_unlock(&store->lock);
	crash_leave(store);

	/* Succeeded or failed, as the test said. */
	if (error != 0)
		return error;
	return 0;
}

/* Marks the store closed without freeing it so tests may inspect its final state. */
static void
crash_close(
	void *context)
{
	struct wb_crash_store *store;

	/* Marks entry, logs close, and increments the close counter. */
	store = context;
	crash_enter(store, 'Q', 0, "", NULL);

	pthread_mutex_lock(&store->lock);

	store->closed++;

	pthread_mutex_unlock(&store->lock);
	crash_leave(store);
}
