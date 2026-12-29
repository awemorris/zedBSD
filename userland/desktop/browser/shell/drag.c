/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's drags, carried by the system's drag and drop with
 * libkeiland's calls.  A page's drag (the view's drag_start callback) offers
 * its data under the types other programs know, and always under the
 * program's own type too, so that a drag with data only the page understands
 * still starts.  What comes over the window while the drag is under way goes
 * back to the page of the view it was taken from, and the end of the drag to
 * that view.  A drag from outside (another program's, another window's or
 * another tab's) is told to the page under the pointer with the names of its
 * types, and with its text, HTML, URLs and web data once it was dropped
 * there; its source is told of a copy.  Files are not taken.
 *
 * What is dragged, its types' names and how long it is never go to the log.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most types one drag offers: the text under two, the HTML, the picture and the program's own. */
#define SHELL_DRAG_TYPES	5

/* The types read of a drop from outside, and the most bytes of each. */
#define SHELL_DROP_TYPES	4
#define SHELL_DROP_LIMIT	((size_t)1024 * 1024)

/* One type of a drop from outside: the engine's name of it, and the names it is read by, in the order they are looked for. */
struct drag_reading {
	const char *type;
	const char *names[3];
};

/* The types of a drop, in the order they are read. */
static const struct drag_reading drag_readings[SHELL_DROP_TYPES] = {
	{ "text/plain", { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING" } },
	{ "text/html", { "text/html", NULL, NULL } },
	{ "text/uri-list", { "text/uri-list", NULL, NULL } },
	{ "application/x-keiland-web-data", { "application/x-keiland-web-data", NULL, NULL } }
};

static size_t drag_types(const struct browser_drag *wanted, struct kl_drag_data *data);
static const struct browser_clipboard_item *drag_item(const struct browser_drag *wanted, const char *type);
static unsigned drag_system(unsigned actions);
static unsigned drag_ended(const struct shell_event *event);
static void drag_off_page(struct shell_drag *drag);
static void drag_refuse(struct shell_drag *drag, struct kl_window *window, const struct shell_event *event);
static int drag_offer_types(struct kl_window *window, struct browser_view *under);
static void drag_take(struct shell_drag *drag, struct kl_window *window, struct browser_view *under, float x, float y, uint32_t modifiers);
static size_t drag_read(struct kl_window *window, struct browser_clipboard_item *items, size_t *types);
static const char *drag_offered(const struct drag_reading *reading, const char *const *types, size_t count);
static int drag_files_only(const char *data, size_t length);
static int drag_file_line(const char *line, size_t length);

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
	drag->over = NULL;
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
 * own drag over its view goes to that page, and any other to the page under
 * the pointer as one from outside.  The window's own drag's end is told to
 * its view.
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
	unsigned flags;
	float x;
	int error;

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
		drag->over = NULL;
		drag->on_page = 0;
		drag->answer = BROWSER_DRAG_NONE;
	}

	/* No page under the pointer takes it. */
	if (under == NULL) {
		drag_refuse(drag, window, event);
		return;
	}

	/* Another tab came in front under it. */
	if (drag->on_page && drag->over != under)
		drag_off_page(drag);

	/* The page's own drag over its view, or one from outside, which is offered as it comes over a page. */
	flags = 0U;
	if (drag->own && under == view)
		flags = BROWSER_DRAG_OWN;
	if (!drag->on_page && flags == 0U) {
		if (event->type == SHELL_EVENT_DRAG_DROP) {
			drag_refuse(drag, window, event);
			return;
		}
		error = drag_offer_types(window, under);
		if (error != 0) {
			drag_refuse(drag, window, event);
			return;
		}
	}

	/* A drop: the page takes it; the page's own is finished with the answer the page gave last. */
	x = (float)event->x;
	if (event->type == SHELL_EVENT_DRAG_DROP) {
		if (flags == 0U) {
			drag_take(drag, window, under, x, y, modifiers);
			return;
		}
		drag->on_page = 0;
		drag->over = NULL;
		answer = drag->answer;
		drag->answer = BROWSER_DRAG_NONE;
		(void)browser_view_drag_drop(under, x, y, modifiers, flags);
		kl_window_finish_drop(window, drag_system(answer));
		drag->own = 0;
		return;
	}

	/* The page is told where the drag is; a view without threads of its own answers from inside the call. */
	drag->on_page = 1;
	drag->over = under;
	(void)browser_view_drag_over(under, x, y, modifiers, flags);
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
	if (!drag->on_page || view != drag->over)
		return;

	/* The page's own action for its own drag (a link as a copy); a drag from outside is only ever copied. */
	drag->answer = action;
	system = drag_system(action);
	if (!drag->own || view != drag->view) {
		system = 0U;
		if (action != BROWSER_DRAG_NONE)
			system = KL_DND_COPY;
	}
	kl_window_answer_drop(window, system, system);
}

/* Lets what is kept of a view that is going away go, before it is destroyed. */
void
shell_drag_view_gone(
	struct shell_drag *drag,
	const struct browser_view *view)
{
	/* The view a drag was taken from has no end to hear. */
	if (view == drag->view) {
		shell_drag_forget(drag);
		return;
	}

	/* The view under the drag hears no more of it. */
	if (view == drag->over) {
		drag->over = NULL;
		drag->on_page = 0;
		drag->answer = BROWSER_DRAG_NONE;
	}
}

/* Lets the drag go; its view is told of nothing. */
void
shell_drag_forget(
	struct shell_drag *drag)
{
	memset(drag, 0, sizeof(*drag));
}

/* The files a dropped list names (internal.h). */
int
shell_drag_paths(
	const char *list,
	size_t length,
	const char *host,
	char ***paths,
	size_t *count)
{
	(void)list;
	(void)length;
	(void)host;
	*paths = NULL;
	*count = 0U;
	return 0;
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
	if (drag->on_page && drag->over != NULL)
		(void)browser_view_drag_leave(drag->over);
	drag->over = NULL;
	drag->on_page = 0;
	drag->answer = BROWSER_DRAG_NONE;
}

/* Takes the drag off its page, and answers that nothing takes it; a drop is given up. */
static void
drag_refuse(
	struct shell_drag *drag,
	struct kl_window *window,
	const struct shell_event *event)
{
	/* The page hears it leave. */
	drag_off_page(drag);

	/* The system hears that nothing takes it. */
	if (event->type == SHELL_EVENT_DRAG_DROP)
		kl_window_finish_drop(window, 0U);
	else
		kl_window_answer_drop(window, 0U, 0U);
}

/* Tells a page of a drag from outside with the names of its types.  Returns 0, or an errno value when there is none to give. */
static int
drag_offer_types(
	struct kl_window *window,
	struct browser_view *under)
{
	struct browser_drop drop;
	const char *const *types;
	size_t count;
	int error;

	/* The names, which hold until the next input. */
	types = kl_window_drop_offer_types(window, &count);
	if (count == 0U)
		return ENOENT;

	/* The page's drag from outside. */
	memset(&drop, 0, sizeof(drop));
	drop.types = types;
	drop.type_count = count;
	error = browser_view_drag_offer(under, &drop);
	if (error != 0)
		return error;

	/* Succeeded: the page knows the types. */
	return 0;
}

/*
 * Drops a drag from outside: what the page takes of it is read, given to the
 * view and dropped, and the source told of a copy.  Nothing is read for a drop
 * the page would not take; a drop that reads nothing, or only the paths of
 * files, is given up.
 */
static void
drag_take(
	struct shell_drag *drag,
	struct kl_window *window,
	struct browser_view *under,
	float x,
	float y,
	uint32_t modifiers)
{
	struct browser_clipboard_item items[SHELL_DROP_TYPES];
	struct browser_drop drop;
	size_t types;
	size_t count;
	size_t index;
	int files;
	int differs;
	int error;

	/* A drop the page answered nothing for, or over no page told of it. */
	if (drag->answer == BROWSER_DRAG_NONE || !drag->on_page) {
		drag_off_page(drag);
		kl_window_finish_drop(window, 0U);
		return;
	}

	/* What the drag offers, read. */
	count = drag_read(window, items, &types);
	printf("ZBROWSER DND drop outside types=%lu read=%lu\n", (unsigned long)types, (unsigned long)count);
	fflush(stdout);

	/* A list of files alone is not put in as text: the page would see where they are. */
	files = 0;
	for (index = 0; index < count; index++) {
		differs = strcmp(items[index].type, "text/uri-list");
		if (!differs)
			files = drag_files_only(items[index].data, items[index].length);
	}

	/* Given to the view and dropped, or given up. */
	error = ENOENT;
	if (count != 0U && !files) {
		memset(&drop, 0, sizeof(drop));
		drop.items = items;
		drop.count = count;
		error = browser_view_drag_offer(under, &drop);
	}
	if (error != 0) {
		drag_off_page(drag);
		kl_window_finish_drop(window, 0U);
	} else {
		(void)browser_view_drag_drop(under, x, y, modifiers, 0U);
		kl_window_finish_drop(window, KL_DND_COPY);
		drag->over = NULL;
		drag->on_page = 0;
		drag->answer = BROWSER_DRAG_NONE;
	}

	/* The bytes read go. */
	for (index = 0; index < count; index++)
		free((void *)items[index].data);
}

/*
 * Reads of the drop on the window the types the page takes, in order; one that
 * cannot be read is left out, and after one that timed out no more are read.
 * *types is how many types the drag offers.  Returns how many items were read,
 * whose bytes the caller frees.
 */
static size_t
drag_read(
	struct kl_window *window,
	struct browser_clipboard_item *items,
	size_t *types)
{
	const char *names[SHELL_DROP_TYPES];
	const char *const *offered;
	char *data;
	size_t length;
	size_t count;
	size_t index;
	int error;

	/* The name each type is read by, looked for before any read, after which the offer's names may be gone. */
	offered = kl_window_drop_offer_types(window, types);
	for (index = 0; index < SHELL_DROP_TYPES; index++)
		names[index] = drag_offered(&drag_readings[index], offered, *types);

	/* Each type there is. */
	count = 0U;
	for (index = 0; index < SHELL_DROP_TYPES; index++) {
		if (names[index] == NULL)
			continue;
		error = kl_window_receive_drop_type(window, names[index], SHELL_DROP_LIMIT, &data, &length);
		if (error == ETIMEDOUT)
			break;
		if (error != 0)
			continue;
		items[count].type = drag_readings[index].type;
		items[count].data = data;
		items[count].length = length;
		count++;
	}

	/* Succeeded: what was read. */
	return count;
}

/* The first name of a reading that the drag offers (the reading's own string), or NULL. */
static const char *
drag_offered(
	const struct drag_reading *reading,
	const char *const *types,
	size_t count)
{
	size_t name;
	size_t index;
	int differs;

	/* Each name in turn. */
	for (name = 0; name < sizeof(reading->names) / sizeof(reading->names[0]); name++) {
		if (reading->names[name] == NULL)
			break;
		for (index = 0; index < count; index++) {
			differs = strcmp(types[index], reading->names[name]);
			if (!differs)
				return reading->names[name];
		}
	}

	/* The drag offers none of them. */
	return NULL;
}

/* Tells whether a list of URLs names files and nothing else: each line, but the comments and empty ones, a file URL. */
static int
drag_files_only(
	const char *data,
	size_t length)
{
	size_t start;
	size_t end;
	size_t lines;
	int file;

	/* Each line. */
	lines = 0U;
	for (start = 0; start < length; start = end + 1U) {
		end = start;
		while (end < length && data[end] != '\r' && data[end] != '\n')
			end++;
		if (end == start || data[start] == '#')
			continue;
		file = drag_file_line(data + start, end - start);
		if (!file)
			return 0;
		lines++;
	}

	/* Succeeded: there is a file, and nothing else. */
	return lines != 0U;
}

/* Tells whether a line is a file URL, whatever the case of its scheme. */
static int
drag_file_line(
	const char *line,
	size_t length)
{
	static const char scheme[] = "file:";
	size_t index;
	char byte;

	/* The scheme, letter by letter. */
	if (length < sizeof(scheme) - 1U)
		return 0;
	for (index = 0; index < sizeof(scheme) - 1U; index++) {
		byte = line[index];
		if (byte >= 'A' && byte <= 'Z')
			byte = (char)(byte - 'A' + 'a');
		if (byte != scheme[index])
			return 0;
	}

	/* Succeeded: a file's. */
	return 1;
}
