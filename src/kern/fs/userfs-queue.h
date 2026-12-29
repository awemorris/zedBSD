/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure request and notice queue state machine for a userfs connection.
 *
 * Every function is pure: it allocates no memory, takes no lock and never
 * sleeps.  The caller holds the connection spinlock across every call and
 * owns the storage of every struct userfs_event.
 *
 * Lifetime and wakeup contract for USERFS_EVENT_DONE:
 * Once any transition puts a request into USERFS_EVENT_DONE, the event
 * becomes the waiter's property the instant the connection lock is released
 * (the waiter may wake on its own timeout and free the event immediately).
 * The caller must therefore wake the waiter while still holding the lock and
 * must never read or write the event after unlocking.
 */

#ifndef KERN_FS_USERFS_QUEUE_H
#define KERN_FS_USERFS_QUEUE_H

#include <stdint.h>

/* Maximum number of unfinished requests tracked simultaneously per connection. */
#define USERFS_QUEUE_MAX_OUTSTANDING	256U

/* Lifecycle state of one queued request or notice. */
enum userfs_event_state {
	USERFS_EVENT_IDLE,
	USERFS_EVENT_QUEUED,
	USERFS_EVENT_COPYING,
	USERFS_EVENT_DELIVERED,
	USERFS_EVENT_DONE,
	USERFS_EVENT_ABANDONED
};

/* One request or notice.  It is part of a larger record, and the queue never frees it. */
struct userfs_event {
	struct userfs_event *next;
	struct userfs_event *previous;
	struct userfs_event *req_next;		/* waiting/copying request chain; NULL for notices or other states */
	struct userfs_event *req_previous;
	uint64_t id;		/* 0 for a notice */
	uint64_t order;		/* put sequence number, used to restore put order on untake */
	uint64_t queued;	/* when it was put, in milliseconds */
	enum userfs_event_state state;
	unsigned copy_abandoned;	/* nonzero if abandoned while COPYING */
	unsigned copy_drained;		/* nonzero if drained while COPYING */
	int error;		/* once DONE */
};

/* Ordered waiting, in-copyout and delivered event lists for one userfs connection. */
struct userfs_queue {
	struct userfs_event waiting;	/* the head of the events not taken yet, in order */
	struct userfs_event copying;	/* events currently in RECEIVE copyout; invisible to find() */
	struct userfs_event taken;	/* the head of the requests delivered and not answered, ABANDONED ones too */
	struct userfs_event *waiting_req_head;	/* first waiting request (id != 0) in put order, or NULL */
	struct userfs_event *waiting_req_tail;	/* last waiting request (id != 0) in put order, or NULL */
	struct userfs_event *copying_req_head;	/* first copying request (id != 0), or NULL */
	struct userfs_event *copying_req_tail;	/* last copying request (id != 0), or NULL */
	uint64_t next_id;
	uint64_t next_order;
	unsigned outstanding;		/* the requests QUEUED, COPYING, DELIVERED or ABANDONED */
	unsigned waiting_notices;	/* notices currently in waiting */
	unsigned copying_notices;	/* notices currently in copying */
};

/* Initializes an empty queue with request identifiers starting at 1. */
void userfs_queue_init(struct userfs_queue *queue);

/*
 * Enqueues a request at the tail of waiting with a fresh nonzero id.
 *
 * Returns 0 on success, EINVAL on NULL arguments, or EAGAIN when outstanding
 * has already reached USERFS_QUEUE_MAX_OUTSTANDING.
 */
int userfs_queue_put_request(struct userfs_queue *queue, struct userfs_event *event, uint64_t now);

/* Enqueues a notice (id 0) at the tail of waiting without counting toward outstanding. */
void userfs_queue_put_notice(struct userfs_queue *queue, struct userfs_event *event, uint64_t now);

/*
 * Moves the head of waiting into copying as USERFS_EVENT_COPYING (invisible
 * to find()) and returns it, or returns NULL when waiting is empty.
 */
struct userfs_event *userfs_queue_take(struct userfs_queue *queue);

/*
 * Completes a successful RECEIVE copyout for an event in USERFS_EVENT_COPYING.
 *
 * Return values:
 *  -1: invalid arguments, event is not in USERFS_EVENT_COPYING, or event is
 *      already detached.
 *   0: for a notice (id == 0), detached and set to USERFS_EVENT_IDLE (caller
 *      finishes notice cleanup after unlocking).  For an undrained request,
 *      moved into taken as USERFS_EVENT_DELIVERED or USERFS_EVENT_ABANDONED
 *      (if abandoned during copyout).  When event->state is ABANDONED, any
 *      body pointer to be freed after unlocking must be read before releasing
 *      the lock, because a concurrent REPLY or drain may free the header as
 *      soon as the lock is dropped.
 *   1: drained live request; detached, outstanding decremented, state set to
 *      USERFS_EVENT_DONE with error EIO.  Caller must wake the waiter before
 *      unlocking and must not touch event afterward.
 *   2: drained abandoned request; detached, outstanding decremented, state set
 *      to USERFS_EVENT_ABANDONED.  Caller runs late cleanup and frees header
 *      and body after unlocking.
 */
int userfs_queue_finish_take(struct userfs_queue *queue, struct userfs_event *event);

/*
 * Reverts a failed RECEIVE copyout (EFAULT) for an event in USERFS_EVENT_COPYING.
 *
 * Return values:
 *  -1: invalid arguments, event is not in USERFS_EVENT_COPYING, or event is
 *      already detached.
 *   0: undrained, unabandoned event (request or notice) restored to waiting as
 *      USERFS_EVENT_QUEUED at its original put-order position with its queued
 *      timestamp preserved; caller wakes arrival and poll waiters.
 *   1: drained live request; detached, outstanding decremented, state set to
 *      USERFS_EVENT_DONE with error EIO.  Caller must wake the waiter before
 *      unlocking and must not touch event afterward.
 *   2: retired without delivery (drained notice, drained abandoned request, or
 *      undrained abandoned request); detached, outstanding decremented for
 *      requests, state set to USERFS_EVENT_IDLE.  Caller completes notice
 *      cleanup or frees request header and body after unlocking.
 */
int userfs_queue_untake(struct userfs_queue *queue, struct userfs_event *event);

/* Looks up a DELIVERED or ABANDONED request in taken by id; COPYING is invisible. */
struct userfs_event *userfs_queue_find(struct userfs_queue *queue, uint64_t id);

/*
 * Finishes a DELIVERED or ABANDONED request in taken when its reply arrives.
 *
 * Return values:
 *  -1: invalid arguments, event is not in DELIVERED or ABANDONED, or event is
 *      already detached (next == NULL or previous == NULL).
 *   0: DELIVERED request detached from taken, outstanding decremented, state
 *      set to USERFS_EVENT_DONE with event->error set to error.  Caller must
 *      wake the waiter before unlocking and must not touch event afterward.
 *   1: ABANDONED request detached from taken, outstanding decremented, and
 *      event->error set to error (state remains ABANDONED).  Caller runs late
 *      cleanup and frees the header after unlocking.
 */
int userfs_queue_finish(struct userfs_queue *queue, struct userfs_event *event, int error);

/*
 * Abandons a request when its waiter leaves.
 *
 * Return values:
 *  -1: invalid arguments, event is already IDLE or ABANDONED, or a linked
 *      state (QUEUED, COPYING, DELIVERED) is already detached.
 *   0: deferred retirement with two distinct meanings inspected while still
 *      holding the lock:
 *      - event->state == USERFS_EVENT_COPYING: marked copy_abandoned without
 *        unlinking; copyout is still reading the request, so the caller must
 *        not touch or free either the header or the body (finish_take or
 *        untake owns cleanup).
 *      - event->state == USERFS_EVENT_ABANDONED (was DELIVERED): stays in
 *        taken and counted in outstanding until finish or drain; the caller
 *        may free the body, while leaving the header owned by the queue.
 *   1: QUEUED event detached immediately (outstanding decremented for
 *      requests) and set to USERFS_EVENT_IDLE; caller frees header and body.
 *   2: event was already USERFS_EVENT_DONE; reply already arrived, so caller
 *      consumes the reply and frees header and body.
 */
int userfs_queue_abandon(struct userfs_queue *queue, struct userfs_event *event);

/*
 * Drains all requests and notices on connection teardown (gone).
 *
 * Marks every event in copying with copy_drained without unlinking it and pops
 * one event per call from waiting or taken until NULL is returned.  The caller
 * must hold the queue lock continuously across the entire loop until NULL is
 * returned (releasing the lock mid-drain would let a replacement daemon's new
 * requests be drained).  Every returned event is detached (next and previous
 * are NULL), so the caller may reuse event->next to link notices and ABANDONED
 * headers onto a local cleanup list handled after unlocking.  Any returned
 * request in USERFS_EVENT_DONE must have its waiter woken before unlocking and
 * must not be touched after unlocking.
 */
struct userfs_event *userfs_queue_drain(struct userfs_queue *queue);

/*
 * Drains only requests (id != 0) for normal unmount, leaving notices queued.
 *
 * Marks only requests in copying with copy_drained and pops one request per
 * call from waiting or taken until NULL is returned, independent of how many
 * notices remain queued.  The same continuous-lock, event->next reuse and
 * DONE-wakeup rules as userfs_queue_drain() apply.
 */
struct userfs_event *userfs_queue_drain_requests(struct userfs_queue *queue);

/* Returns the queued timestamp of the oldest waiting request in O(1), or UINT64_MAX. */
uint64_t userfs_queue_oldest(const struct userfs_queue *queue);

/* Reports 1 when waiting holds at least one request or notice, 0 otherwise. */
int userfs_queue_has_waiting(const struct userfs_queue *queue);

/* Reports 1 when waiting or copying holds at least one notice (id == 0), 0 otherwise. */
int userfs_queue_has_notices(const struct userfs_queue *queue);

#endif
