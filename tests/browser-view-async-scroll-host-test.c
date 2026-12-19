/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the drawing thread's scroll (libbrowser): in a view of
 * its own threads, the drawing draws the latest committed frame at the
 * scroll and the shift past an end the program placed (browser_view_scroll_to,
 * _set_overscroll) before the view's thread has run them.  A key whose
 * handler spins holds the view's thread up; meanwhile the program places a
 * scroll and the frame is drawn (the placed scroll, asynchronously); once
 * the view's thread has caught up the frame is drawn again (the scroll
 * the page committed).  Both pictures must be the same, pixel by pixel.  A
 * page with a fixed box (which stays with the viewport) must not be moved
 * by the drawing: it is drawn at the committed frame's scroll.
 *
 *   browser-view-async-scroll-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-async-scroll-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * pages and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		600U
#define HEIGHT		400U
#define BANDS		120
#define SPIN_MS		800
#define SHOWN_LIMIT_MS	15000.0
#define DONE_LIMIT_MS	15000.0
#define PIXELS		(WIDTH * HEIGHT)
#define FLAG_UNPINNED	0x100

static unsigned checks;
static unsigned failures;

/* How many times the view told the drawing thread, and the thread that did last. */
static volatile unsigned wake_count;
static pthread_t wake_thread;
static pthread_t main_thread;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static double
now_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

static void
frame_wake(void *context)
{
	(void)context;
	wake_thread = pthread_self();
	__atomic_fetch_add(&wake_count, 1U, __ATOMIC_SEQ_CST);
}

static unsigned
wakes(void)
{
	return __atomic_load_n(&wake_count, __ATOMIC_SEQ_CST);
}

/* Brings the view's state up to date until the condition holds or the time is out. */
static int
wait_for(struct browser_view *view, int (*done)(struct browser_view *view), double limit_ms)
{
	double end;

	end = now_ms() + limit_ms;
	for (;;) {
		browser_view_process(view);
		if (done(view))
			return 1;
		if (now_ms() > end)
			return 0;
		usleep(2000);
	}
}

static int
page_shown(struct browser_view *view)
{
	return browser_view_url(view) != NULL;
}

static int
scroll_done(struct browser_view *view)
{
	return !browser_view_scroll_pending(view);
}

static int
script_idle(struct browser_view *view)
{
	uint32_t task;
	uint32_t milliseconds;

	return browser_view_script_busy(view, &task, &milliseconds) == 0;
}

static int
script_running(struct browser_view *view)
{
	uint32_t task;
	uint32_t milliseconds;

	return browser_view_script_busy(view, &task, &milliseconds) == 1;
}

/* A counter of the view's, or -1. */
static long long
stat_of(struct browser_view *view, const char *name)
{
	struct browser_stats stats;
	unsigned index;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	if (browser_view_stats(view, &stats) != 0)
		return -1;
	for (index = 0; index < stats.count; index++)
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	return -1;
}

static int
write_page(const char *path, int fixed)
{
	FILE *file;
	int band;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><html><head><script>"
	    "document.onkeydown=function(){var t=Date.now();while(Date.now()-t<%d);};"
	    "</script></head><body style=\"margin:0\">", SPIN_MS);
	if (fixed)
		fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:40px;background:#123456\"></div>");
	for (band = 0; band < BANDS; band++)
		fprintf(file, "<div style=\"height:50px;background:#%02x%02x%02x\">row %d</div>",
		    (band * 37 + 40) & 255, (band * 91 + 80) & 255, (band * 53 + 120) & 255, band);
	fprintf(file, "</body></html>\n");
	return fclose(file);
}

static int
make_view(struct browser_view **view, const struct browser_fonts *fonts)
{
	struct browser_view_options options;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = frame_wake;
	options.frame_wake_context = NULL;
	return browser_view_create(&options, view);
}

static int
render(struct browser_view *view, uint32_t *pixels)
{
	return browser_view_render_pixels(view, pixels, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
}

/* Counts the pixels that differ, and where the first is. */
static unsigned
differ(const uint32_t *left, const uint32_t *right, unsigned *first)
{
	unsigned count;
	unsigned index;

	count = 0;
	*first = 0;
	for (index = 0; index < PIXELS; index++) {
		if (left[index] == right[index])
			continue;
		if (count == 0)
			*first = index;
		count++;
	}
	return count;
}

static void
check_same(const uint32_t *left, const uint32_t *right, const char *what)
{
	unsigned first;
	unsigned count;
	char text[256];

	count = differ(left, right, &first);
	if (count != 0) {
		printf("  %s: %u pixels differ, the first at (%u, %u)\n", what, count, first % WIDTH, first / WIDTH);
	}
	snprintf(text, sizeof(text), "%s: the pictures are the same", what);
	check(count == 0, text);
}

/* Waits until the view's thread commits no more frames (a frame is committed shortly after a change). */
static void
quiesce(struct browser_view *view)
{
	long long before;
	long long after;
	double end;

	end = now_ms() + 3000.0;
	for (;;) {
		before = stat_of(view, "commit.count");
		usleep(150000);
		after = stat_of(view, "commit.count");
		if (before == after || now_ms() > end)
			return;
	}
}

/* Places the scroll with no shift and waits until the view's thread has run it and the frame it committed is the latest; draws it. */
static void
settle_at(struct browser_view *view, double y, uint32_t *picture)
{
	(void)browser_view_scroll_to(view, 0.0, y);
	(void)browser_view_set_overscroll(view, 0.0, 0.0);
	(void)wait_for(view, scroll_done, DONE_LIMIT_MS);
	quiesce(view);
	check(render(view, picture) == 0, "settle: the frame is drawn");
}

/* A key whose handler spins holds the view's thread up. */
static int
busy(struct browser_view *view)
{
	int index;

	(void)browser_view_key(view, "a", "KeyA", "a", 1, 0, 0);
	for (index = 0; index < 500; index++) {
		if (script_running(view))
			return 1;
		usleep(2000);
	}
	return 0;
}

/*
 * While the view's thread is held up: places a scroll (NaN: none) and a
 * shift (NaN: none) and draws the frame.  Returns 1 when the thread was
 * still held up after the drawing (the drawing went ahead of it).
 */
static int
shot_async(struct browser_view *view, double y, double over, uint32_t *picture)
{
	int still;

	if (!isnan(y))
		(void)browser_view_scroll_to(view, 0.0, y);
	if (!isnan(over))
		(void)browser_view_set_overscroll(view, 0.0, over);
	check(render(view, picture) == 0, "async: the frame is drawn");
	still = script_running(view);
	return still;
}

/* Lets the view's thread catch up, and draws the frame it commits. */
static void
shot_caught(struct browser_view *view, uint32_t *picture)
{
	(void)browser_view_key(view, "a", "KeyA", "a", 0, 0, 0);
	(void)wait_for(view, scroll_done, DONE_LIMIT_MS);
	(void)wait_for(view, script_idle, DONE_LIMIT_MS);
	quiesce(view);
	check(render(view, picture) == 0, "caught: the frame is drawn");
}

/* The whole case: busy, an async drawing at a placement, caught up; the two pictures are the same. */
static void
case_same(struct browser_view *view, const char *what, double y, double over, uint32_t *async_picture, uint32_t *caught_picture)
{
	char text[256];
	int ahead;
	long long before;
	long long after;

	snprintf(text, sizeof(text), "%s: the view's thread is held up", what);
	check(busy(view), text);
	before = stat_of(view, "scroll.async.count");
	ahead = shot_async(view, y, over, async_picture);
	after = stat_of(view, "scroll.async.count");
	if (!ahead) {
		/* The thread caught up first: once more with a longer spin is not possible here, so the case cannot tell. */
		snprintf(text, sizeof(text), "%s: the drawing went ahead of the view's thread", what);
		check(0, text);
	}
	snprintf(text, sizeof(text), "%s: the drawing was made at the placed scroll", what);
	check(before >= 0 && after > before, text);
	shot_caught(view, caught_picture);
	check_same(async_picture, caught_picture, what);
}

static void
test_plain(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;
	uint32_t *at_1000;
	unsigned first;
	unsigned wakes_before;
	long long before;
	long long after;
	double drawn;
	double limit;
	int ahead;
	int error;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	at_1000 = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL || c == NULL || at_1000 == NULL) {
		check(0, "memory for the pictures");
		return;
	}

	/* 1: before the first committed frame the drawing is not told. */
	wake_count = 0;
	error = make_view(&view, fonts);
	check(error == 0, "view: made");
	if (error != 0)
		return;
	(void)browser_view_set_overscroll(view, 0.0, 5.0);
	usleep(100000);
	check(wakes() == 0, "1: no wake of the drawing before the first frame");
	error = browser_view_load(view, page);
	check(error == 0, "view: loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "view: the page is shown");
	quiesce(view);

	/* 2: the placed scroll is the committed one: the same picture, drawn at the placement. */
	settle_at(view, 1000.0, a);
	memcpy(at_1000, a, PIXELS * sizeof(uint32_t));
	check(busy(view), "2: the view's thread is held up");
	before = stat_of(view, "scroll.async.count");
	ahead = shot_async(view, 1000.0, NAN, b);
	after = stat_of(view, "scroll.async.count");
	check(ahead, "2: the drawing went ahead of the view's thread");
	check(before >= 0 && after > before, "2: the drawing was made at the placed scroll");
	check_same(b, a, "2: the same scroll");

	/* 3: caught up, the picture is still the same. */
	shot_caught(view, c);
	check_same(c, a, "3: caught up");

	/* 4: a new scroll, drawn before the view's thread runs it, is the picture the view's thread then commits. */
	settle_at(view, 1000.0, a);
	check(busy(view), "4: the view's thread is held up");
	before = stat_of(view, "scroll.async.count");
	wakes_before = wakes();
	ahead = shot_async(view, 1333.3, NAN, b);
	after = stat_of(view, "scroll.async.count");
	check(ahead, "4: the drawing went ahead of the view's thread");
	check(before >= 0 && after > before, "4: the drawing was made at the placed scroll");
	check(differ(b, at_1000, &first) != 0, "4: the picture moved from the one before the scroll");
	drawn = browser_view_drawn_scroll_y(view);
	limit = 1.0 / 64.0 + 1e-6;
	check(fabs(drawn - 1333.3) <= limit, "4: the scroll drawn is the one placed");
	/* 5: the program's own thread told the drawing thread, once for the scroll. */
	check(wakes() == wakes_before + 1U, "5: one wake of the drawing for the scroll");
	check(pthread_equal(wake_thread, main_thread), "5: the wake came from the program's thread");
	shot_caught(view, c);
	check_same(b, c, "4: the placed scroll");

	/* 6: with a shift past an end. */
	settle_at(view, 0.0, a);
	case_same(view, "6: scroll and shift", 1333.3, 37.5, b, c);

	/* 7: a shift alone. */
	settle_at(view, 1333.3, a);
	case_same(view, "7: shift only", NAN, -40.0, b, c);

	/* 8: past the bottom, kept inside the document. */
	settle_at(view, 0.0, a);
	case_same(view, "8: past the bottom", 999999.0, NAN, b, c);

	/* 9: past the top. */
	settle_at(view, 500.0, a);
	case_same(view, "9: past the top", -50.0, NAN, b, c);

	/* 10: several placements while held up: the last is the one the view's thread ends at. */
	settle_at(view, 0.0, a);
	check(busy(view), "10: the view's thread is held up");
	(void)browser_view_scroll_to(view, 0.0, 1500.0);
	(void)browser_view_scroll_to(view, 0.0, 1600.0);
	(void)browser_view_set_overscroll(view, 0.0, 0.0);
	(void)browser_view_scroll_to(view, 0.0, 1700.0);
	check(render(view, b) == 0, "10: the frame is drawn");
	shot_caught(view, c);
	check_same(b, c, "10: several placements");
	check(browser_view_scroll_y(view) == 1700.0, "10: the view ends at the last scroll");

	browser_view_destroy(view);
	free(a);
	free(b);
	free(c);
	free(at_1000);
}

static void
test_fixed(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;
	unsigned first;
	long long before;
	long long after;
	long long flags;
	int ahead;
	int error;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL || c == NULL) {
		check(0, "memory for the pictures");
		return;
	}

	/* 11: a page with a fixed box is drawn at the committed frame's scroll. */
	error = make_view(&view, fonts);
	check(error == 0, "fixed: view made");
	if (error != 0)
		return;
	error = browser_view_load(view, page);
	check(error == 0, "fixed: view loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "fixed: the page is shown");
	quiesce(view);
	settle_at(view, 500.0, a);
	check(busy(view), "11: the view's thread is held up");
	before = stat_of(view, "scroll.async.refused.count");
	ahead = shot_async(view, 900.0, NAN, b);
	after = stat_of(view, "scroll.async.refused.count");
	flags = stat_of(view, "scroll.async.flags");
	check(ahead, "11: the drawing went ahead of the view's thread");
	check(before >= 0 && after > before, "11: the drawing was refused the placed scroll");
	check((flags & FLAG_UNPINNED) != 0, "11: the flags say the page has boxes that stay with the viewport");
	check_same(b, a, "11: the frame's own scroll");
	check(stat_of(view, "scroll.async.count") == 0, "11: no drawing was made at a placed scroll");
	shot_caught(view, c);
	check(differ(c, a, &first) != 0, "11: the view's thread then moved to the scroll");
	browser_view_destroy(view);
	free(a);
	free(b);
	free(c);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char plain[1024];
	char fixed[1024];
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-async-scroll-host-test BUILD_DIR\n");
		return 2;
	}
	main_thread = pthread_self();
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(plain, sizeof(plain), "%s/plain.html", argv[1]);
	snprintf(fixed, sizeof(fixed), "%s/fixed.html", argv[1]);
	if (write_page(plain, 0) != 0 || write_page(fixed, 1) != 0) {
		printf("FAIL: the pages were not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	test_plain(&fonts, plain);
	test_fixed(&fonts, fixed);

	printf("browser-view-async-scroll-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
