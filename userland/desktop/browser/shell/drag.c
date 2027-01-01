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
 * still starts.  An image the page drags is offered as a PNG too, filled in
 * once the drag started, and as its URL where the data has no text.  What comes over the window while the drag is under way goes
 * back to the page of the view it was taken from, and the end of the drag to
 * that view.  A drag from outside (another program's, another window's or
 * another tab's) is told to the page under the pointer with the names of its
 * types, and with its text, HTML, URLs and web data once it was dropped
 * there; its source is told of a copy.  A list of URLs that names files gives
 * the page the files alone, by their paths, which the engine reads and never
 * shows the page.  Where the page takes nothing of a drag from outside that
 * names URLs, the drop leaves the window the web URLs and, of another program,
 * the files to open (shell_drag_take_urls).
 *
 * What is dragged, its types' names and how long it is never go to the log,
 * but for the size of a picture dragged and its URL as the log says URLs.
 */

#include "shell/internal.h"
#include "shell/log.h"
#include "../../picture/png-write.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most types one drag offers: the text under two, the HTML, the picture and the program's own. */
#define SHELL_DRAG_TYPES	5

/* The longest side of the PNG of an image dragged. */
#define SHELL_DRAG_SIDE		2048

/* The types read of a drop from outside, the list of URLs among them, and the most bytes of each. */
#define SHELL_DROP_TYPES	4
#define SHELL_DROP_URI		2
#define SHELL_DROP_LIMIT	((size_t)1024 * 1024)

/* The most bytes of this machine's name that a file: URL may give. */
#define SHELL_HOST_BYTES	256

/* The most URLs a drop opens. */
#define SHELL_DROP_OPENED	10U

/* One type of a drop from outside: the engine's name of it, and the names it is read by, in the order they are looked for. */
struct drag_reading {
	const char *type;
	const char *names[3];
};

/* The types of a drop, in the order the view is given them. */
static const struct drag_reading drag_readings[SHELL_DROP_TYPES] = {
	{ "text/plain", { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING" } },
	{ "text/html", { "text/html", NULL, NULL } },
	{ "text/uri-list", { "text/uri-list", NULL, NULL } },
	{ "application/x-keiland-web-data", { "application/x-keiland-web-data", NULL, NULL } }
};

static size_t drag_types(const struct browser_drag *wanted, struct kl_drag_data *data);
static void drag_fill_png(struct kl_window *window, const struct browser_image *picture);
static const struct browser_clipboard_item *drag_item(const struct browser_drag *wanted, const char *type);
static unsigned drag_system(unsigned actions);
static unsigned drag_ended(const struct shell_event *event);
static void drag_off_page(struct shell_drag *drag);
static void drag_refuse(struct shell_drag *drag, struct kl_window *window, const struct shell_event *event);
static int drag_offer_types(struct kl_window *window, struct browser_view *under);
static void drag_take(struct shell_drag *drag, struct kl_window *window, struct browser_view *under, float x, float y, uint32_t modifiers);
static int drag_offers_urls(struct kl_window *window);
static void drag_open_dropped(struct shell_drag *drag, struct kl_window *window);
static int drag_urls_kept(const char *list, size_t length, const char *host, int foreign, char **urls);
static void drag_host(char *host, size_t size);
static size_t drag_read(struct kl_window *window, struct browser_clipboard_item *items, size_t *types, char ***paths, size_t *path_count, int *error);
static const char *drag_offered(const struct drag_reading *reading, const char *const *types, size_t count);
static int drag_line(const char *list, size_t length, size_t *start, const char **line, size_t *size);
static int drag_file_line(const char *line, size_t length);
static int drag_line_path(const char *line, size_t length, const char *host, char *path);
static int drag_same(const char *bytes, const char *word, size_t length);
static int drag_hex(char digit);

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
	const struct browser_clipboard_item *picture_item;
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

	/* The PNG of an image dragged, which was offered with nothing yet. */
	picture_item = drag_item(wanted, "image/png");
	if (wanted->picture != NULL && wanted->picture->url != NULL && picture_item == NULL)
		drag_fill_png(window, wanted->picture);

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
		drag->has_urls = 0;
		return;
	}

	/* A drag that comes is the window's own when one of a page's is under way. */
	if (event->type == SHELL_EVENT_DRAG_ENTER) {
		drag->own = event->pressed && view != NULL;
		drag->over = NULL;
		drag->on_page = 0;
		drag->answer = BROWSER_DRAG_NONE;
		drag->has_urls = 0;
		drag->foreign = !event->pressed;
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
		drag->has_urls = drag_offers_urls(window);
	}

	/* A drop: the page takes it; the page's own is finished with the answer the page gave last. */
	x = (float)event->x;
	if (event->type == SHELL_EVENT_DRAG_DROP) {
		if (flags == 0U) {
			if (drag->answer == BROWSER_DRAG_NONE && drag->on_page && drag->has_urls)
				drag_open_dropped(drag, window);
			else
				drag_take(drag, window, under, x, y, modifiers);
			drag->has_urls = 0;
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
		if (action != BROWSER_DRAG_NONE || drag->has_urls)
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
		free(drag->open_urls);
		drag->open_urls = NULL;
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
	free(drag->open_urls);
	memset(drag, 0, sizeof(*drag));
}

/* The URLs a drop left for the window to open (internal.h). */
char *
shell_drag_take_urls(
	struct shell_drag *drag)
{
	char *urls;

	/* The window's to open and free from now on. */
	urls = drag->open_urls;
	drag->open_urls = NULL;

	/* Succeeded: what was left, or NULL. */
	return urls;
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
	const char *line;
	char **table;
	char *text;
	size_t start;
	size_t size;
	size_t files;
	size_t index;
	int more;
	int file;
	int error;

	/* How many lines are file URLs. */
	*paths = NULL;
	*count = 0U;
	files = 0U;
	start = 0U;
	for (;;) {
		more = drag_line(list, length, &start, &line, &size);
		if (!more)
			break;
		file = drag_file_line(line, size);
		if (file)
			files++;
	}
	if (files == 0U)
		return 0;

	/* The table and the paths in one block: a path is never longer than its line. */
	table = malloc((files + 1U) * sizeof(*table) + length + files);
	if (table == NULL)
		return ENOMEM;
	text = (char *)(table + files + 1U);

	/* Each file line's path. */
	index = 0U;
	start = 0U;
	while (index < files) {
		more = drag_line(list, length, &start, &line, &size);
		if (!more)
			break;
		file = drag_file_line(line, size);
		if (!file)
			continue;
		error = drag_line_path(line, size, host, text);
		if (error != 0) {
			free(table);
			return error;
		}
		table[index++] = text;
		text += strlen(text) + 1U;
	}
	table[index] = NULL;
	*paths = table;
	*count = index;

	/* Succeeded: the paths are given. */
	return 0;
}

/*
 * Gives the data of a drag the types it is offered as: the text under both of
 * its names, the HTML, the picture, and the program's own data last, empty
 * when the page has none.  An image the page drags gives its URL as the text
 * and an empty picture, to be filled in, where the items have none.  Returns
 * how many there are.
 */
static size_t
drag_types(
	const struct browser_drag *wanted,
	struct kl_drag_data *data)
{
	const struct browser_clipboard_item *item;
	const char *url;
	const void *text;
	size_t text_length;
	size_t count;

	/* The URL of the image dragged, when the drag is of one. */
	url = NULL;
	if (wanted->picture != NULL)
		url = wanted->picture->url;

	/* The text: the items', or else the image's URL. */
	count = 0U;
	text = NULL;
	text_length = 0U;
	item = drag_item(wanted, "text/plain");
	if (item != NULL) {
		text = item->data;
		text_length = item->length;
	} else if (url != NULL && url[0] != '\0') {
		text = url;
		text_length = strlen(url);
	}

	/* The text under both of its names. */
	if (text != NULL) {
		data[count].type = "text/plain;charset=utf-8";
		data[count].data = text;
		data[count].length = text_length;
		count++;
		data[count].type = "text/plain";
		data[count].data = text;
		data[count].length = text_length;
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
	} else if (url != NULL) {
		data[count].type = "image/png";
		data[count].data = NULL;
		data[count].length = 0U;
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

/* Makes the PNG of an image dragged, shrunk to fit, and fills it into the drag on the window. */
static void
drag_fill_png(
	struct kl_window *window,
	const struct browser_image *picture)
{
	unsigned char *png;
	uint32_t *fitted;
	size_t size;
	int fitted_width;
	int fitted_height;
	int error;
	char url_room[SHELL_LOG_URL_ROOM];
	const char *url_said;

	/* The PNG, shrunk. */
	png = NULL;
	size = 0;
	error = kl_picture_fit(picture->pixels, picture->width, picture->height, (size_t)picture->width, SHELL_DRAG_SIDE, &fitted, &fitted_width,
	    &fitted_height);
	if (error == 0) {
		error = kl_picture_png(fitted, fitted_width, fitted_height, (size_t)fitted_width, &png, &size);
		free(fitted);
	}

	/* Given to the drag. */
	if (error == 0)
		error = kl_window_drag_fill(window, "image/png", png, size);
	free(png);

	/* The log line the tests read; the drag goes on. */
	url_said = shell_log_url(url_room, picture->url);
	printf("ZBROWSER DND drag image size=%dx%d bytes=%lu url=%s errno=%d\n", picture->width, picture->height, (unsigned long)size,
	    url_said, error);
	fflush(stdout);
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
 * view and dropped, and the source told of a copy.  A list of URLs that names
 * files gives the view their paths alone, so that the page never sees where
 * they are.  Nothing is read for a drop the page would not take; a drop that
 * reads nothing, or names a file that is not one of this machine's, is given
 * up.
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
	char **paths;
	size_t path_count;
	size_t types;
	size_t count;
	size_t index;
	int refused;
	int error;

	/* A drop the page answered nothing for, or over no page told of it. */
	if (drag->answer == BROWSER_DRAG_NONE || !drag->on_page) {
		drag_off_page(drag);
		kl_window_finish_drop(window, 0U);
		return;
	}

	/* What the drag offers, read. */
	count = drag_read(window, items, &types, &paths, &path_count, &refused);
	printf("ZBROWSER DND drop outside types=%lu read=%lu files=%lu\n", (unsigned long)types, (unsigned long)count, (unsigned long)path_count);
	fflush(stdout);

	/* The files alone, or else what was read, given to the view and dropped; else given up. */
	error = ENOENT;
	memset(&drop, 0, sizeof(drop));
	if (refused == 0 && path_count != 0U) {
		drop.files = (const char *const *)paths;
		drop.file_count = path_count;
		error = browser_view_drag_offer(under, &drop);
	} else if (refused == 0 && count != 0U) {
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

	/* The bytes read and the paths go. */
	free(paths);
	for (index = 0; index < count; index++)
		free((void *)items[index].data);
}

/* Tells whether the drag over the window names URLs. */
static int
drag_offers_urls(
	struct kl_window *window)
{
	const char *const *offered;
	const char *name;
	size_t count;

	offered = kl_window_drop_offer_types(window, &count);
	name = drag_offered(&drag_readings[SHELL_DROP_URI], offered, count);

	/* Succeeded: whether the list is offered. */
	return name != NULL;
}

/*
 * Drops a drag from outside where the page takes nothing: the list of URLs is
 * read, the page hears the drag leave, and the URLs that may be opened are left
 * for the window; a list that cannot be read or has none is given up.
 */
static void
drag_open_dropped(
	struct shell_drag *drag,
	struct kl_window *window)
{
	const char *const *offered;
	const char *name;
	char host[SHELL_HOST_BYTES];
	char *data;
	char *urls;
	size_t count;
	size_t length;
	int error;

	/* The list, read. */
	offered = kl_window_drop_offer_types(window, &count);
	name = drag_offered(&drag_readings[SHELL_DROP_URI], offered, count);
	urls = NULL;
	error = ENOENT;
	if (name != NULL)
		error = kl_window_receive_drop_type(window, name, SHELL_DROP_LIMIT, &data, &length);
	if (error == 0) {
		drag_host(host, sizeof(host));
		error = drag_urls_kept(data, length, host, drag->foreign, &urls);
		free(data);
	}

	/* The page hears it leave; it took nothing. */
	drag_off_page(drag);
	if (error != 0 || urls == NULL) {
		kl_window_finish_drop(window, 0U);
		return;
	}

	/* What the window opens once the input is over. */
	free(drag->open_urls);
	drag->open_urls = urls;
	kl_window_finish_drop(window, KL_DND_COPY);
}

/*
 * Keeps in *urls (NULL: none) the first ten URLs of a list that may be opened:
 * the web's, and of another program the files of this machine (a page could
 * write any file's URL into its own drag).  Returns 0 or ENOMEM.
 */
static int
drag_urls_kept(
	const char *list,
	size_t length,
	const char *host,
	int foreign,
	char **urls)
{
	static const char http[] = "http:";
	static const char https[] = "https:";
	const char *line;
	const char *nul;
	char **paths;
	char *kept;
	size_t start;
	size_t size;
	size_t used;
	size_t opened;
	size_t count;
	int more;
	int web;
	int file;
	int error;

	/* Room for every line with its NUL, and the empty one that ends them. */
	*urls = NULL;
	kept = malloc(length + 2U);
	if (kept == NULL)
		return ENOMEM;

	/* Each line, in order, until there are enough. */
	used = 0U;
	opened = 0U;
	start = 0U;
	while (opened < SHELL_DROP_OPENED) {
		more = drag_line(list, length, &start, &line, &size);
		if (!more)
			break;
		nul = memchr(line, '\0', size);
		if (nul != NULL)
			continue;
		web = 0;
		if (size >= sizeof(http) - 1U)
			web = drag_same(line, http, sizeof(http) - 1U);
		if (!web && size >= sizeof(https) - 1U)
			web = drag_same(line, https, sizeof(https) - 1U);
		if (!web) {
			/* A file of this machine, of another program only. */
			file = drag_file_line(line, size);
			if (!file || !foreign)
				continue;
			error = shell_drag_paths(line, size, host, &paths, &count);
			if (error == ENOMEM) {
				free(kept);
				return ENOMEM;
			}
			if (error != 0)
				continue;
			free(paths);
			if (count != 1U)
				continue;
		}
		memcpy(kept + used, line, size);
		used += size;
		kept[used++] = '\0';
		opened++;
	}

	/* No URL that may be opened. */
	if (opened == 0U) {
		free(kept);
		return 0;
	}
	kept[used] = '\0';
	*urls = kept;

	/* Succeeded: the URLs are kept. */
	return 0;
}

/* Gives this machine's name, as a file URL may give it (empty when it cannot be told). */
static void
drag_host(
	char *host,
	size_t size)
{
#if !defined(_WIN32)
	int failed;

	failed = gethostname(host, size);
	if (failed != 0)
		host[0] = '\0';
	host[size - 1U] = '\0';
#else
	/* Windows names its own files in file: URLs with no host, so only an empty one or localhost is this machine. */
	(void)size;
	host[0] = '\0';
#endif
}

/*
 * Reads of the drop on the window the types the page takes: the list of URLs
 * first, and when it names files nothing more (*paths, which the caller
 * frees); then the others in order.  One that cannot be read is left out, and
 * after one that timed out no more are read.  *types is how many types the drag
 * offers, and *error is not 0 for a list whose files cannot be given.  Returns
 * how many items were read, whose bytes the caller frees.
 */
static size_t
drag_read(
	struct kl_window *window,
	struct browser_clipboard_item *items,
	size_t *types,
	char ***paths,
	size_t *path_count,
	int *error)
{
	static const size_t order[SHELL_DROP_TYPES] = { SHELL_DROP_URI, 0, 1, 3 };
	struct browser_clipboard_item taken[SHELL_DROP_TYPES];
	const char *names[SHELL_DROP_TYPES];
	const char *const *offered;
	char host[SHELL_HOST_BYTES];
	char *data;
	size_t length;
	size_t count;
	size_t index;
	size_t reading;
	int failed;

	/* The name each type is read by, looked for before any read, after which the offer's names may be gone. */
	offered = kl_window_drop_offer_types(window, types);
	for (index = 0; index < SHELL_DROP_TYPES; index++)
		names[index] = drag_offered(&drag_readings[index], offered, *types);

	/* This machine's name, as a file URL may give it. */
	drag_host(host, sizeof(host));

	/* Each type there is. */
	*paths = NULL;
	*path_count = 0U;
	*error = 0;
	memset(taken, 0, sizeof(taken));
	for (index = 0; index < SHELL_DROP_TYPES; index++) {
		reading = order[index];
		if (names[reading] == NULL)
			continue;
		failed = kl_window_receive_drop_type(window, names[reading], SHELL_DROP_LIMIT, &data, &length);
		if (failed == ETIMEDOUT)
			break;
		if (failed != 0)
			continue;
		taken[reading].type = drag_readings[reading].type;
		taken[reading].data = data;
		taken[reading].length = length;

		/* Files named by the list are all the page is given. */
		if (reading != SHELL_DROP_URI)
			continue;
		*error = shell_drag_paths(data, length, host, paths, path_count);
		if (*error != 0 || *path_count != 0U)
			break;
	}

	/* The items in the table's order, the order the page sees their types in. */
	count = 0U;
	for (index = 0; index < SHELL_DROP_TYPES; index++) {
		if (taken[index].type != NULL)
			items[count++] = taken[index];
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

/*
 * Gives the next line of a list from *start, without its end, passing over the
 * comments and the empty ones: 1, or 0 past the last.
 */
static int
drag_line(
	const char *list,
	size_t length,
	size_t *start,
	const char **line,
	size_t *size)
{
	size_t at;
	size_t end;

	/* The next line that is neither empty nor a comment. */
	for (at = *start; at < length; at = end + 1U) {
		end = at;
		while (end < length && list[end] != '\r' && list[end] != '\n')
			end++;
		if (end == at || list[at] == '#')
			continue;
		*line = list + at;
		*size = end - at;
		*start = end + 1U;
		return 1;
	}

	/* No line is left. */
	*start = length;
	return 0;
}

/* Tells whether a line is a file URL, whatever the case of its scheme. */
static int
drag_file_line(
	const char *line,
	size_t length)
{
	static const char scheme[] = "file:";
	int same;

	/* The scheme. */
	if (length < sizeof(scheme) - 1U)
		return 0;
	same = drag_same(line, scheme, sizeof(scheme) - 1U);
	return same;
}

/*
 * Writes into path, of at least the line's length and a NUL, the path a file
 * URL names on this machine: no authority, localhost or this host's name; the
 * query and fragment left off and the %XX bytes decoded.  Returns 0, or
 * EINVAL for one that is not a path of this machine.
 */
static int
drag_line_path(
	const char *line,
	size_t length,
	const char *host,
	char *path)
{
	static const char localhost[] = "localhost";
	const char *from;
	const char *end;
	const char *name;
	size_t name_length;
	size_t host_length;
	size_t used;
	int high;
	int low;
	int byte;
	int local;
	int same;

	/* The path ends at a query or a fragment. */
	from = line + 5;
	end = from;
	while (end < line + length && *end != '?' && *end != '#')
		end++;

	/* An authority, which is this machine or nothing. */
	if (end - from >= 2 && from[0] == '/' && from[1] == '/') {
		name = from + 2;
		from = name;
		while (from < end && *from != '/')
			from++;
		name_length = (size_t)(from - name);
		local = name_length == 0U;
		if (!local && name_length == sizeof(localhost) - 1U)
			local = drag_same(name, localhost, name_length);
		host_length = strlen(host);
		if (!local && host_length != 0U && name_length == host_length) {
			same = drag_same(name, host, name_length);
			local = same;
		}
		if (!local)
			return EINVAL;
	}

	/* The path, from the root. */
	if (from >= end || *from != '/')
		return EINVAL;
	used = 0U;
	while (from < end) {
		byte = (unsigned char)*from;
		from++;

		/* A %XX byte; a NUL would cut the path short and a slash split a name. */
		if (byte == '%') {
			if (end - from < 2)
				return EINVAL;
			high = drag_hex(from[0]);
			low = drag_hex(from[1]);
			if (high < 0 || low < 0)
				return EINVAL;
			byte = high * 16 + low;
			if (byte == '/')
				return EINVAL;
			from += 2;
		}
		if (byte == 0)
			return EINVAL;
		path[used++] = (char)byte;
	}
	path[used] = '\0';

	/* Succeeded: the path is written. */
	return 0;
}

/* Tells whether bytes spell a word, whatever the case of their ASCII letters. */
static int
drag_same(
	const char *bytes,
	const char *word,
	size_t length)
{
	size_t index;
	int left;
	int right;

	/* Letter by letter. */
	for (index = 0; index < length; index++) {
		left = (unsigned char)bytes[index];
		right = (unsigned char)word[index];
		if (left >= 'A' && left <= 'Z')
			left += 'a' - 'A';
		if (right >= 'A' && right <= 'Z')
			right += 'a' - 'A';
		if (left != right)
			return 0;
	}

	/* Succeeded: the same. */
	return 1;
}

/* The value of a hexadecimal digit, or -1. */
static int
drag_hex(
	char digit)
{
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Not a digit. */
	return -1;
}
