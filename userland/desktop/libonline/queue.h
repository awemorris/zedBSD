/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Durable local change queue and incoming spool for offline synchronization.
 *
 * Only three persisted change states exist: OL_CHANGE_WAITING,
 * OL_CHANGE_SENDING and OL_CHANGE_BLOCKED.  Ambiguous send outcomes set
 * unsure = 1 and preserve first_sent so retries verify delivery via probe or
 * now/same before re-sending.
 *
 * Kind contract:
 * - send: return OL_UNKNOWN (not OL_BROKEN) when a 2xx response body cannot be
 *   read or parsed; the core also treats OL_BROKEN with 2xx status as unknown.
 * - probe: every op (including OL_HOW_KEYED) must implement probe.  Return
 *   OL_PROBE_NOT_DONE only with positive proof the change was not accepted
 *   (e.g. an unsent draft or incomplete upload session); "not found" returns
 *   OL_PROBE_LATER.
 * - same: for a create op, return 1 when now returns an object bearing the
 *   change's own marker/id even if contents differ; for files compare size/hash.
 * - now: return transport/throttle failures as their outcome kind.
 * - restart == 1: discard cached upload sessions, waits, ETags and confirmed
 *   offsets and start from scratch, keeping the same base and pre-allocated
 *   uuid/id and never deleting k/send/ proof of an earlier try.
 * - twice == 1: visible on that single send only after user confirmation that
 *   a second delivery is acceptable; bypass "may already be sent" guards only
 *   when twice == 1.
 * - Non-transient refusals return OL_REFUSED with outcome->word set to a
 *   vocabulary word from words.h.
 * - OL_HOW_REPEAT | OL_HOW_JOINS: join may be called even when earlier->unsure
 *   is 1 (stuck with earlier->error); join must keep in patch any state that
 *   earlier tries may already have sent while preserving earlier->base, and
 *   send/conflict must recognize any of those prior states as our own try
 *   without raising a conflict.  Return 0 when they cannot be represented or
 *   when the blocked word requires user choice (such as conflict).
 * - If change->error is an automatic retry word (OL_WORD_AUTO) when send is
 *   called, call ol_stall_retry before beginning.
 * - Locking: send, probe, now, same, conflict and waits are called WITHOUT the
 *   queue lock.  how and join MAY be called with the queue lock held and must
 *   inspect only their arguments (never call ol_queue_*, take kind locks, or
 *   perform file/network I/O).  Lock order is kind -> queue -> db -> watch.
 * - Allowed reentrancy: conflict and send may call ol_queue_add,
 *   ol_queue_next, and ol_queue_discard on OTHER changes (EBUSY on self);
 *   waits may call ol_queue_next and read the db; never call ol_queue_run,
 *   ol_queue_hold or ol_queue_close from any callback.
 * - conflict is called with outcome initialized to OL_DONE (0); if conflict
 *   sets outcome->kind to anything else, that outcome drives R-table handling.
 * - join operates on a copy of earlier; on 0 return or commit failure the copy
 *   is discarded.  join may alter only op, patch, base and payload/payload_size/
 *   payload_hash (all three payload fields together); never alter seq, uuid,
 *   object, after or delivery flags.  Changes carrying after[] never join.
 *
 * Application read order:
 * - Read incoming/ via ol_incoming_each, then call ol_db_refresh, then scan
 *   ol_queue_next, ignoring incoming entries whose uuid already exists in u/.
 *   Ignore ENOENT races while reading incoming/.
 *
 * Damaged database reopening:
 * - When ol_queue_open is called with damaged = 1 (or n/last missing), it
 *   advances n/last and prepares recovery durably before returning 0, so
 *   reopening repeatedly with damaged = 1 until ol_db_damage_done is safe.
 */

#ifndef LIBONLINE_QUEUE_H
#define LIBONLINE_QUEUE_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"

#include <stddef.h>
#include <stdint.h>

/* Delivery idempotency classes returned by ops->how. */
#define OL_HOW_REPEAT		1U	/* sending it again gives the same result */
#define OL_HOW_KEYED		2U	/* the service refuses a second one by the change's UUID */
#define OL_HOW_PROBE		3U	/* ask the service first */
#define OL_HOW_JOINS		0x100U	/* with REPEAT: a later change may join this one, stuck, although an earlier try of it may have been accepted; the kind keeps in patch what may have been sent */

/* Persisted change states. */
#define OL_CHANGE_WAITING	0U
#define OL_CHANGE_SENDING	1U
#define OL_CHANGE_BLOCKED	2U

/* What became of a change, by its uuid (ol_queue_record). */
#define OL_RECORD_NONE		0U	/* never taken from incoming/, or ended more than 30 days ago */
#define OL_RECORD_QUEUED	1U
#define OL_RECORD_DONE		2U
#define OL_RECORD_DISCARDED	3U
#define OL_RECORD_JOINED	4U

/* Probe outcomes returned by ops->probe when outcome->kind == OL_DONE. */
#define OL_PROBE_DONE		0U
#define OL_PROBE_NOT_DONE	1U
#define OL_PROBE_LATER		2U
#define OL_PROBE_CANNOT_TELL	3U

/* Conflict resolution actions returned by ops->conflict when outcome->kind == OL_DONE. */
#define OL_CONFLICT_DONE	0U
#define OL_CONFLICT_AGAIN	1U
#define OL_CONFLICT_BLOCK	2U

/* Queue capacity and serialized payload limits. */
#define OL_QUEUE_MAX		100000U
#define OL_QUEUE_PATCH_MAX	(64U * 1024U)
#define OL_QUEUE_JSON_MAX	(128U * 1024U)

/*
 * One queued local change record stored under "q/<20-digit seq>".
 *
 * payload names the file in payload/ (usually its own uuid or, after join, the
 * later change's uuid).  unsure marks that an earlier send may have been
 * accepted; first_sent records when the first ambiguous attempt began.
 * tried is set once the first sending commit occurs and is never cleared.
 */
struct ol_change {
	uint64_t seq;
	uint64_t touched;
	char uuid[37];
	char *object;
	unsigned op;
	struct mj_value *patch;
	char *base;
	char *payload;
	uint64_t payload_size;
	char payload_hash[65];
	char after[4][37];
	unsigned state;
	int unsure;
	int restart;
	int twice;
	int tried;
	unsigned attempts;
	int64_t added;
	int64_t next_time;
	int64_t first_sent;
	char error[17];
	int status;
	char *detail;
};

/*
 * Current service state returned by send, probe and now to settle an item.
 *
 * When key is NULL, no item value is written (and any stale 'X' placeholder
 * on the last pending change is removed).
 */
struct ol_settle {
	char *key;
	void *value;
	size_t length;
	int gone;
};

/*
 * Kind-specific operations supplied to ol_queue_open by the sync daemon.
 */
struct ol_queue_ops {
	unsigned (*how)(void *context, const struct ol_change *change);
	void (*send)(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
	unsigned (*probe)(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);	/* OL_PROBE_DONE, _NOT_DONE, _LATER, _CANNOT_TELL */
	void (*now)(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);	/* the object as the service has it; settle->gone when it has none */
	int (*same)(void *context, const struct ol_change *change, const struct ol_settle *settle);	/* 1: the change is in it already */
	unsigned (*conflict)(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);	/* OL_CONFLICT_DONE, _AGAIN (patch and base were changed), _BLOCK */
	int (*join)(void *context, struct ol_change *earlier, const struct ol_change *later);	/* 1: earlier now holds both (op, patch, base and the payload may be other ones) */
	uint64_t (*waits)(void *context, const struct ol_change *change);	/* the seq of an earlier change that must be settled first, 0: none; NULL: this kind has none */
};

struct ol_queue;

int ol_queue_open(struct ol_db *db, const char *directory, unsigned damaged, const struct ol_queue_ops *ops, void *context, struct ol_queue **queue);	/* ops NULL: a reader's */
int ol_queue_add(struct ol_queue *queue, const struct ol_change *change, uint64_t *seq);	/* a uuid added before: 0 and nothing is added */
int ol_queue_take(struct ol_queue *queue, unsigned *taken);		/* from incoming/ */
int ol_queue_run(struct ol_queue *queue, struct ol_cancel *cancel, int64_t *next_time, int *again);	/* several threads may */
void ol_queue_wake(struct ol_queue *queue);		/* the session can speak again: forget its wait, and those of one op */
int ol_queue_next(struct ol_queue *queue, const char *object, uint64_t after, struct ol_change *change);	/* object NULL: any */
int ol_queue_retry(struct ol_queue *queue, uint64_t seq, int twice);	/* twice: the user was told it may arrive twice and said yes */
int ol_queue_discard(struct ol_queue *queue, uint64_t seq);		/* EBUSY while the queue is at work on it, or its result waits to be saved */
int ol_queue_hold(struct ol_queue *queue, const char *word);	/* every change that waits becomes blocked with this word */
int ol_queue_settled_after(struct ol_queue *queue, const char *key, uint64_t serial);
void ol_queue_counts(struct ol_queue *queue, size_t *waiting, size_t *blocked);	/* blocked: with those tried again by themselves, until they succeed */
int ol_queue_knows(struct ol_queue *queue, const char *uuid);	/* 1: a change with this uuid was added before; adding it again does nothing */
int ol_queue_record(struct ol_db *db, const char *uuid, unsigned *record);		/* OL_RECORD_*; any handle, a reader's too */
uint64_t ol_queue_last(struct ol_queue *queue);		/* the last number given, ever */
int ol_queue_beyond(struct ol_queue *queue, uint64_t through, int *beyond);	/* takes incoming/ first; not 0: something there could not be taken */
void ol_change_clear(struct ol_change *change);
int ol_object_is_new(const char *object);						/* 1: a name given before the service made the object: "new-..." or "i/<stream>/new-<uuid>" */
char *ol_queue_resolve_object(struct ol_db *db, const char *object);			/* the object as it is now, the caller's; NULL: no memory */
void ol_queue_close(struct ol_queue *queue);
int ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);	/* the application's side; payload: a descriptor to copy, or -1 */
int ol_incoming_each(const char *directory, int (*each)(void *context, const struct ol_change *change), void *context);

#endif
