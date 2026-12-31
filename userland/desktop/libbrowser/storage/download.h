/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The downloads of an instance (storage/download.c): the list of them and
 * the one thread that writes them into the program's folder, so that the
 * pages' threads never wait for a disk.  A response still coming is handed
 * over with its request, which goes on in the thread after its view.
 * browser_downloads_read and its neighbours of <browser/browser.h> are
 * defined there too.
 */

#ifndef KEILAND_BROWSER_STORAGE_DOWNLOAD_H
#define KEILAND_BROWSER_STORAGE_DOWNLOAD_H

#include "base/base.h"
#include "storage/download-name.h"

#include <browser/browser.h>

struct net_loader;
struct net_request;
struct wb_downloads;

/*
 * Makes an instance's downloads, saving into folder (not NULL, not empty),
 * with no thread yet; wake (NULL for none) is called with wake_context when
 * the list changes.  Returns 0, EINVAL, ENOMEM or the error of its lock.
 */
int wb_downloads_open(const char *folder, browser_wake wake, void *wake_context, struct wb_downloads **downloads);

/*
 * Cancels the downloads under way, waits until their ".part" files are
 * removed and frees everything; NULL does nothing.
 */
void wb_downloads_close(struct wb_downloads *downloads);

/*
 * Saves bytes that are all here; the body is taken over (emptied) when 0 is
 * returned.  error: why the response is not whole, which fails the download
 * at once (0: it is).  From any of the engine's threads.  Returns 0 or
 * ENOMEM; a download that cannot be saved is in the list as a failed one.
 */
int wb_downloads_add(struct wb_downloads *downloads, const struct wb_download_source *source, struct wb_buffer *body, int error);

/*
 * Takes a response still coming over, to write it as it comes: request is
 * one told of progress, whose head was handed over, first the body bytes
 * that came so far and total the body's length when it is known (0: not).
 * From the thread of the client the request is of (also from its progress
 * callback); the callbacks of the request never run for the caller again.
 * Returns 0 (first is emptied), EAGAIN, ENOMEM, EALREADY when the request
 * has ended already, or another errno value; a failure leaves the request
 * and first as they were.
 */
int wb_downloads_take(struct wb_downloads *downloads, const struct wb_download_source *source, struct net_request *request, struct wb_buffer *first, uint64_t total);

/*
 * Before destroying a loader: returns 1 when downloads go on it, which the
 * downloads then own (the requests of its own client that do not go on are
 * cancelled, and it tells nobody of its news), or 0, and it stays the
 * caller's.  NULL downloads: 0.
 */
int wb_downloads_keep_loader(struct wb_downloads *downloads, struct net_loader *loader);

#endif
