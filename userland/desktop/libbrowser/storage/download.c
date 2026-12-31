/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The downloads of an instance: a list, newest first, and one thread
 * ("browser-saves"), started with the first download, which writes them
 * through storage/download-name.c.  Bytes that are all here are written in
 * turn, the oldest first.  A response still coming (wb_downloads_take) is
 * the thread's from then on: the request is given to a client of its loader
 * that only this thread dispatches, so it is written as it comes and goes on
 * after the view it came from.  A loader whose view ends while downloads use
 * it is kept and destroyed by the thread (wb_downloads_keep_loader).
 *
 * The list, every item's words and counts and the records of the loaders are
 * under the lock, which is never held while the loader is called.  An item
 * under way that the thread has taken stays until the thread ends it: the
 * program cannot remove it, the list does not drop it, and only the thread
 * touches its body, its files and its request.  The program's wake is called
 * outside the lock, once until the program has read the list; while a file is
 * written it is called no more often than every quarter of a second.  At most
 * DOWNLOAD_ITEMS_MAX are kept, the oldest ended ones going first.
 */

#include "storage/download.h"

#include "base/os-file.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "net/net.h"
#include "storage/instance.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most downloads the list keeps. */
#define DOWNLOAD_ITEMS_MAX		100U

/* The most downloads under way at once; one more is a failed one. */
#define DOWNLOAD_GOING_MAX		32U

/* The bytes written at once, between two looks at whether to stop. */
#define DOWNLOAD_PIECE			(256U * 1024U)

/* The least time between two wakes while a file is written, in nanoseconds. */
#define DOWNLOAD_WAKE_NS		250000000ULL

/*
 * A loader whose requests downloads go on, with the client of it that the
 * thread dispatches: uses counts the downloads of it (and a caller that is
 * handing the loader over); owned says the thread destroys the loader when
 * it has no use left, its view gone; closing says the thread is closing it.
 */
struct download_loader {
	struct download_loader *next;
	struct net_loader *loader;
	struct net_loader_client *client;
	size_t uses;
	int owned;
	int closing;
};

/*
 * One download.
 *
 * name is the file's name as it will be (the numbered one once the ".part"
 * file exists, the final one at the end); path is the file as it is now
 * ("" when it failed or was canceled); body is what is still to be written,
 * which the thread alone touches once taken is set; canceled asks the
 * thread to stop; taken says the thread writes it.
 *
 * planned is the name the file was planned with, partial and file the
 * ".part" file while it is written (the thread's).  A response that is still
 * coming has its request and the record of its loader, and pending holds
 * the bytes that came before the thread had it.
 */
struct download_item {
	struct download_item *next;
	uint64_t id;
	enum browser_download_state state;
	struct wb_buffer name;
	struct wb_buffer path;
	struct wb_buffer origin;
	uint64_t received;
	uint64_t total;
	int error;
	struct wb_buffer body;
	int canceled;
	int taken;
	struct wb_downloads *downloads;
	struct wb_buffer planned;
	struct wb_buffer partial;
	FILE *file;
	struct net_request *request;
	struct download_loader *record;
	struct wb_buffer pending;
};

/* What browser_downloads_read copies of an item, so that it calls the program without the lock. */
struct download_copy {
	struct browser_download download;
	struct wb_buffer name;
	struct wb_buffer path;
	struct wb_buffer origin;
};

/*
 * An instance's downloads.
 *
 * items is the list, newest first, count long; news says the thread has a
 * wake to give or an item to look for; rung that a loader has news for it, or
 * a response was taken; loaders are the records of the loaders whose
 * responses it writes (only the thread removes one); stopping ends the
 * thread; woken says the program was woken and has not read the list since;
 * woke_ns is when.  folder, wake and wake_context never change.
 */
struct wb_downloads {
	struct wb_mutex lock;
	struct wb_cond changed;
	struct wb_thread thread;
	int started;
	int stopping;
	int news;
	int rung;
	struct download_loader *loaders;
	char *folder;
	struct download_item *items;
	size_t count;
	uint64_t next_id;
	browser_wake wake;
	void *wake_context;
	int woken;
	uint64_t woke_ns;
};

static void download_run(void *argument);
static struct download_item *download_next(const struct wb_downloads *downloads);
static void download_write(struct wb_downloads *downloads, struct download_item *item);
static void download_serve(struct wb_downloads *downloads);
static void download_attend(struct wb_downloads *downloads);
static struct download_item *download_waiting(const struct wb_downloads *downloads);
static void download_close_unused(struct wb_downloads *downloads);
static void download_stop_requests(struct wb_downloads *downloads);
static void download_notify(void *context);
static void download_progress(void *context, struct net_request *request);
static void download_done(void *context, struct net_request *request);
static int download_flush(struct wb_downloads *downloads, struct download_item *item);
static void download_fail_request(struct wb_downloads *downloads, struct download_item *item, int error);
static void download_end(struct wb_downloads *downloads, struct download_item *item, int error);
static int download_open(struct wb_downloads *downloads, struct download_item *item);
static int download_write_bytes(struct wb_downloads *downloads, struct download_item *item, const uint8_t *bytes, size_t length);
static int download_item_new(const struct wb_download_source *source, struct download_item **item);
static int download_start_thread(struct wb_downloads *downloads);
static struct download_loader *download_record(struct wb_downloads *downloads, struct net_loader *loader);
static int download_record_use(struct wb_downloads *downloads, struct net_loader *loader, struct download_loader **record);
static int download_should_stop(struct wb_downloads *downloads, const struct download_item *item);
static void download_announce(struct wb_downloads *downloads);
static void download_news(struct wb_downloads *downloads);
static void download_ring(struct wb_downloads *downloads);
static void download_insert(struct wb_downloads *downloads, struct download_item *item);
static void download_trim(struct wb_downloads *downloads);
static size_t download_going(const struct wb_downloads *downloads);
static struct download_item *download_find(const struct wb_downloads *downloads, uint64_t id);
static void download_item_free(struct download_item *item);
static int download_origin(const char *url, struct wb_buffer *origin);
static void download_text_set(struct wb_buffer *buffer, const char *text, size_t length);
static const char *download_basename(const char *path);
static int download_copy_item(const struct download_item *item, struct download_copy *copy);
static void download_copy_release(struct download_copy *copy);

/*
 * Makes an instance's downloads, with no thread yet.
 */
int
wb_downloads_open(
	const char *folder,
	browser_wake wake,
	void *wake_context,
	struct wb_downloads **downloads)
{
	struct wb_downloads *made;
	int error;

	/* Refuses a call with nowhere to put the result, or no folder. */
	if (downloads == NULL)
		return EINVAL;
	*downloads = NULL;
	if (folder == NULL || folder[0] == '\0')
		return EINVAL;

	/* The record and its folder. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->folder = strdup(folder);
	if (made->folder == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Its lock and its condition. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made->folder);
		free(made);
		return error;
	}
	error = wb_cond_init(&made->changed);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made->folder);
		free(made);
		return error;
	}

	/* Keeps the program's wake. */
	made->wake = wake;
	made->wake_context = wake_context;

	/* Succeeded: the downloads take what is added. */
	*downloads = made;
	return 0;
}

/*
 * Stops the downloads under way and frees the list.
 */
void
wb_downloads_close(
	struct wb_downloads *downloads)
{
	struct download_item *item;
	struct download_item *next;

	/* No downloads. */
	if (downloads == NULL)
		return;

	/* Tells the thread to stop what it writes and end. */
	wb_mutex_lock(&downloads->lock);

	downloads->stopping = 1;
	wb_cond_broadcast(&downloads->changed);

	wb_mutex_unlock(&downloads->lock);

	/* It has removed its ".part" file when it ends. */
	if (downloads->started)
		wb_thread_join(&downloads->thread);

	/* Frees what the list holds. */
	for (item = downloads->items; item != NULL; item = next) {
		next = item->next;
		download_item_free(item);
	}

	/* The record. */
	wb_cond_destroy(&downloads->changed);
	wb_mutex_destroy(&downloads->lock);
	free(downloads->folder);
	free(downloads);
}

/*
 * Puts bytes that are all here into the list, to be written.
 */
int
wb_downloads_add(
	struct wb_downloads *downloads,
	const struct wb_download_source *source,
	struct wb_buffer *body,
	int failure)
{
	struct download_item *item;
	size_t going;
	int started;
	int error;

	/* Refuses a call with nothing to add. */
	if (downloads == NULL || source == NULL || body == NULL)
		return EINVAL;

	/* The item, with its name and its origin. */
	error = download_item_new(source, &item);
	if (error != 0)
		return error;

	/* Takes the body over and puts the item at the head of the list. */
	wb_mutex_lock(&downloads->lock);

	/* One more than can be under way at once is a failed one. */
	going = download_going(downloads);
	if (failure == 0 && going >= DOWNLOAD_GOING_MAX)
		failure = EAGAIN;

	/* A download that cannot go keeps nothing to write. */
	item->downloads = downloads;
	item->state = BROWSER_DOWNLOAD_GOING;
	if (failure == 0) {
		item->total = body->length;
		item->body = *body;
		wb_buffer_init(body);
	} else {
		item->state = BROWSER_DOWNLOAD_FAILED;
		item->error = failure;
		wb_buffer_release(body);
	}

	download_insert(downloads, item);

	/* The thread, started at the first download; without it what is under way fails. */
	(void)download_start_thread(downloads);
	started = downloads->started;
	if (!started && item->state == BROWSER_DOWNLOAD_GOING) {
		item->state = BROWSER_DOWNLOAD_FAILED;
		item->error = EAGAIN;
		wb_buffer_release(&item->body);
	}

	download_news(downloads);

	wb_mutex_unlock(&downloads->lock);

	/* With no thread to tell the program, this one does. */
	if (!started)
		download_announce(downloads);

	/* Succeeded: the download is in the list. */
	return 0;
}

/*
 * Takes a response that is still coming over, to write it as it comes.
 */
int
wb_downloads_take(
	struct wb_downloads *downloads,
	const struct wb_download_source *source,
	struct net_request *request,
	struct wb_buffer *first,
	uint64_t total)
{
	struct download_item *item;
	struct download_loader *record;
	struct net_loader *loader;
	size_t going;
	int error;

	/* Refuses a call with nothing to take. */
	if (downloads == NULL || source == NULL || request == NULL || first == NULL)
		return EINVAL;

	/* The item, with its name and its origin. */
	error = download_item_new(source, &item);
	if (error != 0)
		return error;

	/* The thread must be there to take it, and there must be room for one more under way. */
	wb_mutex_lock(&downloads->lock);

	error = download_start_thread(downloads);
	going = download_going(downloads);
	if (error == 0 && going >= DOWNLOAD_GOING_MAX)
		error = EAGAIN;

	wb_mutex_unlock(&downloads->lock);

	/* The record of the request's loader, with a use for this download. */
	record = NULL;
	loader = net_request_loader(request);
	if (error == 0)
		error = download_record_use(downloads, loader, &record);
	if (error != 0) {
		download_item_free(item);
		return error;
	}

	/* The bytes that came already are written first. */
	item->downloads = downloads;
	item->state = BROWSER_DOWNLOAD_GOING;
	item->taken = 1;
	item->total = total;
	item->request = request;
	item->record = record;
	item->pending = *first;
	wb_buffer_init(first);

	/* The request is the thread's from here; one that ended meanwhile stays the caller's. */
	error = net_request_give(request, record->client, download_done, download_progress, item, 1);
	if (error != 0) {
		*first = item->pending;
		wb_buffer_init(&item->pending);
		download_item_free(item);

		wb_mutex_lock(&downloads->lock);

		record->uses--;
		download_ring(downloads);

		wb_mutex_unlock(&downloads->lock);

		return error;
	}

	/* The list has it, and the thread looks. */
	wb_mutex_lock(&downloads->lock);

	download_insert(downloads, item);
	download_news(downloads);
	download_ring(downloads);

	wb_mutex_unlock(&downloads->lock);

	/* Succeeded: the download goes on by itself. */
	return 0;
}

/*
 * Keeps a loader that is to be destroyed while downloads go on it.
 */
int
wb_downloads_keep_loader(
	struct wb_downloads *downloads,
	struct net_loader *loader)
{
	struct download_loader *record;

	/* No downloads, so none go on it. */
	if (downloads == NULL || loader == NULL)
		return 0;

	/* A record being closed is let end first: the loader stays the caller's. */
	wb_mutex_lock(&downloads->lock);

	for (;;) {
		record = download_record(downloads, loader);
		if (record == NULL || !record->closing)
			break;
		wb_cond_wait(&downloads->changed, &downloads->lock);
	}
	if (record == NULL) {
		wb_mutex_unlock(&downloads->lock);

		return 0;
	}

	/* The thread destroys it from now on, once this use of it is over. */
	record->owned = 1;
	record->uses++;

	wb_mutex_unlock(&downloads->lock);

	/* What its own client asked for goes, but for what goes on, and it tells nobody any more. */
	net_loader_keep_only(loader);
	net_loader_set_notify(loader, NULL, NULL);

	wb_mutex_lock(&downloads->lock);

	record->uses--;
	download_ring(downloads);

	wb_mutex_unlock(&downloads->lock);

	/* Succeeded: the loader is the thread's. */
	return 1;
}

/*
 * Reads the list, newest first, and lets the wake sound again.
 */
int
browser_downloads_read(
	struct browser_instance *instance,
	browser_download_each each,
	void *context)
{
	struct wb_downloads *downloads;
	struct download_copy *copies;
	const struct download_item *item;
	size_t count;
	size_t made;
	size_t index;
	int error;

	/* Refuses a call with nothing to read into. */
	if (instance == NULL || each == NULL)
		return EINVAL;

	/* An instance that saves nothing has nothing to read. */
	downloads = instance->downloads;
	if (downloads == NULL)
		return 0;

	/* Copies the list while it holds still, so that the program is called without the lock. */
	error = 0;
	made = 0;
	copies = NULL;
	wb_mutex_lock(&downloads->lock);

	count = downloads->count;
	if (count != 0) {
		copies = calloc(count, sizeof(*copies));
		if (copies == NULL)
			error = ENOMEM;
	}
	item = downloads->items;
	while (error == 0 && item != NULL) {
		error = download_copy_item(item, &copies[made]);
		made++;
		item = item->next;
	}

	/* Whatever changes from now on wakes the program again. */
	downloads->woken = 0;

	wb_mutex_unlock(&downloads->lock);

	/* Tells the program of each, then frees the copies. */
	for (index = 0; index < made; index++) {
		if (error == 0)
			each(context, &copies[index].download);
		download_copy_release(&copies[index]);
	}
	free(copies);

	/* Reports a list that could not be copied. */
	if (error != 0)
		return error;

	/* Succeeded: the program has read the list. */
	return 0;
}

/*
 * Stops a download under way; one that has ended stays as it is.
 */
int
browser_download_cancel(
	struct browser_instance *instance,
	uint64_t id)
{
	struct wb_downloads *downloads;
	struct download_item *item;

	/* Refuses no instance, and finds nothing in one that saves nothing. */
	if (instance == NULL)
		return EINVAL;
	downloads = instance->downloads;
	if (downloads == NULL)
		return ENOENT;

	wb_mutex_lock(&downloads->lock);

	item = download_find(downloads, id);
	if (item == NULL) {
		wb_mutex_unlock(&downloads->lock);

		return ENOENT;
	}

	/* The thread stops the one it writes; one it has not taken is canceled here. */
	if (item->state == BROWSER_DOWNLOAD_GOING) {
		item->canceled = 1;
		if (!item->taken) {
			item->state = BROWSER_DOWNLOAD_CANCELED;
			wb_buffer_release(&item->body);
		}
		download_news(downloads);
	}

	wb_mutex_unlock(&downloads->lock);

	/* Succeeded: the download is stopping or has ended. */
	return 0;
}

/*
 * Takes an ended download out of the list; its file stays.
 */
int
browser_download_remove(
	struct browser_instance *instance,
	uint64_t id)
{
	struct wb_downloads *downloads;
	struct download_item **link;
	struct download_item *item;

	/* Refuses no instance, and finds nothing in one that saves nothing. */
	if (instance == NULL)
		return EINVAL;
	downloads = instance->downloads;
	if (downloads == NULL)
		return ENOENT;

	wb_mutex_lock(&downloads->lock);

	/* Finds the link that holds it. */
	link = &downloads->items;
	while (*link != NULL && (*link)->id != id)
		link = &(*link)->next;
	item = *link;
	if (item == NULL) {
		wb_mutex_unlock(&downloads->lock);

		return ENOENT;
	}

	/* One under way is stopped first, with browser_download_cancel. */
	if (item->state == BROWSER_DOWNLOAD_GOING) {
		wb_mutex_unlock(&downloads->lock);

		return EBUSY;
	}
	*link = item->next;
	downloads->count--;

	wb_mutex_unlock(&downloads->lock);

	/* Succeeded: the list no longer holds it. */
	download_item_free(item);
	return 0;
}

/* The thread: writes each download in turn until the instance ends. */
static void
download_run(
	void *argument)
{
	struct wb_downloads *downloads;
	struct download_item *item;
	int tell;

	/* The downloads it writes. */
	downloads = argument;
	for (;;) {
		wb_mutex_lock(&downloads->lock);

		/* Waits for a change, a loader's news or a download to write. */
		item = download_next(downloads);
		while (!downloads->stopping && !downloads->news && !downloads->rung && item == NULL) {
			wb_cond_wait(&downloads->changed, &downloads->lock);
			item = download_next(downloads);
		}

		/* The instance is ending: what was not begun is left as it is. */
		if (downloads->stopping) {
			wb_mutex_unlock(&downloads->lock);

			download_stop_requests(downloads);
			return;
		}

		/* Takes the news and the item. */
		tell = downloads->news;
		downloads->news = 0;
		if (item != NULL)
			item->taken = 1;

		wb_mutex_unlock(&downloads->lock);

		/* Tells the program, serves the responses still coming, then writes. */
		if (tell)
			download_announce(downloads);
		download_serve(downloads);
		if (item != NULL)
			download_write(downloads, item);
	}
}

/* The oldest download under way that the thread has not taken, or NULL; the lock is held. */
static struct download_item *
download_next(
	const struct wb_downloads *downloads)
{
	struct download_item *item;
	struct download_item *oldest;

	/* The list is newest first, so the last found is the oldest. */
	oldest = NULL;
	for (item = downloads->items; item != NULL; item = item->next) {
		if (item->state == BROWSER_DOWNLOAD_GOING && !item->taken)
			oldest = item;
	}

	return oldest;
}

/* Writes one taken download whose bytes are all here and records how it ended. */
static void
download_write(
	struct wb_downloads *downloads,
	struct download_item *item)
{
	uint64_t free_bytes;
	int error;
	int space;

	/* A file larger than the room left is refused before it is written (a folder not there yet cannot be asked). */
	error = 0;
	if (item->total > 0) {
		space = wb_os_file_space(downloads->folder, &free_bytes);
		if (space == 0 && free_bytes < item->total)
			error = ENOSPC;
	}

	/* Makes the file and writes the bytes. */
	if (error == 0)
		error = download_open(downloads, item);
	if (error == 0)
		error = download_write_bytes(downloads, item, item->body.data, item->body.length);

	/* The bytes are written; their memory goes while the item is still the thread's alone. */
	wb_buffer_release(&item->body);

	/* Gives the file its name, or removes it, and records how it ended. */
	download_end(downloads, item, error);
}

/* Serves the responses still coming: their files, their loaders' dispatches and the loaders no longer used. */
static void
download_serve(
	struct wb_downloads *downloads)
{
	struct download_loader *record;

	/* The news the loaders rang about is looked at from here on. */
	wb_mutex_lock(&downloads->lock);

	downloads->rung = 0;

	wb_mutex_unlock(&downloads->lock);

	/* Files for the ones just taken, and an end for the ones canceled. */
	download_attend(downloads);

	/* Each loader's responses; only this thread removes a record, so each stays while it is dispatched. */
	wb_mutex_lock(&downloads->lock);

	record = downloads->loaders;

	wb_mutex_unlock(&downloads->lock);

	while (record != NULL) {
		(void)net_loader_client_dispatch_until(record->client, UINT64_MAX);

		wb_mutex_lock(&downloads->lock);

		record = record->next;

		wb_mutex_unlock(&downloads->lock);
	}

	/* A cancel that came while bytes were written. */
	download_attend(downloads);

	/* The loaders no download uses any more. */
	download_close_unused(downloads);
}

/* Makes the files of the responses just taken, and ends the canceled ones. */
static void
download_attend(
	struct wb_downloads *downloads)
{
	struct download_item *item;
	int canceled;
	int error;

	/* One at a time, each either gets its file or ends, so the search ends. */
	for (;;) {
		wb_mutex_lock(&downloads->lock);

		item = download_waiting(downloads);
		canceled = item != NULL && item->canceled;

		wb_mutex_unlock(&downloads->lock);

		if (item == NULL)
			return;

		/* A canceled one goes; another gets its file, with what came so far. */
		error = ECANCELED;
		if (!canceled)
			error = download_flush(downloads, item);
		if (error != 0)
			download_fail_request(downloads, item, error);
	}
}

/* A response's download that has no file yet or is canceled, or NULL; the lock is held. */
static struct download_item *
download_waiting(
	const struct wb_downloads *downloads)
{
	struct download_item *item;

	/* Looks through the list. */
	for (item = downloads->items; item != NULL; item = item->next) {
		if (item->state != BROWSER_DOWNLOAD_GOING || item->request == NULL)
			continue;
		if (item->file == NULL || item->canceled)
			return item;
	}

	/* None waits. */
	return NULL;
}

/* Closes the clients of the loaders no download uses, and destroys the loaders whose views are gone. */
static void
download_close_unused(
	struct wb_downloads *downloads)
{
	struct download_loader *record;
	struct download_loader **link;

	/* One at a time, the lock let go while it is closed. */
	for (;;) {
		wb_mutex_lock(&downloads->lock);

		record = downloads->loaders;
		while (record != NULL && record->uses != 0)
			record = record->next;
		if (record != NULL)
			record->closing = 1;

		wb_mutex_unlock(&downloads->lock);

		if (record == NULL)
			return;

		/* Its client, and the loader when nobody else holds it. */
		net_loader_client_close(record->client);
		if (record->owned)
			net_loader_destroy(record->loader);

		/* It is out of the records; a caller waiting for it goes on. */
		wb_mutex_lock(&downloads->lock);

		link = &downloads->loaders;
		while (*link != record)
			link = &(*link)->next;
		*link = record->next;
		wb_cond_broadcast(&downloads->changed);

		wb_mutex_unlock(&downloads->lock);

		free(record);
	}
}

/* At the instance's end: cancels the responses still coming, removing their files, and closes the loaders. */
static void
download_stop_requests(
	struct wb_downloads *downloads)
{
	struct download_item *item;

	/* Each response's download under way, one at a time. */
	for (;;) {
		wb_mutex_lock(&downloads->lock);

		item = downloads->items;
		while (item != NULL && (item->state != BROWSER_DOWNLOAD_GOING || item->request == NULL))
			item = item->next;

		wb_mutex_unlock(&downloads->lock);

		if (item == NULL)
			break;
		download_fail_request(downloads, item, ECANCELED);
	}

	/* Every record is unused now. */
	download_close_unused(downloads);
}

/* A loader's news: the thread looks.  From the loader's network thread. */
static void
download_notify(
	void *context)
{
	struct wb_downloads *downloads;

	downloads = context;
	wb_mutex_lock(&downloads->lock);

	download_ring(downloads);

	wb_mutex_unlock(&downloads->lock);
}

/* More of a response came: writes it, and cancels the request when it cannot be written or was canceled. */
static void
download_progress(
	void *context,
	struct net_request *request)
{
	struct download_item *item;
	struct net_progress progress;
	int error;

	/* What came joins what waits to be written. */
	item = context;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	error = 0;
	if (progress.bytes.length != 0)
		error = wb_buffer_append(&item->pending, progress.bytes.data, progress.bytes.length);
	net_progress_release(&progress);

	/* Writes it. */
	if (error == 0)
		error = download_flush(item->downloads, item);
	if (error != 0)
		download_fail_request(item->downloads, item, error);
}

/* A response ended: writes what was not written yet and ends its download. */
static void
download_done(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	struct download_item *item;
	struct wb_downloads *downloads;
	struct net_progress progress;
	int error;

	/* What came last is taken from the progress first, as the callback of progress does. */
	item = context;
	downloads = item->downloads;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	error = 0;
	if (progress.bytes.length != 0)
		error = wb_buffer_append(&item->pending, progress.bytes.data, progress.bytes.length);
	net_progress_release(&progress);
	if (error == 0)
		error = download_flush(downloads, item);

	/* A request that failed, or whose body stopped short, is a failed download. */
	if (error == 0)
		error = net_request_error(request);
	response = net_request_response(request);
	if (error == 0 && response->cut)
		error = ECONNABORTED;

	/* A streamed body came in parts alone; one that ended before the loader knew it was given brings it whole, with its tail. */
	if (error == 0 && response->body.length != 0 && response->body.length < item->received)
		error = EIO;
	if (error == 0 && response->body.length != 0)
		error = download_write_bytes(downloads, item, response->body.data + item->received, response->body.length - (size_t)item->received);

	/* The request ends here, and its download with it. */
	item->request = NULL;
	download_end(downloads, item, error);
}

/* Makes a response's file if it has none, and writes what waits to be written. */
static int
download_flush(
	struct wb_downloads *downloads,
	struct download_item *item)
{
	uint64_t free_bytes;
	int space;
	int error;

	/* The file, made at the first bytes; a response larger than the room left is refused first. */
	if (item->file == NULL) {
		if (item->total > 0) {
			space = wb_os_file_space(downloads->folder, &free_bytes);
			if (space == 0 && free_bytes < item->total)
				return ENOSPC;
		}
		error = download_open(downloads, item);
		if (error != 0)
			return error;
	}

	/* What waits. */
	error = download_write_bytes(downloads, item, item->pending.data, item->pending.length);
	wb_buffer_clear(&item->pending);
	if (error != 0)
		return error;

	/* Succeeded: what came is in the file. */
	return 0;
}

/* Cancels a response's request and ends its download with an error (ECANCELED for a canceled one). */
static void
download_fail_request(
	struct wb_downloads *downloads,
	struct download_item *item,
	int error)
{
	/* The connection closes, and no callback of it comes any more. */
	net_request_cancel(item->request);
	item->request = NULL;

	download_end(downloads, item, error);
}

/*
 * Ends a download's file and records how it ended: 0 gives the ".part" file
 * its name, ECANCELED and failures remove it.  A response's download lets go
 * of the record of its loader.
 */
static void
download_end(
	struct wb_downloads *downloads,
	struct download_item *item,
	int error)
{
	struct download_loader *record;
	struct wb_buffer final_path;
	const char *name;
	int closed;
	int stop;

	/* Closes the file, which shows a failure of the disk that came late. */
	wb_buffer_init(&final_path);
	if (item->file != NULL) {
		errno = 0;
		closed = fclose(item->file);
		item->file = NULL;
		if (closed != 0 && error == 0) {
			error = errno;
			if (error == 0)
				error = EIO;
		}

		/* A download stopped at the end gets no name either. */
		if (error == 0) {
			stop = download_should_stop(downloads, item);
			if (stop)
				error = ECANCELED;
		}

		/* The whole file takes its name; a download that did not end leaves none. */
		if (error == 0)
			error = wb_download_finish(downloads->folder, wb_buffer_string(&item->planned), wb_buffer_string(&item->partial), &final_path);
		if (error != 0)
			(void)wb_os_file_remove(wb_buffer_string(&item->partial));
	}
	wb_buffer_release(&item->pending);
	wb_buffer_release(&item->partial);
	wb_buffer_release(&item->planned);

	/* Records how it ended, and lets the loader go. */
	wb_mutex_lock(&downloads->lock);

	if (error == ECANCELED) {
		item->state = BROWSER_DOWNLOAD_CANCELED;
		download_text_set(&item->path, "", 0);
	} else if (error != 0) {
		item->state = BROWSER_DOWNLOAD_FAILED;
		item->error = error;
		download_text_set(&item->path, "", 0);
	} else {
		item->state = BROWSER_DOWNLOAD_DONE;
		download_text_set(&item->path, wb_buffer_string(&final_path), final_path.length);
		name = download_basename(wb_buffer_string(&final_path));
		download_text_set(&item->name, name, strlen(name));
	}
	record = item->record;
	item->record = NULL;
	if (record != NULL)
		record->uses--;
	download_news(downloads);

	wb_mutex_unlock(&downloads->lock);

	/* The name is no longer needed. */
	wb_buffer_release(&final_path);
}

/* Makes a download's ".part" file of the first free number and shows it in the list. */
static int
download_open(
	struct wb_downloads *downloads,
	struct download_item *item)
{
	const char *name;
	size_t length;
	int error;

	/* The name the download was planned with: the one in the item changes as the file is made. */
	wb_buffer_clear(&item->planned);
	error = wb_buffer_append(&item->planned, item->name.data, item->name.length);
	if (error != 0)
		return error;

	/* The file. */
	error = wb_download_begin(downloads->folder, wb_buffer_string(&item->planned), &item->partial, &item->file);
	if (error != 0)
		return error;

	/* The list shows the file being written and the name its number gives it. */
	name = download_basename(wb_buffer_string(&item->partial));
	length = strlen(name) - strlen(".part");
	wb_mutex_lock(&downloads->lock);

	download_text_set(&item->path, wb_buffer_string(&item->partial), item->partial.length);
	download_text_set(&item->name, name, length);
	download_news(downloads);

	wb_mutex_unlock(&downloads->lock);

	download_announce(downloads);

	/* Succeeded: the file takes the bytes. */
	return 0;
}

/* Writes bytes into a download's file in pieces, counting them; ECANCELED when it was stopped. */
static int
download_write_bytes(
	struct wb_downloads *downloads,
	struct download_item *item,
	const uint8_t *bytes,
	size_t length)
{
	size_t offset;
	size_t piece;
	size_t written;
	uint64_t now;
	int stop;
	int tell;
	int rung;
	int code;

	/* Writes one piece at a time. */
	offset = 0;
	while (offset < length) {
		piece = length - offset;
		if (piece > DOWNLOAD_PIECE)
			piece = DOWNLOAD_PIECE;
		errno = 0;
		written = fwrite(bytes + offset, 1U, piece, item->file);
		code = errno;
		offset += written;

		/* Counts what went out and looks whether to stop or to tell the program. */
		now = wb_os_monotonic_ns();
		wb_mutex_lock(&downloads->lock);

		item->received += written;
		stop = item->canceled || downloads->stopping;
		tell = downloads->news || now - downloads->woke_ns >= DOWNLOAD_WAKE_NS;
		downloads->news = 0;
		rung = downloads->rung && item->record == NULL;

		wb_mutex_unlock(&downloads->lock);

		if (tell)
			download_announce(downloads);

		/* A piece not written whole is a failure of the disk. */
		if (written != piece) {
			if (code == 0)
				return EIO;
			return code;
		}

		/* The program or the instance's end stops it. */
		if (stop)
			return ECANCELED;

		/* A long write of bytes that are all here does not hold up the responses still coming. */
		if (rung)
			download_serve(downloads);
	}

	/* Succeeded: every byte is written. */
	return 0;
}

/* Makes an item with its name and its origin, not yet in the list. */
static int
download_item_new(
	const struct wb_download_source *source,
	struct download_item **item)
{
	struct download_item *made;
	int error;

	/* The record and its empty buffers. */
	*item = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	wb_buffer_init(&made->name);
	wb_buffer_init(&made->path);
	wb_buffer_init(&made->origin);
	wb_buffer_init(&made->body);
	wb_buffer_init(&made->planned);
	wb_buffer_init(&made->partial);
	wb_buffer_init(&made->pending);

	/* What the list shows of it. */
	error = wb_download_name(source, &made->name);
	if (error == 0 && source->url != NULL)
		error = download_origin(source->url, &made->origin);
	if (error != 0) {
		download_item_free(made);
		return error;
	}

	/* Succeeded: the item is the caller's. */
	*item = made;
	return 0;
}

/* Starts the thread unless it runs; the lock is held. */
static int
download_start_thread(
	struct wb_downloads *downloads)
{
	int error;

	/* One thread for every download. */
	if (downloads->started)
		return 0;
	error = wb_thread_start("browser-saves", 0, download_run, downloads, &downloads->thread);
	if (error != 0)
		return EAGAIN;
	downloads->started = 1;

	/* Succeeded: it writes what is in the list. */
	return 0;
}

/* The record of a loader, or NULL; the lock is held. */
static struct download_loader *
download_record(
	struct wb_downloads *downloads,
	struct net_loader *loader)
{
	struct download_loader *record;

	/* Looks through the records. */
	for (record = downloads->loaders; record != NULL; record = record->next) {
		if (record->loader == loader)
			return record;
	}

	/* No record of it. */
	return NULL;
}

/* Gives a loader's record one more use, making it (with a client of the loader) when there is none. */
static int
download_record_use(
	struct wb_downloads *downloads,
	struct net_loader *loader,
	struct download_loader **record)
{
	struct download_loader *found;
	struct download_loader *made;
	int error;

	/* The record there is; one being closed is let end first. */
	*record = NULL;
	wb_mutex_lock(&downloads->lock);

	for (;;) {
		found = download_record(downloads, loader);
		if (found == NULL || !found->closing)
			break;
		wb_cond_wait(&downloads->changed, &downloads->lock);
	}
	if (found != NULL)
		found->uses++;

	wb_mutex_unlock(&downloads->lock);

	if (found != NULL) {
		*record = found;
		return 0;
	}

	/* A new one, with a client of the loader that the thread dispatches. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->loader = loader;
	made->uses = 1;
	error = net_loader_client_open(loader, download_notify, downloads, &made->client);
	if (error != 0) {
		free(made);
		return error;
	}

	/* One made meanwhile by another thread of the loader is used instead. */
	wb_mutex_lock(&downloads->lock);

	found = download_record(downloads, loader);
	if (found != NULL && !found->closing) {
		found->uses++;
	} else {
		made->next = downloads->loaders;
		downloads->loaders = made;
		found = made;
	}

	wb_mutex_unlock(&downloads->lock);

	if (found != made) {
		net_loader_client_close(made->client);
		free(made);
	}

	/* Succeeded: the record has a use for the caller. */
	*record = found;
	return 0;
}

/* Whether the program canceled the download or the instance is ending. */
static int
download_should_stop(
	struct wb_downloads *downloads,
	const struct download_item *item)
{
	int stop;

	wb_mutex_lock(&downloads->lock);

	stop = item->canceled || downloads->stopping;

	wb_mutex_unlock(&downloads->lock);

	return stop;
}

/* Wakes the program, unless it was woken and has not read the list since; the lock is not held. */
static void
download_announce(
	struct wb_downloads *downloads)
{
	uint64_t now;
	int fire;

	/* Marks the wake as given. */
	now = wb_os_monotonic_ns();
	wb_mutex_lock(&downloads->lock);

	fire = 0;
	if (!downloads->woken) {
		downloads->woken = 1;
		downloads->woke_ns = now;
		fire = 1;
	}

	wb_mutex_unlock(&downloads->lock);

	/* The program's wake, which may call back in. */
	if (fire && downloads->wake != NULL)
		downloads->wake(downloads->wake_context);
}

/* Has the thread look at its loaders; the lock is held. */
static void
download_ring(
	struct wb_downloads *downloads)
{
	/* The thread wakes to it. */
	downloads->rung = 1;
	wb_cond_broadcast(&downloads->changed);
}

/* Puts an item at the head of the list with its id; the lock is held. */
static void
download_insert(
	struct wb_downloads *downloads,
	struct download_item *item)
{
	/* The newest first; the oldest ended ones past the most kept go. */
	downloads->next_id++;
	item->id = downloads->next_id;
	item->next = downloads->items;
	downloads->items = item;
	downloads->count++;
	download_trim(downloads);
}

/* Notes a change for the thread to tell of; the lock is held. */
static void
download_news(
	struct wb_downloads *downloads)
{
	/* The thread gives the wake. */
	downloads->news = 1;
	wb_cond_broadcast(&downloads->changed);
}

/* Drops the oldest ended downloads past the most the list keeps; the lock is held. */
static void
download_trim(
	struct wb_downloads *downloads)
{
	struct download_item **link;
	struct download_item **ended;
	struct download_item *item;

	/* Until the list fits, or only downloads under way are left. */
	while (downloads->count > DOWNLOAD_ITEMS_MAX) {
		/* The last ended one found is the oldest. */
		ended = NULL;
		for (link = &downloads->items; *link != NULL; link = &(*link)->next) {
			if ((*link)->state != BROWSER_DOWNLOAD_GOING)
				ended = link;
		}
		if (ended == NULL)
			return;

		/* Takes it out. */
		item = *ended;
		*ended = item->next;
		downloads->count--;
		download_item_free(item);
	}
}

/* How many downloads are under way; the lock is held. */
static size_t
download_going(
	const struct wb_downloads *downloads)
{
	const struct download_item *item;
	size_t going;

	/* Counts them. */
	going = 0;
	for (item = downloads->items; item != NULL; item = item->next) {
		if (item->state == BROWSER_DOWNLOAD_GOING)
			going++;
	}

	return going;
}

/* The download of an id, or NULL; the lock is held. */
static struct download_item *
download_find(
	const struct wb_downloads *downloads,
	uint64_t id)
{
	struct download_item *item;

	/* Looks through the list. */
	for (item = downloads->items; item != NULL; item = item->next) {
		if (item->id == id)
			return item;
	}

	/* No such download. */
	return NULL;
}

/* Frees an item taken out of the list. */
static void
download_item_free(
	struct download_item *item)
{
	/* The buffers, then the record. */
	wb_buffer_release(&item->name);
	wb_buffer_release(&item->path);
	wb_buffer_release(&item->origin);
	wb_buffer_release(&item->body);
	wb_buffer_release(&item->planned);
	wb_buffer_release(&item->partial);
	wb_buffer_release(&item->pending);
	free(item);
}

/*
 * Appends the origin of an http, https or other URL that has one; nothing for
 * a blob:, data: or opaque one, or a URL that cannot be read.
 */
static int
download_origin(
	const char *url,
	struct wb_buffer *origin)
{
	struct net_url parts;
	int blob;
	int data;
	int opaque;
	int error;

	/* A blob: or data: URL has no origin of its own to show. */
	blob = strncmp(url, "blob:", 5U);
	data = strncmp(url, "data:", 5U);
	if (blob == 0 || data == 0)
		return 0;

	/* The origin of the URL; only a lack of memory is a failure. */
	memset(&parts, 0, sizeof(parts));
	error = net_url_parse(url, strlen(url), NULL, &parts);
	if (error == 0)
		error = net_url_component(&parts, NET_URL_ORIGIN, origin);
	net_url_release(&parts);
	if (error == ENOMEM)
		return ENOMEM;

	/* An opaque origin, or a URL that gives none, shows nothing. */
	opaque = strcmp(wb_buffer_string(origin), "null");
	if (error != 0 || opaque == 0)
		wb_buffer_clear(origin);

	/* Succeeded: the origin is known, or there is none. */
	return 0;
}

/* Replaces a buffer's text; a lack of memory keeps what it held. */
static void
download_text_set(
	struct wb_buffer *buffer,
	const char *text,
	size_t length)
{
	int error;

	/* Makes the room first, so that the replacement cannot fail half way. */
	error = wb_buffer_reserve(buffer, length);
	if (error != 0)
		return;
	wb_buffer_clear(buffer);
	(void)wb_buffer_append(buffer, text, length);
}

/* The part of a path after its last separator. */
static const char *
download_basename(
	const char *path)
{
	const char *at;
	const char *name;

	/* Follows each separator. */
	name = path;
	for (at = path; *at != '\0'; at++) {
		if (*at == '/' || *at == '\\')
			name = at + 1;
	}

	return name;
}

/* Copies one item's words for the program. */
static int
download_copy_item(
	const struct download_item *item,
	struct download_copy *copy)
{
	int error;

	/* The strings of its own. */
	wb_buffer_init(&copy->name);
	wb_buffer_init(&copy->path);
	wb_buffer_init(&copy->origin);
	error = wb_buffer_append(&copy->name, item->name.data, item->name.length);
	if (error != 0)
		return error;
	error = wb_buffer_append(&copy->path, item->path.data, item->path.length);
	if (error != 0)
		return error;
	error = wb_buffer_append(&copy->origin, item->origin.data, item->origin.length);
	if (error != 0)
		return error;

	/* The record the program reads. */
	copy->download.id = item->id;
	copy->download.state = item->state;
	copy->download.name = wb_buffer_string(&copy->name);
	copy->download.path = wb_buffer_string(&copy->path);
	copy->download.origin = wb_buffer_string(&copy->origin);
	copy->download.received = item->received;
	copy->download.total = item->total;
	copy->download.error = item->error;

	/* Succeeded: the copy stands on its own. */
	return 0;
}

/* Frees a copy's strings (one that was not filled holds none). */
static void
download_copy_release(
	struct download_copy *copy)
{
	/* The three strings. */
	wb_buffer_release(&copy->name);
	wb_buffer_release(&copy->path);
	wb_buffer_release(&copy->origin);
}
