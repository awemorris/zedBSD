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
 * library's thread's (library.c), which answers with the new tree; a window
 * asks for one change at a time.
 */

#include "shell/internal.h"
#include "shell/library.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void bookmark_card(struct shell_bookmarking *mark, uint32_t id, int known, uint64_t now_ms);
static void bookmark_failed(struct shell_bookmarking *mark, int error, uint64_t now_ms);
static void bookmark_answer(void *context, int error);

/*
 * Bookmarks the page of url (NULL: a page that could not be opened) and title,
 * or says that it is bookmarked already.  A page that is not kept (about:,
 * data:) does nothing, and so does a press while the card shows or while the
 * last change is on its way.
 */
void
shell_bookmark_add(
	struct shell_bookmarking *mark,
	const char *url,
	const char *title,
	uint64_t now_ms)
{
	const struct bookmark *known;
	struct bookmark_change change;
	char name[HISTORY_TITLE_MAX];
	char *kept;
	int error;

	/* Nothing to bookmark, or one still on its way or being said. */
	if (url == NULL || mark->adding || mark->removing)
		return;

	/* A card already asking is left as it is. */
	if (mark->prompt->shown && mark->prompt->kind == SHELL_PROMPT_BOOKMARK)
		return;

	/* The URL as it is kept: the schemes of pages, without a user's name and password. */
	error = history_url_keep(url, &kept);
	if (error == ENOMEM)
		bookmark_failed(mark, error, now_ms);

	/* A page that cannot be bookmarked is left alone. */
	if (error != 0)
		return;

	/* One bookmarked already is only said, and can be taken away. */
	known = bookmark_of_url(mark->bookmarks, kept);
	if (known != NULL) {
		free(kept);
		bookmark_card(mark, known->id, 1, now_ms);
		return;
	}

	/* The page's title, or its URL where it has none. */
	history_title_clean(title, name, sizeof(name));
	if (name[0] == '\0')
		history_title_clean(kept, name, sizeof(name));

	/* A new bookmark at the end of the folder the last one went to. */
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_ADD;
	change.parent = mark->bookmarks->last_folder;
	change.when_ms = shell_library_now();
	change.url = kept;
	change.title = name;
	error = shell_library_change(mark->library, &change, mark->ticket);
	free(kept);
	if (error != 0) {
		bookmark_failed(mark, error, now_ms);
		return;
	}

	/* Succeeded: the card comes with the answer. */
	mark->adding = 1;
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
	/* A removal says nothing when it went well; one another writer removed already is gone, which is what was asked. */
	if (mark->removing) {
		mark->removing = 0;
		if (error != 0 && error != ENOENT)
			bookmark_failed(mark, error, now_ms);

		/* The removal is answered. */
		return;
	}

	/* An answer to nothing this window added. */
	if (!mark->adding)
		return;

	/* The addition is answered. */
	mark->adding = 0;

	/* The card says what happened. */
	if (error != 0) {
		bookmark_failed(mark, error, now_ms);
		return;
	}

	/* Shows the card of the bookmark made. */
	bookmark_card(mark, made, 0, now_ms);
}

/* Shows the card of a bookmark of the list, whose Remove then takes it away; with another card, nothing is said. */
static void
bookmark_card(
	struct shell_bookmarking *mark,
	uint32_t id,
	int known,
	uint64_t now_ms)
{
	const struct bookmark *found;
	const char *name;
	int shown;

	/* The bookmark the card names, by its title or, without one, its URL. */
	found = bookmark_find(mark->bookmarks, id);
	if (found == NULL || found->url == NULL)
		return;

	/* The card names the page by its title, or by its URL without one. */
	name = found->title;
	if (name == NULL || name[0] == '\0')
		name = found->url;

	/* The card, and what its Remove is about. */
	shown = shell_prompt_bookmark(mark->prompt, mark->render, name, known, 0, bookmark_answer, mark, now_ms);
	if (shown == 0)
		mark->asked = id;
}

/* Says in the card that the bookmarks could not be written, and the reason in the log (no URL or title). */
static void
bookmark_failed(
	struct shell_bookmarking *mark,
	int error,
	uint64_t now_ms)
{
	printf("ZBROWSER ERROR bookmark error=%d\n", error);
	fflush(stdout);
	(void)shell_prompt_bookmark(mark->prompt, mark->render, "", 0, error, NULL, NULL, now_ms);
}

/* The card went: Remove (EACCES) takes its bookmark away. */
static void
bookmark_answer(
	void *context,
	int error)
{
	struct shell_bookmarking *mark;
	struct bookmark_change change;
	uint64_t now_ms;
	uint32_t id;

	/* The bookmark the card was about, answered once. */
	mark = context;
	id = mark->asked;
	mark->asked = 0U;
	if (error != EACCES || id == 0U)
		return;

	/* Asks to remove it. */
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_REMOVE;
	change.id = id;
	error = shell_library_change(mark->library, &change, mark->ticket);
	if (error != 0) {
		now_ms = shell_clock();
		bookmark_failed(mark, error, now_ms);
		return;
	}

	/* Succeeded: the answer says whether it went. */
	mark->removing = 1;
}
