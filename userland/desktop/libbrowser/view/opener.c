/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of an instance's top-level windows and their cross-window
 * message and navigation queues (view/opener.h).
 *
 * Each row tracks one top-level window across document replacements: from
 * reservation (RESERVED) or view entry (OPENING) through its first published
 * document (LIVE) and close decision (CLOSING) until the view leaves.  Post
 * parcels are queued in FIFO order as a linked list so that dropping a queue
 * detaches the chain under the lock in constant time and releases payloads
 * after unlocking.  At most one navigation parcel is remembered per row, with
 * each newer navigation replacing the earlier one.  A published document whose
 * policy parts its window from the others gives the row a new number and a
 * new group.
 *
 * A row also keeps the address of the document it shows and how many entries
 * its history has, and whether it was asked to close; who may read, navigate
 * or close a window is judged here, under the same lock as what it reads.
 *
 * Every wake callback ring(context) runs while the registry lock is held so
 * that once opener_leave removes a row and unlocks, no later ring can ever
 * reach that context.
 */

#include "view/opener.h"
#include "base/thread.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Lifecycle state of one top-level window row. */
enum opener_state {
	/* Reserved for a pending open; no view has joined yet. */
	OPENER_RESERVED,
	/* View has joined, but no document has been published yet. */
	OPENER_OPENING,
	/* At least one document has been published. */
	OPENER_LIVE,
	/* Window has been marked to close. */
	OPENER_CLOSING
};

/*
 * One queued post parcel in a row's FIFO list.
 *
 * Allocated when a post is accepted by opener_post and freed outside the
 * registry lock when taken, discarded on document transition, or removed on
 * leave/destroy.
 */
struct opener_post_node {
	struct opener_parcel parcel;
	struct opener_post_node *next;
};

/*
 * What the registry keeps of one document to judge the next one by: its
 * policy and its origin.  An empty origin is one of the document's own, equal
 * to no other; a zeroed record is a document with no policy and such an origin.
 */
struct opener_document {
	enum opener_policy policy;
	char origin[OPENER_ORIGIN_MAX];
};

/*
 * One top-level window tracked by the registry.
 *
 * number and group are monotonic non-zero identifiers, replaced together when
 * a document parts the window from the others.  creator is the opening
 * window's number (0 for an independent window, and after parting), opener is
 * the currently visible opener number (clearable), and made marks a
 * script-opened window permanently.  ring and context are NULL while state is
 * RESERVED.  held suppresses delivery until the published document is shown.  post_head,
 * post_tail, post_count, and post_bytes hold the FIFO queue of post parcels;
 * has_nav and nav hold at most one pending navigation parcel, whose bytes are
 * not counted in post_bytes.
 *
 * shown is the document the window shows (for a reservation, the one the
 * asking window showed), and coming the published one that is not shown yet,
 * present while has_coming is set.  settled becomes 1 once a document other
 * than about:blank has been shown; while it is 0 the arriving document is the
 * window's first.
 *
 * url goes with shown, and coming_url with coming (has_coming_url says one was
 * told, though it may be NULL when its copy could not be made); url is NULL
 * when nothing is known of the address.  steps is the number of entries of the
 * window's history.  close_asked is set once a close was granted and until the
 * window took it, and close_left counts the posts queued before it that are
 * still to be taken.
 */
struct opener_window {
	uint64_t number;
	uint64_t group;
	uint64_t creator;
	uint64_t opener;
	int made;
	enum opener_state state;
	void (*ring)(void *context);
	void *context;
	int held;
	struct opener_post_node *post_head;
	struct opener_post_node *post_tail;
	size_t post_count;
	size_t post_bytes;
	int has_nav;
	struct opener_parcel nav;
	struct opener_document shown;
	struct opener_document coming;
	int has_coming;
	int settled;
	char *url;
	char *coming_url;
	int has_coming_url;
	uint32_t steps;
	int close_asked;
	size_t close_left;
};

/*
 * The window registry owned by one browser instance.
 *
 * lock protects windows, next_number, next_group, next_bridge, and total_bytes.
 * next_number and next_group start at 1 and only increase, on successful
 * row insertion and when a window is parted.  total_bytes is the sum, across
 * all rows, of post_bytes and of the bytes of the remembered navigation.
 */
struct view_openers {
	struct wb_mutex lock;
	struct wb_vector windows;
	uint64_t next_number;
	uint64_t next_group;
	/* The number of the next bridge between two windows' message ports. */
	uint64_t next_bridge;
	size_t total_bytes;
};

static struct opener_window *opener_row_of(struct view_openers *openers, const void *context);
static struct opener_window *opener_find_reserved(struct view_openers *openers, uint64_t number);
static struct opener_window *opener_find_other(struct view_openers *openers, const struct opener_window *own, uint64_t number);
static void opener_remove(struct view_openers *openers, struct opener_window *window);
static void opener_count_waiting(struct view_openers *openers, uint64_t creator, size_t *creator_waiting, size_t *total_waiting);
static struct opener_post_node *opener_detach_posts(struct view_openers *openers, struct opener_window *window, int all);
static int opener_detach_nav(struct view_openers *openers, struct opener_window *window, struct opener_parcel *parcel);
static int opener_nav_fits(const struct view_openers *openers, const struct opener_window *target, size_t bytes);
static int opener_post_fits(const struct view_openers *openers, const struct opener_window *target, size_t bytes);
static void opener_parcel_free(const struct opener_parcel *parcel);
static void opener_posts_free(struct opener_post_node *head);
static void opener_ring_if_ready(const struct opener_window *window);
static void opener_document_set(struct opener_document *document, const struct opener_arrival *arrival);
static int opener_origin_same(const struct opener_document *a, const struct opener_document *b);
static int opener_document_is(const struct opener_document *document, const char *origin);
static int opener_severs(const struct opener_window *window, const struct opener_document *coming, int redirected, int hop_policy);
static int opener_sever(struct view_openers *openers, struct opener_window *window, struct opener_parcel *trash);

/*
 * Creates an empty window registry for an instance.
 *
 * Returns 0 on success, ENOMEM on allocation failure, or the mutex
 * initialization error.
 */
int
view_openers_create(
	struct view_openers **openers)
{
	struct view_openers *made;
	int error;

	/* Clears the output before allocating the registry record. */
	*openers = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Initializes the mutex protecting all rows and counters. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Initializes the empty row table; 0 is reserved to mean no window or group. */
	wb_vector_init(&made->windows, sizeof(struct opener_window));
	made->next_number = 1U;
	made->next_group = 1U;
	made->next_bridge = 1U;
	made->total_bytes = 0U;

	/* Succeeded: the caller owns the new registry. */
	*openers = made;
	return 0;
}

/*
 * Destroys a window registry and releases all remaining queued parcels.
 *
 * Payload release callbacks run after releasing the registry lock.
 */
void
view_openers_destroy(
	struct view_openers *openers)
{
	struct wb_vector rows;
	struct opener_window *window;
	size_t index;

	/* Ignores a registry that was never created. */
	if (openers == NULL)
		return;

	/* Detaches the entire row table under the lock so releases run unlocked. */
	wb_mutex_lock(&openers->lock);

	rows = openers->windows;
	wb_vector_init(&openers->windows, sizeof(struct opener_window));
	openers->total_bytes = 0U;

	wb_mutex_unlock(&openers->lock);

	/* Releases every queued post and pending navigation outside the lock. */
	for (index = 0U; index < rows.count; index++) {
		window = wb_vector_at(&rows, index);

		/* Releases any remembered navigation held on this row. */
		if (window->has_nav)
			opener_parcel_free(&window->nav);

		/* Releases all queued posts held on this row. */
		opener_posts_free(window->post_head);

		/* Frees the addresses the row keeps. */
		free(window->url);
		free(window->coming_url);
	}

	/* Frees the detached row storage, the lock, and the registry record. */
	wb_vector_release(&rows);
	wb_mutex_destroy(&openers->lock);
	free(openers);
}

/*
 * Registers a view in the window registry under its opaque context.
 *
 * If reserved names an existing RESERVED row, the view claims that row and
 * moves it to OPENING while preserving its group, creator, opener, made flag,
 * and any pending navigation.  Otherwise, a fresh row and group are created.
 * Delivery starts held until opener_shown is called.  Returns 0 or ENOMEM.
 */
int
opener_enter(
	struct view_openers *openers,
	uint64_t reserved,
	void (*ring)(void *context),
	void *context)
{
	struct opener_window *window;
	struct opener_window made;
	int error;

	/* Rejects invalid arguments before taking the lock. */
	if (openers == NULL || context == NULL)
		return EINVAL;

	/* Claims the reservation if still RESERVED, or inserts a new independent row. */
	error = 0;
	wb_mutex_lock(&openers->lock);

	window = NULL;
	if (reserved != 0U)
		window = opener_find_reserved(openers, reserved);
	if (window != NULL) {
		window->state = OPENER_OPENING;
		if (window->close_asked)
			window->state = OPENER_CLOSING;
		window->ring = ring;
		window->context = context;

		/* Delivery stays held until the first document is shown. */
		window->held = 1;
	} else {
		memset(&made, 0, sizeof(made));
		made.number = openers->next_number;
		made.group = openers->next_group;
		made.state = OPENER_OPENING;
		made.ring = ring;
		made.context = context;

		/* Delivery stays held until the first document is shown. */
		made.held = 1;
		error = wb_vector_push(&openers->windows, &made);
		if (error == 0) {
			/* Advances both monotonic counters only after insertion succeeds. */
			openers->next_number++;
			openers->next_group++;
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports allocation failure when inserting a new row. */
	if (error != 0)
		return error;

	/* Succeeded: the view now has an OPENING row in the registry. */
	return 0;
}

/*
 * Removes a view's row and discards its queued parcels.
 *
 * Because every ring call occurs under the registry lock, no ring for context
 * can be invoked after this function returns.
 */
void
opener_leave(
	struct view_openers *openers,
	void *context)
{
	struct opener_window *window;
	struct opener_post_node *trash_posts;
	struct opener_parcel trash_nav;
	int has_trash_nav;

	/* Ignores a missing registry or context. */
	if (openers == NULL || context == NULL)
		return;

	/* Detaches the row's queued items and removes the row under the lock. */
	trash_posts = NULL;
	has_trash_nav = 0;
	memset(&trash_nav, 0, sizeof(trash_nav));
	wb_mutex_lock(&openers->lock);

	window = opener_row_of(openers, context);
	if (window != NULL) {
		trash_posts = opener_detach_posts(openers, window, 1);
		has_trash_nav = opener_detach_nav(openers, window, &trash_nav);
		opener_remove(openers, window);
	}

	wb_mutex_unlock(&openers->lock);

	/* Releases a detached pending navigation outside the lock. */
	if (has_trash_nav)
		opener_parcel_free(&trash_nav);

	/* Releases all detached post parcels outside the lock. */
	opener_posts_free(trash_posts);
}

/*
 * Reserves a new RESERVED row in the calling window's group.
 *
 * The reserved row records the calling window as both creator and opener and
 * permanently marks the window as script-made.  Returns 0 with the reserved
 * number, ENOENT if context has no row, EAGAIN if delivery is held or pending
 * window limits are reached, or ENOMEM.
 */
int
opener_reserve(
	struct view_openers *openers,
	void *context,
	uint64_t *number)
{
	struct opener_window *asking;
	struct opener_window made;
	char *url;
	size_t creator_waiting;
	size_t total_waiting;
	int error;

	/* Validates the output slot and initializes it to zero. */
	if (number == NULL)
		return EINVAL;

	/* Rejects a missing registry or context before taking the lock. */
	*number = 0U;
	if (openers == NULL || context == NULL)
		return ENOENT;

	/* Checks the calling row, its hold state, and pending window limits under lock. */
	error = 0;
	creator_waiting = 0U;
	total_waiting = 0U;
	wb_mutex_lock(&openers->lock);

	asking = opener_row_of(openers, context);
	if (asking == NULL) {
		error = ENOENT;
	} else if (asking->held) {
		error = EAGAIN;
	} else {
		opener_count_waiting(openers, asking->number, &creator_waiting, &total_waiting);
		if (creator_waiting >= OPENER_WAITING_PER_CREATOR ||
		    total_waiting >= OPENER_WAITING_MAX)
			error = EAGAIN;
	}

	/* Appends the RESERVED row; asking must not be dereferenced after push. */
	if (error == 0) {
		memset(&made, 0, sizeof(made));
		made.number = openers->next_number;
		made.group = asking->group;
		made.creator = asking->number;
		made.opener = asking->number;
		made.made = 1;
		made.state = OPENER_RESERVED;
		made.held = 1;

		/* The new window's first document is judged by what the asking one shows. */
		made.shown = asking->shown;

		/* It is at about:blank until a document of its own shows. */
		url = strdup("about:blank");
		made.url = url;
		error = ENOMEM;
		if (url != NULL)
			error = wb_vector_push(&openers->windows, &made);
		if (error != 0)
			free(url);
		if (error == 0) {
			/* Advances the monotonic window number only after insertion succeeds. */
			openers->next_number++;
			*number = made.number;
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports why the reservation could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: *number holds the new RESERVED window number. */
	return 0;
}

/*
 * Discards an unclaimed RESERVED row by number.
 *
 * Rows that are no longer RESERVED (already claimed or already dropped) are
 * left untouched, so dropping the same number twice is harmless.
 */
void
opener_drop(
	struct view_openers *openers,
	uint64_t number)
{
	struct opener_window *window;
	struct opener_post_node *trash_posts;
	struct opener_parcel trash_nav;
	int has_trash_nav;

	/* Ignores a missing registry or zero window number. */
	if (openers == NULL || number == 0U)
		return;

	/* Removes the row only while it is still RESERVED and detaches any pending navigation. */
	trash_posts = NULL;
	has_trash_nav = 0;
	memset(&trash_nav, 0, sizeof(trash_nav));
	wb_mutex_lock(&openers->lock);

	window = opener_find_reserved(openers, number);
	if (window != NULL) {
		trash_posts = opener_detach_posts(openers, window, 1);
		has_trash_nav = opener_detach_nav(openers, window, &trash_nav);
		opener_remove(openers, window);
	}

	wb_mutex_unlock(&openers->lock);

	/* Releases any detached pending navigation outside the registry lock. */
	if (has_trash_nav)
		opener_parcel_free(&trash_nav);

	/* Releases any detached post parcels outside the registry lock. */
	opener_posts_free(trash_posts);
}

/*
 * Marks the start of a new document before its first script runs.
 *
 * Moves OPENING to LIVE (preserving CLOSING), sets held so delivery waits
 * until the document is shown, discards queued post parcels meant for the
 * earlier document, and keeps any pending navigation parcel.  When the
 * policies of the earlier and the arriving document part the window from the
 * others, the row also gets a new number and group and the pending navigation
 * is discarded.  An about:blank arriving before any other document was shown
 * is not judged.
 */
int
opener_publish(
	struct view_openers *openers,
	void *context,
	const struct opener_arrival *arrival)
{
	/* The arrival of a document that nothing is told about: no policy, an origin of its own. */
	static const struct opener_arrival plain;
	struct opener_window *window;
	struct opener_post_node *trash_posts;
	struct opener_parcel trash_nav;
	int has_trash_nav;
	int parts;

	/* Ignores a missing registry or context. */
	if (openers == NULL || context == NULL)
		return 0;

	/* A document that is not told about counts as the plain one. */
	if (arrival == NULL)
		arrival = &plain;

	/* Transitions state, enables hold, detaches queued posts, and judges the document under lock. */
	trash_posts = NULL;
	has_trash_nav = 0;
	parts = 0;
	memset(&trash_nav, 0, sizeof(trash_nav));
	wb_mutex_lock(&openers->lock);

	window = opener_row_of(openers, context);
	if (window != NULL) {
		if (window->state != OPENER_CLOSING)
			window->state = OPENER_LIVE;

		/* Holds queued items until the published document becomes shown. */
		window->held = 1;
		trash_posts = opener_detach_posts(openers, window, 0);

		/* The address comes with the document, and takes the shown one's place when the document shows. */
		free(window->coming_url);
		window->coming_url = NULL;
		if (arrival->url != NULL)
			window->coming_url = strdup(arrival->url);
		window->has_coming_url = 1;

		/* The about:blank a window starts with is not judged; any other document may part the window. */
		window->has_coming = 0;
		if (!arrival->blank || window->settled) {
			opener_document_set(&window->coming, arrival);
			window->has_coming = 1;
			parts = opener_severs(window, &window->coming, arrival->redirected, arrival->hop_policy);
			if (parts)
				has_trash_nav = opener_sever(openers, window, &trash_nav);
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Releases a navigation discarded by parting outside the registry lock. */
	if (has_trash_nav)
		opener_parcel_free(&trash_nav);

	/* Releases discarded post payloads outside the registry lock. */
	opener_posts_free(trash_posts);

	/* Succeeded: whether the window stands apart from the others now. */
	return parts;
}

/*
 * Marks the published document as shown and resumes delivery.
 *
 * Clears held and wakes the view if a navigation or post parcel is waiting.
 */
void
opener_shown(
	struct view_openers *openers,
	void *context)
{
	struct opener_window *window;

	/* Ignores a missing registry or context. */
	if (openers == NULL || context == NULL)
		return;

	/* Clears the hold and rings while the lock keeps the row and context alive. */
	wb_mutex_lock(&openers->lock);

	window = opener_row_of(openers, context);
	if (window != NULL) {
		/* Delivery may proceed for the shown document now. */
		window->held = 0;

		/* The shown document is the one the next is judged by. */
		if (window->has_coming) {
			window->shown = window->coming;
			window->settled = 1;
			window->has_coming = 0;
		}

		/* The address changes with the origin it goes with, under the same lock. */
		if (window->has_coming_url) {
			free(window->url);
			window->url = window->coming_url;
			window->coming_url = NULL;
			window->has_coming_url = 0;
		}

		opener_ring_if_ready(window);
	}

	wb_mutex_unlock(&openers->lock);
}

/*
 * Handles a published document that disappeared before being shown.
 *
 * Discards queued posts meant for the lost document while preserving any
 * pending navigation.  If an earlier page remains shown (page_left != 0),
 * delivery resumes and rings if an item awaits; otherwise delivery stays held
 * and a LIVE window reverts to OPENING.
 */
void
opener_lost(
	struct view_openers *openers,
	void *context,
	int page_left)
{
	struct opener_window *window;
	struct opener_post_node *trash_posts;

	/* Ignores a missing registry or context. */
	if (openers == NULL || context == NULL)
		return;

	/* Discards posts and restores state or resumes delivery under lock. */
	trash_posts = NULL;
	wb_mutex_lock(&openers->lock);

	window = opener_row_of(openers, context);
	if (window != NULL) {
		trash_posts = opener_detach_posts(openers, window, 0);

		/* The lost document is never judged by; the earlier one still is. */
		window->has_coming = 0;
		free(window->coming_url);
		window->coming_url = NULL;
		window->has_coming_url = 0;
		if (page_left) {
			/* The previous page remains visible, so delivery resumes for it. */
			window->held = 0;
			opener_ring_if_ready(window);
		} else {
			/* No page is visible yet; keep delivery held and revert LIVE to OPENING. */
			window->held = 1;
			if (window->state == OPENER_LIVE)
				window->state = OPENER_OPENING;
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Releases discarded post payloads outside the registry lock. */
	opener_posts_free(trash_posts);
}

/*
 * Enqueues a post parcel (or a bridge's message, when parcel's kind says so)
 * onto a target window in the same group.
 *
 * Ownership of parcel's payload always transfers to the registry; on any
 * error or drop the payload is released after dropping the lock.  Only
 * targets in LIVE or CLOSING state accept posts.  Returns 0, ENOENT, ENOBUFS,
 * or ENOMEM.
 */
int
opener_post(
	struct view_openers *openers,
	void *context,
	uint64_t number,
	struct opener_parcel *parcel)
{
	struct opener_parcel taken;
	struct opener_window *own;
	struct opener_window *target;
	struct opener_post_node *node;
	int fits;
	int error;

	/* Requires a parcel descriptor. */
	if (parcel == NULL)
		return EINVAL;

	/* Takes ownership of the parcel payload immediately. */
	taken = *parcel;
	parcel->payload = NULL;
	parcel->release = NULL;
	if (taken.kind != OPENER_PARCEL_PORT)
		taken.kind = OPENER_PARCEL_POST;

	/* Rejects a missing registry or sender context, releasing the payload. */
	if (openers == NULL || context == NULL) {
		opener_parcel_free(&taken);
		return ENOENT;
	}

	/* Looks up both windows, checks state and bounds, and enqueues under lock. */
	error = 0;
	node = NULL;
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	target = opener_find_other(openers, own, number);
	if (target == NULL) {
		error = ENOENT;
	} else if (target->state != OPENER_LIVE && target->state != OPENER_CLOSING) {
		error = ENOENT;
	} else {
		fits = opener_post_fits(openers, target, taken.bytes);
		if (!fits)
			error = ENOBUFS;
	}

	/* Allocates the queue node and appends it in FIFO order when accepted. */
	if (error == 0) {
		node = malloc(sizeof(*node));
		if (node == NULL) {
			error = ENOMEM;
		} else {
			taken.sender = own->number;
			taken.group = own->group;
			node->parcel = taken;
			node->next = NULL;
			if (target->post_tail != NULL) {
				target->post_tail->next = node;
			} else {
				target->post_head = node;
			}
			target->post_tail = node;

			/* Tracks per-window and instance-wide queued post volume. */
			target->post_count++;
			target->post_bytes += taken.bytes;
			openers->total_bytes += taken.bytes;
			opener_ring_if_ready(target);
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Releases the unqueued payload outside the lock on failure. */
	if (error != 0) {
		opener_parcel_free(&taken);
		return error;
	}

	/* Succeeded: the target's post queue owns the parcel now. */
	return 0;
}

/*
 * Reports a number for a bridge between message ports of two windows of the
 * instance.  It is never 0 and no other bridge ever has it.
 */
uint64_t
opener_bridge(
	struct view_openers *openers)
{
	uint64_t number;

	/* The next of a counter that only goes on. */
	wb_mutex_lock(&openers->lock);

	number = openers->next_bridge;
	openers->next_bridge++;

	wb_mutex_unlock(&openers->lock);

	/* Succeeded: the number is the caller's. */
	return number;
}

/*
 * Stores a navigation parcel for a target window in the same group.
 *
 * At most one pending navigation is retained per target row; a newer call
 * replaces and releases the earlier navigation outside the lock.  Accepted
 * when the target is RESERVED, OPENING, or LIVE, and its bytes fit within the
 * instance limit in place of the earlier navigation's.  The sender must have
 * opened the target, or the target must be its opener and the parcel not
 * confined.  Returns 0, ENOENT, EACCES, or ENOBUFS; a refused call leaves the
 * earlier navigation in place.
 */
int
opener_send(
	struct view_openers *openers,
	void *context,
	uint64_t number,
	struct opener_parcel *parcel)
{
	struct opener_parcel taken;
	struct opener_parcel replaced;
	struct opener_window *own;
	struct opener_window *target;
	int has_replaced;
	int fits;
	int error;

	/* Requires a parcel descriptor. */
	if (parcel == NULL)
		return EINVAL;

	/* Takes ownership of the parcel payload immediately. */
	taken = *parcel;
	parcel->payload = NULL;
	parcel->release = NULL;
	taken.kind = OPENER_PARCEL_NAVIGATE;

	/* Rejects a missing registry or sender context, releasing the payload. */
	if (openers == NULL || context == NULL) {
		opener_parcel_free(&taken);
		return ENOENT;
	}

	/* Looks up both windows, checks state, and installs the navigation under lock. */
	error = 0;
	has_replaced = 0;
	memset(&replaced, 0, sizeof(replaced));
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	target = opener_find_other(openers, own, number);
	if (target == NULL) {
		error = ENOENT;
	} else if (target->creator != own->number &&
		   (own->opener != target->number || taken.confined)) {
		/* Only the window it opened may be navigated, and its opener by a document not confined. */
		error = EACCES;
	} else if (target->state != OPENER_RESERVED &&
		   target->state != OPENER_OPENING &&
		   target->state != OPENER_LIVE) {
		error = ENOENT;
	} else {
		fits = opener_nav_fits(openers, target, taken.bytes);
		if (!fits) {
			error = ENOBUFS;
		} else {
			/* The navigation it replaces goes, and its bytes are counted out before the new ones. */
			taken.sender = own->number;
			taken.group = own->group;
			has_replaced = opener_detach_nav(openers, target, &replaced);
			target->nav = taken;
			target->has_nav = 1;
			openers->total_bytes += taken.bytes;
			opener_ring_if_ready(target);
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Releases a superseded pending navigation outside the lock. */
	if (has_replaced)
		opener_parcel_free(&replaced);

	/* Releases the rejected navigation payload outside the lock. */
	if (error != 0) {
		opener_parcel_free(&taken);
		return error;
	}

	/* Succeeded: the target row holds the pending navigation. */
	return 0;
}

/*
 * Takes the next deliverable parcel from the calling view's row.
 *
 * Returns 0 while delivery is held or when no matching item is queued.
 * Otherwise returns 1 with ownership of parcel transferred to the caller,
 * preferring the remembered navigation ahead of the FIFO post queue.  Items
 * whose recorded group no longer matches the row's current group are dropped
 * and released outside the lock; the sender's row is not consulted.
 */
int
opener_take(
	struct view_openers *openers,
	void *context,
	struct opener_parcel *parcel)
{
	struct opener_window *window;
	struct opener_post_node *node;
	struct opener_post_node *taken_node;
	struct opener_post_node *trash_head;
	struct opener_post_node *trash_tail;
	struct opener_parcel trash_nav;
	int has_trash_nav;
	int found;

	/* Requires an output parcel descriptor. */
	if (parcel == NULL)
		return 0;

	/* Clears the output parcel before checking registry and context. */
	memset(parcel, 0, sizeof(*parcel));
	if (openers == NULL || context == NULL)
		return 0;

	/* Dequeues the first matching item under lock, collecting stale items to release later. */
	taken_node = NULL;
	trash_head = NULL;
	trash_tail = NULL;
	has_trash_nav = 0;
	memset(&trash_nav, 0, sizeof(trash_nav));
	found = 0;
	wb_mutex_lock(&openers->lock);

	window = opener_row_of(openers, context);
	if (window != NULL && !window->held) {
		/* Delivers the remembered navigation ahead of queued posts when its group matches. */
		if (window->has_nav) {
			if (window->nav.group == window->group) {
				found = opener_detach_nav(openers, window, parcel);
			} else {
				has_trash_nav = opener_detach_nav(openers, window, &trash_nav);
			}
		}

		/* Scans the FIFO post queue until a parcel of the current group is found. */
		while (!found && window->post_head != NULL) {
			node = window->post_head;
			window->post_head = node->next;
			if (window->post_head == NULL)
				window->post_tail = NULL;

			/* Detaches the node and updates per-window and instance byte totals. */
			node->next = NULL;
			window->post_count--;
			if (window->close_left != 0U)
				window->close_left--;
			window->post_bytes -= node->parcel.bytes;
			openers->total_bytes -= node->parcel.bytes;

			/* Returns a post matching the current group; otherwise chains it for unlocked release. */
			if (node->parcel.group == window->group) {
				*parcel = node->parcel;
				taken_node = node;
				found = 1;
			} else {
				if (trash_tail != NULL) {
					trash_tail->next = node;
				} else {
					trash_head = node;
				}
				trash_tail = node;
			}
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Frees the taken node container outside the lock. */
	free(taken_node);

	/* Releases any group-mismatched navigation payload outside the lock. */
	if (has_trash_nav)
		opener_parcel_free(&trash_nav);

	/* Releases all group-mismatched post payloads outside the lock. */
	opener_posts_free(trash_head);

	/* Reports whether a deliverable parcel was returned to the caller. */
	if (found)
		return 1;

	/* Succeeded: no deliverable parcel is queued right now. */
	return 0;
}

/*
 * Tells whether the context's window is alone in its group of mutually
 * reachable windows: no other row has its group, whatever that row's state.
 * A context with no row is not told to be alone.
 */
int
opener_alone(
	struct view_openers *openers,
	void *context)
{
	const struct opener_window *own;
	const struct opener_window *window;
	size_t index;
	int alone;

	/* A missing registry or context tells nothing. */
	if (openers == NULL || context == NULL)
		return 0;

	/* Looks for another row of the caller's group. */
	wb_mutex_lock(&openers->lock);
	own = opener_row_of(openers, context);
	alone = own != NULL;
	for (index = 0U; alone && index < openers->windows.count; index++) {
		window = wb_vector_at(&openers->windows, index);
		if (window != own && window->group == own->group)
			alone = 0;
	}
	wb_mutex_unlock(&openers->lock);

	/* Reports what was found. */
	return alone;
}

/*
 * Keeps where the document a window shows is now and how many entries its
 * history has.
 *
 * The address of a published document that is not shown yet is not touched.
 * An address that cannot be copied is left unknown.
 */
void
opener_place(
	struct view_openers *openers,
	void *context,
	const char *url,
	uint32_t steps)
{
	struct opener_window *window;

	/* Ignores a missing registry or context. */
	if (openers == NULL || context == NULL)
		return;

	/* Takes the new address and count on the row. */
	wb_mutex_lock(&openers->lock);

	window = opener_row_of(openers, context);
	if (window != NULL) {
		free(window->url);
		window->url = NULL;
		if (url != NULL)
			window->url = strdup(url);
		window->steps = steps;
	}

	wb_mutex_unlock(&openers->lock);
}

/*
 * Tells whether the window a number names is closed as the caller sees it: no
 * window of the caller's group has that number, or it is closing or was asked
 * to close.  A caller with no row sees every window closed.
 */
int
opener_closed(
	struct view_openers *openers,
	const void *context,
	uint64_t number)
{
	const struct opener_window *own;
	const struct opener_window *target;
	int closed;

	/* A missing registry or context sees nothing open. */
	if (openers == NULL || context == NULL)
		return 1;

	/* Looks the number up as the caller sees it. */
	wb_mutex_lock(&openers->lock);

	/* Number 0 is the caller's own window. */
	own = opener_row_of(openers, context);
	target = number == 0U ? own : opener_find_other(openers, own, number);
	closed = 1;
	if (target != NULL && target->state != OPENER_CLOSING && !target->close_asked)
		closed = 0;

	wb_mutex_unlock(&openers->lock);

	/* Reports what was found. */
	return closed;
}

/*
 * Tells whether the caller's window is the opener of the window a number names.
 */
int
opener_is_mine(
	struct view_openers *openers,
	const void *context,
	uint64_t number)
{
	const struct opener_window *own;
	const struct opener_window *target;
	int mine;

	/* A missing registry or context opened nothing. */
	if (openers == NULL || context == NULL)
		return 0;

	/* The tie is the opener number of the other row. */
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	target = opener_find_other(openers, own, number);
	mine = 0;
	if (target != NULL && target->opener == own->number)
		mine = 1;

	wb_mutex_unlock(&openers->lock);

	/* Reports what was found. */
	return mine;
}

/*
 * Appends the address of the document a window shows, for a caller whose
 * document has the same origin.  The origin is compared and the address copied
 * under one lock, so they are of one document.
 *
 * Returns 0, ENOENT (no such window), EACCES (another origin), or ENOMEM (also
 * for an address that is not known).
 */
int
opener_url(
	struct view_openers *openers,
	const void *context,
	uint64_t number,
	const char *origin,
	struct wb_buffer *out)
{
	const struct opener_window *own;
	const struct opener_window *target;
	int same;
	int error;

	/* A missing registry or context names no window. */
	if (openers == NULL || context == NULL)
		return ENOENT;

	/* Judges the caller and copies the address. */
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	target = opener_find_other(openers, own, number);
	if (target == NULL) {
		error = ENOENT;
	} else {
		same = opener_document_is(&target->shown, origin);
		if (!same) {
			error = EACCES;
		} else if (target->url == NULL) {
			error = ENOMEM;
		} else {
			error = wb_buffer_append_string(out, target->url);
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports why the address was not told. */
	if (error != 0)
		return error;

	/* Succeeded: the address is appended. */
	return 0;
}

/*
 * Tells the number of the caller's opener, or 0 when it has none or that
 * window is gone.
 */
uint64_t
opener_read(
	struct view_openers *openers,
	const void *context)
{
	const struct opener_window *own;
	const struct opener_window *target;
	uint64_t number;

	/* A missing registry or context has no opener. */
	if (openers == NULL || context == NULL)
		return 0U;

	/* The opener counts only while the caller can still reach it. */
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	number = 0U;
	if (own != NULL) {
		target = opener_find_other(openers, own, own->opener);
		if (target != NULL)
			number = target->number;
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports the number. */
	return number;
}

/*
 * Ends an opener tie: the caller's own (number 0), or that of a window the
 * caller opened which has shown no document of its own yet.
 *
 * Returns 0, ENOENT (no such window), or EACCES.
 */
int
opener_disown(
	struct view_openers *openers,
	const void *context,
	uint64_t number)
{
	struct opener_window *own;
	struct opener_window *target;
	int error;

	/* A missing registry or context names no window. */
	if (openers == NULL || context == NULL)
		return ENOENT;

	/* Judges and clears the tie under one lock. */
	error = 0;
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	if (own == NULL) {
		error = ENOENT;
	} else if (number == 0U) {
		own->opener = 0U;
	} else {
		target = opener_find_other(openers, own, number);
		if (target == NULL) {
			error = ENOENT;
		} else if (target->creator != own->number || target->settled) {
			error = EACCES;
		} else {
			target->opener = 0U;
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports why the tie stays. */
	if (error != 0)
		return error;

	/* Succeeded: the tie is ended. */
	return 0;
}

/*
 * Asks that a window close (number 0: the caller's own).
 *
 * The window must be one a script opened, or have a history of at most one
 * entry, and the caller must be that window, the one that opened it, its
 * current opener, or a window of the same origin as the document it shows.
 * Once granted the window counts as closed, and it takes the asking through
 * opener_close_asked after the posts queued before it.  A window already asked
 * or closing is left as it is.
 *
 * Returns 0, ENOENT (no such window), or EACCES.
 */
int
opener_close(
	struct view_openers *openers,
	const void *context,
	uint64_t number,
	const char *origin)
{
	struct opener_window *own;
	struct opener_window *target;
	int closable;
	int allowed;
	int error;

	/* A missing registry or context names no window. */
	if (openers == NULL || context == NULL)
		return ENOENT;

	/* Judges the asking and marks the window under one lock. */
	error = 0;
	target = NULL;
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	if (own != NULL) {
		if (number == 0U)
			target = own;
		else
			target = opener_find_other(openers, own, number);
	}

	if (target == NULL) {
		error = ENOENT;
	} else if (target->state != OPENER_CLOSING && !target->close_asked) {
		/* What may be closed at all: a window a script made, or one with no history to go back through. */
		closable = 0;
		if (target->made || target->steps <= 1U)
			closable = 1;

		/* Who may ask. */
		allowed = opener_document_is(&target->shown, origin);
		if (target == own || target->creator == own->number || target->opener == own->number)
			allowed = 1;

		if (!closable || !allowed) {
			error = EACCES;
		} else {
			/* The posts queued before the asking are taken first. */
			target->close_asked = 1;
			target->close_left = target->post_count;

			/* A reservation stays so until a view joins it. */
			if (target->state != OPENER_RESERVED)
				target->state = OPENER_CLOSING;

			/* Wakes a held view too: it closes without waiting for what is held. */
			if (target->ring != NULL)
				target->ring(target->context);
		}
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports why the asking was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the window closes, or was closing already. */
	return 0;
}

/*
 * Takes, once, that the caller's window was asked to close: after the posts
 * queued before the asking were taken, or at once while delivery is held.
 */
int
opener_close_asked(
	struct view_openers *openers,
	const void *context)
{
	struct opener_window *own;
	int asked;

	/* A missing registry or context was asked nothing. */
	if (openers == NULL || context == NULL)
		return 0;

	/* Takes the mark when its time has come. */
	wb_mutex_lock(&openers->lock);

	own = opener_row_of(openers, context);
	asked = 0;
	if (own != NULL && own->close_asked && (own->held || own->close_left == 0U)) {
		own->close_asked = 0;
		asked = 1;
	}

	wb_mutex_unlock(&openers->lock);

	/* Reports what was taken. */
	return asked;
}

/* Finds the row belonging to context (registry lock held); NULL if absent. */
static struct opener_window *
opener_row_of(
	struct view_openers *openers,
	const void *context)
{
	struct opener_window *window;
	size_t index;

	/* Reserved rows carry a NULL context and never match a caller. */
	if (context == NULL)
		return NULL;

	/* Scans every row linearly for the matching context pointer. */
	for (index = 0U; index < openers->windows.count; index++) {
		window = wb_vector_at(&openers->windows, index);
		if (window->context == context)
			return window;
	}

	/* No row is associated with this context. */
	return NULL;
}

/* Finds an unclaimed RESERVED row by its window number (registry lock held). */
static struct opener_window *
opener_find_reserved(
	struct view_openers *openers,
	uint64_t number)
{
	struct opener_window *window;
	size_t index;

	/* Number 0 never names a window. */
	if (number == 0U)
		return NULL;

	/* Scans every row linearly for a RESERVED row with this number. */
	for (index = 0U; index < openers->windows.count; index++) {
		window = wb_vector_at(&openers->windows, index);
		if (window->number == number && window->state == OPENER_RESERVED)
			return window;
	}

	/* No matching RESERVED row exists. */
	return NULL;
}

/* Finds another window by number within own's group only (registry lock held). */
static struct opener_window *
opener_find_other(
	struct view_openers *openers,
	const struct opener_window *own,
	uint64_t number)
{
	struct opener_window *window;
	size_t index;

	/* Without a valid caller row or non-zero number, no target is reachable. */
	if (own == NULL || number == 0U)
		return NULL;

	/* Scans every row and exposes a row only when it shares own's group. */
	for (index = 0U; index < openers->windows.count; index++) {
		window = wb_vector_at(&openers->windows, index);
		if (window->number == number) {
			if (window->group != own->group)
				return NULL;
			return window;
		}
	}

	/* No row with this number exists in the registry. */
	return NULL;
}

/* Removes a row from the registry vector, shifting later rows down (registry lock held). */
static void
opener_remove(
	struct view_openers *openers,
	struct opener_window *window)
{
	struct opener_window *first;
	size_t index;
	size_t tail_count;

	/* Frees the addresses before the row's slot is written over. */
	free(window->url);
	free(window->coming_url);

	/* Computes the row's index inside the contiguous vector storage. */
	first = wb_vector_at(&openers->windows, 0U);
	index = (size_t)(window - first);
	tail_count = openers->windows.count - index - 1U;

	/* Shifts subsequent rows into the vacated slot. */
	if (tail_count != 0U)
		memmove(&first[index], &first[index + 1U], tail_count * sizeof(*first));

	/* Shrinks the active row count by one. */
	openers->windows.count--;
}

/* Counts RESERVED and OPENING windows created by creator and across the instance (registry lock held). */
static void
opener_count_waiting(
	struct view_openers *openers,
	uint64_t creator,
	size_t *creator_waiting,
	size_t *total_waiting)
{
	const struct opener_window *window;
	size_t index;
	size_t per_creator;
	size_t overall;

	/* Walks every row; independent windows without a creator are not counted. */
	per_creator = 0U;
	overall = 0U;
	for (index = 0U; index < openers->windows.count; index++) {
		window = wb_vector_at(&openers->windows, index);
		if (window->creator == 0U)
			continue;
		if (window->state != OPENER_RESERVED && window->state != OPENER_OPENING)
			continue;
		overall++;
		if (window->creator == creator)
			per_creator++;
	}

	/* Publishes both pending counts. */
	*creator_waiting = per_creator;
	*total_waiting = overall;
}

/*
 * Detaches a row's queued parcels and counts them off the totals (registry
 * lock held): all of them, or, when all is 0, only the posts, leaving the
 * parcels of bridges between message ports queued in their order.
 */
static struct opener_post_node *
opener_detach_posts(
	struct view_openers *openers,
	struct opener_window *window,
	int all)
{
	struct opener_post_node *head;
	struct opener_post_node *tail;
	struct opener_post_node *kept_head;
	struct opener_post_node *kept_tail;
	struct opener_post_node *node;
	struct opener_post_node *next;
	size_t kept;
	size_t kept_bytes;

	/* Splits the queue into the parcels that go and those that stay. */
	head = NULL;
	tail = NULL;
	kept_head = NULL;
	kept_tail = NULL;
	kept = 0U;
	kept_bytes = 0U;
	for (node = window->post_head; node != NULL; node = next) {
		next = node->next;
		node->next = NULL;

		/* A bridge's parcel stays for the next document unless the window goes. */
		if (!all && node->parcel.kind == OPENER_PARCEL_PORT) {
			if (kept_tail != NULL) {
				kept_tail->next = node;
			} else {
				kept_head = node;
			}
			kept_tail = node;
			kept++;
			kept_bytes += node->parcel.bytes;
			continue;
		}

		/* Every other one goes. */
		if (tail != NULL) {
			tail->next = node;
		} else {
			head = node;
		}
		tail = node;
	}

	/* The row and the instance count only what stays. */
	window->post_head = kept_head;
	window->post_tail = kept_tail;
	window->post_count = kept;
	window->close_left = kept;
	openers->total_bytes -= window->post_bytes - kept_bytes;
	window->post_bytes = kept_bytes;

	/* Succeeded: caller releases the returned chain outside the lock. */
	return head;
}

/* Takes a row's remembered navigation out and off the instance's byte total (registry lock held); returns 1 with it, 0 when there is none. */
static int
opener_detach_nav(
	struct view_openers *openers,
	struct opener_window *window,
	struct opener_parcel *parcel)
{
	/* A row without one leaves the parcel as it is. */
	if (!window->has_nav)
		return 0;

	/* Moves the parcel out and counts its bytes off the instance total. */
	*parcel = window->nav;
	openers->total_bytes -= parcel->bytes;
	window->has_nav = 0;
	memset(&window->nav, 0, sizeof(window->nav));

	/* Succeeded: the caller owns the parcel now. */
	return 1;
}

/* Reports whether a navigation of bytes fits within the instance limit in place of the row's earlier one (registry lock held). */
static int
opener_nav_fits(
	const struct view_openers *openers,
	const struct opener_window *target,
	size_t bytes)
{
	size_t used;

	/* The earlier navigation goes when the new one is taken, so its bytes do not count. */
	used = openers->total_bytes;
	if (target->has_nav)
		used -= target->nav.bytes;

	/* Enforces the instance-wide byte limit without unsigned overflow. */
	if (used > OPENER_INSTANCE_BYTES_MAX)
		return 0;
	if (bytes > OPENER_INSTANCE_BYTES_MAX - used)
		return 0;

	/* Succeeded: the navigation fits. */
	return 1;
}

/* Reports whether a post of bytes fits within per-row and instance limits (registry lock held). */
static int
opener_post_fits(
	const struct view_openers *openers,
	const struct opener_window *target,
	size_t bytes)
{
	/* Enforces the instance-wide byte limit without unsigned overflow. */
	if (openers->total_bytes > OPENER_INSTANCE_BYTES_MAX)
		return 0;
	if (bytes > OPENER_INSTANCE_BYTES_MAX - openers->total_bytes)
		return 0;

	/* An empty row queue admits one parcel up to the instance limit. */
	if (target->post_count == 0U)
		return 1;

	/* A non-empty row queue must respect both count and per-row byte limits. */
	if (target->post_count >= OPENER_QUEUE_COUNT_MAX)
		return 0;
	if (target->post_bytes > OPENER_QUEUE_BYTES_MAX)
		return 0;
	if (bytes > OPENER_QUEUE_BYTES_MAX - target->post_bytes)
		return 0;

	/* Succeeded: the post fits within every limit. */
	return 1;
}

/* Invokes the parcel's payload release callback when present (called outside registry lock). */
static void
opener_parcel_free(
	const struct opener_parcel *parcel)
{
	/* Skips release when the parcel carries no release callback. */
	if (parcel->release == NULL)
		return;

	/* Transfers payload cleanup to the caller-supplied release function. */
	parcel->release(parcel->payload);
}

/* Releases every post parcel and node in a detached FIFO chain (called outside registry lock). */
static void
opener_posts_free(
	struct opener_post_node *head)
{
	struct opener_post_node *node;
	struct opener_post_node *next;

	/* Walks the detached chain and releases each payload before freeing its node. */
	node = head;
	while (node != NULL) {
		next = node->next;
		opener_parcel_free(&node->parcel);
		free(node);
		node = next;
	}
}

/* Wakes window's view when delivery is unheld and at least one parcel awaits (registry lock held). */
static void
opener_ring_if_ready(
	const struct opener_window *window)
{
	/* Suppresses wakes while delivery is held or no ring callback is attached. */
	if (window->held || window->ring == NULL)
		return;

	/* Wakes the view if either a navigation or a post is waiting. */
	if (window->has_nav || window->post_head != NULL)
		window->ring(window->context);
}

/* Keeps a document's policy and origin; an origin that is not kept whole is left empty (registry lock held). */
static void
opener_document_set(
	struct opener_document *document,
	const struct opener_arrival *arrival)
{
	size_t length;

	/* Takes the policy, and starts from an origin of the document's own. */
	document->policy = arrival->policy;
	document->origin[0] = '\0';
	if (arrival->origin == NULL)
		return;

	/* An origin too long to keep whole is left empty. */
	length = strlen(arrival->origin);
	if (length >= OPENER_ORIGIN_MAX)
		return;

	/* Copies the whole origin with its end. */
	memcpy(document->origin, arrival->origin, length + 1U);
}

/* Reports whether two documents are of one origin; an empty origin equals none (registry lock held). */
static int
opener_origin_same(
	const struct opener_document *a,
	const struct opener_document *b)
{
	int differ;

	/* A document whose origin is its own matches nothing, not even another such one. */
	if (a->origin[0] == '\0')
		return 0;
	if (b->origin[0] == '\0')
		return 0;

	/* Compares the two texts. */
	differ = strcmp(a->origin, b->origin);
	if (differ != 0)
		return 0;

	/* Succeeded: the origins are equal. */
	return 1;
}

/* Reports whether a document is of the origin a text names; an empty or missing one is of no document (registry lock held). */
static int
opener_document_is(
	const struct opener_document *document,
	const char *origin)
{
	int differ;

	/* Neither side may be an origin of its own. */
	if (origin == NULL || origin[0] == '\0')
		return 0;
	if (document->origin[0] == '\0')
		return 0;

	/* Compares the two texts. */
	differ = strcmp(document->origin, origin);
	if (differ != 0)
		return 0;

	/* Succeeded: the document is of the origin. */
	return 1;
}

/*
 * Reports whether the arriving document parts the window from the others
 * (registry lock held).  The cases are tried in order and the first that
 * applies answers; a window that has not settled is receiving its first
 * document.
 */
static int
opener_severs(
	const struct opener_window *window,
	const struct opener_document *coming,
	int redirected,
	int hop_policy)
{
	enum opener_policy earlier;
	int same_origin;

	earlier = window->shown.policy;

	/* A response on the way that had a policy parts. */
	if (hop_policy)
		return 1;

	/* A first document that allows popups without an opener parts. */
	if (!window->settled && coming->policy == OPENER_POLICY_NOOPENER_ALLOW_POPUPS)
		return 1;

	/* A redirected first document parts when the earlier policy is same-origin or it brings a policy. */
	if (!window->settled && redirected &&
	    (earlier == OPENER_POLICY_SAME_ORIGIN || coming->policy != OPENER_POLICY_NONE))
		return 1;

	/* A first document without a policy stays with an opener that allows popups. */
	if (!window->settled && coming->policy == OPENER_POLICY_NONE &&
	    (earlier == OPENER_POLICY_SAME_ORIGIN_ALLOW_POPUPS || earlier == OPENER_POLICY_NOOPENER_ALLOW_POPUPS))
		return 0;

	/* A later redirected document parts when there was a policy before it. */
	if (window->settled && redirected && earlier != OPENER_POLICY_NONE)
		return 1;

	/* Documents without a policy stay together. */
	if (earlier == OPENER_POLICY_NONE && coming->policy == OPENER_POLICY_NONE)
		return 0;

	/* The same policy from the same origin stays together. */
	same_origin = opener_origin_same(&window->shown, coming);
	if (earlier == coming->policy && same_origin)
		return 0;

	/* Succeeded: every other pair parts. */
	return 1;
}

/*
 * Parts a window from the others (registry lock held): gives it a number and a
 * group never used, with no creator and no opener, and takes its remembered
 * navigation out.  Returns 1 with that navigation in trash, 0 when there was
 * none.
 */
static int
opener_sever(
	struct view_openers *openers,
	struct opener_window *window,
	struct opener_parcel *trash)
{
	int has_trash;

	/* The old number now names no window, so nothing sent to it arrives. */
	window->number = openers->next_number;
	openers->next_number++;

	/* The new group is this window's alone. */
	window->group = openers->next_group;
	openers->next_group++;

	/* No window opened it from here on, and it is no longer one of another's pending windows. */
	window->creator = 0U;
	window->opener = 0U;

	/* The navigation remembered from the former group goes with it. */
	has_trash = opener_detach_nav(openers, window, trash);

	/* Succeeded: says whether the caller has a parcel to release. */
	return has_trash;
}
