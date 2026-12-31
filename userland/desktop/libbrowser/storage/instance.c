/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The instances of the engine (storage/instance.h): browser_instance_create
 * and browser_instance_destroy of <browser/browser.h>, and the process's
 * default instance.
 *
 * Making an instance starts its storage queue over the program's backend,
 * then opens its cookie jar, which reads the persistent cookies through
 * the queue, and (with a backend) its persistent HTTP cache, which reads
 * the cache's index.  Destroying it does everything queued, stops the queue's
 * thread and closes the backend (storage/queue.h), then frees the jar and
 * the Web Storage areas.
 *
 * A view made without an instance uses the process's default instance,
 * made with no backend on the first such view (or page) and kept for the
 * rest of the process.  It remembers nothing, so it needs no ending; the
 * views that share it are made and used on one thread at a time.
 */

#include "storage/instance.h"
#include "bind/webgpu.h"
#include "storage/download.h"
#include "storage/queue.h"
#include "base/thread.h"
#include "net/net.h"
#include "page/page.h"
#include "pdf/pdf-view.h"
#include "view/drain.h"
#include "view/locks.h"
#include "view/opener.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * The process's default instance: NULL until the first view (or page) made
 * without an instance asks for it, then kept for the rest of the process.
 * Read and written only under instance_default_lock.
 */
static struct browser_instance *instance_default;

/* The lock of instance_default: two threads asking at once make only one. */
static struct wb_static_mutex instance_default_lock = WB_STATIC_MUTEX_INIT;

/* The serial the next instance made takes (atomic: instances are made on any thread). */
static uint64_t instance_serial_next = 1U;

static int instance_make(const struct browser_instance_options *options, size_t cache_limit, struct browser_instance **instance);
static void instance_free(struct browser_instance *instance);

/*
 * Makes an instance of the engine over a storage backend.
 *
 * The backend's close is called exactly once: when the instance is
 * destroyed, or before this returns when it fails.  Returns 0, EINVAL
 * (options or instance NULL, or an empty download folder), ENOTSUP (options
 * or the backend's table of another version, or a table missing a call),
 * ENOMEM, EAGAIN (the storage thread could not start).  A cookie record that cannot be read
 * leaves the jar without it; only a lack of memory fails.
 */
int
browser_instance_create(
	const struct browser_instance_options *options,
	struct browser_instance **instance)
{
	const struct browser_storage_calls *storage;
	void *storage_context;
	size_t cache_limit;
	int error;

	/* The backend, which is the instance's (or is closed) from now on. */
	storage = NULL;
	storage_context = NULL;
	if (options != NULL) {
		storage = options->storage;
		storage_context = options->storage_context;
	}

	/* Refuses a missing output slot or missing options, and options of another version. */
	error = 0;
	if (instance == NULL || options == NULL) {
		error = EINVAL;
	} else if (options->version != BROWSER_API_VERSION) {
		error = ENOTSUP;
	}

	/* Leaves the output in its failure state. */
	if (instance != NULL)
		*instance = NULL;
	if (error != 0) {
		if (storage != NULL && storage->close != NULL)
			storage->close(storage_context);
		return error;
	}

	/* The limit of the persistent cache, 0 for the default. */
	cache_limit = options->cache_limit;
	if (cache_limit == 0)
		cache_limit = WB_INSTANCE_CACHE_LIMIT;

	/* The instance, its queue, its jar and its downloads; a failure closes the backend. */
	error = instance_make(options, cache_limit, instance);
	if (error != 0)
		return error;

	/* Succeeded: the instance is the caller's. */
	return 0;
}

/*
 * Destroys an instance: gives the requests kept alive of its closed views
 * a second to end, does everything its storage queue holds, closes its
 * backend and frees its cookies and Web Storage.  Returns 0, EBUSY (a
 * view made with it is not destroyed yet: nothing is done), or EINVAL
 * (NULL, or the process's default instance, which lasts as long as the
 * process).
 */
int
browser_instance_destroy(
	struct browser_instance *instance)
{
	/* Refuses no instance and a default one. */
	if (instance == NULL)
		return EINVAL;
	if (instance->is_default)
		return EINVAL;

	/* Refuses an instance a view still uses. */
	if (instance->view_count != 0)
		return EBUSY;

	/*
	 * Succeeded: the instance is gone, the PDF readers let go by its views
	 * have had a moment to end, and the GPU threads of its closed pages ended.
	 */
	instance_free(instance);
	pdf_view_wait_all();
	bind_webgpu_join();
	return 0;
}

/*
 * Reports the process's default instance, made on its first use without a
 * backend.  Returns 0, ENOTSUP (the program gave no threads) or ENOMEM.
 */
int
wb_instance_default(
	struct browser_instance **instance)
{
	struct browser_instance *made;
	int error;

	/* The lock of the default. */
	*instance = NULL;
	error = wb_static_mutex_lock(&instance_default_lock);
	if (error != 0)
		return error;

	/* The default made before, or a new one, which remembers nothing. */
	made = instance_default;
	if (made == NULL) {
		error = instance_make(NULL, WB_INSTANCE_CACHE_LIMIT, &made);
		if (error == 0) {
			made->is_default = 1;
			instance_default = made;
		}
	}

	wb_static_mutex_unlock(&instance_default_lock);

	/* A default that could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the process's default instance. */
	*instance = made;
	return 0;
}

/*
 * Reports whether the page icon at the location was fetched through the
 * instance before, and remembers it if not (storage/instance.h).
 */
int
wb_instance_icon_tried(
	struct browser_instance *instance,
	const char *location)
{
	char *copy;
	size_t i;
	size_t count;
	int found;

	/* No instance remembers nothing. */
	if (instance == NULL || location == NULL)
		return 0;

	wb_mutex_lock(&instance->storage_lock);

	/* The location fetched before, among those the ring holds. */
	count = instance->icons_next < WB_INSTANCE_ICONS ? instance->icons_next : WB_INSTANCE_ICONS;
	found = 0;
	for (i = 0; i < count && !found; i++)
		found = instance->icons[i] != NULL && strcmp(instance->icons[i], location) == 0;

	/* A new one takes the place of the oldest; one that cannot be copied is not remembered. */
	if (!found) {
		copy = strdup(location);
		if (copy != NULL) {
			i = instance->icons_next % WB_INSTANCE_ICONS;
			free(instance->icons[i]);
			instance->icons[i] = copy;
			instance->icons_next++;
		}
	}

	wb_mutex_unlock(&instance->storage_lock);
	return found;
}

/*
 * Makes an empty Blob to hold for an object URL.
 */
struct wb_instance_blob *
wb_instance_blob_new(
	const char *url)
{
	struct wb_instance_blob *blob;

	/* The record, empty. */
	blob = calloc(1, sizeof(*blob));
	if (blob == NULL)
		return NULL;
	wb_buffer_init(&blob->bytes);
	wb_buffer_init(&blob->type);
	wb_buffer_init(&blob->policies);
	wb_buffer_init(&blob->referrer);

	/* Its URL. */
	blob->url = strdup(url);
	if (blob->url == NULL) {
		wb_instance_blob_free(blob);
		return NULL;
	}

	/* Succeeded: the Blob is the caller's. */
	return blob;
}

/*
 * Frees a Blob held or taken.
 */
void
wb_instance_blob_free(
	struct wb_instance_blob *blob)
{
	/* None. */
	if (blob == NULL)
		return;

	wb_buffer_release(&blob->bytes);
	wb_buffer_release(&blob->type);
	wb_buffer_release(&blob->policies);
	wb_buffer_release(&blob->referrer);
	free(blob->url);
	free(blob);
}

/*
 * Has the instance hold the Blob, dropping the oldest when it is full.
 */
uint64_t
wb_instance_blob_hold(
	struct browser_instance *instance,
	struct wb_instance_blob *blob)
{
	struct wb_instance_blob *oldest;
	uint64_t serial;

	wb_mutex_lock(&instance->storage_lock);

	/* A full table lets the oldest go. */
	oldest = NULL;
	if (instance->blob_count == WB_INSTANCE_BLOBS) {
		oldest = instance->blobs[0];
		instance->blob_count--;
		memmove(&instance->blobs[0], &instance->blobs[1], instance->blob_count * sizeof(instance->blobs[0]));
	}

	/* The new one goes after those held. */
	instance->blob_serial++;
	serial = instance->blob_serial;
	blob->serial = serial;
	instance->blobs[instance->blob_count] = blob;
	instance->blob_count++;

	wb_mutex_unlock(&instance->storage_lock);
	wb_instance_blob_free(oldest);

	/* Succeeded: the instance holds it under this serial. */
	return serial;
}

/*
 * Takes the oldest Blob held for the URL.
 */
struct wb_instance_blob *
wb_instance_blob_take(
	struct browser_instance *instance,
	const char *url)
{
	struct wb_instance_blob *taken;
	size_t i;
	int differs;

	wb_mutex_lock(&instance->storage_lock);

	/* The first one of the URL leaves the table. */
	taken = NULL;
	for (i = 0; i < instance->blob_count && taken == NULL; i++) {
		differs = strcmp(instance->blobs[i]->url, url);
		if (differs != 0)
			continue;
		taken = instance->blobs[i];
		instance->blob_count--;
		memmove(&instance->blobs[i], &instance->blobs[i + 1U], (instance->blob_count - i) * sizeof(instance->blobs[0]));
	}

	wb_mutex_unlock(&instance->storage_lock);
	return taken;
}

/*
 * Drops the Blob of this serial, if the instance still holds it.
 */
void
wb_instance_blob_drop(
	struct browser_instance *instance,
	uint64_t serial)
{
	struct wb_instance_blob *dropped;
	size_t i;

	wb_mutex_lock(&instance->storage_lock);

	/* The one of the serial leaves the table. */
	dropped = NULL;
	for (i = 0; i < instance->blob_count && dropped == NULL; i++) {
		if (instance->blobs[i]->serial != serial)
			continue;
		dropped = instance->blobs[i];
		instance->blob_count--;
		memmove(&instance->blobs[i], &instance->blobs[i + 1U], (instance->blob_count - i) * sizeof(instance->blobs[0]));
	}

	wb_mutex_unlock(&instance->storage_lock);
	wb_instance_blob_free(dropped);
}

/*
 * Makes an instance: its queue over the options' backend (none without
 * options), whose close is called on failure, then its jar, its cache, its
 * empty areas and, when the options give a folder for them, its downloads.
 */
static int
instance_make(
	const struct browser_instance_options *options,
	size_t cache_limit,
	struct browser_instance **instance)
{
	const struct browser_storage_calls *storage;
	struct browser_instance *made;
	void *storage_context;
	int error;

	/* The backend. */
	storage = NULL;
	storage_context = NULL;
	if (options != NULL) {
		storage = options->storage;
		storage_context = options->storage_context;
	}

	/* The instance, empty. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		if (storage != NULL && storage->close != NULL)
			storage->close(storage_context);
		return ENOMEM;
	}

	/* Records the cache limit and starts the list of storage areas, with its lock. */
	made->cache_limit = cache_limit;
	made->serial = portable_atomic_fetch_add(&instance_serial_next, 1U, PORTABLE_RELAXED);
	wb_vector_init(&made->storage_areas, sizeof(void *));
	error = wb_mutex_init(&made->storage_lock);
	if (error != 0) {
		free(made);
		if (storage != NULL && storage->close != NULL)
			storage->close(storage_context);
		return error;
	}

	/* Its storage thread over the backend; on failure the backend is the caller's to close (storage/queue.h). */
	error = wb_storage_queue_open(storage, storage_context, &made->queue);
	if (error != 0) {
		wb_mutex_destroy(&made->storage_lock);
		free(made);
		if (storage != NULL && storage->close != NULL)
			storage->close(storage_context);
		return error;
	}

	/* Its cookie jar, with the persistent cookies the backend kept; closing the queue closes the backend. */
	error = net_cookie_jar_open(made->queue, &made->cookies);
	if (error != 0) {
		wb_storage_queue_close(made->queue);
		wb_mutex_destroy(&made->storage_lock);
		free(made);
		return error;
	}

	/* Its persistent HTTP cache and the index of its records; an instance without a backend keeps none. */
	if (storage != NULL) {
		error = net_cache_open(made->queue, cache_limit, &made->cache);
		if (error != 0) {
			net_cookie_jar_close(made->cookies);
			wb_storage_queue_close(made->queue);
			wb_mutex_destroy(&made->storage_lock);
			free(made);
			return error;
		}
	}

	/* Its registry of top-level windows and cross-window queues, its locks, its downloads and its drain of closed views' requests. */
	error = view_openers_create(&made->openers);
	if (error == 0)
		error = view_locks_create(&made->locks);
	if (error == 0 && options != NULL && options->download_folder != NULL)
		error = wb_downloads_open(options->download_folder, options->download_wake, options->download_wake_context, &made->downloads);
	if (error == 0)
		error = view_drain_create(made->downloads, &made->drain);
	if (error != 0) {
		wb_downloads_close(made->downloads);
		view_locks_destroy(made->locks);
		view_openers_destroy(made->openers);
		net_cache_close(made->cache);
		wb_storage_queue_close(made->queue);
		net_cookie_jar_close(made->cookies);
		wb_mutex_destroy(&made->storage_lock);
		free(made);
		return error;
	}

	/* Succeeded: the instance is made. */
	*instance = made;
	return 0;
}

/* Frees an instance: its queue done and closed (with the backend), then its jar and its areas. */
static void
instance_free(
	struct browser_instance *instance)
{
	size_t i;

	/* The requests kept alive of closed views end first, while the cookies and the cache they use are there. */
	view_drain_destroy(instance->drain);

	/* The downloads under way stop, and their ".part" files go. */
	wb_downloads_close(instance->downloads);

	/* localStorage areas with unsaved changes are tried once more (an unread one reads and merges first) before the queue closes. */
	page_storage_flush(instance);

	/* The cache's index record, if a use changed it, is queued before the queue is closed. */
	net_cache_close(instance->cache);

	/* Everything queued is written, and the backend closed. */
	wb_storage_queue_close(instance->queue);

	/* The memory of the cookies, of the Web Storage areas, of the icon locations and of the Blobs never taken. */
	for (i = 0; i < WB_INSTANCE_ICONS; i++)
		free(instance->icons[i]);
	for (i = 0; i < instance->blob_count; i++)
		wb_instance_blob_free(instance->blobs[i]);
	net_cookie_jar_close(instance->cookies);
	page_storage_release(&instance->storage_areas);
	wb_vector_release(&instance->storage_areas);
	wb_mutex_destroy(&instance->storage_lock);
	view_locks_destroy(instance->locks);
	view_openers_destroy(instance->openers);
	free(instance);
}
