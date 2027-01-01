/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the PDF viewer's bar, zoom and keys (the view's public calls, pages served on 127.0.0.1 by the shell
 * script).  The served PDF paints its pages red.
 *
 *   host-pdf-toolbar HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
 *
 * The expected places: letter pages (612 x 792 points, 816 x 1056 CSS px at 100 %) in a view 800 x 600 at scale 1.
 * The first zoom fits the width, (800 - 2 * 8) / 816 = 0.960784; the document is 52 above the box, the pages with 8
 * between them, each page's height and top on whole pixels, and 8 below.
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
#define GROUND		0x525659U
#define RED		0xff0000U
#define BLUE		0x0000ffU
#define HEIGHT_FIT	3120.0
#define PAGE2_TOP	1022.588
#define PAGE2_HEIGHT	1014.588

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
tab(struct browser_view *view, int count)
{
	int index;

	for (index = 0; index < count; index++)
		key(view, "Tab", NULL, 0);
}

/* Types text over what the focused field holds, then Enter. */
static void
enter_page(struct browser_view *view, const char *text)
{
	char character[2];
	size_t index;

	key(view, "a", NULL, BROWSER_MOD_CTRL);
	key(view, "Backspace", NULL, 0);
	for (index = 0; text[index] != '\0'; index++) {
		character[0] = text[index];
		character[1] = '\0';
		key(view, character, character, 0);
	}
	key(view, "Enter", NULL, 0);
}

static int
painted(struct browser_view *view, const char *words)
{
	char *dump;
	size_t length;
	int found;

	dump = NULL;
	if (browser_view_dump(view, BROWSER_DUMP_PAINT, &dump, &length) != 0 || dump == NULL)
		return 0;
	found = strstr(dump, words) != NULL;
	browser_free(dump);
	return found;
}

static void
open_pdf(struct browser_view *view, const char *path, double height)
{
	load(view, path);
	expect_height(view, path, height);
	CHECK(wait_pixel(view, 400, 300, RED), "%s: page %06x", path, pixel(400, 300));
}

/* The bar by the keyboard: the number's field, out, in, fit, then the pages. */
static void
test_bar(struct browser_view *view)
{
	printf("bar\n");
	open_pdf(view, "/a.pdf", HEIGHT_FIT);
	CHECK(painted(view, "\"width\""), "fit label");
	tab(view, 1);
	enter_page(view, "3");
	expect_scroll(view, "page 3", 2045.2);
	enter_page(view, "1");
	expect_scroll(view, "page 1", 0.0);
	enter_page(view, "99");
	expect_scroll(view, "past the last", 2045.2);
	CHECK(painted(view, "\"3\""), "the number held to the last");
	enter_page(view, "0");
	expect_scroll(view, "page 0", 0.0);
	enter_page(view, "x");
	expect_scroll(view, "not a number", 0.0);
	CHECK(painted(view, "\"1\""), "the number restored");

	/* Out, in, the fit button's two turns. */
	tab(view, 2);
	key(view, "Enter", NULL, 0);
	expect_height(view, "zoom in", 3244.0);
	CHECK(painted(view, "100%"), "percent");
	key(view, "Tab", NULL, BROWSER_MOD_SHIFT);
	key(view, "Enter", NULL, 0);
	expect_height(view, "zoom out", 2928.0);
	tab(view, 2);
	key(view, "Enter", NULL, 0);
	expect_height(view, "fit width", HEIGHT_FIT);
	CHECK(painted(view, "\"page\""), "fit page label");
	key(view, "Enter", NULL, 0);
	expect_height(view, "fit page", 1696.0);
	CHECK(painted(view, "\"width\""), "fit width label");
	key(view, "Enter", NULL, 0);
	expect_height(view, "fit width again", HEIGHT_FIT);
}

/* The zoom keys, the place kept across them and a resize, the number with the scroll, and the arrows across. */
static void
test_keys(struct browser_view *view)
{
	double want;
	double fraction;
	int index;

	printf("keys\n");
	open_pdf(view, "/a.pdf", HEIGHT_FIT);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "ctrl +", 3244.0);
	key(view, "=", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "ctrl =", 3561.0);
	key(view, "-", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "ctrl -", 3244.0);
	key(view, "0", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "ctrl 0", HEIGHT_FIT);

	(void)browser_view_scroll_to(view, 0.0, 1500.0);
	expect_scroll(view, "scrolled", 1500.0);
	CHECK(painted(view, "\"2\""), "page 2 told");
	/* The point just below the bar, which is the box's 1500, is kept there. */
	fraction = (1500.0 - PAGE2_TOP) / PAGE2_HEIGHT;
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	want = 1064.0 + fraction * 1056.0;
	expect_scroll(view, "zoom keeps the place", want);
	(void)browser_view_resize(view, 600, 600);
	run_for(view, 0.3);
	expect_scroll(view, "a chosen zoom stands at another width", want);
	key(view, "0", NULL, BROWSER_MOD_CTRL);
	want = 763.765 + fraction * 755.765;
	expect_scroll(view, "fit keeps the place", want);
	(void)browser_view_resize(view, 800, 600);
	expect_scroll(view, "a resize keeps the place", 1500.0);

	/*
	 * Wider than the window (125 %, 1020 px): the arrows go across.  The page has a blue band 40 px wide at
	 * that zoom down its left side; the bar stays where it is.
	 */
	open_pdf(view, "/band.pdf", HEIGHT_FIT);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	expect_height(view, "125 %", 4036.0);
	CHECK(wait_pixel(view, 3, 300, RED), "the middle kept: %06x", pixel(3, 300));
	for (index = 0; index < 6; index++)
		key(view, "ArrowLeft", NULL, 0);
	CHECK(wait_pixel(view, 3, 300, BLUE), "at the left: %06x", pixel(3, 300));
	key(view, "ArrowRight", NULL, 0);
	CHECK(wait_pixel(view, 3, 300, RED), "right: %06x", pixel(3, 300));
	key(view, "ArrowLeft", NULL, 0);
	CHECK(wait_pixel(view, 3, 300, BLUE), "left: %06x", pixel(3, 300));
}

/* A small window leaves the bar out; the end of a document is drawn to its last row at two device pixels a pixel. */
static void
test_small_and_end(struct browser_view *view)
{
	uint32_t *big;
	unsigned x;
	unsigned y;
	double end;

	printf("small\n");
	(void)browser_view_resize(view, 200, 400);
	load(view, "/a.pdf");
	expect_height(view, "200 px wide", 824.0);
	(void)browser_view_resize(view, VIEW_WIDTH, VIEW_HEIGHT);
	expect_height(view, "wide again", HEIGHT_FIT);

	printf("end\n");
	(void)browser_view_resize_scaled(view, 1600, 1200, 2.0);
	load(view, "/a4.pdf");
	big = calloc(1600U * 1200U, sizeof(*big));
	run_for(view, 1.0);
	(void)browser_view_scroll_to(view, 0.0, 1e7);
	x = 800;
	y = 1200 - 17;
	end = now_s() + 20.0;
	while (now_s() < end) {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, big, 1600, 1200, 1600 * 4);
		if ((big[y * 1600 + x] & 0xffffffU) == RED)
			break;
		pause_ms(10);
	}
	CHECK((big[y * 1600 + x] & 0xffffffU) == RED, "last row of the page: %06x", big[y * 1600 + x]);
	CHECK((big[(y + 1) * 1600 + x] & 0xffffffU) == GROUND, "ground below: %06x", big[(y + 1) * 1600 + x]);
	free(big);
	(void)browser_view_resize_scaled(view, VIEW_WIDTH, VIEW_HEIGHT, 1.0);
}

/* Zooming at a page far down stops where the page would leave the height the pages have. */
static void
test_long(struct browser_view *view)
{
	double at;
	int index;

	printf("long\n");
	load(view, "/long.pdf");
	CHECK(wait_pixel(view, 400, 300, RED), "long: page %06x", pixel(400, 300));
	run_for(view, 3.0);
	tab(view, 1);
	enter_page(view, "15000");
	run_for(view, 1.0);
	for (index = 0; index < 12; index++)
		key(view, "+", NULL, BROWSER_MOD_CTRL);
	run_for(view, 2.0);
	at = browser_view_scroll_y(view);
	/* 200 %: the top of page 15000 is 14999 * (2112 + 8). */
	CHECK(fabs(at - 14999.0 * 2120.0) < 2.0, "at 200 %%: %.2f", at);
	CHECK(painted(view, "200%"), "stopped at 200 %%");
	CHECK(wait_pixel(view, 400, 300, RED), "page 15000 at 200 %%: %06x", pixel(400, 300));
}

/* A page's keys are its own; a frame's viewer takes them only with the focus. */
static void
test_elsewhere(struct browser_view *view)
{
	printf("elsewhere\n");
	load(view, "/normal");
	CHECK(wait_logged(view, "ready"), "ready: %s", console);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	CHECK(wait_logged(view, "key +"), "keydown: %s", console);
	load(view, "/framed");
	CHECK(wait_pixel(view, 195, 150, RED), "frame: %06x", pixel(195, 150));
	CHECK(pixel(3, 150) == GROUND, "frame ground: %06x", pixel(3, 150));
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	run_for(view, 1.0);
	CHECK(pixel(3, 150) == GROUND, "no focus: %06x", pixel(3, 150));
	(void)browser_view_pointer_button(view, 195.0f, 150.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, 195.0f, 150.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.3);
	key(view, "+", NULL, BROWSER_MOD_CTRL);
	CHECK(wait_pixel(view, 3, 150, RED), "focused: %06x", pixel(3, 150));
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
	test_bar(view);
	test_keys(view);
	test_small_and_end(view);
	test_elsewhere(view);
	test_long(view);
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}
