/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of the locks of Web Locks (see view/locks.h).
 *
 * The requests of every window are kept in one list, in the order they were
 * made (a steal is put at its front).  A name's queue is the requests of its
 * origin and name that wait, in that order: from the front, each that can be
 * granted is, and the first that cannot stops them.  A request's news goes to
 * its window as a note of two numbers through the window's own pair of
 * message port ends, so it runs in a later task of the window's thread; a
 * request whose news cannot go (its window is gone) is dropped, so that it
 * holds nothing back.
 */

#include "view/locks.h"
#include "view/remote.h"
#include "base/base.h"
#include "base/thread.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most requests of one window held or waiting, and the most bytes of a name. */
#define LOCKS_WINDOW_MAX	4096U
#define LOCKS_NAME_BYTES_MAX	65536U

/* One request: who made it, what it asks for and whether it holds it. */
struct view_lock {
	uint64_t serial;
	int mode;
	int held;
	struct view_remotes *remotes;
	struct bind_window *window;
	uint64_t end;
	struct bind_origin origin;
	uint16_t *name;
	size_t length;
	char client[BIND_LOCK_CLIENT_SIZE];
};

/* The registry: its lock, the requests (pointers, in order) and the number of the next. */
struct view_locks {
	struct wb_mutex lock;
	struct wb_vector requests;
	uint64_t next_serial;
};

static struct view_lock *locks_at(struct view_locks *locks, size_t index);
static int locks_same_name(const struct view_lock *a, const struct view_lock *b);
static void locks_remove(struct view_locks *locks, size_t index);
static void locks_free(struct view_lock *one);
static int locks_send(struct view_lock *one, int kind);
static void locks_process(struct view_locks *locks, const struct view_lock *of);
static void locks_leave_matching(struct view_locks *locks, struct view_remotes *remotes, const struct bind_window *window);
static int locks_grantable(struct view_locks *locks, const struct view_lock *one);
static struct view_lock *locks_key_copy(const struct view_lock *one);

/* Makes an empty registry. */
int
view_locks_create(
	struct view_locks **locks)
{
	struct view_locks *made;
	int error;

	/* The record and its lock; the first request is number 1. */
	*locks = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}
	wb_vector_init(&made->requests, sizeof(struct view_lock *));
	made->next_serial = 1;

	/* Succeeded: nothing is held. */
	*locks = made;
	return 0;
}

/* Lets the registry go with what is left in it. */
void
view_locks_destroy(
	struct view_locks *locks)
{
	size_t index;

	/* Nothing to let go. */
	if (locks == NULL)
		return;

	/* Each request, then the list and the lock. */
	for (index = 0; index < locks->requests.count; index++)
		locks_free(locks_at(locks, index));
	wb_vector_release(&locks->requests);
	wb_mutex_destroy(&locks->lock);
	free(locks);
}

/* Asks for a lock for a window. */
int
view_locks_request(
	struct view_locks *locks,
	struct view_remotes *remotes,
	struct bind_window *window,
	const struct bind_lock_request *request,
	uint64_t *serial)
{
	struct view_lock *made;
	struct view_lock *other;
	struct view_lock **slot;
	size_t index;
	size_t count;
	int waiting;
	int error;

	/* A name too long is refused before anything is made. */
	if (request->length > LOCKS_NAME_BYTES_MAX / sizeof(*made->name))
		return ERANGE;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->name = malloc((request->length != 0 ? request->length : 1U) * sizeof(*made->name));
	if (made->name == NULL) {
		free(made);
		return ENOMEM;
	}
	if (request->length != 0)
		memcpy(made->name, request->name, request->length * sizeof(*made->name));
	made->length = request->length;
	made->mode = request->mode;
	made->remotes = remotes;
	made->window = window;
	made->end = request->end;
	made->origin = *request->origin;
	memcpy(made->client, request->client, sizeof(made->client));

	wb_mutex_lock(&locks->lock);

	/* A window may hold and wait for only so many. */
	count = 0;
	for (index = 0; index < locks->requests.count; index++) {
		other = locks_at(locks, index);
		if (other->remotes == remotes && other->window == window)
			count++;
	}
	if (count >= LOCKS_WINDOW_MAX) {
		wb_mutex_unlock(&locks->lock);
		locks_free(made);
		return ERANGE;
	}
	made->serial = locks->next_serial++;
	*serial = made->serial;

	/* A steal breaks the holders of the name, who are told so. */
	if (request->steal) {
		index = 0;
		while (index < locks->requests.count) {
			other = locks_at(locks, index);
			if (other->held && locks_same_name(other, made)) {
				(void)locks_send(other, BIND_LOCK_STOLEN);
				locks_remove(locks, index);
				continue;
			}
			index++;
		}
	}

	/* One that asks only for what is free now is told at once that there is none. */
	if (request->if_available) {
		waiting = 0;
		for (index = 0; index < locks->requests.count; index++) {
			other = locks_at(locks, index);
			if (!other->held && locks_same_name(other, made))
				waiting = 1;
		}
		if (waiting || !locks_grantable(locks, made)) {
			error = locks_send(made, BIND_LOCK_EMPTY) != 0 ? ENOMEM : 0;
			wb_mutex_unlock(&locks->lock);
			locks_free(made);
			return error;
		}
	}

	/* The request joins the queue, at its front for a steal. */
	error = wb_vector_push(&locks->requests, &made);
	if (error != 0) {
		wb_mutex_unlock(&locks->lock);
		locks_free(made);
		return error;
	}
	if (request->steal && locks->requests.count > 1U) {
		slot = wb_vector_at(&locks->requests, 0);
		memmove(slot + 1, slot, (locks->requests.count - 1U) * sizeof(*slot));
		slot[0] = made;
	}
	locks_process(locks, made);

	wb_mutex_unlock(&locks->lock);

	/* Succeeded: the window will hear of it. */
	return 0;
}

/* Lets a lock the window holds go. */
int
view_locks_release(
	struct view_locks *locks,
	struct view_remotes *remotes,
	const struct bind_window *window,
	uint64_t serial)
{
	struct view_lock *one;
	struct view_lock *key;
	size_t index;

	wb_mutex_lock(&locks->lock);
	for (index = 0; index < locks->requests.count; index++) {
		one = locks_at(locks, index);
		if (one->serial != serial || one->remotes != remotes || one->window != window || !one->held)
			continue;
		key = locks_key_copy(one);
		locks_remove(locks, index);
		if (key != NULL) {
			locks_process(locks, key);
			locks_free(key);
		}
		wb_mutex_unlock(&locks->lock);
		return 0;
	}
	wb_mutex_unlock(&locks->lock);

	/* No lock of the window has the number. */
	return ENOENT;
}

/* Takes a waiting request of the window out of its queue. */
int
view_locks_abort(
	struct view_locks *locks,
	struct view_remotes *remotes,
	const struct bind_window *window,
	uint64_t serial)
{
	struct view_lock *one;
	struct view_lock *key;
	size_t index;

	wb_mutex_lock(&locks->lock);
	for (index = 0; index < locks->requests.count; index++) {
		one = locks_at(locks, index);
		if (one->serial != serial || one->remotes != remotes || one->window != window || one->held)
			continue;
		key = locks_key_copy(one);
		locks_remove(locks, index);
		if (key != NULL) {
			locks_process(locks, key);
			locks_free(key);
		}
		wb_mutex_unlock(&locks->lock);
		return 0;
	}
	wb_mutex_unlock(&locks->lock);

	/* Nothing of the window waits under the number. */
	return ENOENT;
}

/* Lists what is held and what waits for an origin. */
int
view_locks_query(
	struct view_locks *locks,
	const struct bind_origin *origin,
	struct bind_lock_info **list,
	size_t *count)
{
	struct bind_lock_info *made;
	struct view_lock *one;
	size_t index;
	size_t total;
	size_t at;
	int held;
	int error;

	*list = NULL;
	*count = 0;
	wb_mutex_lock(&locks->lock);

	/* How many the origin has. */
	total = 0;
	for (index = 0; index < locks->requests.count; index++) {
		if (bind_origin_same(&locks_at(locks, index)->origin, origin))
			total++;
	}
	made = calloc(total != 0 ? total : 1U, sizeof(*made));
	if (made == NULL) {
		wb_mutex_unlock(&locks->lock);
		return ENOMEM;
	}

	/* The held ones, then the waiting ones. */
	at = 0;
	error = 0;
	for (held = 1; held >= 0 && error == 0; held--) {
		for (index = 0; index < locks->requests.count && error == 0; index++) {
			one = locks_at(locks, index);
			if (one->held != held || !bind_origin_same(&one->origin, origin))
				continue;
			made[at].held = held;
			made[at].mode = one->mode;
			memcpy(made[at].client, one->client, sizeof(made[at].client));
			made[at].length = one->length;
			made[at].name = malloc((one->length != 0 ? one->length : 1U) * sizeof(*one->name));
			if (made[at].name == NULL)
				error = ENOMEM;
			else if (one->length != 0)
				memcpy(made[at].name, one->name, one->length * sizeof(*one->name));
			at++;
		}
	}
	wb_mutex_unlock(&locks->lock);
	if (error != 0) {
		bind_lock_list_free(made, total);
		return error;
	}

	/* Succeeded: the list. */
	*list = made;
	*count = at;
	return 0;
}

/* Lets go all a window holds and waits for. */
void
view_locks_leave(
	struct view_locks *locks,
	struct view_remotes *remotes,
	const struct bind_window *window)
{
	wb_mutex_lock(&locks->lock);
	locks_leave_matching(locks, remotes, window);
	wb_mutex_unlock(&locks->lock);
}

/* Lets go all the windows of a view left. */
void
view_locks_leave_view(
	struct view_locks *locks,
	struct view_remotes *remotes)
{
	wb_mutex_lock(&locks->lock);
	locks_leave_matching(locks, remotes, NULL);
	wb_mutex_unlock(&locks->lock);
}

/* Tells whether a window holds or waits for a lock. */
int
view_locks_holds(
	struct view_locks *locks,
	struct view_remotes *remotes,
	const struct bind_window *window)
{
	struct view_lock *one;
	size_t index;
	int found;

	found = 0;
	wb_mutex_lock(&locks->lock);
	for (index = 0; index < locks->requests.count && !found; index++) {
		one = locks_at(locks, index);
		if (one->remotes == remotes && one->window == window)
			found = 1;
	}
	wb_mutex_unlock(&locks->lock);
	return found;
}

/* The request at a place of the list. */
static struct view_lock *
locks_at(
	struct view_locks *locks,
	size_t index)
{
	return *(struct view_lock **)wb_vector_at(&locks->requests, index);
}

/* Tells whether two requests are for one lock: the same origin and name. */
static int
locks_same_name(
	const struct view_lock *a,
	const struct view_lock *b)
{
	if (a->length != b->length || !bind_origin_same(&a->origin, &b->origin))
		return 0;
	return a->length == 0 || memcmp(a->name, b->name, a->length * sizeof(*a->name)) == 0;
}

/* Takes a request out of the list, keeping the order, and lets it go. */
static void
locks_remove(
	struct view_locks *locks,
	size_t index)
{
	struct view_lock **slot;

	locks_free(locks_at(locks, index));
	slot = wb_vector_at(&locks->requests, index);
	memmove(slot, slot + 1, (locks->requests.count - index - 1U) * sizeof(*slot));
	locks->requests.count--;
}

/* Lets a request go. */
static void
locks_free(
	struct view_lock *one)
{
	if (one == NULL)
		return;
	free(one->name);
	free(one);
}

/* A copy of a request's origin and name, to process its queue after it is gone (NULL: no memory). */
static struct view_lock *
locks_key_copy(
	const struct view_lock *one)
{
	struct view_lock *copy;

	copy = calloc(1, sizeof(*copy));
	if (copy == NULL)
		return NULL;
	copy->origin = one->origin;
	copy->length = one->length;
	copy->name = malloc((one->length != 0 ? one->length : 1U) * sizeof(*one->name));
	if (copy->name == NULL) {
		free(copy);
		return NULL;
	}
	if (one->length != 0)
		memcpy(copy->name, one->name, one->length * sizeof(*one->name));
	return copy;
}

/* Sends a request's news to its window; reports 0, or why it could not go. */
static int
locks_send(
	struct view_lock *one,
	int kind)
{
	struct bind_tape tape;
	int error;

	bind_tape_init(&tape);
	error = bind_lock_note(&tape, one->serial, kind);
	if (error == 0)
		error = view_remotes_post_lock(one->remotes, one->end, &tape);
	bind_tape_release(&tape);
	return error;
}

/* Tells whether a request's mode agrees with the locks of its name that are held. */
static int
locks_grantable(
	struct view_locks *locks,
	const struct view_lock *one)
{
	const struct view_lock *other;
	size_t index;

	for (index = 0; index < locks->requests.count; index++) {
		other = locks_at(locks, index);
		if (other == one || !other->held || !locks_same_name(other, one))
			continue;
		if (one->mode == BIND_LOCK_EXCLUSIVE || other->mode == BIND_LOCK_EXCLUSIVE)
			return 0;
	}
	return 1;
}

/* Grants from the front of a name's queue what can be held together with what is. */
static void
locks_process(
	struct view_locks *locks,
	const struct view_lock *of)
{
	struct view_lock *key;
	struct view_lock *one;
	size_t index;

	/* The name is kept aside: the request it came from may be dropped while the queue runs. */
	key = locks_key_copy(of);
	if (key == NULL)
		return;
	index = 0;
	while (index < locks->requests.count) {
		one = locks_at(locks, index);
		if (one->held || !locks_same_name(one, key)) {
			index++;
			continue;
		}
		if (!locks_grantable(locks, one))
			break;
		one->held = 1;
		if (locks_send(one, BIND_LOCK_GRANTED) != 0) {
			locks_remove(locks, index);
			continue;
		}
		index++;
	}
	locks_free(key);
}

/* Lets go the requests of a view's window (every window of the view for NULL), then grants what waited for them. */
static void
locks_leave_matching(
	struct view_locks *locks,
	struct view_remotes *remotes,
	const struct bind_window *window)
{
	struct view_lock *one;
	struct view_lock *key;
	size_t index;

	index = 0;
	while (index < locks->requests.count) {
		one = locks_at(locks, index);
		if (one->remotes != remotes || (window != NULL && one->window != window)) {
			index++;
			continue;
		}
		key = locks_key_copy(one);
		locks_remove(locks, index);
		if (key != NULL) {
			locks_process(locks, key);
			locks_free(key);
		}

		/* The queue may have changed anywhere: it is gone through from the start. */
		index = 0;
	}
}
