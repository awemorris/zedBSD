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

void userfs_queue_init(struct userfs_queue *queue);
int userfs_queue_put_request(struct userfs_queue *queue, struct userfs_event *event, uint64_t now);
void userfs_queue_put_notice(struct userfs_queue *queue, struct userfs_event *event, uint64_t now);
struct userfs_event *userfs_queue_take(struct userfs_queue *queue);
int userfs_queue_finish_take(struct userfs_queue *queue, struct userfs_event *event);
int userfs_queue_untake(struct userfs_queue *queue, struct userfs_event *event);
struct userfs_event *userfs_queue_find(struct userfs_queue *queue, uint64_t id);
int userfs_queue_finish(struct userfs_queue *queue, struct userfs_event *event, int error);
int userfs_queue_abandon(struct userfs_queue *queue, struct userfs_event *event);
struct userfs_event *userfs_queue_drain(struct userfs_queue *queue);
struct userfs_event *userfs_queue_drain_requests(struct userfs_queue *queue);
uint64_t userfs_queue_oldest(const struct userfs_queue *queue);
int userfs_queue_has_waiting(const struct userfs_queue *queue);
int userfs_queue_has_notices(const struct userfs_queue *queue);

#endif
