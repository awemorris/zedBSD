/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of the locks of Web Locks (locks.c): what the windows of an
 * instance's views hold and wait for, one for all of them, by origin and
 * name.
 *
 * The registry has a lock of its own, taken before the lock of a view's
 * frames of other agents (remote.c): it sends a window its news under it,
 * and nothing holding a view's lock calls the registry.  It runs no script
 * and allocates nothing of a script heap.
 */

#ifndef KEILAND_BROWSER_VIEW_LOCKS_H
#define KEILAND_BROWSER_VIEW_LOCKS_H

#include "bind/bind.h"

struct view_locks;
struct view_remotes;

/* Makes an empty registry and lets it go (what is left in it goes). */
int view_locks_create(struct view_locks **locks);
void view_locks_destroy(struct view_locks *locks);

/*
 * Asks for a lock for a window of a view (remotes, which its news goes
 * through).  Writes the request's number to *serial: the window hears of it
 * later, under that number, that it was granted, that its lock was stolen,
 * or (ifAvailable) that none was to be had.  Reports 0, ERANGE (the window
 * holds or waits for too many, or the name is too long) or ENOMEM.
 */
int view_locks_request(struct view_locks *locks, struct view_remotes *remotes, struct bind_window *window,
	const struct bind_lock_request *request, uint64_t *serial);

/* Lets a lock the window holds go (ENOENT: it holds none of that number), and grants what waited for it. */
int view_locks_release(struct view_locks *locks, struct view_remotes *remotes, const struct bind_window *window, uint64_t serial);

/* Takes a request of the window that still waits out of the queue (ENOENT: none waits under that number). */
int view_locks_abort(struct view_locks *locks, struct view_remotes *remotes, const struct bind_window *window, uint64_t serial);

/*
 * Lists what is held and what waits for an origin, the held ones first, each
 * group in the order of the requests; the list is freed with
 * bind_lock_list_free.
 */
int view_locks_query(struct view_locks *locks, const struct bind_origin *origin, struct bind_lock_info **list, size_t *count);

/* Lets go all a window holds and waits for, as it goes; what a view's windows left goes with the view. */
void view_locks_leave(struct view_locks *locks, struct view_remotes *remotes, const struct bind_window *window);
void view_locks_leave_view(struct view_locks *locks, struct view_remotes *remotes);

/* Tells whether a window holds or waits for a lock. */
int view_locks_holds(struct view_locks *locks, struct view_remotes *remotes, const struct bind_window *window);

#endif
