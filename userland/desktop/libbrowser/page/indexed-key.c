/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The storage key of a window's IndexedDB: the name its databases are kept
 * under on disk.  It is ASCII: the window's origin alone when it is top-level
 * or every document that embeds it is of its site, else the origin, '^' and
 * the top-level document's site, so that a frame in another site's page sees
 * only what it kept there.  A web origin is written as it serializes
 * (bind_origin's text), the profile of local files as "file://".
 *
 * A window of an opaque origin has no key.  One under a top-level document
 * that has no site to name is given a key with "view:" and a number of its
 * page in the site's place; that number is met again by another page, so such
 * a key is never written to disk: it is for a store in memory only.  A way up
 * that is cut is an error, never taken for the top.
 */

#include "page/page.h"
#include "bind/internal.h"

#include <errno.h>
#include <string.h>

/*
 * Writes the storage key of a window of the page into out (on the window's
 * thread).  *memory is 1 when the key may not be written to disk.  Returns 0,
 * EACCES for a window of an opaque origin, ENOENT when the way up to the
 * top-level document is cut, or ENOMEM; out is empty on failure.
 */
int
page_window_indexed_key(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *out,
	int *memory)
{
	const struct bind_origin *origin;
	struct wb_buffer partition;
	struct wb_buffer alone;
	const char *own;
	const char *top;
	int opaque;
	int same;
	int error;

	/* Starts with no key. */
	wb_buffer_clear(out);
	*memory = 0;

	/* An opaque origin keeps nothing. */
	origin = bind_window_origin(window);
	if (origin->kind == BIND_ORIGIN_OPAQUE)
		return EACCES;

	/* The profile of local files serializes as "null", which would be any opaque origin's too. */
	own = origin->text;
	if (origin->kind == BIND_ORIGIN_FILE)
		own = "file://";

	/* Finds where the window is embedded. */
	wb_buffer_init(&partition);
	wb_buffer_init(&alone);
	error = page_window_partition(page, window, &partition, &opaque);
	if (error != 0)
		goto done;

	/* Names what follows the origin: nothing, the top's site, or a number of the page for a top without one. */
	top = NULL;
	if (opaque) {
		error = wb_buffer_printf(&alone, "view:%llu", (unsigned long long)page->window->number);
		if (error != 0)
			goto done;
		top = wb_buffer_string(&alone);
	} else {
		same = strcmp(wb_buffer_string(&partition), "1");
		if (same != 0)
			top = wb_buffer_string(&partition) + 2;
	}

	/* Puts the key together. */
	error = page_indexed_key_text(own, top, out);
	if (error != 0)
		goto done;
	*memory = opaque;

done:
	wb_buffer_release(&alone);
	wb_buffer_release(&partition);
	if (error != 0)
		return error;

	/* Succeeded: out holds the key. */
	return 0;
}

/*
 * Writes a storage key from its two parts into out: the origin, and for a
 * window another site's document embeds '^' and the top-level site (NULL:
 * every embedding document is of the window's site).  Returns 0 or ENOMEM;
 * out is empty on failure.
 */
int
page_indexed_key_text(
	const char *origin,
	const char *top_site,
	struct wb_buffer *out)
{
	int error;

	/* The window's own origin. */
	wb_buffer_clear(out);
	error = wb_buffer_append_string(out, origin);
	if (error != 0)
		goto fail;

	/* Then the site it is embedded in; '^' is in no host, so the parts stay apart. */
	if (top_site != NULL) {
		error = wb_buffer_append_byte(out, '^');
		if (error != 0)
			goto fail;
		error = wb_buffer_append_string(out, top_site);
		if (error != 0)
			goto fail;
	}

	/* Succeeded: out holds the key. */
	return 0;

fail:
	wb_buffer_clear(out);
	return error;
}
