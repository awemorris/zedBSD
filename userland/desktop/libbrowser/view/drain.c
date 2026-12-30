/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests kept alive (Fetch's keepalive, sendBeacon) of a view that
 * closed.
 *
 * A view that closes with such requests on their way gives its loader to
 * its instance here instead of ending it.  One thread of the instance
 * dispatches every such loader: its callbacks send a request's next hop
 * (a redirect, the request after its preflight) and tell no one of its
 * end.  A loader goes once all its requests have ended, or thirty seconds
 * after its view closed; an instance destroyed (the program ending) gives
 * them one second more.
 *
 * A loader that downloads still go on when its drain ends is kept for them
 * (storage/download.c).
 *
 * The lists of loaders and the flags are under the lock; a loader taken
 * off the incoming list is the thread's alone.  The thread never ends a
 * loader while it holds the lock: the loader's own network thread may be
 * waiting for it in the notification.
 */

#include "view/drain.h"

#include "base/os-time.h"
#include "base/thread.h"
#include "net/net.h"
#include "page/page.h"
#include "storage/download.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

/* How long after its view closed a loader is dispatched at most, and after its instance's destruction began, in nanoseconds. */
#define DRAIN_VIEW_NS		30000000000ULL
#define DRAIN_END_NS		1000000000ULL

/* One loader taken over, with the requests left behind on it and the downloads that may go on it (NULL for none). */
struct drain_item {
	struct drain_item *next;
	struct wb_downloads *downloads;
	struct net_loader *loader;
	struct script_left left;
	uint64_t deadline;
};

/*
 * An instance's drain.  incoming holds what views handed over and the
 * thread has not taken yet; news says a loader has something to dispatch
 * since the thread last looked; stopping and stop_deadline are set by the
 * instance's destruction.  downloads never changes.
 */
struct view_drain {
	struct wb_mutex lock;
	struct wb_cond changed;
	struct wb_thread thread;
	struct drain_item *incoming;
	struct wb_downloads *downloads;
	uint64_t stop_deadline;
	int started;
	int stopping;
	int news;
};

static void drain_run(void *argument);
static void drain_round(struct drain_item **items, int stopping, uint64_t stop_deadline);
static void drain_item_end(struct drain_item *item);
static void drain_notify(void *context);

/* Makes an instance's drain, with no thread yet. */
int
view_drain_create(
	struct wb_downloads *downloads,
	struct view_drain **drain)
{
	struct view_drain *made;
	int error;

	/* The record. */
	*drain = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->downloads = downloads;

	/* Its lock and its condition. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}
	error = wb_cond_init(&made->changed);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Succeeded: the drain takes loaders. */
	*drain = made;
	return 0;
}

/* Waits for the loaders draining, a second more at the most, and frees the drain. */
void
view_drain_destroy(
	struct view_drain *drain)
{
	/* No drain. */
	if (drain == NULL)
		return;

	/* The thread told to end what is left within the second. */
	wb_mutex_lock(&drain->lock);

	drain->stopping = 1;
	drain->stop_deadline = wb_os_monotonic_ns() + DRAIN_END_NS;
	wb_cond_broadcast(&drain->changed);

	wb_mutex_unlock(&drain->lock);

	/* It ends once every loader has gone. */
	if (drain->started)
		wb_thread_join(&drain->thread);

	/* The record. */
	wb_cond_destroy(&drain->changed);
	wb_mutex_destroy(&drain->lock);
	free(drain);
}

/* Takes a loader over from a view that closes, with the requests left behind on it. */
int
view_drain_take(
	struct view_drain *drain,
	struct net_loader *loader,
	struct script_left *left)
{
	struct drain_item *item;
	int error;

	/* What keeps the loader. */
	item = calloc(1, sizeof(*item));
	if (item == NULL)
		return ENOMEM;

	/* The thread that drains, started at the first loader. */
	error = 0;
	wb_mutex_lock(&drain->lock);

	if (!drain->started) {
		error = wb_thread_start("browser-drain", 0, drain_run, drain, &drain->thread);
		if (error == 0)
			drain->started = 1;
	}

	wb_mutex_unlock(&drain->lock);

	/* Without it the loader stays the view's. */
	if (error != 0) {
		free(item);
		return error;
	}

	/* Only the kept requests go on, and their news wake the drain. */
	item->loader = loader;
	item->downloads = drain->downloads;
	item->deadline = wb_os_monotonic_ns() + DRAIN_VIEW_NS;
	net_loader_keep_only(loader);
	net_loader_set_notify(loader, drain_notify, drain);
	page_script_left_move(left, &item->left, net_loader_own_client(loader));

	/* Handed to the thread. */
	wb_mutex_lock(&drain->lock);

	item->next = drain->incoming;
	drain->incoming = item;
	drain->news = 1;
	wb_cond_broadcast(&drain->changed);

	wb_mutex_unlock(&drain->lock);

	/* Succeeded: the loader is the drain's. */
	return 0;
}

/* The drain's thread: dispatches the loaders' news until each has ended, and ends with the instance. */
static void
drain_run(
	void *argument)
{
	struct view_drain *drain;
	struct drain_item *items;
	struct drain_item *item;
	struct drain_item *taken;
	uint64_t now;
	uint64_t nearest;
	uint64_t stop_deadline;
	int stopping;

	/* The loaders it drains. */
	drain = argument;
	items = NULL;
	for (;;) {
		/* The loaders handed over since, and whether the instance ends. */
		wb_mutex_lock(&drain->lock);

		taken = drain->incoming;
		drain->incoming = NULL;
		drain->news = 0;
		stopping = drain->stopping;
		stop_deadline = drain->stop_deadline;

		wb_mutex_unlock(&drain->lock);

		while (taken != NULL) {
			item = taken;
			taken = item->next;
			item->next = items;
			items = item;
		}

		/* Each loader's news; those that are done go. */
		drain_round(&items, stopping, stop_deadline);

		/* The end, once nothing is left to drain. */
		wb_mutex_lock(&drain->lock);

		if (items == NULL && drain->incoming == NULL && drain->stopping) {
			wb_mutex_unlock(&drain->lock);
			break;
		}

		/* The wait: for news, a loader or the end, at most until the nearest deadline. */
		if (!drain->news && drain->incoming == NULL && drain->stopping == stopping) {
			if (items == NULL) {
				wb_cond_wait(&drain->changed, &drain->lock);
			} else {
				nearest = items->deadline;
				for (item = items->next; item != NULL; item = item->next) {
					if (item->deadline < nearest)
						nearest = item->deadline;
				}
				if (stopping && stop_deadline < nearest)
					nearest = stop_deadline;
				now = wb_os_monotonic_ns();
				if (nearest > now)
					(void)wb_cond_wait_for(&drain->changed, &drain->lock, (uint32_t)((nearest - now + 999999U) / 1000000U));
			}
		}

		wb_mutex_unlock(&drain->lock);
	}
}

/* Dispatches each loader once, and ends those whose requests have all ended or whose time has passed. */
static void
drain_round(
	struct drain_item **items,
	int stopping,
	uint64_t stop_deadline)
{
	struct drain_item **link;
	struct drain_item *item;
	uint64_t deadline;

	/* Each, the list closing up over one that goes. */
	link = items;
	while (*link != NULL) {
		item = *link;
		net_loader_dispatch(item->loader);
		deadline = item->deadline;
		if (stopping && stop_deadline < deadline)
			deadline = stop_deadline;
		if (item->left.first != NULL && wb_os_monotonic_ns() < deadline) {
			link = &item->next;
			continue;
		}

		/* Done, or out of time. */
		*link = item->next;
		drain_item_end(item);
	}
}

/* Ends a loader (with what has not ended) and the requests left behind on it. */
static void
drain_item_end(
	struct drain_item *item)
{
	int kept;

	/* The loader first, unless downloads go on it: nothing of the requests is called back after it. */
	kept = wb_downloads_keep_loader(item->downloads, item->loader);
	if (!kept)
		net_loader_destroy(item->loader);
	page_script_left_release(&item->left);
	free(item);
}

/* A drained loader has news (on its network thread): the drain's thread wakes. */
static void
drain_notify(
	void *context)
{
	struct view_drain *drain;

	/* The mark and the wake. */
	drain = context;
	wb_mutex_lock(&drain->lock);

	drain->news = 1;
	wb_cond_broadcast(&drain->changed);

	wb_mutex_unlock(&drain->lock);
}
