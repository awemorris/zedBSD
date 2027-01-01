/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of the Browser App's drags
 * (userland/desktop/browser/shell/drag.c) with stand-ins for libkeiland's
 * drag and drop, its picture's and the view's: what a page's drag offers the
 * system (an image's picture is filled in once the drag started), what it
 * allows, what goes back to the page as it moves and drops, and what the
 * page is told the drag ended with; and what a drag from outside tells a
 * page, what is read of its drop and what the system is answered.  Each call
 * of a stand-in adds to one line (the trace), which the checks compare: the
 * view's calls name the other view "2", and those with no BROWSER_DRAG_OWN
 * end in "0".  The paths a dropped list of files gives are checked on their
 * own (shell_drag_paths).
 *
 * Run it with browser-shell-drag-host-test.sh.
 */

#include "shell/internal.h"
#include "shell/log.h"
#include "userland/desktop/picture/png-write.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most types one stand-in drag keeps. */
#define FAKE_TYPES	8

/* What the last drag the stand-in was asked to start offered. */
struct fake_drag {
	size_t count;
	unsigned actions;
	uint32_t serial;
	char types[FAKE_TYPES][64];
	char data[FAKE_TYPES][64];
	size_t lengths[FAKE_TYPES];
	int hot_x;
	int hot_y;
};

static struct fake_drag fake_last;
static int fake_start_error;

/* What one type of the drag over the window gives when it is read. */
struct fake_read {
	const char *type;
	const char *data;
	int error;
};

/* The types the drag over the window offers, what reading them gives, and what the view was last given of them. */
static const char *fake_types[FAKE_TYPES];
static size_t fake_type_count;
static struct fake_read fake_reads[FAKE_TYPES];
static size_t fake_read_count;
static struct fake_drag fake_offered;
/* The paths of the files the view was last given. */
static char fake_paths[FAKE_TYPES][128];
static size_t fake_path_count;

/* The answer the stand-in view gives from inside browser_view_drag_over (-1: none then). */
static int fake_over_answer;
static struct shell_drag *fake_drag_of_over;
static char fake_trace[512];

static struct kl_window *const fake_window = (struct kl_window *)&fake_last;
static char fake_tokens[2];
static struct browser_view *const fake_view = (struct browser_view *)&fake_tokens[0];
static struct browser_view *const fake_other_view = (struct browser_view *)&fake_tokens[1];

static int checks;
static int failures;

static void note(const char *format, unsigned first, unsigned second);
static void check(int good, const char *what);
static void check_trace(const char *expected, const char *what);
static void record(const struct kl_drag_data *data, size_t count, unsigned actions, uint32_t serial);
static void input(struct shell_drag *drag, struct browser_view *under, int type, int x, float y, int pressed, int begin);
static int begin(struct shell_drag *drag, const struct browser_clipboard_item *items, size_t count, unsigned actions);
static void test_types(void);
static void test_actions(void);
static void test_start(void);
static void test_image(void);
static void test_drop(void);
static void test_off_page(void);
static void test_others(void);
static void test_outside(void);
static void test_answers(void);
static void test_pages(void);
static void test_reads(void);
static void test_views(void);
static void test_paths(void);
static void test_files(void);
static void open_drop(struct shell_drag *drag, struct browser_view *under, int pressed, unsigned answer);
static void expect_paths(const char *list, const char *wanted, const char *what);
static void offer_list(const char *list);
static void offer_urls(const char *list);
static void test_open(void);
static void check_urls(struct shell_drag *drag, const char *wanted, const char *what);
static void offer_text(void);
static void read_type(const char *type, const char *data, int error);
static void reset_reads(void);

/* Adds one call to the trace. */
static void
note(
	const char *format,
	unsigned first,
	unsigned second)
{
	size_t length;

	length = strlen(fake_trace);
	snprintf(fake_trace + length, sizeof(fake_trace) - length, format, first, second);
}

/* Notes one check. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Compares the trace with what is expected, and empties it. */
static void
check_trace(
	const char *expected,
	const char *what)
{
	int same;

	same = strcmp(fake_trace, expected) == 0;
	check(same, what);
	if (!same)
		printf("  got \"%s\", expected \"%s\"\n", fake_trace, expected);
	fake_trace[0] = '\0';
}

/* Keeps what a drag was started with. */
static void
record(
	const struct kl_drag_data *data,
	size_t count,
	unsigned actions,
	uint32_t serial)
{
	size_t index;
	size_t length;

	memset(&fake_last, 0, sizeof(fake_last));
	fake_last.count = count;
	fake_last.actions = actions;
	fake_last.serial = serial;
	for (index = 0; index < count && index < FAKE_TYPES; index++) {
		snprintf(fake_last.types[index], sizeof(fake_last.types[0]), "%s", data[index].type);
		length = data[index].length;
		if (length >= sizeof(fake_last.data[0]))
			length = sizeof(fake_last.data[0]) - 1U;
		if (length != 0U)
			memcpy(fake_last.data[index], data[index].data, length);
		fake_last.lengths[index] = data[index].length;
	}
}

/* The stand-in of kl_window_press_serial: one press. */
uint32_t
kl_window_press_serial(
	const struct kl_window *window)
{
	(void)window;
	return 77U;
}

/* The stand-in of kl_window_start_drag. */
int
kl_window_start_drag(
	struct kl_window *window,
	const struct kl_drag_data *data,
	size_t count,
	unsigned actions,
	uint32_t serial)
{
	(void)window;
	note("start;", 0U, 0U);
	record(data, count, actions, serial);
	return fake_start_error;
}

/* The stand-in of kl_window_start_drag_icon. */
int
kl_window_start_drag_icon(
	struct kl_window *window,
	const struct kl_drag_data *data,
	size_t count,
	unsigned actions,
	uint32_t serial,
	const struct kl_drag_icon *icon)
{
	(void)window;
	note("icon;", 0U, 0U);
	record(data, count, actions, serial);
	fake_last.hot_x = icon->hot_x;
	fake_last.hot_y = icon->hot_y;
	return fake_start_error;
}

/* The stand-in of kl_picture_fit: a copy as it is, and the side it was asked to fit in. */
int
kl_picture_fit(
	const uint32_t *pixels,
	int width,
	int height,
	size_t stride,
	int side,
	uint32_t **fitted,
	int *fitted_width,
	int *fitted_height)
{
	(void)stride;
	note("fit %u;", (unsigned)side, 0U);
	*fitted = malloc((size_t)width * (size_t)height * sizeof(**fitted));
	if (*fitted == NULL)
		return ENOMEM;
	memcpy(*fitted, pixels, (size_t)width * (size_t)height * sizeof(**fitted));
	*fitted_width = width;
	*fitted_height = height;
	return 0;
}

/* The stand-in of kl_picture_png: three bytes. */
int
kl_picture_png(
	const uint32_t *pixels,
	int width,
	int height,
	size_t stride,
	unsigned char **png,
	size_t *size)
{
	(void)pixels;
	(void)stride;
	note("png %ux%u;", (unsigned)width, (unsigned)height);
	*png = malloc(3U);
	if (*png == NULL)
		return ENOMEM;
	memcpy(*png, "PNG", 3U);
	*size = 3U;
	return 0;
}

/* The stand-in of kl_window_drag_fill. */
int
kl_window_drag_fill(
	struct kl_window *window,
	const char *type,
	const void *data,
	size_t length)
{
	int same;

	(void)window;
	same = strcmp(type, "image/png") == 0 && length == 3U && memcmp(data, "PNG", 3U) == 0;
	check(same, "the PNG filled in");
	note("fill %u;", (unsigned)length, 0U);
	return 0;
}

/* The stand-in of shell_log_url. */
const char *
shell_log_url(
	char *room,
	const char *url)
{
	(void)room;
	return url;
}

/* The stand-in of kl_window_answer_drop. */
void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	(void)window;
	if (actions == preferred)
		note("answer %u;", actions, 0U);
	else
		note("answer %u/%u;", actions, preferred);
}

/* The stand-in of kl_window_finish_drop. */
void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	(void)window;
	note("finish %u;", action, 0U);
}

/* The stand-in of browser_view_drag_over, which answers from inside when a view without threads of its own does. */
int
browser_view_drag_over(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	(void)modifiers;
	note(view == fake_view ? "over" : "over2", 0U, 0U);
	note(flags == BROWSER_DRAG_OWN ? " %u %u;" : "0 %u %u;", (unsigned)x, (unsigned)y);
	if (fake_over_answer >= 0)
		shell_drag_answer(fake_drag_of_over, fake_window, view, (unsigned)fake_over_answer);
	return 0;
}

/* The stand-in of browser_view_drag_leave. */
int
browser_view_drag_leave(
	struct browser_view *view)
{
	note(view == fake_view ? "leave;" : "leave2;", 0U, 0U);
	return 0;
}

/* The stand-in of browser_view_drag_drop. */
int
browser_view_drag_drop(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	(void)modifiers;
	note(view == fake_view ? "drop" : "drop2", 0U, 0U);
	note(flags == BROWSER_DRAG_OWN ? " %u %u;" : "0 %u %u;", (unsigned)x, (unsigned)y);
	return 0;
}

/* The stand-in of browser_view_drag_end. */
int
browser_view_drag_end(
	struct browser_view *view,
	unsigned action)
{
	(void)view;
	note("end %u;", action, 0U);
	return 0;
}

/* The stand-in of browser_view_drag_offer: the types' count, or the items kept. */
int
browser_view_drag_offer(
	struct browser_view *view,
	const struct browser_drop *drop)
{
	struct kl_drag_data data[FAKE_TYPES];
	size_t index;

	note(view == fake_view ? "offer " : "offer2 ", 0U, 0U);
	if (drop->file_count != 0U) {
		note("f%u i%u;", (unsigned)drop->file_count, (unsigned)drop->count);
		fake_path_count = drop->file_count;
		for (index = 0; index < drop->file_count && index < FAKE_TYPES; index++)
			snprintf(fake_paths[index], sizeof(fake_paths[0]), "%s", drop->files[index]);
		return 0;
	}
	if (drop->type_count != 0U) {
		note("t%u;", (unsigned)drop->type_count, 0U);
		return 0;
	}
	note("i%u;", (unsigned)drop->count, 0U);
	for (index = 0; index < drop->count && index < FAKE_TYPES; index++) {
		data[index].type = drop->items[index].type;
		data[index].data = drop->items[index].data;
		data[index].length = drop->items[index].length;
	}
	record(data, drop->count, 0U, 0U);
	fake_offered = fake_last;
	return 0;
}

/* The stand-in of kl_window_drop_offer_types. */
const char *const *
kl_window_drop_offer_types(
	struct kl_window *window,
	size_t *count)
{
	(void)window;
	*count = fake_type_count;
	if (fake_type_count == 0U)
		return NULL;
	return fake_types;
}

/* The stand-in of kl_window_receive_drop_type: what the test says the type gives. */
int
kl_window_receive_drop_type(
	struct kl_window *window,
	const char *type,
	size_t limit,
	char **data,
	size_t *length)
{
	size_t index;
	size_t at;

	(void)window;
	check(limit == 1024U * 1024U, "a read's limit");
	at = strlen(fake_trace);
	snprintf(fake_trace + at, sizeof(fake_trace) - at, "read %s;", type);
	*data = NULL;
	*length = 0U;
	for (index = 0; index < fake_read_count; index++) {
		if (strcmp(fake_reads[index].type, type) != 0)
			continue;
		if (fake_reads[index].error != 0)
			return fake_reads[index].error;
		*data = strdup(fake_reads[index].data);
		*length = strlen(fake_reads[index].data);
		return 0;
	}
	return ENOENT;
}

/* Gives the drag one input of the window, over the view under the pointer. */
static void
input(
	struct shell_drag *drag,
	struct browser_view *under,
	int type,
	int x,
	float y,
	int pressed,
	int action)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = x;
	event.y = (int)y + 30;
	event.pressed = pressed;
	event.begin = action;
	shell_drag_input(drag, fake_window, under, &event, y, 0U);
}

/* Starts a drag of the view's with some items. */
static int
begin(
	struct shell_drag *drag,
	const struct browser_clipboard_item *items,
	size_t count,
	unsigned actions)
{
	struct browser_drag wanted;

	memset(&wanted, 0, sizeof(wanted));
	wanted.items = items;
	wanted.count = count;
	wanted.actions = actions;
	return shell_drag_begin(drag, fake_window, fake_view, &wanted);
}

/* The types a drag offers, in the order of the table, with the program's own data always there. */
static void
test_types(void)
{
	static const struct browser_clipboard_item example[] = {
		{ "text/plain", "k1", 2U },
		{ "application/x-keiland-web-data", "J", 1U }
	};
	static const struct browser_clipboard_item text[] = { { "text/plain", "words", 5U } };
	static const struct browser_clipboard_item all[] = {
		{ "application/x-keiland-web-data", "{}", 2U },
		{ "image/png", "PNG", 3U },
		{ "text/html", "<b>", 3U },
		{ "text/plain", "one", 3U },
		{ "text/plain", "two", 3U }
	};
	static const struct browser_clipboard_item unknown[] = { { "text/uri-list", "a:b", 3U } };
	struct shell_drag drag;
	int error;

	memset(&drag, 0, sizeof(drag));
	error = begin(&drag, example, 2U, BROWSER_DRAG_MOVE);
	check(error == 0 && fake_last.count == 3U, "text and the program's data: three types");
	check(strcmp(fake_last.types[0], "text/plain;charset=utf-8") == 0 && strcmp(fake_last.data[0], "k1") == 0, "utf-8 text first");
	check(strcmp(fake_last.types[1], "text/plain") == 0 && strcmp(fake_last.data[1], "k1") == 0, "then plain text");
	check(strcmp(fake_last.types[2], "application/x-keiland-web-data") == 0 && strcmp(fake_last.data[2], "J") == 0, "then the data");
	check(fake_last.actions == KL_DND_MOVE && fake_last.serial == 77U, "a move, from the press");
	check(drag.view == fake_view && !drag.own && !drag.on_page && drag.answer == BROWSER_DRAG_NONE, "the drag is kept");
	check_trace("start;", "started without a picture");

	error = begin(&drag, text, 1U, BROWSER_DRAG_COPY);
	check(error == 0 && fake_last.count == 3U, "text only: the program's data is added");
	check(strcmp(fake_last.types[2], "application/x-keiland-web-data") == 0 && fake_last.lengths[2] == 0U, "empty data");

	error = begin(&drag, all, 5U, BROWSER_DRAG_COPY);
	check(error == 0 && fake_last.count == 5U, "all kinds: five types");
	check(strcmp(fake_last.types[0], "text/plain;charset=utf-8") == 0 && strcmp(fake_last.data[0], "one") == 0, "the first text item");
	check(strcmp(fake_last.types[2], "text/html") == 0 && strcmp(fake_last.data[2], "<b>") == 0, "html third");
	check(strcmp(fake_last.types[3], "image/png") == 0 && strcmp(fake_last.data[3], "PNG") == 0, "png fourth");
	check(strcmp(fake_last.types[4], "application/x-keiland-web-data") == 0 && strcmp(fake_last.data[4], "{}") == 0, "data last");

	error = begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	check(error == 0 && fake_last.count == 1U && fake_last.lengths[0] == 0U, "no item: the empty data alone");

	error = begin(&drag, unknown, 1U, BROWSER_DRAG_COPY);
	check(error == 0 && fake_last.count == 1U, "a type the system is not given");
	check(strcmp(fake_last.types[0], "application/x-keiland-web-data") == 0, "only the program's data");
	fake_trace[0] = '\0';
}

/* The operations a drag allows. */
static void
test_actions(void)
{
	static const unsigned allowed[] = { BROWSER_DRAG_COPY, BROWSER_DRAG_MOVE, BROWSER_DRAG_LINK, 7U, BROWSER_DRAG_NONE };
	static const unsigned system[] = { KL_DND_COPY, KL_DND_MOVE, KL_DND_COPY, KL_DND_COPY | KL_DND_MOVE, 0U };
	struct shell_drag drag;
	size_t index;

	memset(&drag, 0, sizeof(drag));
	for (index = 0; index < 5U; index++) {
		(void)begin(&drag, NULL, 0U, allowed[index]);
		check(fake_last.actions == system[index], "the operations the system is given");
	}
	fake_trace[0] = '\0';
}

/* An image the page drags itself: offered as a PNG, filled in once the drag started, and as its URL where the items have no text. */
static void
test_image(void)
{
	static const struct browser_clipboard_item web[] = { { "application/x-keiland-web-data", "J", 1U } };
	static const struct browser_clipboard_item given[] = {
		{ "text/plain", "x", 1U },
		{ "image/png", "OWN", 3U }
	};
	static uint32_t pixels[4];
	static char url[] = "http://h/p.png";
	static char none[] = "";
	struct browser_image picture;
	struct browser_drag wanted;
	struct shell_drag drag;
	int error;

	memset(&drag, 0, sizeof(drag));
	memset(&picture, 0, sizeof(picture));
	picture.width = 2;
	picture.height = 2;
	picture.pixels = pixels;
	picture.url = url;
	memset(&wanted, 0, sizeof(wanted));
	wanted.items = web;
	wanted.count = 1U;
	wanted.actions = BROWSER_DRAG_COPY;
	wanted.picture = &picture;
	wanted.hot_x = 1;
	wanted.hot_y = 1;
	error = shell_drag_begin(&drag, fake_window, fake_view, &wanted);
	check(error == 0 && fake_last.count == 4U, "an image: four types");
	check(strcmp(fake_last.types[0], "text/plain;charset=utf-8") == 0 && strcmp(fake_last.data[0], url) == 0, "its URL as the utf-8 text");
	check(strcmp(fake_last.types[1], "text/plain") == 0 && strcmp(fake_last.data[1], url) == 0, "and as the plain text");
	check(strcmp(fake_last.types[2], "image/png") == 0 && fake_last.lengths[2] == 0U, "the picture, not made yet");
	check(strcmp(fake_last.types[3], "application/x-keiland-web-data") == 0 && strcmp(fake_last.data[3], "J") == 0, "the data last");
	check(drag.view == fake_view, "an image's drag is the view's");
	check_trace("icon;fit 2048;png 2x2;fill 3;", "the PNG is filled in after the start");

	wanted.items = given;
	wanted.count = 2U;
	error = shell_drag_begin(&drag, fake_window, fake_view, &wanted);
	check(error == 0 && fake_last.count == 4U, "the page's own text and picture: four types");
	check(strcmp(fake_last.data[0], "x") == 0 && strcmp(fake_last.data[2], "OWN") == 0, "are offered as they are");
	check_trace("icon;", "nothing to fill");

	picture.url = none;
	wanted.count = 0U;
	error = shell_drag_begin(&drag, fake_window, fake_view, &wanted);
	check(error == 0 && fake_last.count == 2U, "no URL: the picture and the data alone");
	check(strcmp(fake_last.types[0], "image/png") == 0, "the picture first");
	check_trace("icon;fit 2048;png 2x2;fill 3;", "filled in all the same");

	picture.url = url;
	fake_start_error = EBUSY;
	error = shell_drag_begin(&drag, fake_window, fake_view, &wanted);
	fake_start_error = 0;
	check(error == EBUSY, "a refused drag of an image");
	check_trace("icon;", "nothing is filled in");
}

/* A picture, and a drag the system refuses. */
static void
test_start(void)
{
	static uint32_t pixels[4];
	struct browser_image picture;
	struct browser_drag wanted;
	struct shell_drag drag;
	int error;

	memset(&drag, 0, sizeof(drag));
	memset(&picture, 0, sizeof(picture));
	picture.width = 2;
	picture.height = 2;
	picture.pixels = pixels;
	memset(&wanted, 0, sizeof(wanted));
	wanted.actions = BROWSER_DRAG_COPY;
	wanted.picture = &picture;
	wanted.hot_x = 1;
	wanted.hot_y = 2;
	error = shell_drag_begin(&drag, fake_window, fake_view, &wanted);
	check(error == 0 && fake_last.hot_x == 1 && fake_last.hot_y == 2, "the picture and its hot point");
	check_trace("icon;", "started with a picture");

	fake_start_error = EBUSY;
	wanted.picture = NULL;
	error = shell_drag_begin(&drag, fake_window, fake_other_view, &wanted);
	fake_start_error = 0;
	check(error == EBUSY, "the system's refusal is reported");
	check(drag.view == fake_view, "the drag before it is kept");
	check_trace("start;", "no end of a drag is told");
}

/* The drag over its own page, its answer, the drop and the end. */
static void
test_drop(void)
{
	struct shell_drag drag;

	memset(&drag, 0, sizeof(drag));
	fake_drag_of_over = &drag;
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_MOVE);
	fake_trace[0] = '\0';

	fake_over_answer = -1;
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 10, 20.0f, 1, 0);
	fake_over_answer = BROWSER_DRAG_MOVE;
	input(&drag, fake_view, SHELL_EVENT_DRAG_MOTION, 11, 21.0f, 0, 0);
	fake_over_answer = -1;
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 11, 21.0f, 0, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, KL_DND_MOVE);
	check_trace("over 10 20;over 11 21;answer 2;drop 11 21;finish 2;end 2;", "over, answer, drop and end");
	check(drag.view == NULL, "the drag is forgotten");

	/* A link is answered as a copy, and nothing as nothing. */
	(void)begin(&drag, NULL, 0U, 7U);
	fake_trace[0] = '\0';
	fake_over_answer = BROWSER_DRAG_LINK;
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 1, 0);
	fake_over_answer = BROWSER_DRAG_NONE;
	input(&drag, fake_view, SHELL_EVENT_DRAG_MOTION, 1, 3.0f, 0, 0);
	fake_over_answer = -1;
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 3.0f, 0, 0);
	check_trace("over 1 2;answer 1;over 1 3;answer 0;drop 1 3;finish 0;", "a link as a copy, nothing as nothing");

	/* An answer of another view's, or one after the drag left the page, is not told. */
	shell_drag_answer(&drag, fake_window, fake_view, BROWSER_DRAG_COPY);
	shell_drag_answer(&drag, fake_window, fake_other_view, BROWSER_DRAG_COPY);
	check_trace("", "no answer once the page was dropped on");
}

/* The drag off its page: no page under the pointer, another view's, and a drag that leaves the window. */
static void
test_off_page(void)
{
	struct shell_drag drag;

	memset(&drag, 0, sizeof(drag));
	fake_drag_of_over = &drag;
	fake_over_answer = -1;
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	fake_trace[0] = '\0';

	input(&drag, NULL, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 1, 0);
	input(&drag, fake_view, SHELL_EVENT_DRAG_MOTION, 3, 4.0f, 0, 0);
	input(&drag, fake_other_view, SHELL_EVENT_DRAG_MOTION, 5, 6.0f, 0, 0);
	input(&drag, fake_other_view, SHELL_EVENT_DRAG_DROP, 5, 6.0f, 0, 0);
	check_trace("answer 0;over 3 4;leave;answer 0;finish 0;", "off the page nothing takes it");

	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 7, 8.0f, 1, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_LEAVE, 0, 0.0f, 0, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_LEAVE, 0, 0.0f, 0, 0);
	check_trace("over 7 8;leave;", "the page hears the drag leave once");
}

/* Another's drag, the end of a drag, and a drag forgotten. */
static void
test_others(void)
{
	struct shell_drag drag;

	memset(&drag, 0, sizeof(drag));
	fake_drag_of_over = &drag;
	fake_over_answer = -1;
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	fake_trace[0] = '\0';
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
	check_trace("answer 0;finish 0;", "another's drag is refused");

	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 0, KL_DND_MOVE);
	check_trace("end 0;", "not dropped");
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	fake_trace[0] = '\0';
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, KL_DND_MOVE);
	check_trace("end 2;", "dropped as a move");
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	fake_trace[0] = '\0';
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, KL_DND_COPY);
	check_trace("end 1;", "dropped as a copy");
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	fake_trace[0] = '\0';
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, 0);
	check_trace("end 1;", "dropped with the operation not known");

	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	shell_drag_forget(&drag);
	fake_trace[0] = '\0';
	input(&drag, fake_view, SHELL_EVENT_DRAG_MOTION, 1, 2.0f, 1, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, KL_DND_MOVE);
	check_trace("answer 0;", "a forgotten drag is told of nothing");
}

/* A drag from outside that offers text and HTML, both readable. */
static void
offer_text(void)
{
	reset_reads();
	fake_types[0] = "text/plain;charset=utf-8";
	fake_types[1] = "text/html";
	fake_type_count = 2U;
	read_type("text/plain;charset=utf-8", "words", 0);
	read_type("text/html", "<b>w</b>", 0);
}

/* Says what reading a type gives. */
static void
read_type(
	const char *type,
	const char *data,
	int error)
{
	fake_reads[fake_read_count].type = type;
	fake_reads[fake_read_count].data = data;
	fake_reads[fake_read_count].error = error;
	fake_read_count++;
}

/* No type offered, nothing to read. */
static void
reset_reads(void)
{
	fake_type_count = 0U;
	fake_read_count = 0U;
	fake_trace[0] = '\0';
}

/* Another program's drag over a page and dropped into it. */
static void
test_outside(void)
{
	struct shell_drag drag;

	memset(&drag, 0, sizeof(drag));
	fake_drag_of_over = &drag;
	offer_text();
	fake_over_answer = BROWSER_DRAG_COPY;
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
	input(&drag, fake_view, SHELL_EVENT_DRAG_MOTION, 3, 4.0f, 0, 0);
	check_trace("offer t2;over0 1 2;answer 1;over0 3 4;answer 1;", "the types, then the place, and a copy");
	fake_over_answer = -1;
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 3, 4.0f, 0, 0);
	check_trace("read text/plain;charset=utf-8;read text/html;offer i2;drop0 3 4;finish 1;", "read, given, dropped and finished");
	check(strcmp(fake_offered.types[0], "text/plain") == 0 && strcmp(fake_offered.data[0], "words") == 0, "the text under the engine's name");
	check(strcmp(fake_offered.types[1], "text/html") == 0 && strcmp(fake_offered.data[1], "<b>w</b>") == 0, "the HTML");
	check(drag.over == NULL && !drag.on_page, "the page is let go");
}

/* What the system is answered for each answer of the page, and a drop answered with nothing. */
static void
test_answers(void)
{
	static const unsigned answers[] = { BROWSER_DRAG_MOVE, BROWSER_DRAG_LINK, BROWSER_DRAG_NONE };
	static const char *const expected[] = { "offer t2;over0 1 2;answer 1;", "offer t2;over0 1 2;answer 1;", "offer t2;over0 1 2;answer 0;" };
	struct shell_drag drag;
	size_t index;

	for (index = 0; index < 3U; index++) {
		memset(&drag, 0, sizeof(drag));
		fake_drag_of_over = &drag;
		offer_text();
		fake_over_answer = (int)answers[index];
		input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
		check_trace(expected[index], "a move and a link are copies, nothing is nothing");
	}
	fake_over_answer = -1;
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
	check_trace("leave;finish 0;", "a drop with no answer reads nothing");
}

/* The pointer leaving the page for the row and coming back, and another tab coming in front under it. */
static void
test_pages(void)
{
	struct shell_drag drag;

	memset(&drag, 0, sizeof(drag));
	fake_drag_of_over = &drag;
	fake_over_answer = -1;
	offer_text();
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_MOTION, 1, 3.0f, 0, 0);
	input(&drag, fake_view, SHELL_EVENT_DRAG_MOTION, 1, 4.0f, 0, 0);
	check_trace("offer t2;over0 1 2;leave;answer 0;offer t2;over0 1 4;", "off the page and back: offered again");
	input(&drag, fake_other_view, SHELL_EVENT_DRAG_MOTION, 1, 5.0f, 0, 0);
	check_trace("leave;offer2 t2;over20 1 5;", "another tab: the old page is left, the new one offered");
	input(&drag, NULL, SHELL_EVENT_DRAG_LEAVE, 0, 0.0f, 0, 0);
	check_trace("leave2;", "out of the window");

	/* A drag with no type is refused, and so is its drop. */
	reset_reads();
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
	check_trace("answer 0;finish 0;", "no type, no page told");
}

/* Reads that fail: one too big, one that waits too long, all of them, and lists of files. */
static void
test_reads(void)
{
	static const struct {
		int text_error;
		int html_error;
		const char *list;
		const char *expected;
	} cases[] = {
		{ E2BIG, 0, NULL, "read text/plain;charset=utf-8;read text/html;offer i1;drop0 1 2;finish 1;" },
		{ ETIMEDOUT, 0, NULL, "read text/plain;charset=utf-8;leave;finish 0;" },
		{ E2BIG, E2BIG, NULL, "read text/plain;charset=utf-8;read text/html;leave;finish 0;" },
		{ 0, 0, "# files\r\nFILE:///home/a\r\n\r\nfile:///home/b\r\n", "read text/uri-list;offer f2 i0;drop0 1 2;finish 1;" },
		{ 0, 0, "https://a/\r\n",
		    "read text/uri-list;read text/plain;charset=utf-8;read text/html;offer i3;drop0 1 2;finish 1;" }
	};
	struct shell_drag drag;
	size_t index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&drag, 0, sizeof(drag));
		fake_drag_of_over = &drag;
		offer_text();
		fake_read_count = 0U;
		read_type("text/plain;charset=utf-8", "words", cases[index].text_error);
		read_type("text/html", "<b>w</b>", cases[index].html_error);
		if (cases[index].list != NULL) {
			fake_types[2] = "text/uri-list";
			fake_type_count = 3U;
			read_type("text/uri-list", cases[index].list, 0);
		}
		fake_over_answer = BROWSER_DRAG_COPY;
		input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
		fake_trace[0] = '\0';
		fake_over_answer = -1;
		input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
		check_trace(cases[index].expected, "what a drop reads and does");
	}
}

/* The paths a list names, joined with "|", or "einval". */
static void
expect_paths(
	const char *list,
	const char *wanted,
	const char *what)
{
	char joined[512];
	char **paths;
	size_t count;
	size_t index;
	size_t used;
	int error;

	error = shell_drag_paths(list, strlen(list), "me", &paths, &count);
	joined[0] = '\0';
	if (error == EINVAL)
		snprintf(joined, sizeof(joined), "einval");
	used = strlen(joined);
	for (index = 0; error == 0 && index < count; index++) {
		snprintf(joined + used, sizeof(joined) - used, "%s%s", index == 0U ? "" : "|", paths[index]);
		used = strlen(joined);
	}
	check(strcmp(joined, wanted) == 0, what);
	if (strcmp(joined, wanted) != 0)
		printf("  got \"%s\", expected \"%s\"\n", joined, wanted);
	if (error == 0)
		free(paths);
}

/* Each form of a line, and the lines that are not paths of this machine. */
static void
test_paths(void)
{
	static const char nul_list[] = "file:///a\0b\r\nfile:///c";
	char *list;
	char **paths;
	size_t count;
	size_t length;
	size_t at;
	int error;

	expect_paths("file:///a/b%20c.txt\r\n", "/a/b c.txt", "three slashes and an escape");
	expect_paths("file:/a/x", "/a/x", "one slash");
	expect_paths("file://localhost/a/x", "/a/x", "localhost");
	expect_paths("FILE://ME/a/x", "/a/x", "this machine's name, whatever the case");
	expect_paths("# c\r\n\r\nfile:///a\nfile:///b", "/a|/b", "comments and empty lines are passed over");
	expect_paths("file://other/x", "einval", "another machine");
	expect_paths("file:///a%00b", "einval", "an escaped NUL");
	expect_paths("file:///a%2Fb", "einval", "an escaped slash");
	expect_paths("file:///a%2", "einval", "an escape cut short");
	expect_paths("file:///a%zz", "einval", "an escape that is none");
	expect_paths("file:a", "einval", "no path from the root");
	expect_paths("file://", "einval", "no path at all");
	expect_paths("file:///a?x=1", "/a", "a query goes");
	expect_paths("file:///a#top", "/a", "a fragment goes");
	expect_paths("file:///a%23b", "/a#b", "an escaped mark stays");
	expect_paths("file:///a\r\nfile://other/b", "einval", "one line that is not one");
	expect_paths("https://a/\r\nfile:///b", "/b", "other schemes are passed over");
	expect_paths("https://a/", "", "no file line");
	expect_paths("", "", "an empty list");
	expect_paths("# only\r\n", "", "a comment alone");

	/* A NUL byte in a line, which strlen would cut at. */
	error = shell_drag_paths(nul_list, sizeof(nul_list) - 1U, "me", &paths, &count);
	check(error == EINVAL, "a NUL in a line");
	if (error == 0)
		free(paths);

	/* A list of a mebibyte, its lines of 20 bytes. */
	length = 1024U * 1024U;
	list = malloc(length);
	if (list == NULL) {
		check(0, "memory for a long list");
		return;
	}
	for (at = 0U; at + 20U <= length; at += 20U)
		memcpy(list + at, "file:///abcdefghij\r\n", 20U);
	memset(list + at, '#', length - at);
	error = shell_drag_paths(list, length, "me", &paths, &count);
	check(error == 0 && count == length / 20U && strcmp(paths[count - 1U], "/abcdefghij") == 0, "a list of a mebibyte");
	if (error == 0)
		free(paths);
	free(list);
}

/* A drag from outside that offers a list, and text and HTML beside it. */
static void
offer_list(
	const char *list)
{
	offer_text();
	fake_types[2] = "text/uri-list";
	fake_type_count = 3U;
	read_type("text/uri-list", list, 0);
}

/* A drag from outside that offers a list of URLs alone. */
static void
offer_urls(
	const char *list)
{
	reset_reads();
	fake_types[0] = "text/uri-list";
	fake_type_count = 1U;
	if (list != NULL)
		read_type("text/uri-list", list, 0);
}

/* Compares the URLs a drop left to open, joined with "|", and frees them. */
static void
check_urls(
	struct shell_drag *drag,
	const char *wanted,
	const char *what)
{
	char joined[1024];
	char *urls;
	const char *url;
	size_t used;

	joined[0] = '\0';
	urls = shell_drag_take_urls(drag);
	used = 0U;
	for (url = urls; url != NULL && *url != '\0'; url += strlen(url) + 1U) {
		snprintf(joined + used, sizeof(joined) - used, "%s%s", used == 0U ? "" : "|", url);
		used = strlen(joined);
	}
	free(urls);
	check(strcmp(joined, wanted) == 0, what);
	if (strcmp(joined, wanted) != 0)
		printf("  got \"%s\", expected \"%s\"\n", joined, wanted);
	check(shell_drag_take_urls(drag) == NULL, "taken once");
}

/* A drag over a page with an answer, dropped there: the trace from the drop. */
static void
open_drop(
	struct shell_drag *drag,
	struct browser_view *under,
	int pressed,
	unsigned answer)
{
	fake_drag_of_over = drag;
	fake_over_answer = (int)answer;
	input(drag, under, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, pressed, 0);
	fake_over_answer = -1;
	input(drag, under, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
}

/* What is dropped where the page takes nothing: the URLs left to open. */
static void
test_open(void)
{
	static const char twelve[] = "http://1/\r\nhttp://2/\r\nhttp://3/\r\nhttp://4/\r\nhttp://5/\r\nhttp://6/\r\n"
	    "http://7/\r\nhttp://8/\r\nhttp://9/\r\nhttp://10/\r\nhttp://11/\r\nhttp://12/\r\n";
	struct shell_drag drag;

	/* Files of another program: a copy is answered, and both open in order. */
	memset(&drag, 0, sizeof(drag));
	offer_urls("file:///a\r\nfile:///b%20c\r\n");
	fake_drag_of_over = &drag;
	fake_over_answer = BROWSER_DRAG_NONE;
	input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
	check_trace("offer t1;over0 1 2;answer 1;", "nothing taken by the page is answered as a copy");
	fake_over_answer = -1;
	input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
	check_trace("read text/uri-list;leave;finish 1;", "the list is read, the page left, the source told");
	check_urls(&drag, "file:///a|file:///b%20c", "both files");

	/* Only web URLs and files of this machine. */
	memset(&drag, 0, sizeof(drag));
	offer_urls("https://a/\r\njavascript:alert(1)\r\ndata:text/html,x\r\nfile://other/x\r\nHTTP://B/\r\nabout:blank\r\nblob:x\r\n");
	open_drop(&drag, fake_view, 0, BROWSER_DRAG_NONE);
	fake_trace[0] = '\0';
	check_urls(&drag, "https://a/|HTTP://B/", "other schemes are passed over");

	/* The program's own page's file: URL is not opened. */
	memset(&drag, 0, sizeof(drag));
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	offer_urls("file:///etc/x\r\n");
	open_drop(&drag, fake_other_view, 1, BROWSER_DRAG_NONE);
	check(strstr(fake_trace, "finish 0;") != NULL, "a page's file: URL alone is given up");
	fake_trace[0] = '\0';
	check_urls(&drag, "", "and nothing opens");

	memset(&drag, 0, sizeof(drag));
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	offer_urls("file:///etc/x\r\nhttps://c/\r\n");
	open_drop(&drag, fake_other_view, 1, BROWSER_DRAG_NONE);
	fake_trace[0] = '\0';
	check_urls(&drag, "https://c/", "the web URL alone");

	/* Ten at most. */
	memset(&drag, 0, sizeof(drag));
	offer_urls(twelve);
	open_drop(&drag, fake_view, 0, BROWSER_DRAG_NONE);
	fake_trace[0] = '\0';
	check_urls(&drag, "http://1/|http://2/|http://3/|http://4/|http://5/|http://6/|http://7/|http://8/|http://9/|http://10/", "ten");

	/* An empty list, one that cannot be read, and a text drag. */
	memset(&drag, 0, sizeof(drag));
	offer_urls("# nothing\r\n");
	open_drop(&drag, fake_view, 0, BROWSER_DRAG_NONE);
	check_trace("offer t1;over0 1 2;answer 1;read text/uri-list;leave;finish 0;", "an empty list is given up");
	check_urls(&drag, "", "and opens nothing");

	memset(&drag, 0, sizeof(drag));
	offer_urls(NULL);
	open_drop(&drag, fake_view, 0, BROWSER_DRAG_NONE);
	check_trace("offer t1;over0 1 2;answer 1;read text/uri-list;leave;finish 0;", "a list that cannot be read is given up");

	memset(&drag, 0, sizeof(drag));
	offer_text();
	open_drop(&drag, fake_view, 0, BROWSER_DRAG_NONE);
	check_trace("offer t2;over0 1 2;answer 0;leave;finish 0;", "a text drag the page does not take");
	check_urls(&drag, "", "opens nothing");

	/* A page that takes the files gets them as before. */
	memset(&drag, 0, sizeof(drag));
	offer_urls("file:///a\r\n");
	open_drop(&drag, fake_view, 0, BROWSER_DRAG_COPY);
	check_trace("offer t1;over0 1 2;answer 1;read text/uri-list;offer f1 i0;drop0 1 2;finish 1;", "a page that takes them");
	check_urls(&drag, "", "and no tab");

	/* A drop off the page opens nothing. */
	memset(&drag, 0, sizeof(drag));
	offer_urls("https://a/\r\n");
	open_drop(&drag, NULL, 0, BROWSER_DRAG_NONE);
	check_urls(&drag, "", "a drop off the page");
	fake_trace[0] = '\0';
}

/* A drop of files and of a URL: what is read, what the view is given and what the source is told. */
static void
test_files(void)
{
	static const struct {
		const char *list;
		const char *expected;
	} cases[] = {
		{ "file:///a/b%20c\r\nfile:///d\r\n", "read text/uri-list;offer f2 i0;drop0 1 2;finish 1;" },
		{ "https://a/\r\n", "read text/uri-list;read text/plain;charset=utf-8;read text/html;offer i3;drop0 1 2;finish 1;" },
		{ "file://other/x", "read text/uri-list;leave;finish 0;" },
		{ "file:///a%00b", "read text/uri-list;leave;finish 0;" },
		{ "file:///a\r\nhttps://b/\r\n", "read text/uri-list;offer f1 i0;drop0 1 2;finish 1;" }
	};
	struct shell_drag drag;
	size_t index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&drag, 0, sizeof(drag));
		fake_drag_of_over = &drag;
		offer_list(cases[index].list);
		fake_over_answer = BROWSER_DRAG_COPY;
		input(&drag, fake_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 0, 0);
		fake_trace[0] = '\0';
		fake_over_answer = -1;
		fake_path_count = 0U;
		input(&drag, fake_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
		check_trace(cases[index].expected, "a drop with a list");
		if (index == 0U)
			check(fake_path_count == 2U && strcmp(fake_paths[0], "/a/b c") == 0 && strcmp(fake_paths[1], "/d") == 0, "the paths given");
	}
}

/* The window's own drag over another tab's page, and views closed while it is under way. */
static void
test_views(void)
{
	struct shell_drag drag;

	memset(&drag, 0, sizeof(drag));
	fake_drag_of_over = &drag;
	fake_over_answer = -1;
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_MOVE);
	offer_text();
	fake_over_answer = BROWSER_DRAG_MOVE;
	input(&drag, fake_other_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 1, 0);
	fake_over_answer = -1;
	input(&drag, fake_other_view, SHELL_EVENT_DRAG_DROP, 1, 2.0f, 0, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, KL_DND_COPY);
	check_trace("offer2 t2;over20 1 2;answer 1;read text/plain;charset=utf-8;read text/html;offer2 i2;drop20 1 2;finish 1;end 1;",
	    "another tab is outside the drag, and the drag's page hears a copy");

	/* The page under the drag is closed: nothing more is called on it. */
	(void)begin(&drag, NULL, 0U, BROWSER_DRAG_COPY);
	offer_text();
	input(&drag, fake_other_view, SHELL_EVENT_DRAG_ENTER, 1, 2.0f, 1, 0);
	fake_trace[0] = '\0';
	shell_drag_view_gone(&drag, fake_other_view);
	input(&drag, NULL, SHELL_EVENT_DRAG_MOTION, 1, 3.0f, 0, 0);
	input(&drag, NULL, SHELL_EVENT_DRAG_DROP, 1, 3.0f, 0, 0);
	check_trace("answer 0;finish 0;", "no call on a closed view");

	/* The page it was taken from is closed: its end is told to nobody. */
	shell_drag_view_gone(&drag, fake_view);
	input(&drag, NULL, SHELL_EVENT_DRAG_DONE, 0, 0.0f, 1, KL_DND_COPY);
	check_trace("", "no end for a closed view");
}

/* Runs the tests. */
int
main(void)
{
	test_types();
	test_actions();
	test_start();
	test_image();
	test_drop();
	test_off_page();
	test_others();
	test_outside();
	test_answers();
	test_pages();
	test_reads();
	test_paths();
	test_files();
	test_open();
	test_views();

	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("browser-shell-drag-host-test: FAIL\n");
		return 1;
	}
	printf("browser-shell-drag-host-test: PASS\n");
	return 0;
}
