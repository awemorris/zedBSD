/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drags the window's pages start, carried by the system's drag and drop
 * with libkeiland's calls.  A page's drag (the view's drag_start callback)
 * offers its data under the types other programs know, and always under the
 * program's own type too, so that a drag with data only the page understands
 * still starts.  What comes over the window while the drag is under way goes
 * back to the page of the view it was taken from; the page's answer goes to
 * the system, and the end of the drag to the view.  Any other drag is
 * refused.
 *
 * What is dragged, and how long it is, never goes to the log.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The most types one drag offers: the text under two, the HTML, the picture and the program's own. */
#define SHELL_DRAG_TYPES	5

static size_t drag_types(const struct browser_drag *wanted, struct kl_drag_data *data);
static const struct browser_clipboard_item *drag_item(const struct browser_drag *wanted, const char *type);
static unsigned drag_system(unsigned actions);
static unsigned drag_ended(const struct shell_event *event);
static void drag_off_page(struct shell_drag *drag);

/*
 * Starts the system's drag of what a page drags, from the press still held,
 * and keeps the view it was taken from.  Returns 0, or the errno value of the
 * system when it starts none; the drag kept before is left as it was then.
 */
int
shell_drag_begin(
	struct shell_drag *drag,
	struct kl_window *window,
	struct browser_view *view,
	const struct browser_drag *wanted)
{
	struct kl_drag_data data[SHELL_DRAG_TYPES];
	struct kl_drag_icon icon;
	size_t count;
	unsigned actions;
	uint32_t serial;
	int error;

	/* The data under the types it is offered as, and the operations. */
	count = drag_types(wanted, data);
	actions = drag_system(wanted->actions);

	/* The drag from the press, with the page's picture under the pointer when it has one. */
	serial = kl_window_press_serial(window);
	if (wanted->picture != NULL) {
		icon.pixels = wanted->picture->pixels;
		icon.width = wanted->picture->width;
		icon.height = wanted->picture->height;
		icon.hot_x = wanted->hot_x;
		icon.hot_y = wanted->hot_y;
		error = kl_window_start_drag_icon(window, data, count, actions, serial, &icon);
	} else {
		error = kl_window_start_drag(window, data, count, actions, serial);
	}
	if (error != 0) {
		printf("ZBROWSER DND drag page failed errno=%d\n", error);
		fflush(stdout);
		return error;
	}

	/* What comes over the window from now on is the view's. */
	drag->view = view;
	drag->own = 0;
	drag->on_page = 0;
	drag->answer = BROWSER_DRAG_NONE;

	/* The log line the tests read: neither what it offers nor how long it is. */
	printf("ZBROWSER DND drag page types=%lu actions=%u\n", (unsigned long)count, actions);
	fflush(stdout);

	/* Succeeded: the drag is under way. */
	return 0;
}

/*
 * Takes an input of a drag over the window: under is the view whose page is
 * under the pointer (NULL: none), and y the place in the page.  The window's
 * own drag over its view goes to that page; any other is refused.  Its end is
 * told to the view.
 */
void
shell_drag_input(
	struct shell_drag *drag,
	struct kl_window *window,
	struct browser_view *under,
	const struct shell_event *event,
	float y,
	uint32_t modifiers)
{
	struct browser_view *view;
	unsigned answer;
	unsigned done;
	float x;
	int over;

	/* The window's own drag ended.  It is forgotten first, so that a drag the view starts from inside is kept. */
	view = drag->view;
	if (event->type == SHELL_EVENT_DRAG_DONE) {
		done = drag_ended(event);
		shell_drag_forget(drag);
		if (view != NULL)
			(void)browser_view_drag_end(view, done);
		return;
	}

	/* The drag left the window. */
	if (event->type == SHELL_EVENT_DRAG_LEAVE) {
		drag_off_page(drag);
		return;
	}

	/* A drag that comes is the window's own when one of a page's is under way. */
	if (event->type == SHELL_EVENT_DRAG_ENTER) {
		drag->own = event->pressed && view != NULL;
		drag->answer = BROWSER_DRAG_NONE;
	}

	/* Off the page of its view nothing takes it. */
	over = drag->own && view != NULL && under == view;
	if (!over) {
		drag_off_page(drag);
		if (event->type == SHELL_EVENT_DRAG_DROP)
			kl_window_finish_drop(window, 0U);
		else
			kl_window_answer_drop(window, 0U, 0U);
		return;
	}

	/* A drop: the page takes it, and the drag is finished with the answer the page gave last. */
	x = (float)event->x;
	if (event->type == SHELL_EVENT_DRAG_DROP) {
		drag->on_page = 0;
		answer = drag->answer;
		drag->answer = BROWSER_DRAG_NONE;
		(void)browser_view_drag_drop(view, x, y, modifiers, BROWSER_DRAG_OWN);
		kl_window_finish_drop(window, drag_system(answer));
		drag->own = 0;
		return;
	}

	/* The page is told where the drag is; a view without threads of its own answers from inside the call. */
	drag->on_page = 1;
	(void)browser_view_drag_over(view, x, y, modifiers, BROWSER_DRAG_OWN);
}

/* The view's answer of what a drop would do, which the system is answered with while the drag is over that page. */
void
shell_drag_answer(
	struct shell_drag *drag,
	struct kl_window *window,
	const struct browser_view *view,
	unsigned action)
{
	unsigned system;

	/* Only the answer of the page the drag is over. */
	if (view != drag->view || !drag->on_page)
		return;

	/* The page's own action, a link as a copy, nothing as nothing. */
	drag->answer = action;
	system = drag_system(action);
	kl_window_answer_drop(window, system, system);
}

/* Lets the drag go; its view is told of nothing. */
void
shell_drag_forget(
	struct shell_drag *drag)
{
	memset(drag, 0, sizeof(*drag));
}

/*
 * Gives the data of a drag the types it is offered as: the text under both of
 * its names, the HTML, the picture, and the program's own data last, empty
 * when the page has none.  Returns how many there are.
 */
static size_t
drag_types(
	const struct browser_drag *wanted,
	struct kl_drag_data *data)
{
	const struct browser_clipboard_item *item;
	size_t count;

	/* The text. */
	count = 0U;
	item = drag_item(wanted, "text/plain");
	if (item != NULL) {
		data[count].type = "text/plain;charset=utf-8";
		data[count].data = item->data;
		data[count].length = item->length;
		count++;
		data[count].type = "text/plain";
		data[count].data = item->data;
		data[count].length = item->length;
		count++;
	}

	/* The HTML and the picture. */
	item = drag_item(wanted, "text/html");
	if (item != NULL) {
		data[count].type = "text/html";
		data[count].data = item->data;
		data[count].length = item->length;
		count++;
	}
	item = drag_item(wanted, "image/png");
	if (item != NULL) {
		data[count].type = "image/png";
		data[count].data = item->data;
		data[count].length = item->length;
		count++;
	}

	/* The program's own data, which the system needs when there is no other. */
	item = drag_item(wanted, "application/x-keiland-web-data");
	data[count].type = "application/x-keiland-web-data";
	data[count].data = "";
	data[count].length = 0U;
	if (item != NULL) {
		data[count].data = item->data;
		data[count].length = item->length;
	}
	count++;

	/* Succeeded: the types are filled in. */
	return count;
}

/* Finds the first item of a type among those the page drags, or NULL. */
static const struct browser_clipboard_item *
drag_item(
	const struct browser_drag *wanted,
	const char *type)
{
	size_t index;
	int differs;

	/* The first of the type. */
	for (index = 0; index < wanted->count; index++) {
		differs = strcmp(wanted->items[index].type, type);
		if (!differs)
			return &wanted->items[index];
	}

	/* None of the type. */
	return NULL;
}

/* The system's operations of the engine's (BROWSER_DRAG_*): a link, which it has none of, as a copy. */
static unsigned
drag_system(
	unsigned actions)
{
	unsigned system;

	/* A copy or a link, and a move. */
	system = 0U;
	if ((actions & (BROWSER_DRAG_COPY | BROWSER_DRAG_LINK)) != 0U)
		system |= KL_DND_COPY;
	if ((actions & BROWSER_DRAG_MOVE) != 0U)
		system |= KL_DND_MOVE;

	/* Succeeded: the operations, or none. */
	return system;
}

/* The operation the view is told its drag ended with, from the end of the window's drag. */
static unsigned
drag_ended(
	const struct shell_event *event)
{
	/* Not dropped: nothing was done. */
	if (!event->pressed)
		return BROWSER_DRAG_NONE;

	/* Dropped: a move when the system says so, else a copy. */
	if (event->begin == (int32_t)KL_DND_MOVE)
		return BROWSER_DRAG_MOVE;
	return BROWSER_DRAG_COPY;
}

/* Tells the page the drag was over that it left. */
static void
drag_off_page(
	struct shell_drag *drag)
{
	/* Only a page that was told of it. */
	if (drag->on_page && drag->view != NULL)
		(void)browser_view_drag_leave(drag->view);
	drag->on_page = 0;
	drag->answer = BROWSER_DRAG_NONE;
}
