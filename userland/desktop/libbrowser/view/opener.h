/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of top-level windows of an instance (opener.c) and the
 * per-window queues for cross-window messages and navigations.
 *
 * Each top-level window of an instance's own-thread views has one row that
 * outlives individual documents, from its reservation or view entry until the
 * view leaves.  A window is named by a monotonically increasing 64-bit number
 * that is never reused, so a number that is no longer present names a closed
 * window.  Windows that may reach one another share a group number.  A
 * document whose policy parts its window from the others gives the window a
 * new number and a new group.
 *
 * This module does not include view or binding headers.  A view supplies a
 * wake callback ring(context) and an opaque context pointer used only for
 * identity and wake calls, and parcels carry opaque payloads with a release
 * callback.
 *
 * ring rings only when something that can be taken is queued, and when
 * opener_shown or opener_lost makes what waits takeable.  Items left after an
 * opener_take do not ring again: the receiver takes until 0 comes back, or
 * wakes itself if it stops before that.
 *
 * Asking, closing and addresses: a window is told the address of another one's
 * document only when its own document has the same origin as the one that
 * window shows.  A window ends the opener tie of itself, or of a window it
 * opened that has shown no document yet.  A navigation is taken for a window
 * the sender opened, and for its opener unless the sending document may
 * navigate no window but those it opened.  A window that a script opened, or
 * whose history has at most one entry, is closed at the asking of itself, the
 * window that opened it, its current opener, or a window whose document has the
 * same origin as the one it shows.
 *
 * Lock ordering:
 *   registry lock (struct view_openers) -> frames/front lock (via ring).
 * Never call any function of this registry while holding any view lock
 * (front->lock, frames->lock, remotes->lock, render_lock, or cluster/frame
 * locks).  While the registry lock is held, never run JavaScript, never
 * perform GC-triggering allocations, never perform file I/O, and never call
 * a parcel's payload release callback; all payload releases happen after
 * dropping the registry lock.
 */

#ifndef KEILAND_BROWSER_VIEW_OPENER_H
#define KEILAND_BROWSER_VIEW_OPENER_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* Most pending windows (reserved or opening) created by one window. */
#define OPENER_WAITING_PER_CREATOR	8U

/* Most pending windows (reserved or opening) with a creator in one instance. */
#define OPENER_WAITING_MAX		256U

/* Most queued posts kept in one window's queue. */
#define OPENER_QUEUE_COUNT_MAX		4096U

/* Most queued post bytes in one window's queue (an empty queue accepts one post up to the instance limit). */
#define OPENER_QUEUE_BYTES_MAX		((size_t)64U * 1024U * 1024U)

/* Most queued post bytes and remembered navigation bytes across every window of one instance. */
#define OPENER_INSTANCE_BYTES_MAX	((size_t)256U * 1024U * 1024U)

/* Bytes of a document's origin as the registry keeps it, its end included. */
#define OPENER_ORIGIN_MAX		512U

struct view_openers;
struct wb_buffer;

/* Kind of item queued in a window's row of the registry. */
enum opener_parcel_kind {
	OPENER_PARCEL_POST,
	OPENER_PARCEL_NAVIGATE,
	/* A message for a bridge between message ports, which a new document does not drop. */
	OPENER_PARCEL_PORT
};

/* What a document's Cross-Origin-Opener-Policy says of the windows it may share a group with. */
enum opener_policy {
	OPENER_POLICY_NONE,
	OPENER_POLICY_SAME_ORIGIN,
	OPENER_POLICY_SAME_ORIGIN_ALLOW_POPUPS,
	OPENER_POLICY_NOOPENER_ALLOW_POPUPS
};

/*
 * The document a window begins, told to opener_publish.
 *
 * origin is a text equal for two documents of one origin; NULL or an empty
 * one is an origin of the document's own, equal to no other.  redirected says
 * a redirect led to the document, hop_policy that a response on the way had
 * a policy, and blank that the document is about:blank.  url is the document's
 * address without its user name and password (NULL: not told).
 */
struct opener_arrival {
	enum opener_policy policy;
	const char *origin;
	int redirected;
	int hop_policy;
	int blank;
	const char *url;
};

/*
 * One message or navigation handed through the registry.
 *
 * Ownership of payload transfers to the registry when passed to opener_post
 * or opener_send, including when the call refuses or drops the item, and
 * transfers back to the caller when opener_take returns 1.  The registry
 * invokes release outside its lock.  sender and group are populated by the
 * registry from the sending window's row.  release may be called on any thread
 * (the sender's, the receiver's, or the one that destroys the instance), so a
 * payload must not depend on a JavaScript heap or on a particular thread.
 * confined says that the asking document may navigate no window but those it
 * opened.
 */
struct opener_parcel {
	enum opener_parcel_kind kind;
	size_t bytes;
	int confined;
	uint64_t sender;
	uint64_t group;
	void *payload;
	void (*release)(void *payload);
};

/* Creates and destroys an instance's window registry. */
int view_openers_create(struct view_openers **openers);
void view_openers_destroy(struct view_openers *openers);

/* Enters a view into the registry (claiming a reservation if present) and removes it on leave. */
int opener_enter(struct view_openers *openers, uint64_t reserved, void (*ring)(void *context), void *context);
void opener_leave(struct view_openers *openers, void *context);

/* Reserves a window row in the caller's group and drops an unclaimed reservation. */
int opener_reserve(struct view_openers *openers, void *context, uint64_t *number);
void opener_drop(struct view_openers *openers, uint64_t number);

/*
 * Updates a window's document lifecycle state in the registry.  In
 * opener_publish, arrival NULL is a document with no policy and an origin of
 * its own; the window may get a new number and group.  Returns 1 when the
 * document parted the window from the others, else 0.
 */
int opener_publish(struct view_openers *openers, void *context, const struct opener_arrival *arrival);
void opener_shown(struct view_openers *openers, void *context);
void opener_lost(struct view_openers *openers, void *context, int page_left);
/* Tells whether no other window of the registry can reach the context's (it is alone in its group). */
int opener_alone(struct view_openers *openers, void *context);

/* A number no other bridge between two windows' message ports of the instance ever has. */
uint64_t opener_bridge(struct view_openers *openers);

/*
 * Queues a post (or, when parcel's kind is OPENER_PARCEL_PORT, a bridge's message) or a pending navigation for another
 * window in the same group, and takes the next deliverable item.
 */
int opener_post(struct view_openers *openers, void *context, uint64_t number, struct opener_parcel *parcel);
int opener_send(struct view_openers *openers, void *context, uint64_t number, struct opener_parcel *parcel);
int opener_take(struct view_openers *openers, void *context, struct opener_parcel *parcel);

/* Tells where the document a window shows is now (a move inside the document), and how many entries its history has. */
void opener_place(struct view_openers *openers, void *context, const char *url, uint32_t steps);

/* Whether the window a number names is closed as the caller sees it (0: the caller's own), and whether the caller's window is its opener. */
int opener_closed(struct view_openers *openers, const void *context, uint64_t number);
int opener_is_mine(struct view_openers *openers, const void *context, uint64_t number);

/*
 * Appends the address of the document a window shows, for a caller whose
 * document has the same origin (a text as opener_arrival's).  Returns 0,
 * ENOENT (no such window), EACCES (another origin), or ENOMEM.
 */
int opener_url(struct view_openers *openers, const void *context, uint64_t number, const char *origin, struct wb_buffer *out);

/* The number of the caller's opener (0: none), and the end of that tie: the caller's own (0), or that of a window it opened which has shown no document yet. */
uint64_t opener_read(struct view_openers *openers, const void *context);
int opener_disown(struct view_openers *openers, const void *context, uint64_t number);

/*
 * Asks that a window close (0: the caller's own), and takes, once, that the
 * caller's was asked to, after the posts that came before.  Returns 0,
 * ENOENT, or EACCES.
 */
int opener_close(struct view_openers *openers, const void *context, uint64_t number, const char *origin);
int opener_close_asked(struct view_openers *openers, const void *context);

#endif
