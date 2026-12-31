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
 * persistent HTTP cache, the Blobs of the windows its pages asked to open
 * until the views made for them take them, and how many views use it.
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

/* The Blobs of windows asked for that an instance holds at once. */
#define WB_INSTANCE_BLOBS		8U

struct wb_storage_queue;
struct net_cookie_jar;
struct net_cache;
struct view_openers;
struct view_locks;
struct wb_downloads;

/*
 * The Blob of an object URL a page asks to open in a new window: read while
 * the page that made it is there, and held until the view the program makes
 * for the window takes it (the view keeps it to load it again).
 *
 * url:      the object URL, as the new view resolves it.
 * bytes:    the Blob's bytes.
 * type:     the Blob's type, which may be empty.
 * policies: the content security policies its document takes
 *           (bind_csp_carry).
 * referrer: what its document.referrer reads, empty for none.
 * serial:   the number the instance gave it when it took it, to drop it by.
 */
struct wb_instance_blob {
	char *url;
	struct wb_buffer bytes;
	struct wb_buffer type;
	struct wb_buffer policies;
	struct wb_buffer referrer;
	uint64_t serial;
};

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
 *                and of icons, icons_next, blobs, blob_count and
 *                blob_serial.
 * icons:         the locations of the page icons already fetched (the
 *                last WB_INSTANCE_ICONS, a ring), so that a page that
 *                names an icon fetched before does not fetch it again.
 * icons_next:    the count of locations put in icons; the next one goes to
 *                the slot of this count modulo WB_INSTANCE_ICONS.
 * blobs:         the Blobs of windows asked for and not yet taken, the
 *                oldest first (blob_count of them, at most
 *                WB_INSTANCE_BLOBS).
 * blob_serial:   the serial of the last one held.
 * cache:        the persistent HTTP cache, over queue (net/cache.c); NULL
 *                for an instance without a backend, which keeps nothing.
 * cache_limit:   bytes of the persistent HTTP cache.
 * drain:         the loaders of views closed with requests kept alive on
 *                their way (view/drain.h).
 * downloads:    the files being saved and saved (storage/download.h), or NULL
 *                when the program gave no folder.
 * openers:       the registry of the top-level windows of its own-thread
 *                views (view/opener.h), made with the instance and under a
 *                lock of its own.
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
	struct view_openers *openers;
	struct view_drain *drain;
	struct wb_downloads *downloads;
	/* The registry of the locks its views' windows hold and wait for (view/locks.c). */
	struct view_locks *locks;
	struct wb_vector storage_areas;
	struct wb_mutex storage_lock;
	char *icons[WB_INSTANCE_ICONS];
	size_t icons_next;
	struct wb_instance_blob *blobs[WB_INSTANCE_BLOBS];
	size_t blob_count;
	uint64_t blob_serial;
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

/*
 * Makes an empty Blob to hold for an object URL, or NULL for a lack of
 * memory.  Freed with wb_instance_blob_free unless the instance takes it.
 */
struct wb_instance_blob *wb_instance_blob_new(const char *url);

/* Frees a Blob held or taken; NULL does nothing. */
void wb_instance_blob_free(struct wb_instance_blob *blob);

/*
 * Has the instance hold the Blob, which is the instance's from now on,
 * dropping the oldest when WB_INSTANCE_BLOBS are held already.  Returns
 * the serial to drop it by.
 */
uint64_t wb_instance_blob_hold(struct browser_instance *instance, struct wb_instance_blob *blob);

/*
 * Takes the oldest Blob held for the URL, which is the caller's to free,
 * or NULL when none is held for it.
 */
struct wb_instance_blob *wb_instance_blob_take(struct browser_instance *instance, const char *url);

/* Drops the Blob of this serial, if the instance still holds it. */
void wb_instance_blob_drop(struct browser_instance *instance, uint64_t serial);

#endif
