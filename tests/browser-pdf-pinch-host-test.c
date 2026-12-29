/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the PDF viewer's pinch, double tap and Control with the wheel (the view's public calls, pages served
 * on 127.0.0.1 by the shell script).  The served PDF paints its pages red with a blue square, whose centre falls on
 * the view point 400, 300 at the first zoom (816 x 1056 CSS px at 100 % fitted to 800 px: 0.960784, 96 %).
 *
 *   host-pdf-pinch HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
 *
 * A zoom around a point keeps what was under it there, within 2 px.
 */

#include "base/stats.h"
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

static int failures;
static unsigned long checks;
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
	(void)text;
	(void)length;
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

	snprintf(url, sizeof(url), "%s%s", base, path);
	error = browser_view_load(view, url);
	CHECK(error == 0, "load %s: %d", url, error);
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

static long long
asked(void)
{
	return (long long)wb_stats_get(WB_STAT_PDF_TILES_ASKED_COUNT);
}

/* Runs until no more tiles are asked for half a second. */
static void
settle(struct browser_view *view)
{
	long long before;
	int rounds;

	for (rounds = 0; rounds < 40; rounds++) {
		before = asked();
		run_for(view, 0.5);
		if (asked() == before)
			break;
	}
}

static void
finger(struct browser_view *view, int kind, unsigned contact, double x, double y)
{
	int error;

	error = browser_view_touch(view, kind, contact, (float)x, (float)y, 0);
	CHECK(error == 0, "touch %d %u: %d", kind, contact, error);
}

/* The page's answer for a finger that went down, waited for a while. */
static unsigned
answer(struct browser_view *view, unsigned contact)
{
	unsigned actions;
	double end;

	end = now_s() + 5.0;
	actions = 0xffffU;
	while (now_s() < end) {
		if (browser_view_touch_action(view, contact, &actions))
			return actions;
		run_for(view, 0.02);
	}
	return 0xffffU;
}

/* The middle of the blue pixels; returns 0 with none. */
static int
mark(double *x, double *y)
{
	double sum_x;
	double sum_y;
	unsigned count;
	int left;
	int top;

	sum_x = 0.0;
	sum_y = 0.0;
	count = 0;
	for (top = 0; top < VIEW_HEIGHT; top++) {
		for (left = 0; left < VIEW_WIDTH; left++) {
			if (pixel(left, top) != BLUE)
				continue;
			sum_x += (double)left + 0.5;
			sum_y += (double)top + 0.5;
			count++;
		}
	}
	if (count == 0)
		return 0;
	*x = sum_x / count;
	*y = sum_y / count;
	return 1;
}

static void
expect_mark(struct browser_view *view, const char *what, double want_x, double want_y)
{
	double x;
	double y;
	double end;

	end = now_s() + 20.0;
	x = -1.0;
	y = -1.0;
	for (;;) {
		run_for(view, 0.1);
		if (mark(&x, &y) && fabs(x - want_x) <= 2.0 && fabs(y - want_y) <= 2.0)
			break;
		if (now_s() > end)
			break;
	}
	CHECK(fabs(x - want_x) <= 2.0 && fabs(y - want_y) <= 2.0, "%s: mark %.1f %.1f want %.1f %.1f", what, x, y, want_x, want_y);
}

static void
expect_zoom(struct browser_view *view, const char *what, const char *percent)
{
	char words[16];
	double end;

	snprintf(words, sizeof(words), "\"%s\"", percent);
	end = now_s() + 10.0;
	while (now_s() < end && !painted(view, words))
		run_for(view, 0.1);
	CHECK(painted(view, words), "%s: not %s", what, percent);
}

static void
open_mark(struct browser_view *view)
{
	load(view, "/mark.pdf");
	CHECK(wait_pixel(view, 400, 300, BLUE), "mark: page %06x", pixel(400, 300));
	settle(view);
	expect_zoom(view, "first", "96%");
}

/* Two fingers 100 px apart around the middle spread to 200 px, or the other way. */
static void
spread(struct browser_view *view, double from, double to)
{
	int step;

	finger(view, BROWSER_TOUCH_DOWN, 1, 400.0 - from / 2.0, 300.0);
	finger(view, BROWSER_TOUCH_DOWN, 2, 400.0 + from / 2.0, 300.0);
	run_for(view, 0.03);
	for (step = 1; step <= 5; step++) {
		double half = (from + (to - from) * step / 5.0) / 2.0;

		finger(view, BROWSER_TOUCH_MOVE, 1, 400.0 - half, 300.0);
		finger(view, BROWSER_TOUCH_MOVE, 2, 400.0 + half, 300.0);
		run_for(view, 0.03);
	}
}

static void
lift(struct browser_view *view, double apart, int kind)
{
	finger(view, kind, 1, 400.0 - apart / 2.0, 300.0);
	finger(view, kind, 2, 400.0 + apart / 2.0, 300.0);
}

/* A pinch out and back, the point between the fingers kept, and no tile asked while it moves. */
static void
test_pinch(struct browser_view *view)
{
	long long before;
	long long after;

	printf("pinch\n");
	open_mark(view);
	before = asked();
	spread(view, 100.0, 200.0);
	CHECK(asked() == before, "asked while pinching: %lld", asked() - before);
	expect_zoom(view, "pinched out", "192%");
	lift(view, 200.0, BROWSER_TOUCH_UP);
	expect_mark(view, "pinched out", 400.0, 300.0);
	settle(view);
	after = asked();
	CHECK(after > before, "no tile asked after the pinch");
	run_for(view, 0.5);
	CHECK(asked() == after, "asked again: %lld", asked() - after);

	spread(view, 200.0, 100.0);
	expect_zoom(view, "pinched back", "96%");
	lift(view, 100.0, BROWSER_TOUCH_UP);
	expect_mark(view, "pinched back", 400.0, 300.0);
}

/* A cancel puts the zoom back; a third finger is left, and one finger lifted ends the pinch. */
static void
test_others(struct browser_view *view)
{
	printf("cancel and others\n");
	open_mark(view);
	spread(view, 100.0, 200.0);
	expect_zoom(view, "before cancel", "192%");
	lift(view, 200.0, BROWSER_TOUCH_CANCEL);
	expect_zoom(view, "canceled", "96%");
	expect_mark(view, "canceled", 400.0, 300.0);

	spread(view, 100.0, 100.0);
	finger(view, BROWSER_TOUCH_DOWN, 3, 100.0, 500.0);
	finger(view, BROWSER_TOUCH_MOVE, 3, 700.0, 100.0);
	run_for(view, 0.3);
	expect_zoom(view, "third finger", "96%");
	finger(view, BROWSER_TOUCH_UP, 1, 350.0, 300.0);
	finger(view, BROWSER_TOUCH_MOVE, 2, 700.0, 300.0);
	run_for(view, 0.3);
	expect_zoom(view, "one left", "96%");
	finger(view, BROWSER_TOUCH_UP, 2, 700.0, 300.0);
	finger(view, BROWSER_TOUCH_UP, 3, 700.0, 100.0);
}

/* What the fingers leave to the browser: a PDF's second keeps the page still, one finger and a normal page's two do not. */
static void
test_actions(struct browser_view *view)
{
	unsigned first;
	unsigned second;

	printf("actions\n");
	open_mark(view);
	finger(view, BROWSER_TOUCH_DOWN, 11, 400.0, 300.0);
	first = answer(view, 11);
	CHECK((first & (BROWSER_TOUCH_PAN_UP | BROWSER_TOUCH_PAN_DOWN | BROWSER_TOUCH_PAN_LEFT | BROWSER_TOUCH_PAN_RIGHT)) == 0x0fU,
	    "one finger scrolls: %02x", first);
	finger(view, BROWSER_TOUCH_DOWN, 12, 420.0, 340.0);
	second = answer(view, 12);
	CHECK((second & 0x1fU) == 0U, "the second is kept: %02x", second);
	finger(view, BROWSER_TOUCH_CANCEL, 11, 400.0, 300.0);
	finger(view, BROWSER_TOUCH_CANCEL, 12, 420.0, 340.0);
	CHECK(browser_view_touch_actions_used(view), "a PDF page asks its touch-action");

	load(view, "/normal");
	run_for(view, 1.0);
	finger(view, BROWSER_TOUCH_DOWN, 13, 300.0, 300.0);
	finger(view, BROWSER_TOUCH_DOWN, 14, 500.0, 300.0);
	first = answer(view, 13);
	second = answer(view, 14);
	CHECK(first == BROWSER_TOUCH_AUTO && second == BROWSER_TOUCH_AUTO, "normal page: %02x %02x", first, second);
	finger(view, BROWSER_TOUCH_MOVE, 14, 700.0, 300.0);
	finger(view, BROWSER_TOUCH_UP, 13, 300.0, 300.0);
	finger(view, BROWSER_TOUCH_UP, 14, 700.0, 300.0);
}

static void
tap(struct browser_view *view, unsigned contact, double x, double y)
{
	finger(view, BROWSER_TOUCH_DOWN, contact, x, y);
	finger(view, BROWSER_TOUCH_UP, contact, x, y);
}

/* Two taps go to 200 % at the point and back to the width; one tap, or taps on the bar, do nothing. */
static void
test_taps(struct browser_view *view)
{
	printf("taps\n");
	open_mark(view);
	tap(view, 21, 400.0, 300.0);
	run_for(view, 0.6);
	expect_zoom(view, "one tap", "96%");
	tap(view, 22, 400.0, 300.0);
	run_for(view, 0.05);
	tap(view, 23, 400.0, 300.0);
	expect_zoom(view, "double tap", "200%");
	expect_mark(view, "double tap", 400.0, 300.0);
	run_for(view, 0.6);
	tap(view, 24, 400.0, 300.0);
	run_for(view, 0.05);
	tap(view, 25, 400.0, 300.0);
	expect_zoom(view, "double tap back", "96%");
	expect_mark(view, "double tap back", 400.0, 300.0);
	run_for(view, 0.6);
	tap(view, 26, 30.0, 22.0);
	run_for(view, 0.05);
	tap(view, 27, 30.0, 22.0);
	run_for(view, 0.6);
	expect_zoom(view, "on the bar", "96%");
}

/* Control with the wheel zooms around the pointer and scrolls nothing; the wheel alone scrolls; a frame's zooms its own. */
static void
test_wheel(struct browser_view *view)
{
	long long before;

	printf("wheel\n");
	open_mark(view);
	before = asked();
	(void)browser_view_wheel(view, 400.0f, 300.0f, 0.0f, -100.0f, BROWSER_MOD_CTRL);
	run_for(view, 0.02);
	(void)browser_view_wheel(view, 400.0f, 300.0f, 0.0f, -100.0f, BROWSER_MOD_CTRL);
	run_for(view, 0.02);
	CHECK(asked() == before, "asked while the wheel turns: %lld", asked() - before);
	expect_zoom(view, "two notches", "150%");
	expect_mark(view, "two notches", 400.0, 300.0);
	(void)browser_view_wheel(view, 400.0f, 300.0f, 0.0f, 100.0f, BROWSER_MOD_CTRL);
	expect_zoom(view, "a notch back", "120%");
	expect_mark(view, "a notch back", 400.0, 300.0);
	settle(view);
	{
		double scroll;

		scroll = browser_view_scroll_y(view);
		(void)browser_view_wheel(view, 400.0f, 300.0f, 0.0f, 100.0f, 0);
		run_for(view, 0.3);
		CHECK(browser_view_scroll_y(view) > scroll + 50.0, "the wheel scrolls: %.2f from %.2f", browser_view_scroll_y(view), scroll);
		expect_zoom(view, "no zoom without control", "120%");
	}

	load(view, "/framed");
	CHECK(wait_pixel(view, 195, 150, RED), "frame: %06x", pixel(195, 150));
	CHECK(pixel(3, 150) == GROUND, "frame ground: %06x", pixel(3, 150));
	(void)browser_view_wheel(view, 195.0f, 150.0f, 0.0f, -100.0f, BROWSER_MOD_CTRL);
	CHECK(wait_pixel(view, 3, 150, RED), "frame zoomed: %06x", pixel(3, 150));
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
	test_pinch(view);
	test_others(view);
	test_actions(view);
	test_taps(view);
	test_wheel(view);
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}
