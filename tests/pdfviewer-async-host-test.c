/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of PDF Viewer's view reading its documents through a worker
 * (view.c, document.c, find.c): what is shown while answers are on their way,
 * that the drawing comes to rest, that a search and a copy take words that
 * come later, that a press held still on a picture gets its pixels to drag,
 * and that nothing waits.  Run by
 * pdfviewer-async-host-test.sh with the real keiland-pdf (mode real) and with
 * tests/pdfviewer-fake-helper.c (mode fake).
 *
 * A frame here is what the window's frame asks of the document: the pages in
 * view, between pv_document_frame and the next tick.  The loop of the program
 * is ticks, a frame when the view is dirty, and a drawing ahead when it is
 * not.
 *
 *   pdfviewer-async-host-test MODE DOCUMENTS LOG
 */

#include "viewer.h"
#include "worker.h"

#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The window, whose pages fit its width. */
#define WINDOW_WIDTH		600
#define WINDOW_HEIGHT		700

/* The most rounds of the loop a case waits for, each a millisecond or more. */
#define ROUNDS			60000

/* The rounds that have to stay calm once everything is drawn. */
#define CALM_ROUNDS		50

/* The longest one tick may take, in microseconds. */
#define TICK_US			20000LL

/* The longest a page's pixels may take while its document is searched, in microseconds. */
#define PIXELS_US		200000LL

/* The pages of the long document, and the page gone to while it is counted. */
#define MANY_PAGES		2000U
#define MANY_SHOWN		1000U

/* The pages counted before it is gone to. */
#define MANY_COUNTED		200U

/* The pages of the document whose words pass an estimate of the copy's size. */
#define BIG_PAGES		200U

/*
 * The long documents, whose words pass the most a copy takes: their pages, the
 * lines and the characters a line of each page under its number, the
 * characters of a page so, and the page gone to while a copy waits.
 */
#define LONG_PAGES		1000U
#define LONG_LINES		50U
#define LONG_COLUMNS		100U
#define LONG_CHARACTERS		(5U + LONG_LINES * LONG_COLUMNS)
#define LONG_SHOWN		500U

/* The pages that may be read besides those of a copy, and a character within the first page a copy starts at. */
#define LONG_AHEAD		4U
#define LONG_MIDWAY		3000U

/* The most bytes a copy takes, as the viewer has it. */
#define COPY_MOST		(4U * 1024U * 1024U)

/* The characters of a long document: ASCII's, Japanese ones of three bytes, or both by turns of lines. */
#define LONG_ASCII		0
#define LONG_WIDE		1
#define LONG_MIXED		2

/* The largest raster side the document draws, in pixels. */
#define RASTER_SIDE		8192.0

/* The red of the mark in a page's top left corner. */
#define RED			0xffff0000U

/* The green of the picture, its middle on its page in points, and a point of the page past it. */
#define GREEN			0xff00ff00U
#define PICTURE_X		100.0
#define PICTURE_Y		142.0
#define BLANK_X			400.0
#define BLANK_Y			400.0

/* The middle of the picture as shown once the page is turned right: 792 - 142 across, 100 down. */
#define TURNED_X		650.0
#define TURNED_Y		100.0

/* The side of the picture's pixels: twice its 100 points. */
#define PICTURE_SIDE		200

static int failures;
static unsigned checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* The viewer under test, and the directory of the documents and the log, from the script. */
static struct pv_app app;
static const char *documents;
static const char *log_path;

/* The longest tick so far, in microseconds. */
static long long longest_us;

/* The calls of wake, added to on a worker's thread. */
static int wakes;

/* The words the view asks libkeiland to translate, as they are. */
const char *
kl_tr(
	const char *text)
{
	return text;
}

const char *
kl_trn(
	const char *one,
	const char *many,
	unsigned long count)
{
	if (count == 1UL)
		return one;
	return many;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *format,
	...)
{
	const char *values[4];
	const char *value;
	unsigned count;
	unsigned place;
	size_t length;
	va_list list;

	/* The values given, up to the NULL that ends them. */
	va_start(list, format);
	for (count = 0; count < 4U; count++) {
		values[count] = va_arg(list, const char *);
		if (values[count] == NULL)
			break;
	}
	va_end(list);

	/* The format, each {N} its value. */
	length = 0;
	while (*format != '\0' && length + 1U < size) {
		if (format[0] == '{' && format[1] >= '1' && format[1] <= '4' && format[2] == '}') {
			place = (unsigned)(format[1] - '1');
			if (place < count) {
				for (value = values[place]; *value != '\0' && length + 1U < size; value++)
					out[length++] = *value;
				format += 3;
				continue;
			}
		}
		out[length++] = *format++;
	}
	out[length] = '\0';
	return 0;
}

/* Wakes the program, as the window's does. */
static void
wake(
	void *context)
{
	(void)context;
	(void)portable_atomic_add_fetch(&wakes, 1, PORTABLE_RELEASE);
}

/* Microseconds of the monotonic clock. */
static long long
now_us(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}

/* How many lines of the log hold some words. */
static unsigned
logged(
	const char *words)
{
	char line[1024];
	unsigned count;
	FILE *file;

	(void)fflush(stderr);
	count = 0U;
	file = fopen(log_path, "r");
	if (file == NULL)
		return 0U;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, words) != NULL)
			count++;
	}
	(void)fclose(file);
	return count;
}

/* The path of a document. */
static const char *
document_path(
	const char *name)
{
	static char path[4][PV_PATH_MAX];
	static unsigned next;

	next = (next + 1U) % 4U;
	(void)snprintf(path[next], sizeof(path[next]), "%s/%s", documents, name);
	return path[next];
}

/* One tick, timed; the time of the view stays, so that no indicator comes and goes. */
static void
tick(void)
{
	long long started;
	long long took;

	started = now_us();
	(void)pv_app_tick(&app, app.now);
	took = now_us() - started;
	if (took > longest_us)
		longest_us = took;
}

/* The frame's questions about the first pages. */
static void
frame(
	size_t visible)
{
	const struct pv_page *page;
	size_t index;

	if (app.has_document) {
		pv_document_frame(&app.document);
		for (index = 0; index < visible && index < app.document.count; index++)
			(void)pv_document_raster(&app.document, index, pv_app_scale(&app, index), 0, &page);
	}
	app.dirty = 0;
}

/* Tells whether a page has its raster at the view's scale, or never will. */
static int
drawn(
	size_t index)
{
	const struct pv_page *page;
	double scale;

	page = &app.document.pages[index];
	if (page->error != 0)
		return 1;
	if (page->raster == NULL)
		return 0;
	scale = pv_app_scale(&app, index);
	if (page->width * scale > RASTER_SIDE)
		scale = RASTER_SIDE / page->width;
	if (page->height * scale > RASTER_SIDE)
		scale = RASTER_SIDE / page->height;
	return fabs(page->raster_scale - scale) < 1e-6;
}

/* One round of the program's loop; returns 1 when it had no frame to draw and drew ahead. */
static int
loop_round(
	size_t visible)
{
	int calm;

	tick();
	calm = !app.dirty;
	if (calm) {
		pv_app_prefetch(&app);
	} else {
		frame(visible);
	}
	(void)usleep(1000);
	return calm;
}

/* Runs the loop until nothing is on the way and the pages in view are drawn; returns 1 when so. */
static int
run(
	size_t visible)
{
	size_t index;
	int round;
	int calm;
	int busy;
	int done;

	for (round = 0; round < ROUNDS; round++) {
		calm = loop_round(visible);
		if (app.opening != NULL || !calm || app.dirty)
			continue;
		if (!app.has_document)
			return 1;
		done = 1;
		for (index = 0; index < visible && index < app.document.count; index++) {
			if (!drawn(index))
				done = 0;
		}
		busy = pv_worker_busy(app.document.worker);
		if (done && !busy)
			return 1;
	}
	return 0;
}

/* Runs the loop until the opening is answered; returns 1 when so. */
static int
await_open(void)
{
	int round;

	for (round = 0; round < ROUNDS; round++) {
		tick();
		if (app.opening == NULL)
			return 1;
		(void)usleep(1000);
	}
	return 0;
}

/* Checks that the drawing is at rest: no new frame is asked and nothing new is drawn. */
static void
expect_calm(
	size_t visible)
{
	unsigned rasters;
	unsigned thumbnails;
	unsigned dirtied;
	int round;

	rasters = logged("RASTER index=");
	thumbnails = logged("THUMBNAIL index=");
	dirtied = 0U;
	app.dirty = 0;
	for (round = 0; round < CALM_ROUNDS; round++) {
		tick();
		if (app.dirty) {
			dirtied++;
			frame(visible);
		}
		pv_app_prefetch(&app);
		(void)usleep(1000);
	}
	CHECK(dirtied == 0U, "dirty %u times at rest", dirtied);
	CHECK(logged("RASTER index=") == rasters, "rasters %u then %u", rasters, logged("RASTER index="));
	CHECK(logged("THUMBNAIL index=") == thumbnails, "thumbnails %u then %u", thumbnails, logged("THUMBNAIL index="));
}

/* The viewer anew. */
static void
fresh(void)
{
	pv_app_release(&app);
	pv_app_init(&app, NULL, WINDOW_WIDTH, WINDOW_HEIGHT);
	app.wake = wake;
	longest_us = 0;
}

/* The viewer anew with a document opened, before any frame. */
static int
open_named(
	const char *name)
{
	int error;
	int answered;

	fresh();
	error = pv_app_open(&app, document_path(name));
	CHECK(error == 0, "open %s: %d", name, error);
	answered = await_open();
	CHECK(answered && app.has_document, "%s not opened", name);
	return app.has_document;
}

/* Pages and thumbnails are drawn, and then all is still. */
static void
test_pages(void)
{
	const struct pv_page *page;
	size_t index;
	int woken;
	int done;

	woken = portable_atomic_load(&wakes, PORTABLE_ACQUIRE);
	if (!open_named("three.pdf"))
		return;
	CHECK(portable_atomic_load(&wakes, PORTABLE_ACQUIRE) > woken, "the opening did not wake");
	pv_app_action(&app, PV_ACTION_THUMBNAILS);
	done = run(2U);
	CHECK(done, "not drawn");
	for (index = 0; index < 2U; index++) {
		page = &app.document.pages[index];
		CHECK(page->raster != NULL && page->error == 0, "page %lu: error %d", (unsigned long)index, page->error);
	}
	for (index = 0; index < app.document.count; index++) {
		page = &app.document.pages[index];
		CHECK(page->thumbnail != NULL, "page %lu has no thumbnail", (unsigned long)index);
	}
	CHECK(app.document.pages[2].raster != NULL, "the next page was not drawn ahead");
	expect_calm(2U);
}

/* Pages too large for the cache together still come to rest, and none is drawn ahead. */
static void
test_large(void)
{
	const struct pv_page *page;
	size_t index;
	int done;

	if (!open_named("large.pdf"))
		return;
	pv_app_zoom_to(&app, 6.0);
	done = run(2U);
	CHECK(done, "not drawn");
	for (index = 0; index < 2U; index++) {
		page = &app.document.pages[index];
		CHECK(page->raster != NULL && page->raster_width == 8192 && page->raster_height == 6144,
		      "page %lu: %dx%d", (unsigned long)index, page->raster_width, page->raster_height);
	}
	CHECK(app.document.pages[2].raster == NULL, "a page with no room was drawn ahead");
	expect_calm(2U);
}

/* The old pixels stay until the ones at a new scale come. */
static void
test_scale(void)
{
	const struct pv_page *page;
	double old;
	double wanted;
	int error;
	int done;

	if (!open_named("three.pdf"))
		return;
	done = run(1U);
	CHECK(done, "not drawn");
	old = app.document.pages[0].raster_scale;
	wanted = old * 1.5;
	pv_app_zoom_to(&app, wanted);
	tick();
	pv_document_frame(&app.document);
	error = pv_document_raster(&app.document, 0U, wanted, 0, &page);
	CHECK(error == EAGAIN, "raster %d", error);
	CHECK(page->raster != NULL && fabs(page->raster_scale - old) < 1e-9, "the old pixels went");
	done = run(1U);
	CHECK(done, "not drawn again");
	CHECK(fabs(app.document.pages[0].raster_scale - wanted) < 1e-9, "scale %f want %f", app.document.pages[0].raster_scale, wanted);
}

/* Pixels asked for before a turn are put in turned. */
static void
test_turn(void)
{
	const struct pv_page *page;
	uint32_t pixel;
	int round;

	if (!open_named("three.pdf"))
		return;
	frame(1U);
	pv_app_action(&app, PV_ACTION_ROTATE_RIGHT);
	for (round = 0; round < ROUNDS && app.document.pages[0].raster == NULL; round++) {
		tick();
		(void)usleep(1000);
	}
	page = &app.document.pages[0];
	CHECK(page->raster != NULL, "not drawn");
	if (page->raster == NULL)
		return;
	CHECK(page->raster_width > page->raster_height, "not turned: %dx%d", page->raster_width, page->raster_height);
	pixel = page->raster[3 * page->raster_width + page->raster_width - 3];
	CHECK(pixel == RED, "top right %08x", pixel);
}

/* Another file opened while one is being opened takes its place. */
static void
test_replaced(void)
{
	unsigned opened;
	int error;
	int done;

	fresh();
	opened = logged("OPEN path=");
	error = pv_app_open(&app, document_path("three.pdf"));
	CHECK(error == 0, "open %d", error);
	error = pv_app_open(&app, document_path("large.pdf"));
	CHECK(error == 0, "open %d", error);
	done = run(1U);
	CHECK(done && app.has_document, "not opened");
	CHECK(strcmp(app.document.path, document_path("large.pdf")) == 0, "shown %s", app.document.path);
	CHECK(logged("OPEN path=") == opened + 1U, "opened %u times", logged("OPEN path=") - opened);
}

/* A key pressed. */
static void
press(
	uint32_t key)
{
	struct pv_event event;

	memset(&event, 0, sizeof(event));
	event.type = PV_EVENT_KEY;
	event.key = key;
	event.pressed = 1;
	pv_app_event(&app, &event);
}

/* Types a password into the card and asks to open with it; the card stays until the answer. */
static void
try_password(
	const char *password)
{
	int answered;

	(void)snprintf(app.password, sizeof(app.password), "%s", password);
	app.password_length = strlen(password);
	press(PV_KEY_ENTER);
	CHECK(app.asking_password && app.opening != NULL, "the card closed before the answer");
	answered = await_open();
	CHECK(answered, "no answer");
}

/* The password card: none, a wrong one, then the right one. */
static void
test_password(void)
{
	unsigned accepted;
	int error;
	int answered;

	fresh();
	accepted = logged("PASSWORD accepted");
	error = pv_app_open(&app, document_path("locked.pdf"));
	CHECK(error == 0, "open %d", error);
	answered = await_open();
	CHECK(answered && app.asking_password && !app.password_wrong && !app.has_document, "card %d wrong %d",
	      app.asking_password, app.password_wrong);
	try_password("zq-bad");
	CHECK(app.asking_password && app.password_wrong && !app.has_document, "card %d wrong %d",
	      app.asking_password, app.password_wrong);
	try_password("zq-user");
	CHECK(!app.asking_password && app.has_document, "card %d document %d", app.asking_password, app.has_document);
	CHECK(logged("PASSWORD accepted") == accepted + 1U, "accepted %u", logged("PASSWORD accepted") - accepted);
}

/* A file that is not there leaves the document shown and says why. */
static void
test_missing(void)
{
	int error;
	int answered;

	if (!open_named("three.pdf"))
		return;
	error = pv_app_open(&app, document_path("no-such.pdf"));
	CHECK(error == 0, "open %d", error);
	answered = await_open();
	CHECK(answered && app.has_document, "the document went");
	CHECK(strcmp(app.document.path, document_path("three.pdf")) == 0, "shown %s", app.document.path);
	CHECK(app.message[0] != '\0', "no message");
}

/* A pointer input at a window point, at the view's time. */
static void
mouse(
	enum pv_event_type type,
	int x,
	int y,
	int pressed)
{
	struct pv_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = x;
	event.y = y;
	event.button = PV_BUTTON_LEFT;
	event.pressed = pressed;
	event.time = app.now;
	pv_app_event(&app, &event);
}

/* The window point of a point of the first page as shown. */
static void
window_point(
	double x,
	double y,
	int *window_x,
	int *window_y)
{
	double scale;

	scale = pv_app_scale(&app, 0U);
	*window_x = (int)(pv_app_page_left(&app, 0U) + x * scale);
	*window_y = (int)(pv_app_page_top(&app, 0U) - app.scroll_y + y * scale);
}

/* The picture's document drawn, its words read and the worker idle. */
static int
open_picture(void)
{
	int done;

	if (!open_named("picture.pdf"))
		return 0;
	done = run(1U);
	CHECK(done && app.document.pages[0].text_read, "not drawn");
	return done;
}

/* Runs ticks at the view's time until no answer is on the way; returns 1 when so. */
static int
await_answer(void)
{
	int round;
	int busy;

	for (round = 0; round < ROUNDS; round++) {
		busy = pv_worker_busy(app.document.worker);
		if (!busy)
			return 1;
		tick();
		(void)usleep(1000);
	}
	return 0;
}

/* Presses at a window point and holds it in place for PV_DRAG_HOLD_MS; the answer is not taken yet. */
static void
hold(
	int x,
	int y)
{
	mouse(PV_EVENT_BUTTON, x, y, 1);
	(void)pv_app_tick(&app, app.now + PV_DRAG_HOLD_MS);
	CHECK(app.image_asked, "not asked");
}

/* Takes the pixels and the request as the window does. */
static void
take_drag(void)
{
	free(app.drag_pixels);
	app.drag_pixels = NULL;
	app.drag_request = PV_DRAG_NONE;
}

/* A move after a press held still on the picture drags its pixels, at the end of the time and not before. */
static void
test_drag_held(void)
{
	unsigned said;
	int x;
	int y;
	int due;
	int busy;
	int answered;

	if (!open_picture())
		return;
	window_point(PICTURE_X, PICTURE_Y, &x, &y);
	said = logged("DND image page=0 size=200x200");
	mouse(PV_EVENT_BUTTON, x, y, 1);
	due = pv_app_tick(&app, app.now + PV_DRAG_HOLD_MS - 1U);
	busy = pv_worker_busy(app.document.worker);
	CHECK(!app.image_asked && !busy && due == 1, "asked %d busy %d due %d", app.image_asked, busy, due);
	(void)pv_app_tick(&app, app.now + 1U);
	busy = pv_worker_busy(app.document.worker);
	CHECK(app.image_asked && busy, "asked %d busy %d", app.image_asked, busy);
	answered = await_answer();
	CHECK(answered, "no answer");
	CHECK(app.drag_pixels != NULL && app.drag_width == PICTURE_SIDE && app.drag_height == PICTURE_SIDE && app.drag_page == 0U,
	      "pixels %d %dx%d page %lu", app.drag_pixels != NULL, app.drag_width, app.drag_height, (unsigned long)app.drag_page);
	if (app.drag_pixels == NULL)
		return;
	CHECK(app.drag_pixels[(PICTURE_SIDE / 2) * PICTURE_SIDE + PICTURE_SIDE / 2] == GREEN, "middle %08x",
	      app.drag_pixels[(PICTURE_SIDE / 2) * PICTURE_SIDE + PICTURE_SIDE / 2]);
	mouse(PV_EVENT_MOTION, x + 20, y, 0);
	CHECK(app.drag_request == PV_DRAG_IMAGE && !app.pressed && app.scroll_y == 0.0, "request %d pressed %d scroll %f",
	      app.drag_request, app.pressed, app.scroll_y);
	CHECK(logged("DND image page=0 size=200x200") == said + 1U, "not said");
	take_drag();
	mouse(PV_EVENT_BUTTON, x + 20, y, 0);
}

/* A press moved at once drags the view, and the picture is not asked for. */
static void
test_drag_moved(void)
{
	int x;
	int y;
	int busy;

	if (!open_picture())
		return;
	window_point(PICTURE_X, PICTURE_Y, &x, &y);
	mouse(PV_EVENT_BUTTON, x, y, 1);
	(void)pv_app_tick(&app, app.now + 10U);
	mouse(PV_EVENT_MOTION, x, y - 30, 0);
	CHECK(app.dragging == 2 && app.drag_request == PV_DRAG_NONE && fabs(app.scroll_y - 30.0) < 1e-9,
	      "dragging %d request %d scroll %f", app.dragging, app.drag_request, app.scroll_y);
	(void)pv_app_tick(&app, app.now + PV_DRAG_HOLD_MS);
	busy = pv_worker_busy(app.document.worker);
	CHECK(!app.image_asked && !busy && app.drag_pixels == NULL, "asked %d busy %d", app.image_asked, busy);
	mouse(PV_EVENT_BUTTON, x, y - 30, 0);
}

/* A press held off the picture drags the view. */
static void
test_drag_blank(void)
{
	int x;
	int y;
	int answered;

	if (!open_picture())
		return;
	window_point(BLANK_X, BLANK_Y, &x, &y);
	hold(x, y);
	answered = await_answer();
	CHECK(answered, "no answer");
	CHECK(app.drag_pixels == NULL, "pixels off the picture");
	mouse(PV_EVENT_MOTION, x, y - 30, 0);
	CHECK(app.dragging == 2 && app.drag_request == PV_DRAG_NONE, "dragging %d request %d", app.dragging, app.drag_request);
	mouse(PV_EVENT_BUTTON, x, y - 30, 0);
}

/* The answer of a press let go is dropped, and so it is when another press is held by then. */
static void
test_drag_released(void)
{
	int x;
	int y;
	int blank_x;
	int blank_y;
	int answered;

	if (!open_picture())
		return;
	window_point(PICTURE_X, PICTURE_Y, &x, &y);
	window_point(BLANK_X, BLANK_Y, &blank_x, &blank_y);
	hold(x, y);
	mouse(PV_EVENT_BUTTON, x, y, 0);
	answered = await_answer();
	CHECK(answered, "no answer");
	CHECK(app.drag_pixels == NULL && app.drag_request == PV_DRAG_NONE, "kept after the release, request %d", app.drag_request);

	/* Another press, whose time has not come, when the answer is taken. */
	hold(x, y);
	mouse(PV_EVENT_BUTTON, x, y, 0);
	mouse(PV_EVENT_BUTTON, blank_x, blank_y, 1);
	answered = await_answer();
	CHECK(answered, "no answer");
	CHECK(app.drag_pixels == NULL && !app.image_asked, "the press before's answer, asked %d", app.image_asked);
	mouse(PV_EVENT_MOTION, blank_x, blank_y - 30, 0);
	CHECK(app.dragging == 2 && app.drag_request == PV_DRAG_NONE, "dragging %d request %d", app.dragging, app.drag_request);
	mouse(PV_EVENT_BUTTON, blank_x, blank_y - 30, 0);
}

/* The same picture is got on a page turned right. */
static void
test_drag_turned(void)
{
	int x;
	int y;
	int done;
	int answered;

	if (!open_picture())
		return;
	pv_app_action(&app, PV_ACTION_ROTATE_RIGHT);
	done = run(1U);
	CHECK(done, "not drawn turned");
	window_point(TURNED_X, TURNED_Y, &x, &y);
	hold(x, y);
	answered = await_answer();
	CHECK(answered, "no answer");
	CHECK(app.drag_pixels != NULL && app.drag_width == PICTURE_SIDE && app.drag_height == PICTURE_SIDE,
	      "pixels %d %dx%d", app.drag_pixels != NULL, app.drag_width, app.drag_height);
	mouse(PV_EVENT_MOTION, x + 20, y, 0);
	CHECK(app.drag_request == PV_DRAG_IMAGE, "request %d", app.drag_request);
	take_drag();
	mouse(PV_EVENT_BUTTON, x + 20, y, 0);
}

/* A page that finds the worker busy with the picture is drawn once it answers. */
static void
test_drag_wanted(void)
{
	int x;
	int y;
	int done;

	if (!open_picture())
		return;
	window_point(PICTURE_X, PICTURE_Y, &x, &y);
	hold(x, y);
	pv_app_zoom_to(&app, 1.5);
	frame(1U);
	CHECK(app.document.wanted && !app.dirty, "wanted %d dirty %d", app.document.wanted, app.dirty);
	mouse(PV_EVENT_BUTTON, x, y, 0);
	done = run(1U);
	CHECK(done, "not drawn after the picture's answer");
}

/* Runs the loop until no search, count or copy waits; returns 1 when so. */
static int
settle_find(void)
{
	int round;

	for (round = 0; round < ROUNDS; round++) {
		(void)loop_round(1U);
		if (!app.find_seeking && !app.copy_waiting && (app.find_key_length == 0 || app.find_counted))
			return 1;
	}
	return 0;
}

/* How many pages of the document have their words. */
static size_t
words_read(void)
{
	size_t index;
	size_t count;

	count = 0;
	for (index = 0; index < app.document.count; index++) {
		if (app.document.pages[index].text_read)
			count++;
	}
	return count;
}

/* A search shows the first place once the words come, then moves both ways round. */
static void
test_seek(void)
{
	unsigned found;
	int done;

	if (!open_named("words.pdf"))
		return;
	found = logged("FIND found");
	pv_find_text(&app, "same");
	CHECK(!app.find_found && app.find_seeking, "found %d seeking %d", app.find_found, app.find_seeking);
	done = settle_find();
	CHECK(done && app.find_found && app.find_page == 1U, "found %d page %lu", app.find_found, (unsigned long)app.find_page);
	CHECK(app.find_total == 2U && logged("total=2") == 1U, "total %lu", (unsigned long)app.find_total);
	pv_find_next(&app, 1);
	CHECK(!app.find_seeking && app.find_page == 4U, "next: page %lu", (unsigned long)app.find_page);
	pv_find_next(&app, 1);
	CHECK(!app.find_seeking && app.find_page == 1U, "round: page %lu", (unsigned long)app.find_page);
	pv_find_next(&app, -1);
	CHECK(!app.find_seeking && app.find_page == 4U, "back: page %lu", (unsigned long)app.find_page);
	CHECK(logged("FIND found") == found + 4U, "found logged %u times", logged("FIND found") - found);
}

/* Another document opened: the count of the one before does not stay, ended or under way. */
static void
test_seek_reopened(void)
{
	unsigned round;
	int pass;
	int error;
	int answered;
	int done;

	for (pass = 0; pass < 2; pass++) {
		/* The count of the first is over, or 200 pages in. */
		if (pass == 0) {
			if (!open_named("words.pdf"))
				return;
			pv_find_text(&app, "same");
			done = settle_find();
			CHECK(done && app.find_total == 2U, "total %lu", (unsigned long)app.find_total);
		} else {
			if (!open_named("many.pdf"))
				return;
			pv_find_text(&app, "same");
			for (round = 0; round < ROUNDS && app.find_count_next < MANY_COUNTED; round++)
				(void)loop_round(1U);
			CHECK(!app.find_counted, "counted %lu", (unsigned long)app.find_count_next);
		}

		/* Three pages, the words on each. */
		error = pv_app_open(&app, document_path("other.pdf"));
		CHECK(error == 0, "open %d", error);
		answered = await_open();
		CHECK(answered && app.has_document && app.document.count == 3U, "not opened");
		done = settle_find();
		CHECK(done, "not settled");
		app.message[0] = '\0';
		pv_app_action(&app, PV_ACTION_FIND_NEXT);
		done = settle_find();
		CHECK(done && app.find_found, "found %d", app.find_found);
		CHECK(strcmp(app.message, "Match 1 of 3") == 0, "pass %d: message %s", pass, app.message);
	}
}

/* Words nowhere in the document are said to be nowhere once, after every page. */
static void
test_seek_none(void)
{
	unsigned none;
	int round;
	int done;

	if (!open_named("words.pdf"))
		return;
	none = logged("FIND none");
	pv_find_text(&app, "zzz");
	CHECK(app.find_seeking && logged("FIND none") == none, "answered before the words");
	for (round = 0; round < ROUNDS && app.find_seeking; round++)
		(void)loop_round(1U);
	CHECK(!app.find_seeking && words_read() == 5U, "seeking %d pages %lu", app.find_seeking, (unsigned long)words_read());
	CHECK(strcmp(app.message, "Not found") == 0, "message %s", app.message);
	done = settle_find();
	CHECK(done && logged("FIND none") == none + 1U, "said %u times", logged("FIND none") - none);
}

/* Words changed while a search is on: the search for the words before says nothing. */
static void
test_seek_changed(void)
{
	unsigned none;
	int done;

	if (!open_named("words.pdf"))
		return;
	none = logged("FIND none");
	pv_find_text(&app, "zzz");
	CHECK(app.find_seeking, "not seeking");
	pv_find_text(&app, "same");
	done = settle_find();
	CHECK(done && app.find_found && app.find_page == 1U, "found %d page %lu", app.find_found, (unsigned long)app.find_page);
	CHECK(logged("FIND none") == none, "the words before said nothing found");
	CHECK(strcmp(app.message, "Not found") != 0, "message %s", app.message);
}

/* Copy of the whole document waits for its words, unless the selection goes first. */
static void
test_copy(void)
{
	int done;

	/* Every page's words come after the request. */
	if (!open_named("words.pdf"))
		return;
	pv_app_action(&app, PV_ACTION_SELECT_ALL);
	pv_app_action(&app, PV_ACTION_COPY);
	CHECK(app.copy_text == NULL && app.copy_waiting, "copied before the words");
	done = settle_find();
	CHECK(done && app.copy_text != NULL, "not copied");
	if (app.copy_text != NULL)
		CHECK(strcmp(app.copy_text, "word0\nword1\nsame\nword2\nword3\nword4\nsame") == 0, "copied %s", app.copy_text);

	/* Let go while it waits: nothing is copied. */
	if (!open_named("words.pdf"))
		return;
	free(app.copy_text);
	app.copy_text = NULL;
	pv_app_action(&app, PV_ACTION_SELECT_ALL);
	pv_app_action(&app, PV_ACTION_COPY);
	press(PV_KEY_ESCAPE);
	CHECK(!app.copy_waiting, "still waiting");
	pv_find_text(&app, "zzz");
	done = settle_find();
	CHECK(done && words_read() == 5U && app.copy_text == NULL, "copied after the selection went");

	/* A drag's copy that finds no words is dropped. */
	if (!open_named("words.pdf"))
		return;
	pv_app_action(&app, PV_ACTION_SELECT_ALL);
	pv_select_copy(&app, 0);
	CHECK(app.copy_text == NULL && !app.copy_waiting, "kept waiting");
	pv_find_text(&app, "zzz");
	done = settle_find();
	CHECK(done && words_read() == 5U && app.copy_text == NULL, "copied later");
}

/* A copy takes every page its bytes allow, whatever the words' count suggests before they come. */
static void
test_copy_big(void)
{
	size_t length;
	int done;

	if (!open_named("big.pdf"))
		return;
	pv_app_action(&app, PV_ACTION_SELECT_ALL);
	pv_app_action(&app, PV_ACTION_COPY);
	done = settle_find();
	CHECK(done && app.copy_text != NULL, "not copied");
	if (app.copy_text == NULL)
		return;
	CHECK(words_read() == BIG_PAGES, "pages read %lu", (unsigned long)words_read());
	length = strlen(app.copy_text);
	CHECK(length > 4U && strcmp(app.copy_text + length - 4U, "zend") == 0, "the last page is not copied (%lu bytes)", (unsigned long)length);
	free(app.copy_text);
	app.copy_text = NULL;
}

/* Writes what a copy holds of a long document's page: its number and its lines; returns the bytes. */
static size_t
long_page(
	int kind,
	unsigned page,
	char *out)
{
	char number[8];
	size_t length;
	unsigned line;
	unsigned column;
	unsigned at;

	/* The number: "p0000", or the same in full width. */
	(void)snprintf(number, sizeof(number), "p%04u", page);
	length = 0;
	for (at = 0; at < 5U; at++) {
		if (kind != LONG_WIDE) {
			out[length++] = number[at];
		} else if (at == 0U) {
			memcpy(out + length, "\xef\xbd\x90", 3);
			length += 3;
		} else {
			out[length++] = (char)0xef;
			out[length++] = (char)0xbc;
			out[length++] = (char)(0x90 + (number[at] - '0'));
		}
	}

	/* The lines of "a", or of U+3042. */
	for (line = 0; line < LONG_LINES; line++) {
		out[length++] = '\n';
		for (column = 0; column < LONG_COLUMNS; column++) {
			if (kind == LONG_WIDE || (kind == LONG_MIXED && line % 2U != 0U)) {
				memcpy(out + length, "\xe3\x81\x82", 3);
				length += 3;
			} else {
				out[length++] = 'a';
			}
		}
	}
	out[length] = '\0';
	return length;
}

/* The bytes of a long page's text before one of its characters, the newlines between them counted. */
static size_t
long_skip(
	const char *text,
	size_t characters)
{
	size_t at;
	size_t count;

	/* Past one character at a time, a line's newline with it. */
	at = 0;
	for (count = 0; count < characters; count++) {
		at++;
		while (((unsigned char)text[at] & 0xc0U) == 0x80U)
			at++;
		if (text[at] == '\n')
			at++;
	}
	return at;
}

/*
 * A copy of a long document takes the pages from the one it starts on (at a
 * character of it), none left out, up to the most a copy takes; only the
 * pages up to the one that does not fit are read (and the few read ahead),
 * and while their words come the ticks stay short and a page gone to is drawn
 * soon.
 */
static void
test_copy_long(
	const char *name,
	int kind,
	size_t start)
{
	static char expected[3U * LONG_CHARACTERS + LONG_LINES + 1U];
	const struct pv_page *page;
	long long started;
	long long asked;
	long long took;
	long long longest;
	long long last;
	long long before;
	size_t bytes;
	size_t length;
	size_t at;
	size_t skip;
	size_t characters;
	char message[64];
	unsigned pages;
	unsigned index;
	int shown;
	int round;

	/* The pages the copy takes: up to the one whose characters, five bytes each, would pass the most. */
	length = 0;
	for (pages = 0; pages < LONG_PAGES; pages++) {
		bytes = long_page(kind, pages, expected);
		characters = LONG_CHARACTERS;
		if (pages == 0U) {
			bytes -= long_skip(expected, start);
			characters -= start;
		}
		if (length + characters * 5U + 2U > COPY_MOST)
			break;
		if (length > 0)
			length++;
		length += bytes;
	}

	if (!open_named(name))
		return;
	started = now_us();
	pv_app_action(&app, PV_ACTION_SELECT_ALL);
	app.select_anchor = start;
	pv_app_action(&app, PV_ACTION_COPY);
	CHECK(app.copy_waiting, "not waiting");

	/* Waits, going to another page on the way. */
	longest = 0;
	last = 0;
	shown = 0;
	asked = 0;
	took = -1;
	for (round = 0; round < ROUNDS && app.copy_waiting; round++) {
		before = now_us();
		tick();
		last = now_us() - before;
		if (app.copy_waiting && last > longest)
			longest = last;
		if (!shown && words_read() >= 100U) {
			shown = 1;
			pv_app_go_to(&app, LONG_SHOWN);
			app.dirty = 1;
			asked = now_us();
		}
		if (app.dirty && shown) {
			pv_document_frame(&app.document);
			(void)pv_document_raster(&app.document, LONG_SHOWN, pv_app_scale(&app, LONG_SHOWN), 0, &page);
			app.dirty = 0;
		} else if (app.dirty) {
			frame(1U);
		} else {
			pv_app_prefetch(&app);
		}
		if (shown && took < 0 && drawn(LONG_SHOWN))
			took = now_us() - asked;
		(void)usleep(1000);
	}
	CHECK(longest <= TICK_US, "a tick of %lld us while waiting", longest);
	CHECK(took >= 0 && took <= PIXELS_US, "pixels after %lld us", took);
	CHECK(app.copy_text != NULL, "not copied");
	if (app.copy_text == NULL)
		return;
	CHECK(words_read() >= pages + 1U && words_read() <= pages + 1U + LONG_AHEAD, "pages read %lu, copied %u",
	      (unsigned long)words_read(), pages);
	CHECK(!app.document.pages[pages + 1U].text_read && !app.document.pages[LONG_PAGES - 1U].text_read,
	      "a page past the one that does not fit was read");

	/* Each page in turn, none left out. */
	at = 0;
	for (index = 0; index < pages; index++) {
		bytes = long_page(kind, index, expected);
		skip = 0;
		if (index > 0U) {
			if (app.copy_text[at] != '\n')
				break;
			at++;
		} else {
			skip = long_skip(expected, start);
			bytes -= skip;
		}
		if (strncmp(app.copy_text + at, expected + skip, bytes) != 0)
			break;
		at += bytes;
	}
	CHECK(index == pages && app.copy_text[at] == '\0', "page %u of %u not there (%lu of %lu bytes)",
	      index, pages, (unsigned long)at, (unsigned long)app.copy_length);
	(void)snprintf(message, sizeof(message), "Copied the first %u pages", pages);
	CHECK(strcmp(app.message, message) == 0, "message %s", app.message);
	printf("%s: copied %u pages (%lu bytes) of %lu read in %lld ms; waiting tick %lld us, last tick %lld us, pixels %lld us\n",
	       name, pages, (unsigned long)app.copy_length, (unsigned long)words_read(), (now_us() - started) / 1000LL, longest, last, took);
	free(app.copy_text);
	app.copy_text = NULL;
}

/* Counting a long document holds no tick, and a page gone to meanwhile is drawn soon. */
static void
test_many(void)
{
	const struct pv_page *page;
	long long started;
	long long asked;
	long long took;
	int round;
	int done;

	if (!open_named("many.pdf"))
		return;
	started = now_us();
	pv_find_text(&app, "same");
	for (round = 0; round < ROUNDS && app.find_count_next < MANY_COUNTED; round++)
		(void)loop_round(1U);
	CHECK(app.find_count_next >= MANY_COUNTED && !app.find_counted, "counted %lu", (unsigned long)app.find_count_next);

	/* Another page, whose frame asks only it. */
	pv_app_go_to(&app, MANY_SHOWN);
	app.dirty = 1;
	asked = now_us();
	for (round = 0; round < ROUNDS; round++) {
		tick();
		if (app.dirty) {
			pv_document_frame(&app.document);
			(void)pv_document_raster(&app.document, MANY_SHOWN, pv_app_scale(&app, MANY_SHOWN), 0, &page);
			app.dirty = 0;
		} else {
			pv_app_prefetch(&app);
		}
		if (drawn(MANY_SHOWN))
			break;
		(void)usleep(1000);
	}
	took = now_us() - asked;
	CHECK(drawn(MANY_SHOWN) && took <= PIXELS_US, "pixels after %lld us", took);
	CHECK(!app.find_counted, "the count was over before the page was gone to");

	/* The rest of the count. */
	done = settle_find();
	CHECK(done && app.find_total == 2U, "total %lu", (unsigned long)app.find_total);
	CHECK(longest_us <= TICK_US, "a tick of %lld us", longest_us);
	printf("counted %u pages in %lld ms, longest tick %lld us, pixels %lld us\n", MANY_PAGES, (now_us() - started) / 1000LL, longest_us, took);
}

/* While a long document is counted, the words and the thumbnails in view come without waiting for the count. */
static void
test_view_first(void)
{
	const struct pv_page *page;
	size_t first;
	size_t last;
	size_t index;
	unsigned words;
	unsigned thumbnails;
	unsigned wanted;
	int round;
	int done;

	if (!open_named("many.pdf"))
		return;
	pv_app_action(&app, PV_ACTION_THUMBNAILS);
	pv_find_text(&app, "same");
	for (round = 0; round < ROUNDS && app.find_count_next < MANY_COUNTED; round++)
		(void)loop_round(1U);
	CHECK(app.find_count_next >= MANY_COUNTED && !app.find_counted, "counted %lu", (unsigned long)app.find_count_next);

	/* Far from the count, with two pages in the frame. */
	pv_app_go_to(&app, MANY_SHOWN);
	app.dirty = 1;
	words = 0U;
	thumbnails = 0U;
	wanted = 1U;
	for (round = 0; round < ROUNDS; round++) {
		tick();
		if (app.dirty) {
			pv_document_frame(&app.document);
			for (index = MANY_SHOWN; index < MANY_SHOWN + 2U; index++)
				(void)pv_document_raster(&app.document, index, pv_app_scale(&app, index), 0, &page);
			app.dirty = 0;
		} else {
			pv_app_prefetch(&app);
		}

		/* The words of the two pages and the thumbnails of the sidebar's view. */
		words = 0U;
		for (index = MANY_SHOWN; index < MANY_SHOWN + 2U; index++) {
			if (app.document.pages[index].text_read)
				words++;
		}
		pv_thumbnail_range(&app, &first, &last);
		thumbnails = 0U;
		wanted = (unsigned)(last - first + 1U);
		for (index = first; index <= last; index++) {
			if (app.document.pages[index].thumbnail != NULL)
				thumbnails++;
		}
		if ((words == 2U && thumbnails == wanted) || app.find_counted)
			break;
		(void)usleep(1000);
	}
	CHECK(first <= MANY_SHOWN && last >= MANY_SHOWN, "the sidebar shows %lu to %lu", (unsigned long)first, (unsigned long)last);
	CHECK(words == 2U && thumbnails == wanted, "words of %u pages, %u of %u thumbnails", words, thumbnails, wanted);
	CHECK(!app.find_counted && app.find_count_next < MANY_SHOWN, "only after the count reached %lu", (unsigned long)app.find_count_next);

	/* The count still ends. */
	done = settle_find();
	CHECK(done && app.find_total == 2U, "total %lu", (unsigned long)app.find_total);
}

/* A page whose words end the helper counts as having none, and the count ends. */
static void
test_text_die(void)
{
	int done;

	if (!open_named("textdie.pdf"))
		return;
	pv_find_text(&app, "a");
	done = settle_find();
	CHECK(done && app.find_counted, "not counted");
	CHECK(app.document.pages[2].text_read && app.document.pages[2].text == NULL && app.document.pages[2].find_count == 0U,
	      "page 2: read %d count %lu", app.document.pages[2].text_read, (unsigned long)app.document.pages[2].find_count);
	CHECK(app.find_total == 2U, "total %lu", (unsigned long)app.find_total);
}

/* A page the helper says nothing of costs only that page, and no tick waits for it. */
static void
test_silent(void)
{
	int done;

	if (!open_named("silent.pdf"))
		return;
	done = run(3U);
	CHECK(done, "not drawn");
	CHECK(longest_us <= TICK_US, "a tick of %lld us", longest_us);
	CHECK(app.document.pages[1].error != 0, "the silent page has no error");
	CHECK(app.document.pages[0].raster != NULL, "page 0 not drawn");
	CHECK(app.document.pages[2].raster != NULL, "page 2 not drawn");
	expect_calm(3U);
}

int
main(
	int argc,
	char **argv)
{
	FILE *log;
	int real;

	if (argc != 4) {
		printf("usage: MODE DOCUMENTS LOG\n");
		return 2;
	}
	documents = argv[2];
	log_path = argv[3];
	log = freopen(log_path, "w", stderr);
	if (log == NULL)
		return 2;
	pv_app_init(&app, NULL, WINDOW_WIDTH, WINDOW_HEIGHT);

	/* The cases of the program this build starts. */
	real = strcmp(argv[1], "real");
	if (real == 0) {
		test_pages();
		test_large();
		test_scale();
		test_turn();
		test_replaced();
		test_password();
		test_missing();
		test_drag_held();
		test_drag_moved();
		test_drag_blank();
		test_drag_released();
		test_drag_turned();
		test_drag_wanted();
		test_seek();
		test_seek_none();
		test_seek_changed();
		test_seek_reopened();
		test_copy();
		test_copy_big();
		test_copy_long("long-ascii.pdf", LONG_ASCII, 0U);
		test_copy_long("long-wide.pdf", LONG_WIDE, 0U);
		test_copy_long("long-mixed.pdf", LONG_MIXED, 0U);
		test_copy_long("long-wide.pdf", LONG_WIDE, LONG_MIDWAY);
		test_many();
		test_view_first();
	} else {
		test_silent();
		test_text_die();
	}

	pv_app_release(&app);
	printf("%u checks, %d failed\n", checks, failures);
	return failures != 0;
}
