/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the history's list (library-rows.c): the visits newest first,
 * a heading for each day, one row for a page visited several times a day, and
 * the search.  Nothing here touches the window or a file, so that a host test
 * runs it.
 */

#ifndef KEILAND_BROWSER_SHELL_LIBRARY_ROWS_H
#define KEILAND_BROWSER_SHELL_LIBRARY_ROWS_H

#include "shell/history.h"

#include <stddef.h>
#include <stdint.h>

/* One row of the history's list: a day's heading, or a page visited that day. */
struct library_row {
	int heading;
	int64_t from_ms;	/* the row's day: its first moment, and the next day's */
	int64_t to_ms;
	size_t visit;		/* the visit shown (of a heading, the day's newest) */
	size_t count;		/* of a heading, the pages under it */
};

/* The rows, in the order of the screen; they name visits of the list they were built of. */
struct library_rows {
	struct library_row *rows;
	size_t count;
};

/*
 * Builds the rows of a list for the words searched (NULL or blank: all),
 * freeing those before only when it succeeds.  Returns 0 or ENOMEM.
 */
int library_rows_build(struct library_rows *rows, const struct history_list *list, const char *words);

/* Frees the rows and sets them to none. */
void library_rows_release(struct library_rows *rows);

/* Tells whether every word of the words is in the title or the URL, ASCII in either case. */
int library_words_match(const char *words, const char *title, const char *url);

/* The local day a moment is in: its first moment, and the next day's. */
void library_day(int64_t when_ms, int64_t *from_ms, int64_t *to_ms);

#endif
