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
 * since the call does not wait.  A read (the person's paste) starts a
 * kl_window_paste_start for each type the engine takes that the clipboard
 * offers; their ends come as the window's KL_WINDOW_PASTE inputs, and the
 * last one answers the view with what came and lets the pastes go.  A type
 * that failed is left out.  A read the view gives up (CANCEL), or whose
 * window closes, is let go without an answer.  A read a page's script asks
 * before the person has said it may (ASK_READ) starts no paste until
 * shell_clipboard_permit gives the person's answer; one at a time waits so.
 * To the engine an EACCES or an ECANCELED of such a read is the person's word
 * (they refused, they closed the question), so once they allowed it a failure
 * of its pastes with one of those is told as EIO.
 *
 * What is copied and pasted, and how long it is, never goes to the log.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * The types a read can ask the clipboard for, the ones the engine takes; a
 * read's part at an index is the paste of the type at that index.  The names
 * are kept here, since a request's live only during the callback.
 */
static const char *const shell_clipboard_types[SHELL_CLIPBOARD_TYPES] = {
	"text/html",
	"image/png",
	"application/x-keiland-web-data",
	"text/plain"
};

static int shell_clipboard_write(struct kl_window *window, struct browser_view *view, const struct browser_clipboard_request *request);
static int shell_clipboard_read(struct shell_clipboard *clipboard, struct kl_window *window, struct browser_view *view, const struct browser_clipboard_request *request);
static int shell_clipboard_ask_read(struct shell_clipboard *clipboard, struct browser_view *view, const struct browser_clipboard_request *request);
static int shell_clipboard_take(struct shell_clipboard *clipboard, const struct browser_clipboard_request *request, struct shell_clipboard_read **taken);
static int shell_clipboard_start(struct shell_clipboard_read *read, struct kl_window *window);
static void shell_clipboard_cancel(struct shell_clipboard *clipboard, struct kl_window *window, const struct browser_view *view, uint64_t id);
static void shell_clipboard_answer(struct shell_clipboard_read *read);
static int shell_clipboard_reason(const struct shell_clipboard_read *read, int error);
static void shell_clipboard_release(struct shell_clipboard_read *read, struct kl_window *window);
static size_t shell_clipboard_type_index(const char *type);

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
	case BROWSER_CLIPBOARD_ASK_READ:
		error = shell_clipboard_ask_read(clipboard, view, request);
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
 * Reports whether a read waits for the person to say whether its page may
 * read the clipboard.
 */
int
shell_clipboard_asking(
	const struct shell_clipboard *clipboard)
{
	size_t index;

	/* Each read that waits. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (clipboard->reads[index].used && clipboard->reads[index].asking)
			return 1;
	}

	/* Succeeded: none waits for the person. */
	return 0;
}

/*
 * Gives the person's answer to the read that waits for it: 0 starts its
 * pastes over the window, any other error (or a paste that cannot start)
 * answers the view with it.  Without such a read nothing happens.
 */
void
shell_clipboard_permit(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	int error)
{
	struct shell_clipboard_read *read;
	struct browser_view *view;
	uint64_t id;
	size_t index;

	/* The read that waits for the person. */
	read = NULL;
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (clipboard->reads[index].used && clipboard->reads[index].asking) {
			read = &clipboard->reads[index];
			break;
		}
	}

	/* None: it was given up. */
	if (read == NULL)
		return;

	/* Allowed: the types asked for are pasted now, and a failure from here on is not the person's answer. */
	if (error == 0) {
		read->allowed = 1;
		error = shell_clipboard_start(read, window);
		if (error == 0) {
			read->asking = 0;
			return;
		}

		/* Nothing was started. */
		error = shell_clipboard_reason(read, error);
	}

	/* The place is free before the answer, which may make the view ask again. */
	view = read->view;
	id = read->id;
	shell_clipboard_release(read, window);

	/* The view hears why nothing is read. */
	(void)browser_view_clipboard_answer(view, id, error, NULL, 0U);
}

/*
 * Takes the end of one type's paste (the window's KL_WINDOW_PASTE input)
 * and, once every paste of its read is over, answers the view with what came
 * or with why nothing did.  A paste that is no read of the view's is left
 * alone.
 */
void
shell_clipboard_paste(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	int32_t number,
	int code)
{
	struct shell_clipboard_read done;
	struct shell_clipboard_read *read;
	struct shell_clipboard_part *part;
	size_t index;
	size_t type;
	int error;

	/* The read and the type of that paste. */
	read = NULL;
	part = NULL;
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS && part == NULL;
	     index++) {
		if (!clipboard->reads[index].used)
			continue;
		for (type = 0U;
		     type < SHELL_CLIPBOARD_TYPES;
		     type++) {
			if (clipboard->reads[index].parts[type].state != SHELL_CLIPBOARD_READING)
				continue;
			if (clipboard->reads[index].parts[type].number != number)
				continue;
			read = &clipboard->reads[index];
			part = &read->parts[type];
			break;
		}
	}

	/* None: it was given up, or the paste is not one of these. */
	if (part == NULL)
		return;

	/* The data of a paste that ended well, which libkeiland lends until the paste is let go. */
	part->state = SHELL_CLIPBOARD_DONE;
	part->data = NULL;
	part->length = 0U;
	error = code;
	if (error == 0)
		error = kl_window_paste_data(window, number, &part->data, &part->length);
	part->error = error;

	/* The read waits for its other types. */
	for (type = 0U;
	     type < SHELL_CLIPBOARD_TYPES;
	     type++) {
		if (read->parts[type].state == SHELL_CLIPBOARD_READING)
			return;
	}

	/* The place is free before the answer, which may make the view ask again. */
	done = *read;
	read->used = 0;

	/* The answer, which copies the data, then the pastes' data is not needed any more. */
	shell_clipboard_answer(&done);
	shell_clipboard_release(&done, window);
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
		shell_clipboard_release(&clipboard->reads[index], window);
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
	struct browser_view *view;
	uint64_t id;
	size_t index;
	int error;

	/* Each read that waits, its place freed before the answer. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_READS;
	     index++) {
		if (!clipboard->reads[index].used)
			continue;

		/* Its place freed, the window's pastes ended, and the view answered. */
		view = clipboard->reads[index].view;
		id = clipboard->reads[index].id;
		error = shell_clipboard_reason(&clipboard->reads[index], ECANCELED);
		shell_clipboard_release(&clipboard->reads[index], window);
		(void)browser_view_clipboard_answer(view, id, error, NULL, 0U);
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
		shell_clipboard_release(&clipboard->reads[index], window);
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

/* Starts a paste for each type a read asks for that the clipboard offers; their ends come as the window's KL_WINDOW_PASTE inputs. */
static int
shell_clipboard_read(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct shell_clipboard_read *slot;
	int error;

	/* A place for the read, with the types asked for that the program takes. */
	error = shell_clipboard_take(clipboard, request, &slot);
	if (error != 0)
		return error;

	/* A paste of each of them; with none started the place is not used. */
	error = shell_clipboard_start(slot, window);
	if (error != 0)
		return error;

	/* Succeeded: the read waits for its pastes. */
	slot->used = 1;
	slot->id = request->id;
	slot->view = view;
	return 0;
}

/* Keeps a script's read until the person says whether its page may read the clipboard; nothing is pasted before. */
static int
shell_clipboard_ask_read(
	struct shell_clipboard *clipboard,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct shell_clipboard_read *slot;
	int waiting;
	int error;

	/* One question at a time: a second is not asked. */
	waiting = shell_clipboard_asking(clipboard);
	if (waiting)
		return EPERM;

	/* A place for the read; a person is not asked about a read the program cannot do. */
	error = shell_clipboard_take(clipboard, request, &slot);
	if (error != 0)
		return error;

	/* Succeeded: the read waits for the person. */
	slot->used = 1;
	slot->asking = 1;
	slot->id = request->id;
	slot->view = view;
	return 0;
}

/*
 * Finds a free place for a read and marks in it the types asked for that the
 * program takes (WANTED).  Reports ENOMEM when no place is free and ENOTSUP
 * when the program takes none of the types; the place stays free.
 */
static int
shell_clipboard_take(
	struct shell_clipboard *clipboard,
	const struct browser_clipboard_request *request,
	struct shell_clipboard_read **taken)
{
	struct shell_clipboard_read *slot;
	struct shell_clipboard_part *part;
	size_t index;
	size_t type;
	size_t wanted;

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

	/* Each type asked for that the program takes, of at most the longest the engine takes. */
	memset(slot, 0, sizeof(*slot));
	slot->limit = request->limit;
	wanted = 0U;
	for (index = 0U;
	     index < request->item_count;
	     index++) {
		type = shell_clipboard_type_index(request->items[index].type);
		if (type == SHELL_CLIPBOARD_TYPES)
			continue;
		part = &slot->parts[type];
		if (part->state != SHELL_CLIPBOARD_NONE)
			continue;
		part->type = shell_clipboard_types[type];
		part->state = SHELL_CLIPBOARD_WANTED;
		wanted++;
	}

	/* The engine takes no type the program has. */
	if (wanted == 0U)
		return ENOTSUP;

	/* Succeeded: the place holds what to paste. */
	*taken = slot;
	return 0;
}

/*
 * Starts the paste of each type a read wants; libkeiland reads them in the
 * window's dispatches.  A type that cannot be started (the clipboard has
 * none, say) is left out.  Reports 0 when one started, else why the first did
 * not.
 */
static int
shell_clipboard_start(
	struct shell_clipboard_read *read,
	struct kl_window *window)
{
	struct shell_clipboard_part *part;
	size_t type;
	size_t started;
	int32_t number;
	int first_error;
	int error;

	/* Each type wanted, in the table's order. */
	started = 0U;
	first_error = 0;
	for (type = 0U;
	     type < SHELL_CLIPBOARD_TYPES;
	     type++) {
		part = &read->parts[type];
		if (part->state != SHELL_CLIPBOARD_WANTED)
			continue;

		/* A paste that cannot start leaves its type out. */
		error = kl_window_paste_start(window, KL_SELECTION_CLIPBOARD, shell_clipboard_types[type], read->limit, &number);
		if (error != 0) {
			part->state = SHELL_CLIPBOARD_NONE;
			if (first_error == 0)
				first_error = error;
			continue;
		}

		/* The part waits for its paste's end. */
		part->number = number;
		part->state = SHELL_CLIPBOARD_READING;
		started++;
	}

	/* Nothing to wait for. */
	if (started == 0U) {
		if (first_error == 0)
			return ENOTSUP;
		return first_error;
	}

	/* Succeeded: the pastes run. */
	return 0;
}

/* Lets go the pastes of a read the view gave up, which wants no answer. */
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
		shell_clipboard_release(&clipboard->reads[index], window);
	}
}

/* Answers a read whose pastes are all over, with the data that came; with none, with why the text failed, else the first type did. */
static void
shell_clipboard_answer(
	struct shell_clipboard_read *read)
{
	struct browser_clipboard_item items[SHELL_CLIPBOARD_TYPES];
	const struct shell_clipboard_part *part;
	size_t count;
	size_t type;
	size_t text;
	int first_error;
	int error;

	/* The types that came, in the table's order. */
	count = 0U;
	first_error = 0;
	for (type = 0U;
	     type < SHELL_CLIPBOARD_TYPES;
	     type++) {
		part = &read->parts[type];
		if (part->state != SHELL_CLIPBOARD_DONE)
			continue;
		if (part->error != 0) {
			if (first_error == 0)
				first_error = part->error;
			continue;
		}

		/* One item of the answer. */
		memset(&items[count], 0, sizeof(items[count]));
		items[count].type = part->type;
		items[count].data = part->data;
		items[count].length = part->length;
		count++;
	}

	/* Something came: the view takes what did. */
	if (count != 0U) {
		(void)browser_view_clipboard_answer(read->view, read->id, 0, items, count);
		return;
	}

	/* Nothing came: the text's failure where there is one, else the first. */
	error = first_error;
	text = shell_clipboard_type_index("text/plain");
	if (read->parts[text].state == SHELL_CLIPBOARD_DONE)
		error = read->parts[text].error;
	error = shell_clipboard_reason(read, error);
	(void)browser_view_clipboard_answer(read->view, read->id, error, NULL, 0U);
}

/* Gives a read's failure as the engine is told it: one the person allowed never says that they refused or closed the question. */
static int
shell_clipboard_reason(
	const struct shell_clipboard_read *read,
	int error)
{
	/* The two that are the person's words. */
	if (read->allowed && (error == EACCES || error == ECANCELED))
		return EIO;

	/* Succeeded: the failure as it is. */
	return error;
}

/* Lets every paste of a read go and frees its place. */
static void
shell_clipboard_release(
	struct shell_clipboard_read *read,
	struct kl_window *window)
{
	size_t type;

	/* Each paste that was started, over or not; a type still wanted has none. */
	for (type = 0U;
	     type < SHELL_CLIPBOARD_TYPES;
	     type++) {
		if (read->parts[type].state == SHELL_CLIPBOARD_NONE)
			continue;
		if (read->parts[type].state != SHELL_CLIPBOARD_WANTED)
			kl_window_paste_end(window, read->parts[type].number);
		read->parts[type].state = SHELL_CLIPBOARD_NONE;
	}

	/* The place is free. */
	read->used = 0;
	read->asking = 0;
}

/* The table's index of a type, or SHELL_CLIPBOARD_TYPES for one the program does not paste. */
static size_t
shell_clipboard_type_index(
	const char *type)
{
	size_t index;
	int same;

	/* Each type of the table. */
	for (index = 0U;
	     index < SHELL_CLIPBOARD_TYPES;
	     index++) {
		same = strcmp(shell_clipboard_types[index], type);
		if (same == 0)
			break;
	}

	/* The place, or the count for none. */
	return index;
}
