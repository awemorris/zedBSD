/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bookmarks as the HTML file other browsers write and read (the
 * NETSCAPE-Bookmark-file-1 form): a folder is an H3 followed by a DL with
 * what is in it, a page is an A with HREF and ADD_DATE.
 */

#include "shell/bookmark.h"

#include <errno.h>
#include <stdlib.h>

/*
 * Reads another browser's file of bookmarks into changes.
 */
int
bookmark_html_read(
	const char *data,
	size_t length,
	const char *folder,
	int64_t now_ms,
	struct bookmark_change **changes,
	size_t *count)
{
	(void)data;
	(void)length;
	(void)folder;
	(void)now_ms;
	*changes = NULL;
	*count = 0U;
	return ENOTSUP;
}

/*
 * Frees what a reading gave.
 */
void
bookmark_changes_free(
	struct bookmark_change *changes,
	size_t count)
{
	(void)count;
	free(changes);
}

/*
 * Writes a list as such a file.
 */
int
bookmark_html_write(
	const struct bookmark_list *list,
	char **text,
	size_t *length)
{
	(void)list;
	*text = NULL;
	*length = 0U;
	return ENOTSUP;
}
