/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view's clipboard requests, carried out on the system's clipboard with
 * libkeiland's calls.  A write (the person's copy or cut, or a script's) is
 * made with kl_window_copy_items and answered from inside the callback,
 * since the call does not wait.  A read (the person's paste) is started
 * with kl_window_paste_start; its end comes as the window's
 * KL_WINDOW_PASTE input, which answers the view with the text and lets the
 * paste go.  A read the view gives up (CANCEL), or whose window closes, is
 * let go without an answer.
 *
 * What is copied and pasted, and how long it is, never goes to the log.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The type of the text the clipboard holds, the only one libkeiland pastes. */
static const char shell_clipboard_type[] = "text/plain";

static int shell_clipboard_write(struct kl_window *window, struct browser_view *view, const struct browser_clipboard_request *request);
static int shell_clipboard_read(struct shell_clipboard *clipboard, struct kl_window *window, struct browser_view *view, const struct browser_clipboard_request *request);
static void shell_clipboard_cancel(struct shell_clipboard *clipboard, struct kl_window *window, const struct browser_view *view, uint64_t id);

/*
 * Carries out what a view asks of the clipboard, over the window the view is
 * in (the view's clipboard callback).
 *
 * Returns 0, or an errno value, which the engine takes as the answer
 * (ENOTSUP for a request this program does not know).
 */
int
shell_clipboard_ask(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	int error;

	/* By what is asked. */
	switch (request->operation) {
	case BROWSER_CLIPBOARD_WRITE:
		error = shell_clipboard_write(window, view, request);
		break;
	case BROWSER_CLIPBOARD_READ:
		error = shell_clipboard_read(clipboard, window, view, request);
		break;
	case BROWSER_CLIPBOARD_CANCEL:
		shell_clipboard_cancel(clipboard, window, view, request->id);
		error = 0;
		break;
	default:
		error = ENOTSUP;
		break;
	}

	/* Reports why the request was not taken. */
	if (error != 0)
		return error;

	/* Succeeded: the request is answered, or will be. */
	return 0;
}

/*
 * Answers the view whose read's paste is over (the window's KL_WINDOW_PASTE
 * input): with the text the paste lends, or with why it failed.  A paste
 * that is no read of the view's is left alone.
 */
void
shell_clipboard_paste(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	int32_t number,
	int code)
{
	struct browser_clipboard_item item;
	struct browser_view *view;
	const void *data;
	size_t length;
	uint64_t id;
	size_t index;
	int error;

	/* The read of that paste. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (clipboard->reads[index].used && clipboard->reads[index].number == number)
			break;
	}

	/* None: it was given up, or the paste is not one of these. */
	if (index == SHELL_CLIPBOARD_READS)
		return;

	/* The place is free before the answer, which may make the view ask again. */
	view = clipboard->reads[index].view;
	id = clipboard->reads[index].id;
	clipboard->reads[index].used = 0;

	/* The data of a paste that ended well, which libkeiland lends until the paste is let go. */
	data = NULL;
	length = 0U;
	error = code;
	if (error == 0)
		error = kl_window_paste_data(window, number, &data, &length);

	/* The answer, which copies the text. */
	if (error != 0) {
		(void)browser_view_clipboard_answer(view, id, error, NULL, 0U);
	} else {
		memset(&item, 0, sizeof(item));
		item.type = shell_clipboard_type;
		item.data = data;
		item.length = length;
		(void)browser_view_clipboard_answer(view, id, 0, &item, 1U);
	}

	/* The paste's data is not needed any more. */
	kl_window_paste_end(window, number);
}

/*
 * Lets every paste under way go, with no answer: the window and its view are
 * going away.
 */
void
shell_clipboard_close(
	struct shell_clipboard *clipboard,
	struct kl_window *window)
{
	size_t index;

	/* Each read that waits. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (!clipboard->reads[index].used)
			continue;
		kl_window_paste_end(window, clipboard->reads[index].number);
		clipboard->reads[index].used = 0;
	}
}

/*
 * Lets every paste under way go and answers its view's read as failed: the
 * window goes, and another takes its place.
 */
void
shell_clipboard_fail(
	struct shell_clipboard *clipboard,
	struct kl_window *window)
{
	size_t index;

	/* Each read that waits, its place freed before the answer. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (!clipboard->reads[index].used)
			continue;

		/* Its place freed, the window's read ended, and the view answered. */
		clipboard->reads[index].used = 0;
		kl_window_paste_end(window, clipboard->reads[index].number);
		(void)browser_view_clipboard_answer(clipboard->reads[index].view, clipboard->reads[index].id, ECANCELED, NULL, 0U);
	}
}

/*
 * Lets go the pastes of one view's reads, with no answer: the view is going
 * away and the window stays.
 */
void
shell_clipboard_drop(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	const struct browser_view *view)
{
	size_t index;

	/* Each read of that view that waits. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (!clipboard->reads[index].used || clipboard->reads[index].view != view)
			continue;

		/* The read is ended. */
		kl_window_paste_end(window, clipboard->reads[index].number);
		clipboard->reads[index].used = 0;
	}
}

/* Puts a write's items on the system's clipboard and answers the view with how that went. */
static int
shell_clipboard_write(
	struct kl_window *window,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct kl_drag_data *items;
	size_t index;
	int error;

	/* A write holds something. */
	if (request->item_count == 0U)
		return EINVAL;

	/* The items as libkeiland takes them, which offers the types it can. */
	items = calloc(request->item_count, sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	for (index = 0U;
	     index < request->item_count;
	     index++) {
		items[index].type = request->items[index].type;
		items[index].data = request->items[index].data;
		items[index].length = request->items[index].length;
	}
	error = kl_window_copy_items(window, items, request->item_count, 0U);
	free(items);

	/* Any failure is a failure to the engine, which leaves what was being cut in its field. */
	(void)browser_view_clipboard_answer(view, request->id, error, NULL, 0U);

	/* Succeeded: the write is answered. */
	return 0;
}

/* Starts the paste a read needs; its end comes as the window's KL_WINDOW_PASTE input. */
static int
shell_clipboard_read(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct shell_clipboard_read *slot;
	size_t index;
	int32_t number;
	int error;
	int same;

	/* The program reads only a type the engine takes, and text is the only one a paste has. */
	for (index = 0U;
	     index < request->item_count;
	     index++) {
		same = strcmp(request->items[index].type, shell_clipboard_type);
		if (same == 0)
			break;
	}
	if (index == request->item_count)
		return ENOTSUP;

	/* A free place for the read. */
	slot = NULL;
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (!clipboard->reads[index].used) {
			slot = &clipboard->reads[index];
			break;
		}
	}
	if (slot == NULL)
		return ENOMEM;

	/* The paste, of at most the longest text the engine takes; libkeiland reads it in the window's dispatches. */
	error = kl_window_paste_start(window, KL_SELECTION_CLIPBOARD, shell_clipboard_type, request->limit, &number);
	if (error != 0)
		return error;

	/* Succeeded: the read waits for its paste. */
	slot->used = 1;
	slot->id = request->id;
	slot->number = number;
	slot->view = view;
	return 0;
}

/* Lets go the paste of a read the view gave up, which wants no answer. */
static void
shell_clipboard_cancel(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	const struct browser_view *view,
	uint64_t id)
{
	size_t index;

	/* The read of that view and number (another view may use the same number). */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (!clipboard->reads[index].used)
			continue;
		if (clipboard->reads[index].view != view || clipboard->reads[index].id != id)
			continue;
		kl_window_paste_end(window, clipboard->reads[index].number);
		clipboard->reads[index].used = 0;
	}
}
