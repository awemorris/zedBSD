/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form of the browser's history (history.c): one line of text per visit
 * after one line of header, read into a list, pruned and erased in memory.
 * Nothing here touches a file or the window, so that a host test runs it.
 *
 * A file of version 1:
 *   keiland-history 1 <generation> <last pruned, ms>
 *   V<TAB><when, ms><TAB><url><TAB><title>
 *   T<TAB><when of the V, ms><TAB><url><TAB><title>
 */

#ifndef KEILAND_BROWSER_SHELL_HISTORY_H
#define KEILAND_BROWSER_SHELL_HISTORY_H

#include <stddef.h>
#include <stdint.h>

/* The version of the file's form. */
#define HISTORY_VERSION		1U

/* The longest URL kept (a longer one is not). */
#define HISTORY_URL_MAX		8191U

/* The room of a title, with its end. */
#define HISTORY_TITLE_MAX	512U

/* How long a visit is kept. */
#define HISTORY_KEPT_MS		(90LL * 24LL * 60LL * 60LL * 1000LL)

/* The most visits kept. */
#define HISTORY_KEPT_VISITS	50000U

/* The room the header's line needs at most. */
#define HISTORY_HEADER_MAX	96U

/* One visit: when (ms since 1970), where, and the page's title ("" for none). */
struct history_visit {
	int64_t when_ms;
	char *url;
	char *title;
};

/* The visits as a file holds them, in its order. */
struct history_list {
	struct history_visit *visits;
	size_t count;
	size_t room;
	uint64_t generation;	/* the file's, which grows as it is written anew */
	int64_t pruned_ms;	/* when the old ones were last taken out */
	size_t skipped;		/* lines that could not be read */
};

/* Which visits to take out: all that match every part given. */
struct history_erase {
	int64_t from_ms;	/* the first moment, INT64_MIN for any */
	int64_t to_ms;		/* the moment after the last, INT64_MAX for any */
	const char *url;	/* the page, or NULL */
	const char *host;	/* the host, or NULL */
};

/*
 * Gives the URL a visit is kept under: an http, https or file URL, without
 * the user's name and password of an http or https one; an absolute path, as
 * a local page is named, is written as its file: URL.  The caller frees
 * *kept.  Returns 0, ENOTSUP for a URL that is not kept, or ENOMEM.
 */
int history_url_keep(const char *url, char **kept);

/*
 * Writes a title as a line holds it into out (size bytes): control bytes
 * become spaces and a long one is cut at a character's boundary.  NULL is
 * the empty title.
 */
void history_title_clean(const char *title, char *out, size_t size);

/*
 * Builds the line of one visit ('V') or of its later title ('T'), with its
 * ending newline.  The caller frees *line.  Returns 0, EINVAL for another
 * kind or a moment before 1970, ENOTSUP for a URL that is not kept, or
 * ENOMEM.
 */
int history_line(char kind, int64_t when_ms, const char *url, const char *title, char **line, size_t *length);

/* Writes the header's line of a list into out (size bytes).  Returns 0 or EOVERFLOW. */
int history_header(const struct history_list *list, char *out, size_t size);

/*
 * Reads the header of a file's bytes: its generation, when it was last
 * pruned and, in *used, where the lines begin.  A file that is empty or is
 * not a history gives a generation of 0 and a *used of 0, and nothing of it
 * is read.  Returns 0, or ENOTSUP for another version.
 */
int history_read_header(const char *data, size_t length, uint64_t *generation, int64_t *pruned_ms, size_t *used);

/*
 * Reads a file's bytes, header and all, into a list the caller has set to
 * zero.  Lines that cannot be read are counted in the list and skipped.
 * Returns 0, ENOTSUP for another version, or ENOMEM with what was read
 * before it.
 */
int history_parse(struct history_list *list, const char *data, size_t length);

/* Writes a list as a whole file's bytes; the caller frees *text.  Returns 0 or ENOMEM. */
int history_text(const struct history_list *list, char **text, size_t *length);

/*
 * The host of an http or https URL, without its port and brackets: gives its
 * length and points *host into url.  0 for a URL with no host.
 */
size_t history_host(const char *url, const char **host);

/* Tells whether a visit matches every part of what is erased. */
int history_matches(const struct history_erase *erase, const struct history_visit *visit);

/* Takes out the matching visits, keeping the order of the rest; returns how many. */
size_t history_remove(struct history_list *list, const struct history_erase *erase);

/* Takes out the visits that are too old and the oldest beyond the most kept; returns how many. */
size_t history_prune(struct history_list *list, int64_t now_ms);

/* Frees what a list holds and sets it to zero. */
void history_release(struct history_list *list);

#endif
