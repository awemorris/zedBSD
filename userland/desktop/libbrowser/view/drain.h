/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loaders of views closed with requests kept alive still on their way
 * (drain.c): an instance holds one of these, whose thread dispatches each
 * loader until its requests have ended, or a time has passed, and then
 * ends the loader.
 */

#ifndef KEILAND_BROWSER_VIEW_DRAIN_H
#define KEILAND_BROWSER_VIEW_DRAIN_H

struct net_loader;
struct script_left;
struct view_drain;

/* Makes an instance's drain, whose thread starts at its first loader.  Returns 0, ENOMEM or an error of the threads. */
int view_drain_create(struct view_drain **drain);

/* Gives the loaders still draining one second more, waits for the thread, and frees the drain; NULL does nothing. */
void view_drain_destroy(struct view_drain *drain);

/*
 * Takes over a loader whose view closes, with the requests left behind on
 * left (which become the drain's).  Every other request of the loader is
 * aborted; no other client of it may be open.  Returns 0, ENOMEM or an
 * error of the thread, when nothing was taken.
 */
int view_drain_take(struct view_drain *drain, struct net_loader *loader, struct script_left *left);

#endif
