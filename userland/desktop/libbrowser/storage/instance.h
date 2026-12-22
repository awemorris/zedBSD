/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An instance of the engine (instance.c): what its views share and what
 * it remembers.  The program makes one with browser_instance_create of
 * <browser/browser.h> and gives it to the views it makes; a view made
 * without one uses the default instance of its thread, which remembers
 * nothing beyond the process (no backend).
 *
 * An instance holds its storage queue (storage/queue.h, the one thread
 * that calls its backend), its cookie jar (net/cookie.c, over the queue),
 * its persistent HTTP cache (net/cache.c, over the queue),
 * the Web Storage areas of its pages (page/storage.c, which reads and
 * writes the localStorage areas through the queue), the limit of its
 * persistent HTTP cache, and how many views use it.
 *
 * An instance and its views are used from one thread, the one that made
 * it (for a default instance, the thread it is the default of): the count
 * of views is that thread's alone.  The Web Storage areas are used by the
 * pages of its views and their frames of other agents, each on a thread
 * of its own, under storage_lock.  The loaders' network threads use only
 * the jar (under its lock) and the queue.
 */

#ifndef KEILAND_BROWSER_STORAGE_INSTANCE_H
#define KEILAND_BROWSER_STORAGE_INSTANCE_H

#include "base/base.h"
#include "base/thread.h"

#include <browser/browser.h>

#include <stddef.h>
#include <stdint.h>

/* The limit of the persistent HTTP cache when the options give 0 (256 MiB). */
#define WB_INSTANCE_CACHE_LIMIT		((size_t)256U * 1024U * 1024U)

/* The page icon locations an instance remembers. */
#define WB_INSTANCE_ICONS		64U

struct wb_storage_queue;
struct net_cookie_jar;
struct net_cache;

/*
 * One instance: made by browser_instance_create (or wb_instance_default)
 * and destroyed by browser_instance_destroy (or the end of its thread),
 * once no view uses it.
 *
 * queue:         the storage thread and queue over the backend (a queue
 *                without a backend when the instance has none).
 * cookies:       the cookie jar, over queue.
 * storage_areas: the local Web Storage areas its pages made (and the
 *                session areas of a page without a view; page/storage.c
 *                owns what the pointers point to), and their items, used
 *                under storage_lock.
 * storage_lock:  the lock of storage_areas and of its views' session
 *                areas (struct browser_view's session_areas), which
 *                page/storage.c holds for each call of a page's window,
 *                and of icons and icons_next.
 * icons:         the locations of the page icons already fetched (the
 *                last WB_INSTANCE_ICONS, a ring), so that a page that
 *                names an icon fetched before does not fetch it again.
 * icons_next:    the count of locations put in icons; the next one goes to
 *                the slot of this count modulo WB_INSTANCE_ICONS.
 * cache:        the persistent HTTP cache, over queue (net/cache.c); NULL
 *                for an instance without a backend, which keeps nothing.
 * cache_limit:   bytes of the persistent HTTP cache.
 * view_count:    the views made with it and not yet destroyed; an
 *                instance with views is not destroyed.
 * is_default:    1 for the process's default instance, which the program
 *                does not see and browser_instance_destroy refuses.
 * serial:        a number no other instance of the process has had (one
 *                that is destroyed may leave its address to a later one,
 *                its number it does not), for what the process keeps
 *                apart per instance.
 */
struct browser_instance {
	struct wb_storage_queue *queue;
	struct net_cookie_jar *cookies;
	struct net_cache *cache;
	struct wb_vector storage_areas;
	struct wb_mutex storage_lock;
	char *icons[WB_INSTANCE_ICONS];
	size_t icons_next;
	size_t cache_limit;
	size_t view_count;
	uint64_t serial;
	int is_default;
};

/*
 * Reports the process's default instance, made the first time (no
 * backend: it remembers nothing beyond the process) and kept until the
 * process ends.  Returns 0, ENOTSUP (the program gave no threads) or
 * ENOMEM.
 */
int wb_instance_default(struct browser_instance **instance);

/*
 * Reports whether the instance fetched the page icon at the location
 * before (1), and if not (0) remembers it, forgetting the oldest of
 * WB_INSTANCE_ICONS.  Returns 0 for a NULL instance, and when the
 * location cannot be remembered (a lack of memory).
 */
int wb_instance_icon_tried(struct browser_instance *instance, const char *location);

#endif
