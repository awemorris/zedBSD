/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the links of the PDF viewer (the view's public calls, pages served on 127.0.0.1 by the shell
 * script).  Page 1 of the served PDF is red and has five links, one a row from the top: to 400 points up page 3
 * (blue above there, magenta below), to page 5 (yellow) as a whole, to an http URL, to an ftp URL and to a
 * JavaScript action.
 *
 *   host-pdf-links HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
 *
 * The expected places: letter pages (612 x 792 points) in a view 800 x 600 at scale 1.  The first zoom fits the
 * width, (800 - 2 * 8) / 816, so a point is 1.281046 CSS px; the box starts 8 across and 52 down, the pages are
 * 1014.588 tall with 8 between them, and the document 5165 tall.  Row n of the links is 40 points tall from
 * 40 + 60 n points down page 1, and from 100 to 300 points across it.
 */

#include "browser/browser.h"
#include "pdf/pdf-client.h"
#include "shell/shell.h"
#include "userland/desktop/portable.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600
#define RED		0xff0000U
#define MAGENTA		0xff00ffU
#define YELLOW		0xffff00U
#define HEIGHT_FIT	5165.0
#define AT_PAGE3	2547.35
#define AT_PAGE5	4090.35

/* The middles of the rows at the first zoom, and a place across them. */
#define ACROSS		264.0f
#define ROW0		129.0f
#define ROW1		206.0f
#define ROW2		283.0f
#define ROW3		359.0f
#define ROW4		436.0f

static int failures;
static unsigned long checks;
static char console[65536];
static size_t console_length;
static const char *stack_base;
static char base[64];
static int threads;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];
static atomic_int woken;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void
pause_ms(long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

static double
now_s(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

static void
on_console(void *context, struct browser_view *view, int level, const char *text, size_t length)
{
	(void)context;
	(void)view;
	(void)level;
	if (console_length + length + 2 >= sizeof(console))
		return;
	memcpy(console + console_length, text, length);
	console_length += length;
	console[console_length++] = '\n';
	console[console_length] = '\0';
}

static void
on_wake(void *context)
{
	(void)context;
	atomic_fetch_add(&woken, 1);
}

static struct browser_view *
view_new(void)
{
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	static struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = on_console;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threads ? BROWSER_THREADING_OWN : BROWSER_THREADING_CALLER;
	options.wake = on_wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("view %d\n", error);
		exit(2);
	}
	return view;
}

/* Runs the view for a time, drawing it so that the viewers come up to the screen. */
static void
run_for(struct browser_view *view, double seconds)
{
	double end;

	end = now_s() + seconds;
	do {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4);
		pause_ms(10);
	} while (now_s() < end);
}

static unsigned
pixel(int x, int y)
{
	return pixels[y * VIEW_WIDTH + x] & 0xffffffU;
}

/* Loads a page and runs until a pixel takes a colour (at most 20 s). */
static int
wait_pixel(struct browser_view *view, int x, int y, unsigned color)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		run_for(view, 0.05);
		if (pixel(x, y) == color)
			return 1;
	}
	return 0;
}

static void
load(struct browser_view *view, const char *path)
{
	char url[256];
	int error;

	console_length = 0;
	console[0] = '\0';
	snprintf(url, sizeof(url), "%s%s", base, path);
	error = browser_view_load(view, url);
	CHECK(error == 0, "load %s: %d", url, error);
}

static int
logged(const char *line)
{
	const char *at;
	size_t length;

	length = strlen(line);
	for (at = console; (at = strstr(at, line)) != NULL; at++) {
		if ((at == console || at[-1] == '\n') && (at[length] == '\n' || at[length] == '\0'))
			return 1;
	}
	return 0;
}

static int
wait_logged(struct browser_view *view, const char *line)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		if (logged(line))
			return 1;
		run_for(view, 0.05);
	}
	return 0;
}

/* Runs the view until the document's height is want, or for 20 s. */
static int
wait_height(struct browser_view *view, double want)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		run_for(view, 0.05);
		if (fabs(browser_view_document_height(view) - want) < 1.5)
			return 1;
	}
	return 0;
}

static void
expect_height(struct browser_view *view, const char *what, double want)
{
	CHECK(wait_height(view, want), "%s: height %.2f want %.2f", what, browser_view_document_height(view), want);
}

static void
expect_scroll(struct browser_view *view, const char *what, double want)
{
	run_for(view, 0.3);
	CHECK(fabs(browser_view_scroll_y(view) - want) < 1.5, "%s: scroll %.2f want %.2f", what, browser_view_scroll_y(view), want);
}

static void
key(struct browser_view *view, const char *name, const char *text, uint32_t modifiers)
{
	(void)browser_view_key(view, name, name, text, 1, 0, modifiers);
	(void)browser_view_key(view, name, name, NULL, 0, 0, modifiers);
	run_for(view, 0.1);
}

static void
pointer(struct browser_view *view, float x, float y, int pressed)
{
	int error;

	error = browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, pressed, 0);
	CHECK(error == 0, "button %d: %d", pressed, error);
}

static void
click(struct browser_view *view, float x, float y)
{
	int error;

	error = browser_view_pointer_move(view, x, y, 0);
	CHECK(error == 0, "move: %d", error);
	pointer(view, x, y, 1);
	pointer(view, x, y, 0);
	run_for(view, 0.5);
}

/* A press, a move down, and the release there. */
static void
drag(struct browser_view *view, float x, float y, float down)
{
	(void)browser_view_pointer_move(view, x, y, 0);
	pointer(view, x, y, 1);
	(void)browser_view_pointer_move(view, x, y + down, 0);
	pointer(view, x, y + down, 0);
	run_for(view, 0.5);
}

static void
top_again(struct browser_view *view)
{
	(void)browser_view_scroll_to(view, 0.0, 0.0);
	expect_scroll(view, "back to the top", 0.0);
}

static int
at_location(struct browser_view *view, const char *path)
{
	char url[256];

	snprintf(url, sizeof(url), "%s%s", base, path);
	return strcmp(browser_view_url(view), url) == 0;
}

/* Waits until the links of the pages shown have been read. */
static void
open_links(struct browser_view *view)
{
	load(view, "/links.pdf");
	expect_height(view, "links.pdf", HEIGHT_FIT);
	CHECK(wait_pixel(view, 400, 300, RED), "page %06x", pixel(400, 300));
	run_for(view, 1.0);
}

/* Clicks in the page's own viewer: into the document, beside a link, a press moved away, and the schemes not followed. */
static void
test_top(struct browser_view *view)
{
	printf("top\n");
	open_links(view);
	click(view, 700.0f, ROW0);
	expect_scroll(view, "beside a link", 0.0);
	click(view, ACROSS, ROW0);
	expect_scroll(view, "to the middle of page 3", AT_PAGE3);
	CHECK(wait_pixel(view, 400, 60, MAGENTA), "page 3 below 400: %06x", pixel(400, 60));
	top_again(view);
	click(view, ACROSS, ROW1);
	expect_scroll(view, "to page 5", AT_PAGE5);
	top_again(view);
	drag(view, ACROSS, ROW0, 20.0f);
	expect_scroll(view, "moved 20 px: no link", 0.0);
	drag(view, ACROSS, ROW0, 3.0f);
	expect_scroll(view, "moved 3 px: the link", AT_PAGE3);
	top_again(view);
	click(view, ACROSS, ROW3);
	click(view, ACROSS, ROW4);
	run_for(view, 1.0);
	expect_scroll(view, "other schemes", 0.0);
	CHECK(at_location(view, "/links.pdf"), "still %s", browser_view_url(view));
}

/* A finger's tap follows a link as a click does. */
static void
test_finger(struct browser_view *view)
{
	int error;

	printf("finger\n");
	top_again(view);
	run_for(view, 0.5);
	(void)browser_view_touch(view, BROWSER_TOUCH_DOWN, 7, ACROSS, ROW0, 0);
	(void)browser_view_touch(view, BROWSER_TOUCH_UP, 7, ACROSS, ROW0, 0);
	error = browser_view_touch_tap(view, 7, ACROSS, ROW0, BROWSER_BUTTON_PRIMARY, 0);
	CHECK(error == 0, "tap: %d", error);
	expect_scroll(view, "tapped to page 3", AT_PAGE3);
}

/* At 125 % the pages are wider than the window: the links move with the zoom and with the pages across. */
static void
test_zoomed(struct browser_view *view)
{
	int index;

	printf("zoomed\n");
	top_again(view);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "125 %", 6692.0);
	run_for(view, 1.0);
	for (index = 0; index < 6; index++)
		key(view, "ArrowRight", NULL, 0);
	/* 125 %: 5/3 px a point, moved 220 across; row 0's middle is at 100 + 52 down. */
	click(view, 113.0f, 152.0f);
	expect_scroll(view, "zoomed to page 3", 2656.0 + 392.0 * 5.0 / 3.0);
	top_again(view);
	for (index = 0; index < 6; index++)
		key(view, "ArrowLeft", NULL, 0);
	click(view, 333.0f, 252.0f);
	expect_scroll(view, "zoomed to page 5", 4.0 * 1328.0);
	top_again(view);
	key(view, "0", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "fit again", HEIGHT_FIT);
}

/* An http link leaves for its page, without a referrer, and back returns to the PDF. */
static void
test_url(struct browser_view *view)
{
	printf("url\n");
	open_links(view);
	click(view, ACROSS, ROW2);
	CHECK(wait_logged(view, "target sent none"), "the target: %s", console);
	CHECK(at_location(view, "/target"), "at %s", browser_view_url(view));
	CHECK(browser_view_go(view, -1) == 0, "back");
	expect_height(view, "back to the PDF", HEIGHT_FIT);
	CHECK(at_location(view, "/links.pdf"), "back at %s", browser_view_url(view));
}

/* A frame's viewer moves in the frame, and an http link moves the frame only. */
static void
test_frame(struct browser_view *view)
{
	printf("frame\n");
	/* 700 x 500: (700 - 16) / 816 is 1.11765 px a point, the box 8 across and 52 down. */
	load(view, "/framed");
	CHECK(wait_pixel(view, 350, 300, RED), "frame: %06x", pixel(350, 300));
	run_for(view, 1.0);
	click(view, 231.0f, 186.0f);
	CHECK(wait_pixel(view, 350, 60, YELLOW), "frame at page 5: %06x", pixel(350, 60));
	load(view, "/framed");
	CHECK(wait_pixel(view, 350, 300, RED), "frame: %06x", pixel(350, 300));
	run_for(view, 1.0);
	click(view, 231.0f, 119.0f);
	CHECK(wait_pixel(view, 350, 60, MAGENTA), "frame at page 3: %06x", pixel(350, 60));
	load(view, "/framed");
	CHECK(wait_pixel(view, 350, 300, RED), "frame: %06x", pixel(350, 300));
	run_for(view, 1.0);
	click(view, 231.0f, 253.0f);
	CHECK(wait_logged(view, "target sent none"), "frame's target: %s", console);
	CHECK(at_location(view, "/framed"), "the page stays: %s", browser_view_url(view));
}

int
main(int argc, char **argv)
{
	const char *stack = (const char *)PORTABLE_FRAME_ADDRESS();
	struct browser_view *view;
	struct wb_pdf_limits limits;
	static char helper[1024];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 4)
		return 2;
	stack_base = stack;
	snprintf(helper, sizeof(helper), "%s", argv[1]);
	snprintf(base, sizeof(base), "http://127.0.0.1:%s", argv[2]);
	threads = strcmp(argv[3], "threads") == 0;
	if (browser_threads_set(shell_threads()) != 0)
		return 2;
	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	wb_pdf_client_set_limits(&limits);

	view = view_new();
	test_top(view);
	test_finger(view);
	test_zoomed(view);
	test_url(view);
	test_frame(view);
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}
