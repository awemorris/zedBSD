/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form of the browser's history (see history.h).
 */

#include "shell/history.h"

#include <errno.h>
#include <string.h>

/*
 * Gives the URL a visit is kept under.
 */
int
history_url_keep(
	const char *url,
	char **kept)
{
	(void)url;
	(void)kept;
	return ENOTSUP;
}

/*
 * Writes a title as a line holds it.
 */
void
history_title_clean(
	const char *title,
	char *out,
	size_t size)
{
	(void)title;
	if (size > 0U)
		out[0] = '\0';
}

/*
 * Builds the line of one visit.
 */
int
history_line(
	char kind,
	int64_t when_ms,
	const char *url,
	const char *title,
	char **line,
	size_t *length)
{
	(void)kind;
	(void)when_ms;
	(void)url;
	(void)title;
	(void)line;
	(void)length;
	return ENOTSUP;
}

/*
 * Writes the header's line of a list.
 */
int
history_header(
	const struct history_list *list,
	char *out,
	size_t size)
{
	(void)list;
	(void)out;
	(void)size;
	return ENOTSUP;
}

/*
 * Reads the header of a file's bytes.
 */
int
history_read_header(
	const char *data,
	size_t length,
	uint64_t *generation,
	int64_t *pruned_ms,
	size_t *used)
{
	(void)data;
	(void)length;
	(void)generation;
	(void)pruned_ms;
	(void)used;
	return ENOTSUP;
}

/*
 * Reads a file's bytes into a list.
 */
int
history_parse(
	struct history_list *list,
	const char *data,
	size_t length)
{
	(void)list;
	(void)data;
	(void)length;
	return ENOTSUP;
}

/*
 * Writes a list as a whole file's bytes.
 */
int
history_text(
	const struct history_list *list,
	char **text,
	size_t *length)
{
	(void)list;
	(void)text;
	(void)length;
	return ENOTSUP;
}

/*
 * Gives the host of a URL.
 */
size_t
history_host(
	const char *url,
	const char **host)
{
	*host = url;
	return 0U;
}

/*
 * Tells whether a visit matches what is erased.
 */
int
history_matches(
	const struct history_erase *erase,
	const struct history_visit *visit)
{
	(void)erase;
	(void)visit;
	return 0;
}

/*
 * Takes out the matching visits.
 */
size_t
history_remove(
	struct history_list *list,
	const struct history_erase *erase)
{
	(void)list;
	(void)erase;
	return 0U;
}

/*
 * Takes out the old visits.
 */
size_t
history_prune(
	struct history_list *list,
	int64_t now_ms)
{
	(void)list;
	(void)now_ms;
	return 0U;
}

/*
 * Frees what a list holds.
 */
void
history_release(
	struct history_list *list)
{
	memset(list, 0, sizeof(*list));
}
