/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Request and notice queue state machine for userfs.
 *
 * Events progress from waiting (QUEUED) through RECEIVE copyout (COPYING) into
 * taken (DELIVERED or ABANDONED) and terminate on REPLY (finish) or drain.
 * Events in COPYING are invisible to userfs_queue_find() and are never
 * unlinked by abandon or drain; instead copy_abandoned and copy_drained record
 * concurrent events so finish_take() or untake() resolves each event once.
 */

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>

#include "kern/fs/userfs-queue.h"

static void userfs_list_init(struct userfs_event *head);
static void userfs_list_push_head(struct userfs_event *head, struct userfs_event *event);
static void userfs_list_push_tail(struct userfs_event *head, struct userfs_event *event);
static void userfs_list_remove(struct userfs_event *event);

/*
 * Initializes an empty userfs event queue.
 *
 * Sets waiting, copying and taken to empty circular lists and starts request
 * identifiers at 1 because identifier 0 is reserved for notices.
 */
void
userfs_queue_init(
	struct userfs_queue *queue)
{
	/* Does nothing when no queue pointer was provided. */
	if (queue == NULL)
		return;

	/* Initializes the three sentinel heads as empty doubly linked lists. */
	userfs_list_init(&queue->waiting);
	userfs_list_init(&queue->copying);
	userfs_list_init(&queue->taken);

	/* Starts request identifiers at 1 and clears the outstanding request counter. */
	queue->next_id = 1U;
	queue->outstanding = 0U;
}

/*
 * Enqueues a new request at the tail of waiting with a fresh nonzero id.
 *
 * Fails with EAGAIN once USERFS_QUEUE_MAX_OUTSTANDING requests are already
 * in flight (QUEUED, COPYING, DELIVERED or ABANDONED).
 */
int
userfs_queue_put_request(
	struct userfs_queue *queue,
	struct userfs_event *event,
	uint64_t now)
{
	/* Refuses missing queue or event pointers. */
	if (queue == NULL || event == NULL)
		return EINVAL;

	/* Enforces the per-connection cap on outstanding requests, including abandoned ones. */
	if (queue->outstanding >= USERFS_QUEUE_MAX_OUTSTANDING)
		return EAGAIN;

	/* Skips zero because id 0 is reserved exclusively for notices. */
	if (queue->next_id == 0U)
		queue->next_id = 1U;

	/* Assigns the next request identifier and advances next_id past zero on wrap. */
	event->id = queue->next_id;
	queue->next_id++;
	if (queue->next_id == 0U)
		queue->next_id = 1U;

	/* Initializes the request state and appends it to the waiting queue in FIFO order. */
	event->queued = now;
	event->state = USERFS_EVENT_QUEUED;
	event->copy_abandoned = 0U;
	event->copy_drained = 0U;
	event->error = 0;
	userfs_list_push_tail(&queue->waiting, event);

	/* Counts this request among the outstanding requests until finished or drained. */
	queue->outstanding++;

	/* Succeeded: the request is queued for delivery. */
	return 0;
}

/*
 * Enqueues a notice (id 0) at the tail of waiting without counting toward outstanding.
 */
void
userfs_queue_put_notice(
	struct userfs_queue *queue,
	struct userfs_event *event,
	uint64_t now)
{
	/* Does nothing when queue or event pointers are missing. */
	if (queue == NULL || event == NULL)
		return;

	/* Marks the event as a notice with id 0 and appends it to waiting. */
	event->id = 0U;
	event->queued = now;
	event->state = USERFS_EVENT_QUEUED;
	event->copy_abandoned = 0U;
	event->copy_drained = 0U;
	event->error = 0;
	userfs_list_push_tail(&queue->waiting, event);
}

/*
 * Moves the head event of waiting into copying for RECEIVE copyout.
 *
 * The event stays invisible to userfs_queue_find() until userfs_queue_finish_take()
 * moves a request into taken.  Returns NULL when waiting is empty.
 */
struct userfs_event *
userfs_queue_take(
	struct userfs_queue *queue)
{
	struct userfs_event *event;

	/* Reports no event when no queue was provided or waiting is empty. */
	if (queue == NULL || queue->waiting.next == &queue->waiting)
		return NULL;

	/* Unlinks the oldest waiting event and places it onto the copying list. */
	event = queue->waiting.next;
	userfs_list_remove(event);

	/* Marks the event in copyout with clean concurrent-abandon and drain flags. */
	event->state = USERFS_EVENT_COPYING;
	event->copy_abandoned = 0U;
	event->copy_drained = 0U;
	userfs_list_push_tail(&queue->copying, event);

	/* Succeeded: returns the event now owned by RECEIVE copyout. */
	return event;
}

/*
 * Completes a successful RECEIVE copyout for an event in COPYING.
 *
 * Notices become IDLE and return 0.  Drained requests decrement outstanding
 * and return 2 if abandoned (state ABANDONED) or 1 otherwise (state DONE with
 * EIO).  Undrained requests move to taken as ABANDONED or DELIVERED and return 0.
 */
int
userfs_queue_finish_take(
	struct userfs_queue *queue,
	struct userfs_event *event)
{
	/* Refuses invalid arguments or an event that is not in COPYING. */
	if (queue == NULL ||
	    event == NULL ||
	    event->state != USERFS_EVENT_COPYING)
		return -1;

	/* Detaches the event from the in-copyout list before applying its final transition. */
	userfs_list_remove(event);

	/* Notices complete immediately once copied out to the daemon. */
	if (event->id == 0U) {
		event->state = USERFS_EVENT_IDLE;
		event->copy_abandoned = 0U;
		event->copy_drained = 0U;

		return 0;
	}

	/* Resolves a request that was drained while copyout was in flight. */
	if (event->copy_drained != 0U) {
		/* This drained request leaves the queue without entering taken. */
		queue->outstanding--;
		event->copy_drained = 0U;

		/* Reports 2 when abandoned so the caller runs late cleanup; otherwise DONE with EIO. */
		if (event->copy_abandoned != 0U) {
			event->state = USERFS_EVENT_ABANDONED;
			event->copy_abandoned = 0U;

			return 2;
		}

		/* Wakes the still-waiting requester with EIO. */
		event->state = USERFS_EVENT_DONE;
		event->error = EIO;

		return 1;
	}

	/* Moves an abandoned request to taken so REPLY or drain still frees its header later. */
	if (event->copy_abandoned != 0U) {
		event->state = USERFS_EVENT_ABANDONED;
		event->copy_abandoned = 0U;
		userfs_list_push_tail(&queue->taken, event);

		return 0;
	}

	/* Publishes a live request in taken so REPLY can locate it by identifier. */
	event->state = USERFS_EVENT_DELIVERED;
	userfs_list_push_tail(&queue->taken, event);

	/* Succeeded: the request is now delivered and awaiting a reply. */
	return 0;
}

/*
 * Reverts a failed RECEIVE copyout (EFAULT) for an event in COPYING.
 *
 * Drained notices become IDLE and return 2; undrained notices return to the
 * head of waiting and return 0.  Drained or abandoned requests decrement
 * outstanding and return 2 (IDLE) or 1 (DONE with EIO); live requests return
 * to the head of waiting preserving their original queued timestamp and return 0.
 */
int
userfs_queue_untake(
	struct userfs_queue *queue,
	struct userfs_event *event)
{
	/* Refuses invalid arguments or an event that is not in COPYING. */
	if (queue == NULL ||
	    event == NULL ||
	    event->state != USERFS_EVENT_COPYING)
		return -1;

	/* Detaches the event from the in-copyout list before restoring or retiring it. */
	userfs_list_remove(event);

	/* Handles a notice whose copyout faulted. */
	if (event->id == 0U) {
		/* Retires a drained notice instead of requeuing it. */
		if (event->copy_drained != 0U) {
			event->state = USERFS_EVENT_IDLE;
			event->copy_abandoned = 0U;
			event->copy_drained = 0U;

			return 2;
		}

		/* Restores an undrained notice to the front of waiting so order is preserved. */
		event->state = USERFS_EVENT_QUEUED;
		event->copy_abandoned = 0U;
		event->copy_drained = 0U;
		userfs_list_push_head(&queue->waiting, event);

		return 0;
	}

	/* Resolves a request that was drained while copyout was in flight. */
	if (event->copy_drained != 0U) {
		/* This drained request never reached the daemon and leaves the queue immediately. */
		queue->outstanding--;
		event->copy_drained = 0U;

		/* Reports 2 when abandoned so the caller frees it directly; otherwise DONE with EIO. */
		if (event->copy_abandoned != 0U) {
			event->state = USERFS_EVENT_IDLE;
			event->copy_abandoned = 0U;

			return 2;
		}

		/* Wakes the still-waiting requester with EIO. */
		event->state = USERFS_EVENT_DONE;
		event->error = EIO;

		return 1;
	}

	/* Retires a request that was abandoned before copyout succeeded. */
	if (event->copy_abandoned != 0U) {
		/* The daemon never received this request, so the caller can free it directly. */
		queue->outstanding--;
		event->state = USERFS_EVENT_IDLE;
		event->copy_abandoned = 0U;

		return 2;
	}

	/* Restores a live request to the front of waiting with its original queued time intact. */
	event->state = USERFS_EVENT_QUEUED;
	userfs_list_push_head(&queue->waiting, event);

	/* Succeeded: the event is back at the head of waiting for the next RECEIVE. */
	return 0;
}

/*
 * Looks up a delivered or abandoned request by identifier in taken.
 *
 * Events in waiting or COPYING are never returned.  Returns NULL if not found.
 */
struct userfs_event *
userfs_queue_find(
	struct userfs_queue *queue,
	uint64_t id)
{
	struct userfs_event *event;

	/* Refuses a missing queue or the notice identifier 0. */
	if (queue == NULL || id == 0U)
		return NULL;

	/* Scans only the taken list so in-copyout requests stay invisible to REPLY. */
	for (event = queue->taken.next; event != &queue->taken; event = event->next) {
		if (event->id == id)
			return event;
	}

	/* Reports that no delivered or abandoned request carries this identifier. */
	return NULL;
}

/*
 * Finishes a delivered or abandoned request when its reply arrives.
 *
 * Detaches the request from taken and decrements outstanding.  Returns 0 when
 * a DELIVERED request transitions to DONE and 1 when an ABANDONED request is
 * detached for the caller to free.
 */
int
userfs_queue_finish(
	struct userfs_queue *queue,
	struct userfs_event *event,
	int error)
{
	/* Refuses missing queue or event pointers. */
	if (queue == NULL || event == NULL)
		return -1;

	/* Refuses finishing an event that is not currently in taken. */
	if (event->state != USERFS_EVENT_DELIVERED &&
	    event->state != USERFS_EVENT_ABANDONED)
		return -1;

	/* Retires an abandoned request whose late reply just arrived. */
	if (event->state == USERFS_EVENT_ABANDONED) {
		userfs_list_remove(event);
		event->error = error;
		queue->outstanding--;

		return 1;
	}

	/* Completes a live delivered request and stores the reply error for its waiter. */
	userfs_list_remove(event);
	event->state = USERFS_EVENT_DONE;
	event->error = error;
	queue->outstanding--;

	/* Succeeded: the delivered request is finished and ready for its waiter. */
	return 0;
}

/*
 * Abandons a waiting, in-copyout or delivered request when its waiter leaves.
 *
 * QUEUED requests are unlinked immediately (returns 1 for caller cleanup);
 * COPYING requests are marked copy_abandoned without unlinking (returns 0);
 * DELIVERED requests become ABANDONED in taken (returns 0); DONE returns 2.
 */
int
userfs_queue_abandon(
	struct userfs_queue *queue,
	struct userfs_event *event)
{
	/* Refuses missing queue or event pointers. */
	if (queue == NULL || event == NULL)
		return -1;

	/* Refuses abandoning an event that is already idle or abandoned. */
	if (event->state != USERFS_EVENT_QUEUED &&
	    event->state != USERFS_EVENT_COPYING &&
	    event->state != USERFS_EVENT_DELIVERED &&
	    event->state != USERFS_EVENT_DONE)
		return -1;

	/* Reports that the reply already arrived before abandonment ran. */
	if (event->state == USERFS_EVENT_DONE)
		return 2;

	/* Unlinks a queued request that no daemon thread has started copying out yet. */
	if (event->state == USERFS_EVENT_QUEUED) {
		userfs_list_remove(event);
		if (event->id != 0U)
			queue->outstanding--;

		event->state = USERFS_EVENT_IDLE;

		return 1;
	}

	/* Defers retirement of an in-copyout request to finish_take() or untake(). */
	if (event->state == USERFS_EVENT_COPYING) {
		event->copy_abandoned = 1U;

		return 0;
	}

	/* Keeps a delivered request's header in taken and counted until REPLY or drain. */
	event->state = USERFS_EVENT_ABANDONED;

	/* Succeeded: the delivered request is marked abandoned without freeing it yet. */
	return 0;
}

/*
 * Drains all requests and notices when a connection becomes gone.
 *
 * Marks every event currently in copying with copy_drained without unlinking
 * it, then pops and returns one event at a time from waiting or taken until
 * both are empty and NULL is returned.
 */
struct userfs_event *
userfs_queue_drain(
	struct userfs_queue *queue)
{
	struct userfs_event *event;

	/* Reports nothing to drain when no queue pointer was provided. */
	if (queue == NULL)
		return NULL;

	/* Marks every event currently in RECEIVE copyout so its completion retires it. */
	for (event = queue->copying.next; event != &queue->copying; event = event->next)
		event->copy_drained = 1U;

	/* Pops the next waiting event (request or notice) first. */
	if (queue->waiting.next != &queue->waiting) {
		event = queue->waiting.next;
		userfs_list_remove(event);

		/* Retires notices to IDLE and queued requests to DONE with EIO. */
		if (event->id == 0U) {
			event->state = USERFS_EVENT_IDLE;
		} else {
			queue->outstanding--;
			event->state = USERFS_EVENT_DONE;
			event->error = EIO;
		}

		return event;
	}

	/* Pops the next delivered or abandoned request from taken. */
	if (queue->taken.next != &queue->taken) {
		event = queue->taken.next;
		userfs_list_remove(event);

		/* Leaves ABANDONED state intact while transitioning DELIVERED to DONE with EIO. */
		if (event->state == USERFS_EVENT_DELIVERED) {
			queue->outstanding--;
			event->state = USERFS_EVENT_DONE;
			event->error = EIO;
		} else if (event->state == USERFS_EVENT_ABANDONED) {
			queue->outstanding--;
		}

		return event;
	}

	/* Succeeded: no waiting or taken events remain to drain. */
	return NULL;
}

/*
 * Drains only requests (id != 0) for a normal unmount, leaving notices queued.
 *
 * Marks only requests in copying with copy_drained so notices whose copyout
 * faults return to waiting, and pops one request at a time from waiting or
 * taken until no requests remain in either list.
 */
struct userfs_event *
userfs_queue_drain_requests(
	struct userfs_queue *queue)
{
	struct userfs_event *event;

	/* Reports nothing to drain when no queue pointer was provided. */
	if (queue == NULL)
		return NULL;

	/* Marks only requests in RECEIVE copyout, leaving in-flight notices undisturbed. */
	for (event = queue->copying.next; event != &queue->copying; event = event->next) {
		if (event->id != 0U)
			event->copy_drained = 1U;
	}

	/* Pops the first request in waiting while leaving queued notices in place. */
	for (event = queue->waiting.next; event != &queue->waiting; event = event->next) {
		if (event->id != 0U) {
			userfs_list_remove(event);
			queue->outstanding--;
			event->state = USERFS_EVENT_DONE;
			event->error = EIO;

			return event;
		}
	}

	/* Pops the first request in taken. */
	for (event = queue->taken.next; event != &queue->taken; event = event->next) {
		if (event->id != 0U) {
			userfs_list_remove(event);

			/* Leaves ABANDONED state intact while transitioning DELIVERED to DONE with EIO. */
			if (event->state == USERFS_EVENT_DELIVERED) {
				queue->outstanding--;
				event->state = USERFS_EVENT_DONE;
				event->error = EIO;
			} else if (event->state == USERFS_EVENT_ABANDONED) {
				queue->outstanding--;
			}

			return event;
		}
	}

	/* Succeeded: no requests remain in waiting or taken. */
	return NULL;
}

/*
 * Returns the queued timestamp of the oldest waiting request, or UINT64_MAX.
 *
 * Notices in waiting are skipped because only unanswered requests drive the
 * stalled-daemon timeout.
 */
uint64_t
userfs_queue_oldest(
	const struct userfs_queue *queue)
{
	const struct userfs_event *event;

	/* Reports no waiting request when no queue pointer was provided. */
	if (queue == NULL)
		return UINT64_MAX;

	/* Scans waiting from head to tail and returns the first request's timestamp. */
	for (event = queue->waiting.next; event != &queue->waiting; event = event->next) {
		if (event->id != 0U)
			return event->queued;
	}

	/* Reports that no request is currently waiting for RECEIVE. */
	return UINT64_MAX;
}

/*
 * Reports whether waiting holds at least one request or notice for poll().
 */
int
userfs_queue_has_waiting(
	const struct userfs_queue *queue)
{
	/* Reports empty when no queue pointer was provided. */
	if (queue == NULL)
		return 0;

	/* Returns 1 when any request or notice is queued in waiting. */
	if (queue->waiting.next != &queue->waiting)
		return 1;

	/* Reports that waiting is empty. */
	return 0;
}

/* Initializes a circular doubly linked list sentinel to the empty state. */
static void
userfs_list_init(
	struct userfs_event *head)
{
	/* Points the sentinel to itself and zeroes its unused metadata fields. */
	head->next = head;
	head->previous = head;
	head->id = 0U;
	head->queued = 0U;
	head->state = USERFS_EVENT_IDLE;
	head->copy_abandoned = 0U;
	head->copy_drained = 0U;
	head->error = 0;
}

/* Inserts event immediately after head so it becomes the first element. */
static void
userfs_list_push_head(
	struct userfs_event *head,
	struct userfs_event *event)
{
	struct userfs_event *first;

	/* Links event between head and the former first element. */
	first = head->next;
	event->next = first;
	event->previous = head;
	first->previous = event;
	head->next = event;
}

/* Inserts event immediately before head so it becomes the last element. */
static void
userfs_list_push_tail(
	struct userfs_event *head,
	struct userfs_event *event)
{
	struct userfs_event *last;

	/* Links event between the former last element and head. */
	last = head->previous;
	event->next = head;
	event->previous = last;
	last->next = event;
	head->previous = event;
}

/* Detaches event from its current circular list and clears its links. */
static void
userfs_list_remove(
	struct userfs_event *event)
{
	struct userfs_event *prev;
	struct userfs_event *next;

	/* Bridges neighboring links across event and clears its pointers. */
	prev = event->previous;
	next = event->next;
	prev->next = next;
	next->previous = prev;
	event->next = NULL;
	event->previous = NULL;
}
