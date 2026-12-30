/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bookmarking the page in front of a window: the page goes at the end of the
 * folder the last bookmark went to, the card says so (or that it was
 * bookmarked already) and can take it away again.  The writing is the
 * library's thread's (library.c), which answers with the new tree.
 */

#include "shell/internal.h"
#include "shell/library.h"

/*
 * Bookmarks the page of url (NULL: a page that could not be opened) and title,
 * or says that it is bookmarked already.
 */
void
shell_bookmark_add(
	struct shell_bookmarking *mark,
	const char *url,
	const char *title,
	uint64_t now_ms)
{
	UNUSED_PARAMETER(mark);
	UNUSED_PARAMETER(url);
	UNUSED_PARAMETER(title);
	UNUSED_PARAMETER(now_ms);
}

/*
 * Takes the library's answer to what this window asked of the bookmarks: made
 * is the id an addition gave, or 0.
 */
void
shell_bookmark_added(
	struct shell_bookmarking *mark,
	int error,
	uint32_t made,
	uint64_t now_ms)
{
	UNUSED_PARAMETER(mark);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(made);
	UNUSED_PARAMETER(now_ms);
}
