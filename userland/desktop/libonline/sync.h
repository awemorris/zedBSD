/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Incremental stream sync marks, item headers and page application engine.
 *
 * Each sync stream stores an opaque mark record under "m/<stream>" and items
 * under "i/<stream>/<id>" (percent-encoded via ol_key).  Every item value
 * begins with a 12-byte header: 'L' (live) or 'X' (deleted at the service
 * while a local change still waits), followed by a 10-digit decimal
 * generation number and '\n'.
 *
 * Pages are committed atomically alongside the updated mark and optional
 * extra keys under the queue lock so concurrent queue settlements never
 * overwrite newer service versions or get lost across crashes.
 */

#ifndef LIBONLINE_SYNC_H
#define LIBONLINE_SYNC_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/session.h"

#include <stddef.h>
#include <stdint.h>

struct ol_queue;

/*
 * One item returned in a sync page.
 *
 * When gone is nonzero, the item was deleted at the service; otherwise value
 * holds length bytes of kind-specific payload (without the 12-byte item header).
 */
struct ol_item {
	char *id;
	int gone;
	void *value;
	size_t length;
};

/*
 * One fetched page of items and opaque continuation/completion marks.
 *
 * extra holds optional kind-specific keys to include in the same database
 * commit as the page's items and mark, or NULL when none are needed.
 */
struct ol_page {
	struct ol_item *items;
	size_t count;
	char *next;
	char *done;
	unsigned skipped;
	struct ol_batch *extra;
};

/*
 * Kind callback that fetches one page from the service starting at mark.
 *
 * whole is nonzero during a FULL resync.  The callback populates outcome->kind
 * (OL_DONE on success) and, on OL_DONE, fills page.
 */
typedef void ol_page_fn(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);

int ol_sync_run(struct ol_db *db, struct ol_queue *queue, const char *stream, const char *scope, ol_page_fn *fetch, void *context, struct ol_cancel *cancel, int *again, struct ol_outcome *outcome);	/* again: run once more soon */
int ol_sync_reset(struct ol_db *db, const char *stream);	/* the mark only, the generation goes on: the next run reads all again */
int ol_sync_forget(struct ol_db *db, const char *stream);	/* the items and the mark (a folder that is gone); items with waiting changes stay as X */
int ol_item_get(struct ol_db *db, const char *key, void **value, size_t *length, int *gone);	/* without the head */
int ol_key(char *key, size_t room, const char *stream, const char *id);	/* i/<stream>/<id> with %XX for %, / and controls; EMSGSIZE past 512 bytes */
int64_t ol_time_read(int64_t saved, int64_t now);		/* clamps future saved wall-clock seconds to now */
int64_t ol_time_read_ahead(int64_t saved, int64_t now, int64_t max_ahead);	/* clamps saved > now + max_ahead to now */

#endif
