/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A reusable in-memory storage backend for host tests of storage/queue.c and
 * higher storage layers.  It simulates slow writes, gated execution, single
 * and burst failures, probabilistic failure rates, a change that is placed
 * yet reported as failed, reads that fail, lie or return damaged bytes, and
 * abrupt power loss after N mutations, also with only a part of the changes
 * that no directory flush covered, while keeping the resulting store
 * inspectable after the queue closes.
 */

#ifndef BROWSER_STORAGE_CRASH_H
#define BROWSER_STORAGE_CRASH_H

#include <browser/storage.h>

#include <stddef.h>
#include <stdint.h>

/*
 * An in-memory backend instance with thread-safe fault and crash controls.
 * Owned by the caller from wb_crash_store_create to wb_crash_store_destroy;
 * the backend's close callback only marks it closed so the caller may inspect
 * the final contents afterwards.
 */
struct wb_crash_store;

/* Returns the constant browser_storage_calls table implemented by this store. */
const struct browser_storage_calls *wb_crash_store_calls(void);

/* Creates an empty store; returns 0 or ENOMEM. */
int wb_crash_store_create(struct wb_crash_store **store);

/* Frees a store and every record it holds; NULL does nothing. */
void wb_crash_store_destroy(struct wb_crash_store *store);

/* Clears all fault, delay, gate, and stop controls while keeping stored records. */
void wb_crash_store_reset_controls(struct wb_crash_store *store);

/* Sets a per-mutation delay in microseconds (0 disables). */
void wb_crash_store_set_delay(struct wb_crash_store *store, unsigned delay_us);

/* Holds (1) or releases (0) the backend thread on entering any call. */
void wb_crash_store_set_gate(struct wb_crash_store *store, int gated);

/* Waits until at least count backend calls have entered the store. */
void wb_crash_store_wait_entered(struct wb_crash_store *store, size_t count);

/* Waits until at least count mutation calls have completed successfully. */
void wb_crash_store_wait_completed(struct wb_crash_store *store, size_t count, unsigned timeout_ms);

/*
 * Fails fail_count consecutive mutation attempts (write, remove, clear)
 * starting at the 0-based start_call attempt with error_code (fail_count 0
 * disables).
 */
void wb_crash_store_fail_at(struct wb_crash_store *store, size_t start_call, size_t fail_count, int error_code);

/* Waits until an active fail_at burst has finished failing (returns 1) or times out (0). */
int wb_crash_store_wait_fail_done(struct wb_crash_store *store, unsigned timeout_ms);

/*
 * Fails percent (0..100) of write and remove attempts using a deterministic
 * generator seeded with seed (percent 0 disables).
 */
void wb_crash_store_fail_rate(struct wb_crash_store *store, unsigned percent, uint64_t seed, int error_code);

/* Fails every write, remove, and clear with error_code when nonzero (0 disables). */
void wb_crash_store_fail_always(struct wb_crash_store *store, int error_code);

/* Fails every write, and no remove, with error_code when nonzero (0 disables): a full disk. */
void wb_crash_store_fail_writes(struct wb_crash_store *store, int error_code);

/*
 * Once a write or a remove of key is reported failed (placed or not), every
 * read of key fails with error_code (0 disables): a record that cannot be read
 * back after its write failed.
 */
void wb_crash_store_unread_after_failure(struct wb_crash_store *store, const char *key, int error_code);

/* Fails every read with error_code when nonzero (0 disables). */
void wb_crash_store_fail_reads(struct wb_crash_store *store, int error_code);

/*
 * The mutation attempt number call (0-based, as fail_at counts), a write or a
 * remove, is carried out, as a change no directory flush covered yet, and reported as failed
 * with error_code (0 disables): a rename that was done and whose flush was
 * not.  It is not counted as completed.
 */
void wb_crash_store_fail_placed(struct wb_crash_store *store, size_t call, int error_code);

/*
 * The next times reads of key (any space; times 0 for every read from now)
 * go wrong: ENOENT answers that the record is absent, EINVAL answers the
 * record with its last byte changed, any other error_code fails the read with
 * it.  A later call for the same key replaces the earlier one.  Returns 0,
 * EINVAL, or ENOSPC when too many keys have a fault.
 */
int wb_crash_store_read_fault(struct wb_crash_store *store, const char *key, int error_code, size_t times);

/*
 * What the store answers when it is asked for its free space: free_bytes, or
 * the error when it is not 0.  A new store answers ENOTSUP.  Clearing the
 * controls keeps it.
 */
void wb_crash_store_set_space(struct wb_crash_store *store, uint64_t free_bytes, int error);

/* Forgets every read fault. */
void wb_crash_store_read_faults_clear(struct wb_crash_store *store);

/*
 * Puts a record directly, as if it had been written and flushed: nothing is
 * counted or logged, and changes of the key noted as unflushed are forgotten.
 * Returns 0, EINVAL or ENOMEM.
 */
int wb_crash_store_put(struct wb_crash_store *store, unsigned space, const char *key, const void *bytes, size_t length);

/* Takes a record out directly, as wb_crash_store_put puts one; a missing one is not an error. */
void wb_crash_store_take(struct wb_crash_store *store, unsigned space, const char *key);

/*
 * Simulates power loss at the stop_call-th mutation attempt (0-based):
 * that mutation and every later mutation leave the stored records unchanged,
 * unless wb_crash_store_cut_any keeps a part of the unflushed ones.
 */
void wb_crash_store_stop_at(struct wb_crash_store *store, size_t stop_call);

/*
 * From now on the store behaves as a disk whose directories are not all
 * flushed.  A successful write to a space whose bit (1 << space) is in
 * flushed_spaces makes that write and every earlier change of the space
 * durable, as the files backend does for space 4; every other write, remove
 * and clear stays unflushed.  At the power cut, at the stop_at point (where
 * the change in flight counts as unflushed) or at wb_crash_store_cut_now, the
 * store keeps only a part of the unflushed changes, chosen by seed, each
 * write or removal whole or not at all, and ignores every later one.
 */
void wb_crash_store_cut_any(struct wb_crash_store *store, unsigned flushed_spaces, uint64_t seed);

/* Cuts the power now, unless it was already cut at the stop point. */
void wb_crash_store_cut_now(struct wb_crash_store *store);

/*
 * Reports the number of changes unflushed at the cut in *unflushed, and in
 * *kept which of the first 64 of them were kept (bit i for the i-th).
 */
void wb_crash_store_cut_result(struct wb_crash_store *store, size_t *unflushed, uint64_t *kept);

/* Reports whether the store has reached its configured stop point (1) or not (0). */
int wb_crash_store_stopped(struct wb_crash_store *store);

/* Enables (1) or disables (0) recording of backend calls in execution order. */
void wb_crash_store_enable_log(struct wb_crash_store *store, int enabled);

/* Reports how many backend calls were recorded in the execution log. */
size_t wb_crash_store_log_count(struct wb_crash_store *store);

/*
 * Copies one entry of the execution log: kind ('R', 'W', 'X', 'L', 'C', 'S', 'Q'),
 * space, and key.  Returns 1 if index is in range, 0 otherwise.
 */
int wb_crash_store_log_entry(struct wb_crash_store *store, size_t index, char *kind, unsigned *space, char *key, size_t key_size);

/* Reports total mutation attempts (writes, removes, and clears, including failed ones). */
size_t wb_crash_store_attempts(struct wb_crash_store *store);

/* Reports how many mutations succeeded and modified the store. */
size_t wb_crash_store_completed(struct wb_crash_store *store);

/* Reports how many records are stored in space (or across all spaces when space is 0). */
size_t wb_crash_store_record_count(struct wb_crash_store *store, unsigned space);

/*
 * Copies a stored record's bytes (malloc'd in *bytes when bytes != NULL) and
 * length, setting *found to 1 if present or 0 if absent.  Returns 0 or ENOMEM.
 */
int wb_crash_store_get(struct wb_crash_store *store, unsigned space, const char *key, unsigned char **bytes, size_t *length, int *found);

/*
 * Calls callback for every stored record in space (or all spaces when space is 0)
 * while holding no lock on the caller's behalf after snapshotting.
 */
int wb_crash_store_foreach(struct wb_crash_store *store, unsigned space, int (*callback)(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length), void *context);

/*
 * Reports whether two stores hold the exact same records in space (or across
 * all spaces when space is 0): 1 if equal, 0 otherwise.
 */
int wb_crash_store_equal(struct wb_crash_store *left, struct wb_crash_store *right, unsigned space);

/* Reports how many times the backend's close callback was called. */
int wb_crash_store_closed(struct wb_crash_store *store);

/* Reports the maximum number of concurrent calls observed inside the backend. */
int wb_crash_store_max_inside(struct wb_crash_store *store);

#endif
