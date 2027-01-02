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
 * page with a fixed box is moved by the drawing as the view's thread moves
 * it: both pictures are the same.  Pages with fixed and sticky boxes in the
 * shapes the drawing handles (and the ones it refuses) are checked the same
 * way, and so are a page that shows a view transition and, when a GPU is
 * given (lavapipe), the drawing on it.  Pages with a scroller the person
 * moved are checked for what the drawing says of moving its content.
 *
 *   browser-view-async-scroll-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-async-scroll-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * pages and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include <vulkan/vulkan.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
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

/* How many pixels of a color a picture has (the color 0xRRGGBB, the alpha ignored). */
static unsigned
count_color(const uint32_t *picture, uint32_t rgb)
{
	unsigned count;
	unsigned index;

	count = 0;
	for (index = 0; index < PIXELS; index++)
		if ((picture[index] & 0xFFFFFFU) == rgb)
			count++;
	return count;
}

/* The color of the band of a number. */
static uint32_t
band_color(int band)
{
	uint32_t red;
	uint32_t green;
	uint32_t blue;

	red = (uint32_t)(band * 37 + 40) & 255U;
	green = (uint32_t)(band * 91 + 80) & 255U;
	blue = (uint32_t)(band * 53 + 120) & 255U;
	return (red << 16) | (green << 8) | blue;
}

/* Starts a page: its keydown handler holds the view's thread up for a key (a: SPIN_MS, b: twice that); more is what the page adds to its head and its script.  The thumb of the page's place, which is over the picture for a second only, is left out (scrollbar-width). */
static void
page_head(FILE *file, const char *more_script, const char *more_head)
{
	fprintf(file, "<!DOCTYPE html><html style=\"scrollbar-width:none\"><head><script>"
	    "document.onkeydown=function(e){%s"
	    "var n=e.key=='a'?%d:(e.key=='b'?%d:0);if(!n)return;var t=Date.now();while(Date.now()-t<n);};"
	    "</script>%s</head><body style=\"margin:0\">", more_script, SPIN_MS, 2 * SPIN_MS, more_head);
}

/* Ends a page. */
static void
page_tail(FILE *file)
{
	fprintf(file, "</body></html>\n");
}

/* Writes bands of 50 pixels, numbered from *next, which moves on. */
static void
bands(FILE *file, int *next, int count)
{
	int index;
	uint32_t color;

	for (index = 0; index < count; index++) {
		color = band_color(*next);
		fprintf(file, "<div style=\"height:50px;background:#%06x\">row %d</div>", (unsigned)color, *next);
		(*next)++;
	}
}

static int
write_page(const char *path, int fixed)
{
	FILE *file;
	int next;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	next = 0;
	page_head(file, "", "");
	if (fixed)
		fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:40px;background:#123456\"></div>");
	bands(file, &next, BANDS);
	page_tail(file);
	return fclose(file);
}

/* How the views made next fetch their pages (a page with an iframe needs a loader: the frame's own thread reads through it). */
static int view_fetch = BROWSER_FETCH_AT_ONCE;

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
	options.fetch = view_fetch;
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
	char text[512];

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

/* The key held down now, which shot_caught lets go of. */
static const char *held_key = "a";
static const char *held_code = "KeyA";

/* A key whose handler spins holds the view's thread up (a: SPIN_MS, b: twice that). */
static int
busy_key(struct browser_view *view, const char *key, const char *code)
{
	int index;

	held_key = key;
	held_code = code;
	(void)browser_view_key(view, key, code, key, 1, 0, 0);
	for (index = 0; index < 500; index++) {
		if (script_running(view))
			return 1;
		usleep(2000);
	}
	return 0;
}

static int
busy(struct browser_view *view)
{
	return busy_key(view, "a", "KeyA");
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
	(void)browser_view_key(view, held_key, held_code, held_key, 0, 0, 0);
	(void)wait_for(view, scroll_done, DONE_LIMIT_MS);
	(void)wait_for(view, script_idle, DONE_LIMIT_MS);
	quiesce(view);
	check(render(view, picture) == 0, "caught: the frame is drawn");
}

/* The whole case: busy, an async drawing at a placement, caught up; the two pictures are the same. */
static void
case_same(struct browser_view *view, const char *what, double y, double over, uint32_t *async_picture, uint32_t *caught_picture)
{
	char text[512];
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

/* Waits for a time, bringing the view's state up to date. */
static void
pass_time(struct browser_view *view, double milliseconds)
{
	double end;

	end = now_ms() + milliseconds;
	while (now_ms() < end) {
		browser_view_process(view);
		usleep(5000);
	}
}

/* Waits for a time, drawing the frame every few milliseconds (a presenting window: the page's animation frames run after a present). */
static void
pass_time_drawing(struct browser_view *view, double milliseconds, uint32_t *picture)
{
	double end;

	end = now_ms() + milliseconds;
	while (now_ms() < end) {
		browser_view_process(view);
		(void)render(view, picture);
		browser_view_presented(view, 0);
		usleep(16000);
	}
}

/* The pages of the table below: each writes the part of its body that makes its shape (the head is the common one). */
typedef void (*page_writer)(FILE *file);

static void
page_fixed_header(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:60px;background:#ff00ff\"></div>");
	bands(file, &next, BANDS);
}

static void
page_sticky_top(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 6);
	fprintf(file, "<div style=\"height:1200px\"><div style=\"position:sticky;top:10px;height:80px;background:#00ff00\"></div>");
	bands(file, &next, 22);
	fprintf(file, "</div>");
	bands(file, &next, 90);
}

static void
page_sticky_bottom(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 30);
	fprintf(file, "<div style=\"height:600px\"><div style=\"height:500px\"></div>"
	    "<div style=\"position:sticky;bottom:0;height:80px;background:#0000ff\"></div><div style=\"height:20px\"></div></div>");
	bands(file, &next, 78);
}

static void
page_sticky_both(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 6);
	fprintf(file, "<div style=\"height:2000px\"><div style=\"height:900px\"></div>"
	    "<div style=\"position:sticky;top:20px;bottom:20px;height:80px;background:#ffff00\"></div><div style=\"height:1020px\"></div></div>");
	bands(file, &next, 74);
}

static void
page_sticky_clip(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 12);
	fprintf(file, "<div style=\"overflow-x:hidden;height:1000px\"><div style=\"height:400px\"></div>"
	    "<div style=\"position:sticky;top:0;height:80px;background:#00ffff\"></div></div>");
	bands(file, &next, 88);
}

static void
page_sticky_nested(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"height:2000px\"><div style=\"position:sticky;top:0;height:200px;background:#ff8800\">"
	    "<div style=\"height:100px\"></div><div style=\"position:sticky;top:0;height:40px;background:#8800ff\"></div></div>");
	bands(file, &next, 36);
	fprintf(file, "</div>");
	bands(file, &next, 80);
}

static void
page_fixed_sticky(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:100px;background:#123456\"><div style=\"height:50px\"></div>"
	    "<div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div></div>");
	bands(file, &next, BANDS);
}

static void
page_frame(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:30px;background:#ffaa00\"></div>");
	bands(file, &next, 9);
	fprintf(file, "<iframe src=\"frame.html\" style=\"display:block;width:600px;height:200px;border:0\"></iframe>");
	bands(file, &next, 100);
}

static void
page_clip_absolute(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"overflow:hidden;height:300px;background:#eeeeee\">"
	    "<div style=\"position:fixed;top:0;left:0;width:600px;height:60px;background:#123456\">"
	    "<div style=\"position:absolute;top:10px;left:10px;width:100px;height:30px;background:#ff00ff\"></div></div></div>");
	bands(file, &next, 114);
}

static void
page_focus_ring(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:60px;background:#123456\"><button style=\"margin:15px\">ok</button></div>");
	bands(file, &next, BANDS);
}

static void
page_sticky_percent(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 6);
	fprintf(file, "<div style=\"height:1700px\"><div style=\"position:sticky;top:10%%;height:80px;background:#00ff00\"></div>");
	bands(file, &next, 33);
	fprintf(file, "</div>");
	bands(file, &next, 80);
}

static void
page_transform(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"transform:translateX(10px)\"><div style=\"position:fixed;top:0;width:300px;height:50px;background:#00aa55\"></div></div>");
	bands(file, &next, BANDS);
}

static void
page_odd(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:60px;background:#123456\">"
	    "<img style=\"position:fixed;top:0;left:200px;width:40px;height:40px\" "
	    "src=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==\"></div>");
	bands(file, &next, BANDS);
}

static void
page_follow(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"height:2000px\"><div style=\"position:sticky;top:0;height:60px;background:#ff8800\"><span style=\"anchor-name:--a\">x</span></div>");
	bands(file, &next, 39);
	fprintf(file, "</div><div style=\"position:absolute;position-anchor:--a;top:anchor(bottom);left:0;width:100px;height:20px;background:#8800ff\"></div>");
	bands(file, &next, 80);
}

static void
page_fixed_clip(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:100px;background:#123456\"><div style=\"overflow:hidden;height:80px\">"
	    "<div style=\"height:20px\"></div><div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div></div></div>");
	bands(file, &next, BANDS);
}

static void
page_fixed_flex(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:60px;display:flex;background:#123456\">"
	    "<div style=\"z-index:1;width:100px;background:#ff8800\"></div></div>");
	bands(file, &next, BANDS);
}

/* Sticky boxes in a fixed one whose parent hides what is outside it: the viewport holds the fixed box, so the parent is not what they stick to. */
static void
page_hidden_fixed_sticky(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"overflow:hidden;height:300px;background:#eeeeee\">"
	    "<div style=\"position:fixed;top:0;left:0;width:60px;height:100%%;background:#123456\">"
	    "<div style=\"position:sticky;top:20px;margin-top:20px;height:40px;background:#ff8800\"></div>"
	    "<div style=\"height:60px\"></div><div style=\"position:sticky;bottom:0;height:30px;background:#8800ff\"></div></div></div>");
	bands(file, &next, 114);
}

/* A sticky box in a fixed one that a transformed ancestor holds: both scroll with the page, and the sticky one sticks to the viewport. */
static void
page_transform_fixed_sticky(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"transform:translateX(10px)\"><div style=\"position:fixed;top:0;width:300px;height:900px;background:#00aa55\">"
	    "<div style=\"position:sticky;top:0;height:40px;background:#ff8800\"></div></div></div>");
	bands(file, &next, BANDS);
}

/* A sticky box in a scroller that is in a fixed box: it sticks to the scroller, which the page's scroll does not move. */
static void
page_fixed_scroller_sticky(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:200px;background:#123456\">"
	    "<div id=\"scroller\" style=\"overflow:auto;margin-top:20px;height:150px\"><div style=\"height:600px\">"
	    "<div style=\"height:50px\"></div><div style=\"position:sticky;top:10px;height:30px;background:#ff8800\"></div></div></div></div>"
	    "<script>document.getElementById(\"scroller\").scrollTop = 200;</script>");
	bands(file, &next, BANDS);
}

/* A sticky box in one with overflow: clip, which does not scroll: it sticks to the viewport. */
static void
page_sticky_overflow_clip(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 6);
	fprintf(file, "<div style=\"overflow-x:clip;height:1200px\"><div style=\"position:sticky;top:10px;height:80px;background:#00ff00\"></div>");
	bands(file, &next, 22);
	fprintf(file, "</div>");
	bands(file, &next, 90);
}

/* The page a frame shows: a fixed header of its own over bands. */
static void
page_frame_inside(FILE *file)
{
	int next;

	next = 0;
	fprintf(file, "<div style=\"position:fixed;top:0;left:0;width:600px;height:40px;background:#00ffff\"></div>");
	bands(file, &next, 20);
}

/* What the drawing does with a page: moves its items by their pins (and the two pictures are the same), or refuses (and draws the frame's own scroll), or either (the shape may or may not be the one that is refused). */
#define EXPECT_ASYNC	0
#define EXPECT_REFUSE	1
#define EXPECT_EITHER	2
/* Moved by the pins as EXPECT_ASYNC, and what it moves scrolls with the page: fewer of its pixels are left in the caught picture than in the settled one (a fixed box whose ancestor contains it). */
#define EXPECT_SCROLLS	3

/* One placement of a case: the scroll the view settles at first (NaN: none before it), the scroll it is settled at, the scroll and the shift placed while the view's thread is held up, and the colors that must be in the settled picture and in the caught one (0: the page's). */
struct pair {
	double before;
	double from;
	double to;
	double over;
	uint32_t color_from;
	uint32_t color_to;
};

#define PAIRS_MAX	4U

/* A page of the table: its writer, the color of what it moves, what is expected and the placements. */
struct page_case {
	const char *name;
	page_writer write;
	uint32_t color;
	int expect;
	unsigned flag;
	int tab;
	int frames;
	unsigned count;
	struct pair pairs[PAIRS_MAX];
};

static const struct page_case cases[] = {
	{ "f1-fixed", page_fixed_header, 0xff00ff, EXPECT_ASYNC, 0, 0, 0, 3, {
	    { NAN, 0.0, 700.5, NAN, 0, 0 }, { NAN, 700.5, 0.0, NAN, 0, 0 }, { NAN, 700.0, 700.0, 37.5, 0, 0 } } },
	{ "f2-sticky-top", page_sticky_top, 0x00ff00, EXPECT_ASYNC, 0, 0, 0, 4, {
	    { 100.0, 150.0, 600.0, NAN, 0, 0 }, { NAN, 600.0, 1450.0, NAN, 0, 0 }, { NAN, 1450.0, 600.0, NAN, 0, 0 }, { NAN, 0.0, 200.0, NAN, 0, 0 } } },
	{ "f3-sticky-bottom", page_sticky_bottom, 0x0000ff, EXPECT_ASYNC, 0, 0, 0, 3, {
	    { NAN, 1150.0, 1500.0, NAN, 0, 0 }, { NAN, 1500.0, 1700.0, NAN, 0, 0 }, { NAN, 1700.0, 1150.0, NAN, 0, 0 } } },
	{ "f4-sticky-both", page_sticky_both, 0xffff00, EXPECT_ASYNC, 0, 0, 0, 3, {
	    { NAN, 500.0, 1000.0, NAN, 0, 0 }, { NAN, 1000.0, 1500.0, NAN, 0, 0 }, { NAN, 1500.0, 500.0, NAN, 0, 0 } } },
	{ "f5-sticky-clip", page_sticky_clip, 0x00ffff, EXPECT_ASYNC, 0, 0, 0, 1, {
	    { NAN, 700.0, 900.0, NAN, 0, 0 } } },
	{ "f6-sticky-nested", page_sticky_nested, 0xff8800, EXPECT_REFUSE, 0x1, 0, 0, 1, {
	    { NAN, 0.0, 800.0, NAN, 0, 0 } } },
	{ "f7-fixed-sticky", page_fixed_sticky, 0xff8800, EXPECT_ASYNC, 0, 0, 0, 1, {
	    { NAN, 0.0, 900.0, NAN, 0, 0 } } },
	{ "f8-frame", page_frame, 0x00ffff, EXPECT_ASYNC, 0, 0, 1, 1, {
	    { NAN, 100.0, 300.0, NAN, 0, 0 } } },
	{ "f9-clip-absolute", page_clip_absolute, 0xff00ff, EXPECT_ASYNC, 0, 0, 0, 2, {
	    { NAN, 0.0, 150.0, NAN, 0, 0 }, { NAN, 0.0, 500.0, NAN, 0xff00ff, 0x123456 } } },
	{ "f10-focus-ring", page_focus_ring, 0x1a73e8, EXPECT_ASYNC, 0, 1, 0, 1, {
	    { NAN, 0.0, 600.0, NAN, 0, 0 } } },
	{ "f11-sticky-percent", page_sticky_percent, 0x00ff00, EXPECT_ASYNC, 0, 0, 0, 1, {
	    { NAN, 0.0, 700.0, NAN, 0, 0 } } },
	{ "f12-transform", page_transform, 0x00aa55, EXPECT_SCROLLS, 0, 0, 0, 1, {
	    { NAN, 0.0, 30.0, NAN, 0, 0 } } },
	{ "f13-odd", page_odd, 0x123456, EXPECT_EITHER, 0x4, 0, 0, 1, {
	    { NAN, 0.0, 900.0, NAN, 0, 0 } } },
	{ "f14-follow", page_follow, 0xff8800, EXPECT_EITHER, 0x2, 0, 0, 1, {
	    { NAN, 0.0, 800.0, NAN, 0, 0 } } },
	{ "f15-fixed-clip", page_fixed_clip, 0xff8800, EXPECT_ASYNC, 0, 0, 0, 1, {
	    { NAN, 0.0, 900.0, NAN, 0, 0 } } },
	{ "f16-fixed-flex", page_fixed_flex, 0xff8800, EXPECT_ASYNC, 0, 0, 0, 1, {
	    { NAN, 0.0, 900.0, NAN, 0, 0 } } },
	{ "f17-hidden-fixed-sticky", page_hidden_fixed_sticky, 0xff8800, EXPECT_ASYNC, 0, 0, 0, 2, {
	    { NAN, 0.0, 900.0, NAN, 0, 0 }, { NAN, 900.0, 150.0, NAN, 0x8800ff, 0x8800ff } } },
	{ "f18-transform-fixed-sticky", page_transform_fixed_sticky, 0xff8800, EXPECT_ASYNC, 0, 0, 0, 2, {
	    { NAN, 0.0, 300.0, NAN, 0, 0 }, { NAN, 300.0, 700.0, NAN, 0, 0 } } },
	{ "f19-fixed-scroller-sticky", page_fixed_scroller_sticky, 0xff8800, EXPECT_ASYNC, 0, 0, 0, 1, {
	    { NAN, 0.0, 900.0, NAN, 0, 0 } } },
	{ "f20-sticky-overflow-clip", page_sticky_overflow_clip, 0x00ff00, EXPECT_ASYNC, 0, 0, 0, 2, {
	    { NAN, 0.0, 400.0, NAN, 0, 0 }, { NAN, 400.0, 1000.0, NAN, 0, 0 } } },
};

/* Gives the view the picture of a drawing held up by a key: when the view's thread has already caught up, once more with a key that holds it twice as long.  Returns 1 when the drawing went ahead of the view's thread. */
static int
async_round(struct browser_view *view, const struct pair *pair, uint32_t *settled, uint32_t *async_picture, const char *what)
{
	char text[512];
	int attempt;
	int held;
	int ahead;

	/* The settled picture, then the held up drawing; the second attempt holds the thread longer. */
	ahead = 0;
	for (attempt = 0; attempt < 2 && !ahead; attempt++) {
		if (!isnan(pair->before))
			settle_at(view, pair->before, settled);
		settle_at(view, pair->from, settled);
		if (attempt == 0)
			held = busy(view);
		else
			held = busy_key(view, "b", "KeyB");
		snprintf(text, sizeof(text), "%s: the view's thread is held up", what);
		check(held, text);
		ahead = shot_async(view, pair->to, pair->over, async_picture);
		if (!ahead && attempt == 0)
			shot_caught(view, async_picture);
	}
	snprintf(text, sizeof(text), "%s: the drawing went ahead of the view's thread", what);
	check(ahead, text);
	return ahead;
}

/* Runs the placements of a case on a view that shows its page. */
static void
run_case(struct browser_view *view, const struct page_case *page, uint32_t *a, uint32_t *b, uint32_t *c)
{
	const struct pair *pair;
	char what[256];
	char text[512];
	unsigned index;
	unsigned colored;
	unsigned settled_colored;
	long long async_before;
	long long async_after;
	long long refused_before;
	long long refused_after;
	long long flags;
	uint32_t color_from;
	uint32_t color_to;
	int refused;

	/* Each placement. */
	for (index = 0; index < page->count; index++) {
		pair = &page->pairs[index];
		snprintf(what, sizeof(what), "%s %u (%.1f to %.1f over %.1f)", page->name, index + 1U, pair->from, pair->to, pair->over);
		color_from = pair->color_from != 0 ? pair->color_from : page->color;
		color_to = pair->color_to != 0 ? pair->color_to : page->color;

		/* The counters before the held up drawing (read again at its end: the retry may have drawn too). */
		async_before = stat_of(view, "scroll.async.count");
		refused_before = stat_of(view, "scroll.async.refused.count");
		async_round(view, pair, a, b, what);
		async_after = stat_of(view, "scroll.async.count");
		refused_after = stat_of(view, "scroll.async.refused.count");
		flags = stat_of(view, "scroll.async.flags");
		shot_caught(view, c);

		/* What the pictures must show: what the page moves is on the screen at both scrolls (a test that shows nothing says nothing). */
		settled_colored = count_color(a, color_from);
		snprintf(text, sizeof(text), "%s: the settled picture shows what the page moves (%u pixels)", what, settled_colored);
		check(settled_colored >= 50U, text);
		colored = count_color(c, color_to);
		snprintf(text, sizeof(text), "%s: the caught picture shows what the page moves (%u pixels)", what, colored);
		check(colored >= 50U, text);

		/* Refused: drawn at the frame's own scroll, and the counters and flags say why. */
		refused = refused_after > refused_before;
		if (page->expect == EXPECT_REFUSE || (page->expect == EXPECT_EITHER && refused)) {
			snprintf(text, sizeof(text), "%s: the drawing was refused the placed scroll", what);
			check(refused, text);
			snprintf(text, sizeof(text), "%s: the flags say why (0x%llx)", what, flags);
			check((flags & (long long)page->flag) != 0, text);
			snprintf(text, sizeof(text), "%s: drawn at the frame's own scroll", what);
			check_same(b, a, text);
			continue;
		}

		/* Moved by the pins: the two pictures are the same. */
		if (page->expect == EXPECT_EITHER)
			printf("  %s: not refused (the shape did not meet the flag 0x%x)\n", what, page->flag);
		snprintf(text, sizeof(text), "%s: the drawing was made at the placed scroll", what);
		check(async_before >= 0 && async_after > async_before, text);
		snprintf(text, sizeof(text), "%s: the drawing was not refused", what);
		check(!refused, text);
		snprintf(text, sizeof(text), "%s: the placed scroll", what);
		check_same(b, c, text);

		/* What scrolls with the page is partly scrolled out of the viewport at the placed scroll. */
		if (page->expect == EXPECT_SCROLLS) {
			snprintf(text, sizeof(text), "%s: it scrolls with the page (%u pixels, %u settled)", what, colored, settled_colored);
			check(colored < settled_colored, text);
		}

		/* The same scroll and no shift is the settled picture itself. */
		if (pair->from == pair->to && isnan(pair->over)) {
			snprintf(text, sizeof(text), "%s: no move", what);
			check_same(b, a, text);
		}
	}
}

/* Loads a page of the table into a new view and runs it. */
static void
test_case(const struct browser_fonts *fonts, const char *directory, const struct page_case *page)
{
	struct browser_view *view;
	char path[1100];
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;
	int error;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL || c == NULL) {
		check(0, "memory for the pictures");
		free(a);
		free(b);
		free(c);
		return;
	}
	snprintf(path, sizeof(path), "%s/%s.html", directory, page->name);
	view_fetch = page->frames ? BROWSER_FETCH_BACKGROUND : BROWSER_FETCH_AT_ONCE;
	error = make_view(&view, fonts);
	view_fetch = BROWSER_FETCH_AT_ONCE;
	check(error == 0, "case: view made");
	if (error != 0) {
		free(a);
		free(b);
		free(c);
		return;
	}
	error = browser_view_load(view, path);
	check(error == 0, "case: view loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "case: the page is shown");
	quiesce(view);
	if (page->frames)
		pass_time(view, 2000.0);

	/* The keyboard moves the focus to the first control, the ring showing. */
	if (page->tab) {
		(void)browser_view_focus(view, 1);
		(void)browser_view_key(view, "Tab", "Tab", NULL, 1, 0, 0);
		(void)browser_view_key(view, "Tab", "Tab", NULL, 0, 0, 0);
		quiesce(view);
	}
	run_case(view, page, a, b, c);
	browser_view_destroy(view);
	free(a);
	free(b);
	free(c);
}

/* A page with a fixed box is moved by the drawing as the view's thread moves it. */
static void
test_fixed(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;
	unsigned colored;
	long long before;
	long long after;
	long long refused_before;
	long long refused_after;
	int ahead;
	int error;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL || c == NULL) {
		check(0, "memory for the pictures");
		return;
	}

	/* 11: the fixed box stays at the top of the viewport, in the drawing at the placed scroll as in the view's own frame. */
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
	before = stat_of(view, "scroll.async.count");
	refused_before = stat_of(view, "scroll.async.refused.count");
	ahead = shot_async(view, 900.0, NAN, b);
	after = stat_of(view, "scroll.async.count");
	refused_after = stat_of(view, "scroll.async.refused.count");
	check(ahead, "11: the drawing went ahead of the view's thread");
	check(before >= 0 && after > before, "11: the drawing was made at the placed scroll");
	check(refused_after == refused_before, "11: the drawing was not refused");
	shot_caught(view, c);
	check_same(b, c, "11: the placed scroll with a fixed box");
	colored = count_color(a, 0x123456);
	check(colored >= 50U, "11: the fixed box is in the settled picture");
	colored = count_color(c, 0x123456);
	check(colored >= 50U, "11: the fixed box is in the caught picture");
	browser_view_destroy(view);
	free(a);
	free(b);
	free(c);
}

/* A page that shows a view transition: the frame is drawn at its own scroll while it does, and moved by the pins once it is over. */
static void
test_transition(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;
	long long async_before;
	long long async_after;
	long long refused_before;
	long long refused_after;
	long long flags;
	int error;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL || c == NULL) {
		check(0, "memory for the pictures");
		return;
	}
	error = make_view(&view, fonts);
	check(error == 0, "transition: view made");
	if (error != 0)
		return;
	error = browser_view_load(view, page);
	check(error == 0, "transition: view loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "transition: the page is shown");
	quiesce(view);
	settle_at(view, 300.0, a);

	/* The transition starts: it is shown while its animation runs, and the drawing is refused the placed scroll. */
	(void)browser_view_key(view, "v", "KeyV", "v", 1, 0, 0);
	(void)browser_view_key(view, "v", "KeyV", "v", 0, 0, 0);
	pass_time_drawing(view, 600.0, a);
	check(busy(view), "transition: the view's thread is held up");
	refused_before = stat_of(view, "scroll.async.refused.count");
	check(shot_async(view, 600.0, NAN, b), "transition: the drawing went ahead of the view's thread");
	refused_after = stat_of(view, "scroll.async.refused.count");
	flags = stat_of(view, "scroll.async.flags");
	check(refused_before >= 0 && refused_after > refused_before, "transition: the drawing was refused the placed scroll");
	check((flags & 0x200) != 0, "transition: the flags say a view transition is shown");
	shot_caught(view, c);

	/* The transition is over: the pins move the boxes again. */
	pass_time_drawing(view, 2500.0, a);
	quiesce(view);
	check(busy(view), "transition over: the view's thread is held up");
	async_before = stat_of(view, "scroll.async.count");
	refused_before = stat_of(view, "scroll.async.refused.count");
	check(shot_async(view, 900.0, NAN, b), "transition over: the drawing went ahead of the view's thread");
	async_after = stat_of(view, "scroll.async.count");
	refused_after = stat_of(view, "scroll.async.refused.count");
	shot_caught(view, c);
	check(async_after > async_before, "transition over: the drawing was made at the placed scroll");
	check(refused_after == refused_before, "transition over: the drawing was not refused");
	check_same(b, c, "transition over: the placed scroll");
	browser_view_destroy(view);
	free(a);
	free(b);
	free(c);
}

/* Writes a page of the table, or the page of a frame. */
static int
write_case(const char *directory, const char *name, page_writer write)
{
	char path[1100];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s.html", directory, name);
	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	page_head(file, "", "");
	write(file);
	page_tail(file);
	return fclose(file);
}

/* Writes the page of the view transition test. */
static int
write_transition(const char *path)
{
	FILE *file;
	int next;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	next = 0;
	page_head(file, "if(e.key=='v'){document.startViewTransition(function(){document.getElementById('h').style.background='#654321';});return;}",
	    "<style>::view-transition-old(root),::view-transition-new(root){animation-duration:2s}</style>");
	fprintf(file, "<div id=\"h\" style=\"position:fixed;top:0;left:0;width:600px;height:60px;background:#123456\">"
	    "<div style=\"position:relative;overflow:hidden;height:40px\">"
	    "<div style=\"position:absolute;top:5px;left:5px;width:50px;height:20px;background:#ab0000\"></div></div></div>"
	    "<div style=\"overflow:hidden;height:300px;background:#eeeeee\">"
	    "<div style=\"position:fixed;top:100px;left:0;width:600px;height:60px;background:#124578\">"
	    "<div style=\"position:absolute;top:10px;left:10px;width:100px;height:30px;background:#ff00ff\"></div></div></div>");
	bands(file, &next, 114);
	page_tail(file);
	return fclose(file);
}

/*
 * Draws the latest committed frame of a view into the image of the
 * offscreen on its GPU and reads it back (what the window's drawing thread
 * does, with a fence in place of a present).  Reports 0 or an error.
 */
static int
render_gpu(struct browser_view *view, struct browser_offscreen *offscreen, const struct browser_gpu *gpu, const struct browser_target *target, uint32_t *pixels)
{
	VkCommandPoolCreateInfo pool_info;
	VkCommandBufferAllocateInfo allocate;
	VkCommandBufferBeginInfo begin;
	VkFenceCreateInfo fence_info;
	VkSubmitInfo submit;
	VkCommandPool pool;
	VkCommandBuffer commands;
	VkFence fence;
	VkQueue queue;
	VkResult result;
	struct browser_gpu_failure failure;
	uint64_t serial;
	int error;

	/* The commands, from the queue family the view draws with. */
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.queueFamilyIndex = gpu->queue_family;
	result = vkCreateCommandPool(gpu->device, &pool_info, NULL, &pool);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1;
	result = vkAllocateCommandBuffers(gpu->device, &allocate, &commands);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}

	/* The frame recorded between the begin and the end. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(commands, &begin);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}
	error = browser_view_render(view, target, commands, &serial);
	result = vkEndCommandBuffer(commands);
	if (error == 0 && result != VK_SUCCESS)
		error = EIO;
	if (error != 0) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return error;
	}

	/* Submitted on the device's queue and waited for. */
	memset(&fence_info, 0, sizeof(fence_info));
	fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(gpu->device, &fence_info, NULL, &fence);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}
	vkGetDeviceQueue(gpu->device, gpu->queue_family, 0, &queue);
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &commands;
	result = vkQueueSubmit(queue, 1, &submit, fence);
	if (result == VK_SUCCESS)
		result = vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, UINT64_MAX);
	vkDestroyFence(gpu->device, fence, NULL);
	vkDestroyCommandPool(gpu->device, pool, NULL);
	if (result != VK_SUCCESS)
		return EIO;

	/* The image's pixels. */
	memset(&failure, 0, sizeof(failure));
	error = browser_offscreen_read(offscreen, pixels, (size_t)WIDTH * sizeof(uint32_t), &failure);
	if (error != 0)
		return error;

	/* Succeeded: the pixels hold the frame. */
	return 0;
}

/* The largest difference of one channel between two pixels (the alpha is not looked at). */
static unsigned
channel_gap(uint32_t left, uint32_t right)
{
	unsigned largest;
	unsigned shift;
	unsigned one;
	unsigned other;
	unsigned gap;

	largest = 0;
	for (shift = 0; shift < 24; shift += 8) {
		one = (left >> shift) & 255U;
		other = (right >> shift) & 255U;
		gap = one > other ? one - other : other - one;
		if (gap > largest)
			largest = gap;
	}
	return largest;
}

/* The pictures of the GPU and of the CPU agree when no channel of any pixel differs by more than 2, but for 0.1% of the pixels. */
static void
check_close(const uint32_t *gpu, const uint32_t *cpu, const char *what)
{
	unsigned over;
	unsigned index;
	char text[512];

	over = 0;
	for (index = 0; index < PIXELS; index++)
		if (channel_gap(gpu[index], cpu[index]) > 2U)
			over++;
	if (over != 0)
		printf("  %s: %u pixels differ by more than 2\n", what, over);
	snprintf(text, sizeof(text), "%s: the GPU's picture agrees with the CPU's", what);
	check(over <= PIXELS / 1000U, text);
}

/* How many pixels are a color of 0xRRGGBB, each channel within 2 of it. */
static unsigned
count_near(const uint32_t *picture, uint32_t rgb)
{
	unsigned count;
	unsigned index;

	count = 0;
	for (index = 0; index < PIXELS; index++)
		if (channel_gap(picture[index], rgb) <= 2U)
			count++;
	return count;
}

/* One placement of a page, drawn on the GPU (an offscreen image on lavapipe): the held up drawing at the placed scroll and the caught up one are the same, and agree with the CPU's. */
static void
test_gpu_pair(const struct browser_fonts *fonts, const char *directory, const struct page_case *page, unsigned which)
{
	struct browser_offscreen *offscreen;
	struct browser_gpu_failure failure;
	struct browser_gpu gpu;
	struct browser_target target;
	struct browser_view *view;
	const struct pair *pair;
	char path[1100];
	char what[256];
	char text[512];
	uint32_t *scratch;
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;
	uint32_t *c_cpu;
	long long before;
	long long after;
	unsigned colored;
	int error;
	int ahead;

	pair = &page->pairs[which];
	snprintf(what, sizeof(what), "gpu %s %u", page->name, which + 1U);
	scratch = calloc(PIXELS, sizeof(uint32_t));
	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	c_cpu = calloc(PIXELS, sizeof(uint32_t));
	if (scratch == NULL || a == NULL || b == NULL || c == NULL || c_cpu == NULL) {
		check(0, "memory for the pictures");
		return;
	}

	/* The view and the GPU it draws on: an offscreen image of the engine's own, on whatever Vulkan picks (lavapipe here). */
	error = make_view(&view, fonts);
	check(error == 0, "gpu: view made");
	if (error != 0)
		return;
	memset(&failure, 0, sizeof(failure));
	error = browser_offscreen_create(WIDTH, HEIGHT, &offscreen, &failure);
	if (error != 0) {
		printf("  %s: no offscreen (%d, %s, %d)\n", what, error, failure.operation != NULL ? failure.operation : "?", (int)failure.result);
		check(0, "gpu: the offscreen image is made");
		browser_view_destroy(view);
		return;
	}
	browser_offscreen_target(offscreen, &gpu, &target);
	browser_view_set_gpu(view, &gpu);
	snprintf(path, sizeof(path), "%s/%s.html", directory, page->name);
	error = browser_view_load(view, path);
	check(error == 0, "gpu: view loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "gpu: the page is shown");
	quiesce(view);

	/* The settled picture on the GPU. */
	if (!isnan(pair->before))
		settle_at(view, pair->before, scratch);
	settle_at(view, pair->from, scratch);
	error = render_gpu(view, offscreen, &gpu, &target, a);
	check(error == 0, "gpu: the settled frame is drawn");

	/* The held up drawing at the placed scroll. */
	snprintf(text, sizeof(text), "%s: the view's thread is held up", what);
	check(busy(view), text);
	before = stat_of(view, "scroll.async.count");
	(void)browser_view_scroll_to(view, 0.0, pair->to);
	(void)browser_view_set_overscroll(view, 0.0, isnan(pair->over) ? 0.0 : pair->over);
	error = render_gpu(view, offscreen, &gpu, &target, b);
	check(error == 0, "gpu: the held up frame is drawn");
	after = stat_of(view, "scroll.async.count");
	ahead = script_running(view);
	snprintf(text, sizeof(text), "%s: the drawing went ahead of the view's thread", what);
	check(ahead, text);
	snprintf(text, sizeof(text), "%s: the drawing was made at the placed scroll", what);
	check(before >= 0 && after > before, text);

	/* The view's thread caught up: the frame it committed, on the GPU and on the CPU. */
	shot_caught(view, scratch);
	error = render_gpu(view, offscreen, &gpu, &target, c);
	check(error == 0, "gpu: the caught up frame is drawn");
	check(render(view, c_cpu) == 0, "gpu: the caught up frame is drawn by the CPU");

	/* What must hold. */
	colored = count_near(c, pair->color_to != 0 ? pair->color_to : page->color);
	snprintf(text, sizeof(text), "%s: the GPU's picture shows what the page moves (%u pixels)", what, colored);
	check(colored >= 50U, text);
	snprintf(text, sizeof(text), "%s: the placed scroll on the GPU", what);
	check_same(b, c, text);
	check_close(c, c_cpu, what);
	(void)a;
	browser_view_set_gpu(view, NULL);
	browser_offscreen_destroy(offscreen);
	browser_view_destroy(view);
	free(scratch);
	free(a);
	free(b);
	free(c);
	free(c_cpu);
}

/* The drawing on a GPU: a fixed box, a sticky box in two placements, and a box held by a clip. */
static void
test_gpu(const struct browser_fonts *fonts, const char *directory)
{
	unsigned index;
	unsigned which;

	/* The cases by name: where they are in the table of pages, and which placement. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		if (strcmp(cases[index].name, "f1-fixed") == 0)
			test_gpu_pair(fonts, directory, &cases[index], 0U);
		if (strcmp(cases[index].name, "f2-sticky-top") == 0)
			for (which = 0; which < 2U; which++)
				test_gpu_pair(fonts, directory, &cases[index], which);
		if (strcmp(cases[index].name, "f9-clip-absolute") == 0)
			test_gpu_pair(fonts, directory, &cases[index], 0U);
	}
}

/*
 * The scroller the person moved, whose content the drawing may move
 * (layout/roll.c): each page says which counter the drawing of its frame
 * moves, scroll.inner.ready or scroll.inner.refused with its flags, and its
 * picture is the one of the same page scrolled by its script.
 */

/* What the drawing says of the scroller of a page: it may move it, it may not for exactly these flags, it may not for these among others, or the flags are only printed. */
#define INNER_READY	0
#define INNER_ONLY	1
#define INNER_HAS	2
#define INNER_PRINT	3

/* How long the thumb of a scroller the person moved is shown at most. */
#define THUMB_MS	2000.0

/* The scroller's box when it is placed at the top left of the view. */
#define INNER_BOX	"position:absolute;left:0;top:0;width:500px;height:400px;overflow:auto"

/* The keys of a page of these cases: s scrolls the scroller by its script, r removes it, c changes the color of a box outside it, v changes it in a view transition. */
#define INNER_SCRIPT \
	"if(e.key=='s'){document.getElementById('s').scrollTop=120;return;}" \
	"if(e.key=='r'){var s=document.getElementById('s');s.parentNode.removeChild(s);return;}" \
	"if(e.key=='c'){window.turns=(window.turns||0)+1;document.getElementById('o').style.background=window.turns%2?'#ff0000':'#0000ff';return;}" \
	"if(e.key=='v'){document.startViewTransition(function(){document.getElementById('o').style.background='#654321';});return;}"

/* Starts the scroller of the style given. */
static void
inner_open(FILE *file, const char *style)
{
	fprintf(file, "<div id=\"s\" style=\"%s\">", style);
}

/* Writes rows of 40 pixels, the fourth of them (or the one given) with a style more. */
static void
inner_rows(FILE *file, int count, int which, const char *more)
{
	uint32_t color;
	int index;

	for (index = 0; index < count; index++) {
		color = band_color(index);
		fprintf(file, "<div style=\"height:40px;background:#%06x;%s\">row %d</div>", (unsigned)color, index == which ? more : "", index);
	}
}

/* The scroller at the top left with its rows, and a box before them. */
static void
inner_box(FILE *file, const char *style, const char *first)
{
	inner_open(file, style);
	fputs(first, file);
	inner_rows(file, 60, -1, "");
	fputs("</div>", file);
}

static void
inner_plain(FILE *file)
{
	inner_box(file, INNER_BOX, "");
}

static void
inner_sticky(FILE *file)
{
	inner_box(file, INNER_BOX, "<div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div>");
}

static void
inner_frame(FILE *file)
{
	fputs("<div style=\"position:fixed;left:0;top:0;width:600px;height:400px\">", file);
	inner_box(file, INNER_BOX, "");
	fputs("</div>", file);
}

static void
inner_scale_inside(FILE *file)
{
	inner_open(file, INNER_BOX);
	inner_rows(file, 60, 5, "transform:scale(.5)");
	fputs("</div>", file);
}

static void
inner_two(FILE *file)
{
	inner_box(file, "position:absolute;left:0;top:0;width:200px;height:400px;overflow:auto", "");
	fputs("<div style=\"position:absolute;left:300px;top:0;width:200px;height:400px;overflow:auto;filter:grayscale(1)\">", file);
	inner_rows(file, 60, -1, "");
	fputs("</div>", file);
}

static void
inner_document(FILE *file)
{
	inner_box(file, INNER_BOX, "");
	fputs("<div style=\"height:3000px\"></div>", file);
}

static void
inner_filter(FILE *file)
{
	inner_box(file, INNER_BOX ";filter:grayscale(1)", "");
}

static void
inner_scaled(FILE *file)
{
	fputs("<div style=\"transform:scale(.8);transform-origin:0 0\">", file);
	inner_box(file, INNER_BOX, "");
	fputs("</div>", file);
}

static void
inner_nested(FILE *file)
{
	inner_box(file, INNER_BOX, "<div style=\"position:sticky;top:0;height:200px;background:#ff8800\"><div style=\"height:60px\"></div>"
	    "<div style=\"position:sticky;top:5px;height:30px;background:#8800ff\"></div></div>");
}

static void
inner_group_sticky(FILE *file)
{
	inner_box(file, INNER_BOX, "<div style=\"filter:grayscale(1);height:400px;background:#00ff00\">"
	    "<div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div></div>");
}

static void
inner_anchor(FILE *file)
{
	inner_box(file, INNER_BOX, "<div style=\"height:200px\"></div><div style=\"anchor-name:--a;width:80px;height:40px;background:#00ff00\"></div>");
	fputs("<div style=\"position:absolute;position-anchor:--a;top:anchor(bottom);left:anchor(left);width:100px;height:20px;background:#8800ff\"></div>", file);
}

static void
inner_local(FILE *file)
{
	inner_box(file, INNER_BOX ";background:linear-gradient(#fff,#88f) local", "<div style=\"height:60px\"></div>");
}

static void
inner_fixed_background(FILE *file)
{
	inner_open(file, INNER_BOX);
	inner_rows(file, 60, 5, "background:linear-gradient(#f00,#00f) fixed");
	fputs("</div>", file);
}

static void
inner_snap(FILE *file)
{
	int index;

	inner_open(file, INNER_BOX ";scroll-snap-type:y mandatory");
	for (index = 0; index < 60; index++)
		fprintf(file, "<div style=\"height:40px;scroll-snap-align:start;background:#%06x\">row %d</div>", (unsigned)band_color(index), index);
	fputs("</div>", file);
}

static void
inner_across(FILE *file)
{
	inner_box(file, INNER_BOX, "<div style=\"width:900px;height:20px;background:#00ff00\"></div>");
}

static void
inner_lines(FILE *file, const char *end)
{
	int index;

	for (index = 0; index < 80; index++)
		fprintf(file, "line %d%s", index, end);
}

static void
inner_text(FILE *file)
{
	inner_open(file, INNER_BOX);
	inner_lines(file, "<br>");
	fputs("</div>", file);
}

static void
inner_area(FILE *file)
{
	fputs("<textarea id=\"s\" style=\"" INNER_BOX "\">", file);
	inner_lines(file, "\n");
	fputs("</textarea>", file);
}

/* The sticky boxes of the document that stick inside one another, and the scroller over them. */
static void
inner_pins(FILE *file)
{
	page_sticky_nested(file);
	inner_box(file, INNER_BOX, "");
}

static void
inner_opacity(FILE *file)
{
	inner_box(file, INNER_BOX ";opacity:.5", "");
}

/* The scroller in a fixed box, whose color a view transition changes. */
static void
inner_in_transition(FILE *file)
{
	fputs("<div id=\"o\" style=\"position:fixed;left:0;top:0;width:600px;height:400px;background:#123456\">", file);
	inner_box(file, "width:500px;height:300px;overflow:auto", "");
	fputs("</div>", file);
}

/* A sticky header of the document, a scroller in its flow with a sticky box, and more of the document. */
static void
inner_follow(FILE *file)
{
	fputs("<div style=\"position:sticky;top:0;height:30px;background:#ff00ff\"></div>", file);
	inner_box(file, "height:300px;overflow:auto", "<div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div>");
	fputs("<div style=\"height:2670px\"></div>", file);
}

/* The plain scroller and a box beside it. */
static void
inner_weight(FILE *file)
{
	inner_box(file, INNER_BOX, "");
	fputs("<div id=\"o\" style=\"position:absolute;left:520px;top:0;width:50px;height:50px;background:#000000\"></div>", file);
}

/* A page whose scroller the person moves once: its writer, what the drawing says of it, and whether its picture is compared with the one its script scrolled. */
struct inner_case {
	const char *name;
	page_writer write;
	int expect;
	long long flags;
	int pixels;
};

static const struct inner_case inner_cases[] = {
	{ "plain", inner_plain, INNER_READY, 0, 1 },
	{ "sticky", inner_sticky, INNER_READY, 0, 1 },
	{ "frame", inner_frame, INNER_READY, 0, 1 },
	{ "inner-scale", inner_scale_inside, INNER_READY, 0, 1 },
	{ "filter", inner_filter, INNER_ONLY, 0x1, 1 },
	{ "scaled", inner_scaled, INNER_HAS, 0x1, 1 },
	{ "nested", inner_nested, INNER_ONLY, 0x2, 1 },
	{ "group-sticky", inner_group_sticky, INNER_ONLY, 0x2, 1 },
	{ "anchor", inner_anchor, INNER_ONLY, 0x4, 1 },
	{ "local", inner_local, INNER_ONLY, 0x8, 1 },
	{ "fixed-bg", inner_fixed_background, INNER_HAS, 0x8, 1 },
	{ "snap", inner_snap, INNER_ONLY, 0x10, 0 },
	{ "across", inner_across, INNER_ONLY, 0x10, 1 },
	{ "text", inner_text, INNER_ONLY, 0x10, 1 },
	{ "area", inner_area, INNER_ONLY, 0x10, 0 },
	{ "pins", inner_pins, INNER_HAS, 0x40, 1 },
	{ "opacity", inner_opacity, INNER_PRINT, 0, 1 },
};

/* The counters of the drawings of a list with a scroller it may move, or may not. */
struct inner_counts {
	long long ready;
	long long refused;
	long long flags;
};

static struct inner_counts
inner_read(struct browser_view *view)
{
	struct inner_counts counts;

	counts.ready = stat_of(view, "scroll.inner.ready.count");
	counts.refused = stat_of(view, "scroll.inner.refused.count");
	counts.flags = stat_of(view, "scroll.inner.flags");
	return counts;
}

/* Draws the frame twice and gives how far the counters moved since the counts given (the flags: the last ones). */
static struct inner_counts
inner_draw(struct browser_view *view, struct inner_counts before, uint32_t *picture)
{
	struct inner_counts after;

	check(render(view, picture) == 0, "inner: the frame is drawn");
	check(render(view, picture) == 0, "inner: the frame is drawn again");
	after = inner_read(view);
	check(after.ready >= 0 && after.refused >= 0, "inner: the view counts the drawings");
	after.ready -= before.ready;
	after.refused -= before.refused;
	return after;
}

/* Checks what two drawings counted against what a page expects of its scroller. */
static void
inner_check(const char *name, struct inner_counts counts, int expect, long long flags)
{
	char text[512];

	printf("  inner %s: ready %lld, refused %lld, flags 0x%llx\n", name, counts.ready, counts.refused, (unsigned long long)counts.flags);
	if (expect == INNER_PRINT)
		return;
	if (expect == INNER_READY) {
		snprintf(text, sizeof(text), "inner %s: the drawing may move the scroller", name);
		check(counts.ready >= 2 && counts.refused == 0, text);
		return;
	}
	snprintf(text, sizeof(text), "inner %s: the drawing may not move the scroller", name);
	check(counts.refused >= 2 && counts.ready == 0, text);
	snprintf(text, sizeof(text), "inner %s: the flags say why (0x%llx expected)", name, (unsigned long long)flags);
	if (expect == INNER_ONLY)
		check(counts.flags == flags, text);
	else
		check((counts.flags & flags) == flags, text);
}

/* Presses and lets go of a key. */
static void
inner_key(struct browser_view *view, const char *key, const char *code)
{
	(void)browser_view_key(view, key, code, key, 1, 0, 0);
	(void)browser_view_key(view, key, code, key, 0, 0, 0);
}

/* Writes a page of these cases into the directory and shows it in a new view.  Returns NULL when it could not. */
static struct browser_view *
inner_view(const struct browser_fonts *fonts, const char *directory, const char *name, page_writer write)
{
	struct browser_view *view;
	char path[1100];
	FILE *file;
	int error;

	snprintf(path, sizeof(path), "%s/inner-%s.html", directory, name);
	file = fopen(path, "w");
	check(file != NULL, "inner: the page is written");
	if (file == NULL)
		return NULL;
	page_head(file, INNER_SCRIPT, "<style>::view-transition-old(root),::view-transition-new(root){animation-duration:2s}</style>");
	write(file);
	page_tail(file);
	check(fclose(file) == 0, "inner: the page is closed");
	error = make_view(&view, fonts);
	check(error == 0, "inner: view made");
	if (error != 0)
		return NULL;
	error = browser_view_load(view, path);
	check(error == 0, "inner: view loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "inner: the page is shown");
	quiesce(view);
	return view;
}

/* Turns the wheel over a place of the view by 120 pixels and waits for the frame. */
static void
inner_wheel(struct browser_view *view, float x)
{
	(void)browser_view_wheel(view, x, 200.0f, 0.0f, 120.0f, 0);
	usleep(50000);
	quiesce(view);
}

/* The picture once the thumbs are gone. */
static void
inner_settled(struct browser_view *view, uint32_t *picture)
{
	pass_time(view, THUMB_MS);
	quiesce(view);
	check(render(view, picture) == 0, "inner: the settled frame is drawn");
}

static void
test_inner_case(const struct browser_fonts *fonts, const char *directory, const struct inner_case *page, uint32_t *moved, uint32_t *scripted)
{
	struct browser_view *view;
	struct browser_view *other;
	struct inner_counts counts;
	char text[512];

	view = inner_view(fonts, directory, page->name, page->write);
	if (view == NULL)
		return;
	counts = inner_read(view);
	inner_wheel(view, 200.0f);
	counts = inner_draw(view, counts, moved);
	inner_check(page->name, counts, page->expect, page->flags);

	/* The same page with the scroll set by its script, whose scroller the drawing is not told of: the same picture. */
	if (page->pixels) {
		inner_settled(view, moved);
		other = inner_view(fonts, directory, page->name, page->write);
		if (other != NULL) {
			inner_key(other, "s", "KeyS");
			inner_settled(other, scripted);
			snprintf(text, sizeof(text), "inner %s: the scroll of the person and of the script", page->name);
			check_same(moved, scripted, text);
			browser_view_destroy(other);
		}
	}
	browser_view_destroy(view);
}

/* Two scrollers: the last one the person moved is the one the drawing is told of. */
static void
test_inner_two(const struct browser_fonts *fonts, const char *directory, uint32_t *picture)
{
	struct browser_view *view;
	struct inner_counts counts;

	view = inner_view(fonts, directory, "two", inner_two);
	if (view == NULL)
		return;
	counts = inner_read(view);
	inner_wheel(view, 100.0f);
	counts = inner_draw(view, counts, picture);
	inner_check("two (left)", counts, INNER_READY, 0);
	counts = inner_read(view);
	inner_wheel(view, 400.0f);
	counts = inner_draw(view, counts, picture);
	inner_check("two (right)", counts, INNER_ONLY, 0x1);
	browser_view_destroy(view);
}

/* A scroller only a script moved, in a document the program scrolled: nothing is counted. */
static void
test_inner_document(const struct browser_fonts *fonts, const char *directory, uint32_t *picture)
{
	struct browser_view *view;
	struct inner_counts counts;

	view = inner_view(fonts, directory, "document", inner_document);
	if (view == NULL)
		return;
	counts = inner_read(view);
	inner_key(view, "s", "KeyS");
	quiesce(view);
	settle_at(view, 50.0, picture);
	counts = inner_draw(view, counts, picture);
	printf("  inner document: ready %lld, refused %lld\n", counts.ready, counts.refused);
	check(counts.ready == 0 && counts.refused == 0, "inner document: a scroller the person did not move is not counted");
	browser_view_destroy(view);
}

/* The scroller the person moved is removed: nothing is counted from then on. */
static void
test_inner_gone(const struct browser_fonts *fonts, const char *directory, uint32_t *picture)
{
	struct browser_view *view;
	struct inner_counts counts;

	view = inner_view(fonts, directory, "gone", inner_plain);
	if (view == NULL)
		return;
	counts = inner_read(view);
	inner_wheel(view, 200.0f);
	counts = inner_draw(view, counts, picture);
	inner_check("gone (before)", counts, INNER_READY, 0);
	inner_key(view, "r", "KeyR");
	usleep(50000);
	quiesce(view);
	counts = inner_read(view);
	counts = inner_draw(view, counts, picture);
	printf("  inner gone: ready %lld, refused %lld\n", counts.ready, counts.refused);
	check(counts.ready == 0 && counts.refused == 0, "inner gone: a scroller that is gone is not counted");
	browser_view_destroy(view);
}

/* While a view transition is shown the scroller is not moved. */
static void
test_inner_transition(const struct browser_fonts *fonts, const char *directory, uint32_t *picture)
{
	struct browser_view *view;
	struct inner_counts counts;

	view = inner_view(fonts, directory, "transition", inner_in_transition);
	if (view == NULL)
		return;
	counts = inner_read(view);
	inner_wheel(view, 200.0f);
	counts = inner_draw(view, counts, picture);
	inner_check("transition (before)", counts, INNER_READY, 0);
	inner_key(view, "v", "KeyV");
	pass_time_drawing(view, 600.0, picture);
	counts = inner_read(view);
	counts = inner_draw(view, counts, picture);
	inner_check("transition", counts, INNER_ONLY, 0x20);
	browser_view_destroy(view);
}

/* Scrolls the document five times by 100 pixels and gives how far the counters of the followed paint moved. */
static void
inner_follow_run(struct browser_view *view, uint32_t *picture, long long *followed, long long *refused)
{
	long long followed_before;
	long long refused_before;
	int index;

	followed_before = stat_of(view, "paint.follow.count");
	refused_before = stat_of(view, "paint.follow.refused.count");
	for (index = 1; index <= 5; index++)
		settle_at(view, 100.0 * index, picture);
	*followed = stat_of(view, "paint.follow.count") - followed_before;
	*refused = stat_of(view, "paint.follow.refused.count") - refused_before;
}

/* The paint follows a scroll of the document as well with a scroller the person moved as without one. */
static void
test_inner_follow(const struct browser_fonts *fonts, const char *directory, uint32_t *picture)
{
	struct browser_view *view;
	long long followed;
	long long refused;
	long long still_followed;
	long long still_refused;
	long long ready;

	view = inner_view(fonts, directory, "follow", inner_follow);
	if (view == NULL)
		return;
	inner_follow_run(view, picture, &still_followed, &still_refused);
	browser_view_destroy(view);
	view = inner_view(fonts, directory, "follow", inner_follow);
	if (view == NULL)
		return;
	inner_wheel(view, 200.0f);

	/* The end of the thumb's time paints the page once more, which is not what is counted here. */
	pass_time(view, THUMB_MS);
	quiesce(view);
	ready = stat_of(view, "scroll.inner.ready.count");
	check(render(view, picture) == 0, "inner follow: the frame is drawn");
	inner_follow_run(view, picture, &followed, &refused);
	ready = stat_of(view, "scroll.inner.ready.count") - ready;
	check(ready >= 5, "inner follow: the drawing may move the scroller while the paint follows");
	printf("  inner follow: followed %lld (%lld without), refused %lld (%lld without)\n", followed, still_followed, refused, still_refused);
	check(refused == 0, "inner follow: no followed paint is refused");
	check(followed == still_followed, "inner follow: as many paints follow as without the scroller moved");
	browser_view_destroy(view);
}

/* Painting again and again takes no more of the layout's memory. */
static void
test_inner_weight(const struct browser_fonts *fonts, const char *directory, uint32_t *picture)
{
	struct browser_view *view;
	long long commits;
	long long early;
	long long late;
	double end;
	int index;

	view = inner_view(fonts, directory, "weight", inner_weight);
	if (view == NULL)
		return;
	inner_wheel(view, 200.0f);

	/* The end of the thumb's time paints the page another way once, which is not what is measured here. */
	pass_time(view, THUMB_MS);
	quiesce(view);
	early = 0;
	late = 0;
	for (index = 1; index <= 200; index++) {
		commits = stat_of(view, "commit.count");
		inner_key(view, "c", "KeyC");
		end = now_ms() + 3000.0;
		while (stat_of(view, "commit.count") == commits && now_ms() < end) {
			browser_view_process(view);
			usleep(1000);
		}
		check(render(view, picture) == 0, "inner weight: the frame is drawn");
		if (index == 20)
			early = stat_of(view, "mem.layout.bytes");
		if (index == 200)
			late = stat_of(view, "mem.layout.bytes");
	}
	printf("  inner weight: layout bytes %lld after 20 paints, %lld after 200\n", early, late);
	check(early > 0 && late == early, "inner weight: the layout's memory does not grow with the paints");
	browser_view_destroy(view);
}

static void
test_inner(const struct browser_fonts *fonts, const char *directory)
{
	uint32_t *a;
	uint32_t *b;
	unsigned index;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL) {
		check(0, "memory for the pictures");
		free(a);
		free(b);
		return;
	}
	for (index = 0; index < sizeof(inner_cases) / sizeof(inner_cases[0]); index++)
		test_inner_case(fonts, directory, &inner_cases[index], a, b);
	test_inner_two(fonts, directory, a);
	test_inner_document(fonts, directory, a);
	test_inner_gone(fonts, directory, a);
	test_inner_transition(fonts, directory, a);
	test_inner_follow(fonts, directory, a);
	test_inner_weight(fonts, directory, a);
	free(a);
	free(b);
}

/*
 * The scroller drawn moving ahead of the page: while a key's handler holds the
 * view's thread up, a gesture's moves of a scroller the person moved are drawn
 * at once, and the picture once the thread has caught up is the same one.
 */

/* The rows of the scroller, whose colors say which row and how far it is scrolled, and its size. */
#define ROLL_ROWS	200
#define ROLL_ROW	40
#define ROLL_BOX	"position:absolute;left:0;top:0;width:500px;height:300px;overflow:auto"

/* The distance of the gesture's first move, which makes the scroller the one the drawing may move. */
#define ROLL_FIRST	100.0f

/* Where the scroller's thumb is drawn over its right side, which the pictures compared leave out. */
#define ROLL_THUMB_LEFT	480U
#define ROLL_THUMB_RIGHT	500U

/* The keys of the pages of these cases (the a and b of every page hold the view's thread up). */
#define ROLL_SCRIPT \
	"var s=document.getElementById('s');" \
	"var spin=function(m){var t=Date.now();while(Date.now()-t<m);};" \
	"if(e.key=='q'){spin(800);s.scrollTop=2000;return;}" \
	"if(e.key=='p'){spin(800);for(var i=0;i<5;i++){var d=document.createElement('div');d.style.cssText='height:40px;background:#00ff00';s.insertBefore(d,s.firstChild);}s.scrollTop+=200;return;}" \
	"if(e.key=='k'){spin(800);s.style.overflow='hidden';return;}" \
	"if(e.key=='g'){spin(800);s.parentNode.removeChild(s);return;}" \
	"if(e.key=='x'){spin(800);while(s.children.length>12)s.removeChild(s.lastChild);return;}" \
	"if(e.key=='y'){spin(800);for(var i=200;i<250;i++){var d=document.createElement('div');d.style.cssText='height:40px;background:#'+(0x400000|(i<<8)|(255-i)).toString(16);s.appendChild(d);}return;}" \
	"if(e.key=='i'){window.timer=setInterval(function(){spin(80);},100);return;}" \
	"if(e.key=='t'){window.timer=setInterval(function(){spin(Math.random()*12);},7);return;}" \
	"if(e.key=='o'){clearInterval(window.timer);return;}" \
	"if(e.key=='1'){s.scrollTop=124;return;}" \
	"if(e.key=='2'){s.scrollTop=976;return;}" \
	"if(e.key=='r'){document.title=String(s.scrollTop);return;}" \
	"if(e.key=='c'){document.getElementById('o').style.background='#ff0000';return;}"

/* Writes one row, numbered. */
static void
roll_row(FILE *file, int index)
{
	unsigned color;

	color = 0x400000U | ((unsigned)index << 8) | (255U - (unsigned)index);
	fprintf(file, "<div data-i=\"%d\" style=\"height:%dpx;background:#%06x\"></div>", index, ROLL_ROW, color);
}

static void
roll_rows(FILE *file, int from, int to)
{
	int index;

	for (index = from; index < to; index++)
		roll_row(file, index);
}

/* The scroller of the style given with its rows, and a box beside it. */
static void
roll_box(FILE *file, const char *style, const char *first, const char *last)
{
	fprintf(file, "<div id=\"s\" style=\"%s\">%s", style, first);
	roll_rows(file, 0, ROLL_ROWS);
	fprintf(file, "%s</div>", last);
	fputs("<div id=\"o\" style=\"position:absolute;left:520px;top:0;width:50px;height:50px;background:#000000\"></div>", file);
}

static void
roll_plain(FILE *file)
{
	roll_box(file, ROLL_BOX, "", "");
}

/* Sections of ten rows, each with a heading that sticks. */
static void
roll_sticky(FILE *file)
{
	int section;

	fputs("<div id=\"s\" style=\"" ROLL_BOX "\">", file);
	for (section = 0; section < ROLL_ROWS / 10; section++) {
		fputs("<section><div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div>", file);
		roll_rows(file, section * 10, section * 10 + 10);
		fputs("</section>", file);
	}
	fputs("</div>", file);
}

static void
roll_sticky_own(FILE *file)
{
	roll_box(file, ROLL_BOX, "<div style=\"position:sticky;top:0;height:30px;background:#ff8800\"></div>",
	    "<div style=\"position:sticky;bottom:0;height:30px;background:#8800ff\"></div>");
}

static void
roll_round(FILE *file)
{
	roll_box(file, ROLL_BOX ";border-radius:20px;box-shadow:0 0 12px #000", "", "");
}

/* A scroller inside the scroller, with a sticky box of its own. */
static void
roll_inner(FILE *file)
{
	int index;

	fputs("<div id=\"s\" style=\"" ROLL_BOX "\">", file);
	roll_rows(file, 0, 6);
	fputs("<div id=\"n\" style=\"height:150px;overflow:auto\"><div style=\"position:sticky;top:0;height:20px;background:#ff8800\"></div>", file);
	for (index = 0; index < 20; index++)
		roll_row(file, index);
	fputs("</div>", file);
	roll_rows(file, 6, ROLL_ROWS);
	fputs("</div><script>document.getElementById('n').scrollTop=60;</script>", file);
}

static void
roll_reverse(FILE *file)
{
	int index;

	fputs("<div id=\"s\" style=\"" ROLL_BOX ";display:flex;flex-direction:column-reverse\">", file);
	for (index = 0; index < ROLL_ROWS; index++)
		fprintf(file, "<div style=\"flex:none;height:%dpx;background:#%06x\"></div>", ROLL_ROW, (unsigned)band_color(index));
	fputs("</div>", file);
}

static void
roll_frame_fixed(FILE *file)
{
	fputs("<div style=\"position:fixed;left:0;top:20px;width:500px;height:400px\">", file);
	roll_box(file, ROLL_BOX, "", "");
	fputs("</div><div style=\"height:3000px\"></div>", file);
}

static void
roll_frame_sticky(FILE *file)
{
	fputs("<div style=\"height:100px\"></div><div style=\"position:sticky;top:10px;width:500px;height:320px\">", file);
	roll_box(file, "width:500px;height:300px;overflow:auto", "", "");
	fputs("</div><div style=\"height:3000px\"></div>", file);
}

/* Rows painted as layers, and rows in a translucent box. */
static void
roll_layers(FILE *file)
{
	int index;

	fputs("<div id=\"s\" style=\"" ROLL_BOX "\">", file);
	roll_rows(file, 0, 4);
	for (index = 4; index < 9; index++)
		fprintf(file, "<div style=\"position:relative;z-index:1;height:%dpx;background:#%06x\"></div>", ROLL_ROW, (unsigned)band_color(index));
	fputs("<div style=\"opacity:.5\">", file);
	roll_rows(file, 9, 13);
	fputs("</div>", file);
	roll_rows(file, 13, ROLL_ROWS);
	fputs("</div>", file);
}

static void
roll_filtered(FILE *file)
{
	roll_box(file, ROLL_BOX ";filter:grayscale(1)", "", "");
}

static void
roll_listener(FILE *file)
{
	roll_box(file, ROLL_BOX, "", "");
	fputs("<script>document.getElementById('s').addEventListener('wheel',function(){},{passive:false});</script>", file);
}

static void
roll_passive(FILE *file)
{
	roll_box(file, ROLL_BOX, "", "");
	fputs("<script>document.getElementById('s').addEventListener('wheel',function(){},{passive:true});</script>", file);
}

static void
roll_unanchored(FILE *file)
{
	roll_box(file, ROLL_BOX ";overflow-anchor:none", "", "");
}

static void
roll_clicked(FILE *file)
{
	roll_box(file, ROLL_BOX, "", "");
	fputs("<script>document.getElementById('s').addEventListener('click',function(e){document.title='row '+e.target.dataset.i;});</script>", file);
}

static void
roll_two(FILE *file)
{
	fputs("<div id=\"s\" style=\"position:absolute;left:0;top:0;width:240px;height:300px;overflow:auto\">", file);
	roll_rows(file, 0, ROLL_ROWS);
	fputs("</div><div style=\"position:absolute;left:250px;top:0;width:240px;height:300px;overflow:auto\">", file);
	roll_rows(file, 0, ROLL_ROWS);
	fputs("</div>", file);
}

static void
roll_other(FILE *file)
{
	int next;

	next = 0;
	bands(file, &next, 20);
}

/* Reads from a picture how far the scroller of the plain rows is scrolled, or -1. */
static int
roll_at(const uint32_t *picture)
{
	uint32_t color;
	uint32_t other;
	unsigned y;
	unsigned row;

	color = picture[10] & 0xFFFFFFU;
	row = (color >> 8) & 255U;
	if ((color >> 16) != 0x40U || (color & 255U) != 255U - row)
		return -1;
	for (y = 1; y < 300U; y++) {
		other = picture[y * WIDTH + 10U] & 0xFFFFFFU;
		if (other == color)
			continue;
		if (other != (0x400000U | ((row + 1U) << 8) | (255U - row - 1U)))
			return -1;
		return (int)((row + 1U) * ROLL_ROW) - (int)y;
	}
	return -1;
}

/* Paints over the columns of a picture where a thumb is drawn. */
static void
roll_hide(uint32_t *picture, unsigned left, unsigned right)
{
	unsigned x;
	unsigned y;

	for (y = 0; y < HEIGHT; y++)
		for (x = left; x < right; x++)
			picture[y * WIDTH + x] = 0xFF00FF00U;
}

/* Two pictures the same but for the thumb's columns. */
static void
roll_same(uint32_t *left, uint32_t *right, const char *name, const char *what)
{
	char text[512];

	roll_hide(left, ROLL_THUMB_LEFT, ROLL_THUMB_RIGHT);
	roll_hide(right, ROLL_THUMB_LEFT, ROLL_THUMB_RIGHT);
	snprintf(text, sizeof(text), "roll %s: %s", name, what);
	check_same(left, right, text);
}

static void
roll_check(const char *name, int condition, const char *what)
{
	char text[512];

	snprintf(text, sizeof(text), "roll %s: %s", name, what);
	check(condition, text);
}

/* The scroller's place read from a picture is the one expected. */
static void
roll_expect(const char *name, const uint32_t *picture, int expected, const char *what)
{
	int at;

	at = roll_at(picture);
	if (at != expected)
		printf("  roll %s: %s: at %d, expected %d\n", name, what, at, expected);
	roll_check(name, at == expected, what);
}

/* Writes a page of these cases into the directory and shows it in a new view at a scale.  Returns NULL when it could not. */
static struct browser_view *
roll_view(const struct browser_fonts *fonts, const char *directory, const char *name, page_writer write, double scale)
{
	struct browser_view *view;
	char path[1100];
	FILE *file;
	int error;

	snprintf(path, sizeof(path), "%s/roll-%s.html", directory, name);
	file = fopen(path, "w");
	check(file != NULL, "roll: the page is written");
	if (file == NULL)
		return NULL;
	page_head(file, ROLL_SCRIPT, "");
	write(file);
	page_tail(file);
	check(fclose(file) == 0, "roll: the page is closed");
	error = make_view(&view, fonts);
	check(error == 0, "roll: view made");
	if (error != 0)
		return NULL;
	if (scale != 1.0)
		check(browser_view_resize_scaled(view, WIDTH, HEIGHT, scale) == 0, "roll: view scaled");
	error = browser_view_load(view, path);
	check(error == 0, "roll: view loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "roll: the page is shown");
	quiesce(view);
	return view;
}

/* Moves the gesture's scroller by a distance, the view's thread left to itself. */
static void
roll_by(struct browser_view *view, uint32_t gesture, float dy)
{
	check(browser_view_scroll_by(view, gesture, 0.0f, dy) == 0, "roll: the move is queued");
}

/* Moves and waits until the frame of the move is committed. */
static void
roll_by_settled(struct browser_view *view, uint32_t gesture, float dy)
{
	roll_by(view, gesture, dy);
	usleep(50000);
	quiesce(view);
}

/* Begins a gesture at a place of the view (a touch pad's with pad), waits for its answer, and moves once when a first distance is given. */
static void
roll_begin(struct browser_view *view, uint32_t gesture, int pad, float x, float y, float first)
{
	struct browser_scroll_target target;
	double end;
	float toward;
	int answered;

	/* The distance it begins toward only chooses the scroller. */
	toward = first != 0.0f ? first : 24.0f;
	if (pad)
		check(browser_view_scroll_begin_pad(view, gesture, x, y, 0.0f, toward) == 0, "roll: a pad's gesture begins");
	else
		check(browser_view_scroll_begin(view, gesture, x, y, 0.0f, toward) == 0, "roll: a gesture begins");
	end = now_ms() + DONE_LIMIT_MS;
	answered = 0;
	while (!answered && now_ms() < end) {
		browser_view_process(view);
		answered = browser_view_scroll_target(view, gesture, &target) == 1;
		usleep(2000);
	}
	check(answered, "roll: the gesture is answered");
	quiesce(view);
	if (first != 0.0f)
		roll_by_settled(view, gesture, first);
}

/* Lets the view's thread finish what holds it up, with no input more, and waits for its frames. */
static void
roll_quiet(struct browser_view *view)
{
	(void)wait_for(view, script_idle, DONE_LIMIT_MS);
	usleep(50000);
	quiesce(view);
}

/* Waits until the view shows the page of a file, and then its frames. */
static void
roll_arrive(struct browser_view *view, const char *file)
{
	const char *url;
	double end;

	end = now_ms() + DONE_LIMIT_MS;
	do {
		browser_view_process(view);
		url = browser_view_url(view);
		usleep(2000);
	} while ((url == NULL || strstr(url, file) == NULL) && now_ms() < end);
	check(url != NULL && strstr(url, file) != NULL, "roll: the view arrives at the page");
	roll_quiet(view);
}

/* Reads the scroller's place from the page (the r key writes it as the title). */
static int
roll_place_of(struct browser_view *view)
{
	const char *title;
	double end;

	inner_key(view, "r", "KeyR");
	quiesce(view);
	end = now_ms() + DONE_LIMIT_MS;
	while (now_ms() < end) {
		browser_view_process(view);
		title = browser_view_title(view);
		if (title != NULL && title[0] >= '0' && title[0] <= '9')
			return atoi(title);
		usleep(2000);
	}
	return -1;
}

/* While the thread is held up: moves of a distance, one drawing; then caught up: the two pictures are the same and the drawing moved the scroller. */
static void
roll_ahead_of(struct browser_view *view, const char *name, uint32_t gesture, int count, float dy, uint32_t *ahead, uint32_t *caught)
{
	long long before;
	long long after;
	int index;

	roll_check(name, busy(view), "the view's thread is held up");
	before = stat_of(view, "scroll.inner.count");
	for (index = 0; index < count; index++)
		roll_by(view, gesture, dy);
	roll_check(name, render(view, ahead) == 0, "the frame is drawn");
	roll_check(name, script_running(view), "the drawing went ahead of the view's thread");
	after = stat_of(view, "scroll.inner.count");
	roll_check(name, before >= 0 && after > before, "the drawing moved the scroller ahead of the page");
	shot_caught(view, caught);
	roll_same(ahead, caught, name, "the picture once the page caught up");
}

/* Ahead, ten moves drawn one by one; and the same of a finger's gesture. */
static void
test_roll_ahead(const struct browser_fonts *fonts, const char *directory, const char *name, int pad, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	unsigned woken;
	int index;

	view = roll_view(fonts, directory, name, roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, pad, 200.0f, 200.0f, ROLL_FIRST);
	roll_check(name, busy(view), "the view's thread is held up");
	woken = wakes();
	for (index = 1; index <= 10; index++) {
		roll_by(view, 1, 24.0f);
		roll_check(name, render(view, a) == 0, "the frame is drawn");
		roll_expect(name, a, 100 + 24 * index, "the drawing moves with each move");
	}
	roll_check(name, wakes() - woken >= 10U, "the drawing thread is woken for each move");
	roll_check(name, script_running(view), "the drawing went ahead of the view's thread");
	roll_check(name, stat_of(view, "scroll.inner.count") >= 10, "the drawings moved the scroller ahead");
	shot_caught(view, b);
	roll_expect(name, b, 340, "the page caught up");
	roll_same(a, b, name, "the picture once the page caught up");
	browser_view_destroy(view);
}

/* The first move of a scroller not moved yet waits for the page. */
static void
test_roll_first(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b, uint32_t *c)
{
	struct browser_view *view;

	view = roll_view(fonts, directory, "first", roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, 0.0f);
	check(render(view, c) == 0, "roll first: drawn");
	roll_check("first", busy(view), "the view's thread is held up");
	roll_by(view, 1, 24.0f);
	check(render(view, a) == 0, "roll first: drawn while held up");
	roll_same(a, c, "first", "the drawing waits for the page");
	shot_caught(view, b);
	roll_expect("first", b, 24, "the page moved");
	browser_view_destroy(view);
}

/* A second gesture on the same scroller moves it ahead from its first move. */
static void
test_roll_again(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;

	view = roll_view(fonts, directory, "again", roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	check(browser_view_scroll_end(view, 1) == 0, "roll again: ends");
	roll_begin(view, 2, 1, 200.0f, 200.0f, 0.0f);
	roll_ahead_of(view, "again", 2, 1, 24.0f, a, b);
	roll_expect("again", a, 124, "the first move of the gesture is drawn");
	browser_view_destroy(view);
}

/* A move past an end is dropped, and the way back moves at once. */
static void
test_roll_ends(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	int end;

	view = roll_view(fonts, directory, "ends", roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	roll_by_settled(view, 1, -100.0f);
	roll_check("ends", busy(view), "the view's thread is held up");
	roll_by(view, 1, -50.0f);
	roll_by(view, 1, 30.0f);
	check(render(view, a) == 0, "roll ends: drawn");
	roll_expect("ends", a, 30, "the top");
	shot_caught(view, b);
	roll_same(a, b, "ends", "the top, once the page caught up");
	end = ROLL_ROWS * ROLL_ROW - 300;
	roll_by_settled(view, 1, 10000.0f);
	roll_check("ends", busy(view), "the view's thread is held up at the bottom");
	roll_by(view, 1, 50.0f);
	roll_by(view, 1, -30.0f);
	check(render(view, a) == 0, "roll ends: drawn at the bottom");
	roll_expect("ends", a, end - 30, "the bottom");
	shot_caught(view, b);
	roll_same(a, b, "ends", "the bottom, once the page caught up");
	browser_view_destroy(view);
}

/* The shapes the scroller may have: the drawing ahead is the picture the page then makes. */
static void
test_roll_shape(const struct browser_fonts *fonts, const char *directory, const char *name, page_writer write, float y, float first, float dy, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;

	view = roll_view(fonts, directory, name, write, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, y, first);
	roll_ahead_of(view, name, 1, 5, dy, a, b);
	browser_view_destroy(view);
}

/* At a scale that gives fractions of pixels: the pictures may differ a little; the one once caught up stays. */
static void
test_roll_frac(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	unsigned first;
	int index;

	view = roll_view(fonts, directory, "frac", roll_plain, 1.5);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	roll_check("frac", busy(view), "the view's thread is held up");
	for (index = 0; index < 7; index++)
		roll_by(view, 1, 10.3f);
	check(render(view, a) == 0, "roll frac: drawn");
	shot_caught(view, b);
	printf("  roll frac: %u pixels differ\n", differ(a, b, &first));
	pass_time(view, 100.0);
	check(render(view, a) == 0, "roll frac: drawn again");
	roll_same(a, b, "frac", "nothing moves once caught up");
	browser_view_destroy(view);
}

/* A scroller the drawing may not move, and a listener that may cancel the wheel of a pad: the drawing waits for the page. */
static void
test_roll_waits(const struct browser_fonts *fonts, const char *directory, const char *name, page_writer write, int pad, int waits, uint32_t *a, uint32_t *b, uint32_t *c)
{
	struct browser_view *view;
	unsigned first;

	view = roll_view(fonts, directory, name, write, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, pad, 200.0f, 200.0f, ROLL_FIRST);
	check(render(view, c) == 0, "roll waits: drawn");
	roll_check(name, busy(view), "the view's thread is held up");
	roll_by(view, 1, 24.0f);
	check(render(view, a) == 0, "roll waits: drawn while held up");
	shot_caught(view, b);
	if (waits) {
		roll_same(a, c, name, "the drawing waits for the page");
		roll_hide(b, ROLL_THUMB_LEFT, ROLL_THUMB_RIGHT);
		roll_check(name, differ(a, b, &first) != 0, "the page moved");
	} else {
		roll_expect(name, a, 124, "the drawing moves ahead");
		roll_same(a, b, name, "the picture once the page caught up");
	}
	browser_view_destroy(view);
}

/* The script's scroll wins, and only the moves not run yet are added to it. */
static void
test_roll_script(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	int index;

	view = roll_view(fonts, directory, "script-set", roll_plain, 1.0);
	if (view != NULL) {
		roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
		roll_check("script-set", busy_key(view, "q", "KeyQ"), "the view's thread is held up");
		for (index = 0; index < 5; index++)
			roll_by(view, 1, 24.0f);
		check(render(view, a) == 0, "roll script-set: drawn");
		shot_caught(view, b);
		roll_expect("script-set", b, 2120, "the script's place and the moves");
		browser_view_destroy(view);
	}
	view = roll_view(fonts, directory, "prepend", roll_unanchored, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	roll_check("prepend", busy_key(view, "p", "KeyP"), "the view's thread is held up");
	for (index = 0; index < 5; index++)
		roll_by(view, 1, 24.0f);
	check(render(view, a) == 0, "roll prepend: drawn");
	shot_caught(view, b);
	roll_same(a, b, "prepend", "the picture once the page caught up");
	browser_view_destroy(view);
}

/* What the moves went to is gone or does not take them: the picture comes to the page's, with no input more. */
static void
test_roll_left(const struct browser_fonts *fonts, const char *directory, const char *name, const char *key, const char *code, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	char other[1100];
	int index;

	/* The view that was held up with moves queued. */
	view = roll_view(fonts, directory, name, roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	snprintf(other, sizeof(other), "%s/roll-other.html", directory);
	if (key != NULL)
		roll_check(name, busy_key(view, key, code), "the view's thread is held up");
	else
		roll_check(name, busy(view), "the view's thread is held up");
	for (index = 0; index < 5; index++)
		roll_by(view, 1, 24.0f);
	check(render(view, a) == 0, "roll: drawn ahead");
	if (strcmp(name, "zoom") == 0)
		check(browser_view_resize_scaled(view, WIDTH, HEIGHT, 1.5) == 0, "roll zoom: scaled");
	if (strcmp(name, "navigate") == 0 || strcmp(name, "back") == 0)
		check(browser_view_load(view, other) == 0, "roll navigate: loads");
	roll_quiet(view);
	if (strcmp(name, "navigate") == 0)
		roll_arrive(view, "roll-other.html");
	if (strcmp(name, "back") == 0) {
		roll_arrive(view, "roll-other.html");
		check(browser_view_go(view, -1) == 0, "roll back: goes back");
		roll_arrive(view, "roll-back.html");
	}
	check(render(view, a) == 0, "roll: the quiet frame is drawn");
	browser_view_destroy(view);

	/* A view brought to the same state with no moves left behind. */
	view = roll_view(fonts, directory, name, roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	if (key != NULL) {
		inner_key(view, key, code);
	} else {
		roll_by_settled(view, 1, 120.0f);
	}
	roll_quiet(view);
	if (strcmp(name, "zoom") == 0)
		check(browser_view_resize_scaled(view, WIDTH, HEIGHT, 1.5) == 0, "roll zoom: scaled");
	if (strcmp(name, "navigate") == 0 || strcmp(name, "back") == 0)
		check(browser_view_load(view, other) == 0, "roll navigate: loads");
	roll_quiet(view);
	if (strcmp(name, "navigate") == 0)
		roll_arrive(view, "roll-other.html");
	if (strcmp(name, "back") == 0) {
		roll_arrive(view, "roll-other.html");
		check(browser_view_go(view, -1) == 0, "roll back: goes back");
		roll_arrive(view, "roll-back.html");
	}
	check(render(view, b) == 0, "roll: the reference frame is drawn");
	roll_same(a, b, name, "the picture comes to the page's");
	browser_view_destroy(view);
}

/*
 * The script that holds the thread up changes how far the scroller goes while
 * moves wait: rows at the bottom removed (the moves pass the new end) or added
 * (the moves pass the old end).  The picture goes to the page's place in one
 * step, and nothing of the old moves is left.
 */
static void
test_roll_resize(
	const struct browser_fonts *fonts,
	const char *directory,
	int grows,
	uint32_t *a,
	uint32_t *b)
{
	struct browser_view *view;
	const char *name;
	const char *key;
	const char *code;
	float first;
	double end;
	int start;
	int reached;
	int expected;
	int at;
	int last;
	int changes;
	int back;
	int index;

	name = grows ? "grow" : "shrink";
	key = grows ? "y" : "x";
	code = grows ? "KeyY" : "KeyX";
	first = grows ? 7600.0f : ROLL_FIRST;
	start = (int)first;
	view = roll_view(fonts, directory, name, roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, first);

	/* Held up: the drawing moves within what the scroller went to before. */
	roll_check(name, busy_key(view, key, code), "the view's thread is held up");
	last = start;
	for (index = 1; index <= 5; index++) {
		roll_by(view, 1, 24.0f);
		check(render(view, a) == 0, "roll resize: drawn ahead");
		last = start + 24 * index;
		if (grows && last > ROLL_ROWS * ROLL_ROW - 300)
			last = ROLL_ROWS * ROLL_ROW - 300;
		roll_expect(name, a, last, "the drawing ahead of the held up page");
	}
	roll_check(name, script_running(view), "the drawing went ahead of the view's thread");

	/* Let go: each picture until the page has run everything, which may move once, one way. */
	reached = grows ? start + 120 : 12 * ROLL_ROW - 300;
	changes = 0;
	back = 0;
	end = now_ms() + 2000.0;
	while (now_ms() < end) {
		browser_view_process(view);
		check(render(view, a) == 0, "roll resize: drawn");
		at = roll_at(a);
		if (at != last) {
			changes++;
			if (grows ? at < last : at > last)
				back++;
			if (at != reached)
				printf("  roll %s: drawn at %d on the way\n", name, at);
			last = at;
		}
		usleep(3000);
	}
	printf("  roll %s: %d changes, the last at %d\n", name, changes, last);
	roll_check(name, changes <= 1 && back == 0, "the picture goes to its place once, one way");
	roll_quiet(view);
	(void)browser_view_key(view, key, code, key, 0, 0, 0);
	roll_quiet(view);
	check(render(view, a) == 0, "roll resize: drawn once quiet");
	roll_expect(name, a, reached, "the new place");
	roll_check(name, roll_place_of(view) == reached, "the page is there too");

	/* Held up again: at the new end the same way goes nowhere (a grown one goes on), and the way back moves at once. */
	check(render(view, a) == 0, "roll resize: drawn before more moves");
	roll_check(name, busy(view), "the view's thread is held up again");
	expected = reached;
	for (index = 0; index < 3; index++) {
		roll_by(view, 1, 24.0f);
		if (grows)
			expected += 24;
		check(render(view, a) == 0, "roll resize: drawn again ahead");
		roll_expect(name, a, expected, "more moves the same way");
	}
	roll_by(view, 1, -24.0f);
	expected -= 24;
	check(render(view, a) == 0, "roll resize: drawn the way back");
	roll_expect(name, a, expected, "the way back moves at once");
	shot_caught(view, b);
	roll_expect(name, b, expected, "the page caught up");
	roll_same(a, b, name, "the picture once the page caught up");
	browser_view_destroy(view);
}

/* Two scrollers: a gesture on one and then on the other, both queued while held up. */
static void
test_roll_two(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b, uint32_t *c)
{
	struct browser_view *view;
	int queued;

	for (queued = 1; queued >= 0; queued--) {
		view = roll_view(fonts, directory, "two", roll_two, 1.0);
		if (view == NULL)
			return;
		roll_begin(view, 1, 1, 100.0f, 200.0f, ROLL_FIRST);
		if (queued)
			roll_check("two", busy(view), "the view's thread is held up");
		roll_by(view, 1, 24.0f);
		check(browser_view_scroll_end(view, 1) == 0, "roll two: ends");
		check(browser_view_scroll_begin_pad(view, 2, 350.0f, 200.0f, 0.0f, 24.0f) == 0, "roll two: begins");
		roll_by(view, 2, 24.0f);
		check(render(view, c) == 0, "roll two: drawn");
		if (queued) {
			shot_caught(view, a);
		} else {
			roll_quiet(view);
			check(render(view, b) == 0, "roll two: the reference is drawn");
		}
		browser_view_destroy(view);
	}
	roll_hide(a, 220U, 240U);
	roll_hide(b, 220U, 240U);
	roll_hide(a, 470U, 490U);
	roll_hide(b, 470U, 490U);
	check_same(a, b, "roll two: both scrollers are where the page has them");
}

/* Far past what is painted: the drawing goes on, and a press then lands on the row the picture shows. */
static void
test_roll_edge(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b, uint32_t *c)
{
	struct browser_view *view;
	const char *title;
	long long edges;
	double end;
	int index;

	view = roll_view(fonts, directory, "edge", roll_clicked, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	edges = stat_of(view, "scroll.inner.edge.count");
	roll_check("edge", busy(view), "the view's thread is held up");
	for (index = 0; index < 10; index++)
		roll_by(view, 1, 300.0f);
	check(render(view, a) == 0, "roll edge: drawn");
	roll_check("edge", stat_of(view, "scroll.inner.edge.count") > edges, "the drawing is counted past what is painted");
	check(browser_view_pointer_button(view, 200.0f, 200.0f, BROWSER_BUTTON_PRIMARY, 1, 0) == 0, "roll edge: pressed");
	check(browser_view_pointer_button(view, 200.0f, 200.0f, BROWSER_BUTTON_PRIMARY, 0, 0) == 0, "roll edge: released");
	shot_caught(view, b);
	end = now_ms() + DONE_LIMIT_MS;
	do {
		browser_view_process(view);
		title = browser_view_title(view);
		usleep(2000);
	} while ((title == NULL || strncmp(title, "row ", 4) != 0) && now_ms() < end);
	roll_check("edge", title != NULL && strcmp(title, "row 82") == 0, "the press lands on the row shown");
	if (title != NULL && strcmp(title, "row 82") != 0)
		printf("  roll edge: title %s\n", title);
	roll_expect("edge", b, 3100, "the page went the whole way");
	browser_view_destroy(view);
	view = roll_view(fonts, directory, "edge", roll_clicked, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	roll_by_settled(view, 1, 3000.0f);
	check(render(view, c) == 0, "roll edge: the reference is drawn");
	roll_same(b, c, "edge", "the picture once the page caught up");
	browser_view_destroy(view);
}

/* The items of the latest frame's list. */
static long long
roll_items(struct browser_view *view, uint32_t *picture)
{
	check(render(view, picture) == 0, "roll room: drawn");
	return stat_of(view, "list.items.count");
}

/* Just after a move, more is painted the way it goes; a second later, as much as for any scroller. */
static void
test_roll_room(const struct browser_fonts *fonts, const char *directory, float first, float dy, const char *key, const char *code, uint32_t *a)
{
	struct browser_view *view;
	long long moved;
	long long later;
	long long still;

	view = roll_view(fonts, directory, "room", roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, first);
	/* The list's count is set at most once a second. */
	pass_time(view, 1500.0);
	roll_by_settled(view, 1, dy);
	moved = roll_items(view, a);
	pass_time(view, 2000.0);
	inner_key(view, "c", "KeyC");
	roll_quiet(view);
	later = roll_items(view, a);
	browser_view_destroy(view);
	view = roll_view(fonts, directory, "room", roll_plain, 1.0);
	if (view == NULL)
		return;
	inner_key(view, key, code);
	pass_time(view, 1500.0);
	inner_key(view, "c", "KeyC");
	roll_quiet(view);
	still = roll_items(view, a);
	browser_view_destroy(view);
	printf("  roll room %.0f: %lld items just after the move, %lld later, %lld without a move\n", dy, moved, later, still);
	/* Beyond the thumb's items, whole rows more are painted. */
	roll_check("room", moved >= later + 4, "more is painted just after the move");
	roll_check("room", later == still, "no more is painted later");
}

/* A random walk of moves while the page's script holds the thread up now and then: once quiet, the picture is where the page is. */
static void
test_roll_stress(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	unsigned seed;
	long long moved;
	double next_draw;
	int index;
	int at;
	int place;

	view = roll_view(fonts, directory, "stress", roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	inner_key(view, "t", "KeyT");
	seed = 20260101U;
	next_draw = now_ms();
	for (index = 0; index < 2000; index++) {
		roll_by(view, 1, (float)((int)(rand_r(&seed) % 81U) - 40));
		usleep((rand_r(&seed) % 4U) * 1000U);
		browser_view_process(view);
		if (now_ms() >= next_draw) {
			check(render(view, a) == 0, "roll stress: drawn");
			next_draw += 16.0;
		}
	}
	inner_key(view, "o", "KeyO");
	usleep(200000);
	roll_quiet(view);
	check(render(view, a) == 0, "roll stress: drawn once quiet");
	at = roll_at(a);
	moved = stat_of(view, "scroll.inner.count");
	place = roll_place_of(view);
	check(render(view, a) == 0, "roll stress: drawn at the end");
	printf("  roll stress: drawn at %d (first %d), the page at %d, %lld drawings ahead\n", roll_at(a), at, place, moved);
	roll_check("stress", roll_at(a) == place, "the picture is where the page is");
	roll_check("stress", at == place, "it was there once quiet");
	memcpy(b, a, PIXELS * sizeof(uint32_t));
	moved = stat_of(view, "scroll.inner.count");
	pass_time_drawing(view, 1000.0, a);
	check(render(view, a) == 0, "roll stress: drawn a second later");
	roll_check("stress", stat_of(view, "scroll.inner.count") == moved, "no more drawings go ahead");
	roll_same(a, b, "stress", "nothing moves any more");
	browser_view_destroy(view);
}

/* A glide of a touch pad while the page's script holds the thread up most of the time: every drawing moves. */
static void
test_roll_glide(const struct browser_fonts *fonts, const char *directory, uint32_t *a, uint32_t *b)
{
	struct browser_view *view;
	long long before;
	long long after;
	unsigned woken;
	int sum;
	int distance;
	int index;
	int at;
	int last;
	int moved;
	int wrong;

	view = roll_view(fonts, directory, "glide", roll_plain, 1.0);
	if (view == NULL)
		return;
	roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
	inner_key(view, "i", "KeyI");
	usleep(30000);
	before = stat_of(view, "scroll.inner.count");
	woken = wakes();
	sum = 100;
	last = 100;
	moved = 0;
	wrong = 0;
	for (index = 0; index < 150; index++) {
		distance = 24 - index * 23 / 149;
		sum += distance;
		roll_by(view, 1, (float)distance);
		check(render(view, a) == 0, "roll glide: drawn");
		at = roll_at(a);
		if (at != sum)
			wrong++;
		if (at != last)
			moved++;
		last = at;
		usleep(16000);
		browser_view_process(view);
	}
	woken = wakes() - woken;
	after = stat_of(view, "scroll.inner.count");
	printf("  roll glide: %d of 150 pictures moved, %d not where expected, %u wakes, %lld drawings ahead\n", moved, wrong, woken, after - before);
	roll_check("glide", wrong == 0, "every picture is where the moves so far put it");
	roll_check("glide", woken >= 150U, "the drawing thread is woken for each move");
	roll_check("glide", after - before >= 75, "most drawings go ahead of the page");
	inner_key(view, "o", "KeyO");
	check(browser_view_scroll_end(view, 1) == 0, "roll glide: ends");
	usleep(200000);
	roll_quiet(view);
	check(render(view, b) == 0, "roll glide: drawn once quiet");
	roll_expect("glide", b, sum, "the picture stays");
	roll_check("glide", roll_place_of(view) == sum, "the page is there too");
	browser_view_destroy(view);
}

/* One page drawn on the GPU: ahead of the held up page and once it caught up, the same; and the CPU's agrees. */
static void
test_roll_gpu(const struct browser_fonts *fonts, const char *directory, const char *name, page_writer write)
{
	struct browser_offscreen *offscreen;
	struct browser_gpu_failure failure;
	struct browser_gpu gpu;
	struct browser_target target;
	struct browser_view *view;
	char text[512];
	uint32_t *a;
	uint32_t *b;
	uint32_t *cpu;
	int index;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	cpu = calloc(PIXELS, sizeof(uint32_t));
	view = NULL;
	if (a != NULL && b != NULL && cpu != NULL)
		view = roll_view(fonts, directory, name, write, 1.0);
	memset(&failure, 0, sizeof(failure));
	if (view != NULL && browser_offscreen_create(WIDTH, HEIGHT, &offscreen, &failure) == 0) {
		browser_offscreen_target(offscreen, &gpu, &target);
		browser_view_set_gpu(view, &gpu);
		roll_begin(view, 1, 1, 200.0f, 200.0f, ROLL_FIRST);
		check(render_gpu(view, offscreen, &gpu, &target, a) == 0, "roll gpu: drawn");
		roll_check(name, busy(view), "the view's thread is held up (gpu)");
		for (index = 0; index < 5; index++)
			roll_by(view, 1, 24.0f);
		check(render_gpu(view, offscreen, &gpu, &target, a) == 0, "roll gpu: drawn ahead");
		roll_check(name, script_running(view), "the drawing went ahead of the view's thread (gpu)");
		shot_caught(view, cpu);
		check(render_gpu(view, offscreen, &gpu, &target, b) == 0, "roll gpu: drawn caught up");
		check(render(view, cpu) == 0, "roll gpu: drawn by the CPU");
		roll_same(a, b, name, "the GPU's pictures");
		roll_hide(cpu, ROLL_THUMB_LEFT, ROLL_THUMB_RIGHT);
		snprintf(text, sizeof(text), "roll %s on the GPU", name);
		check_close(b, cpu, text);
		browser_view_set_gpu(view, NULL);
		browser_offscreen_destroy(offscreen);
	} else {
		check(0, "roll gpu: the view and the offscreen image are made");
	}
	if (view != NULL)
		browser_view_destroy(view);
	free(a);
	free(b);
	free(cpu);
}

static void
test_roll(const struct browser_fonts *fonts, const char *directory)
{
	char other[1100];
	uint32_t *a;
	uint32_t *b;
	uint32_t *c;

	a = calloc(PIXELS, sizeof(uint32_t));
	b = calloc(PIXELS, sizeof(uint32_t));
	c = calloc(PIXELS, sizeof(uint32_t));
	if (a == NULL || b == NULL || c == NULL) {
		check(0, "memory for the pictures");
		free(a);
		free(b);
		free(c);
		return;
	}
	snprintf(other, sizeof(other), "%s/roll-other.html", directory);
	check(write_case(directory, "roll-other", roll_other) == 0, "roll: the other page is written");
	test_roll_ahead(fonts, directory, "ahead", 1, a, b);
	test_roll_ahead(fonts, directory, "finger", 0, a, b);
	test_roll_first(fonts, directory, a, b, c);
	test_roll_again(fonts, directory, a, b);
	test_roll_ends(fonts, directory, a, b);
	test_roll_shape(fonts, directory, "sticky", roll_sticky, 200.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_shape(fonts, directory, "sticky-own", roll_sticky_own, 200.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_shape(fonts, directory, "round", roll_round, 200.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_shape(fonts, directory, "inner", roll_inner, 50.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_shape(fonts, directory, "reverse", roll_reverse, 200.0f, -ROLL_FIRST, -24.0f, a, b);
	test_roll_shape(fonts, directory, "frame-fixed", roll_frame_fixed, 200.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_shape(fonts, directory, "frame-sticky", roll_frame_sticky, 200.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_shape(fonts, directory, "layers", roll_layers, 200.0f, ROLL_FIRST, 24.0f, a, b);
	test_roll_frac(fonts, directory, a, b);
	test_roll_waits(fonts, directory, "refused", roll_filtered, 1, 1, a, b, c);
	test_roll_waits(fonts, directory, "listener", roll_listener, 1, 1, a, b, c);
	test_roll_waits(fonts, directory, "listener-finger", roll_listener, 0, 0, a, b, c);
	test_roll_waits(fonts, directory, "passive", roll_passive, 1, 0, a, b, c);
	test_roll_script(fonts, directory, a, b);
	test_roll_left(fonts, directory, "stuck", "k", "KeyK", a, b);
	test_roll_left(fonts, directory, "gone", "g", "KeyG", a, b);
	test_roll_left(fonts, directory, "zoom", NULL, NULL, a, b);
	test_roll_left(fonts, directory, "navigate", NULL, NULL, a, b);
	test_roll_left(fonts, directory, "back", NULL, NULL, a, b);
	test_roll_resize(fonts, directory, 0, a, b);
	test_roll_resize(fonts, directory, 1, a, b);
	test_roll_two(fonts, directory, a, b, c);
	test_roll_edge(fonts, directory, a, b, c);
	test_roll_room(fonts, directory, ROLL_FIRST, 24.0f, "1", "Digit1", a);
	test_roll_room(fonts, directory, 1000.0f, -24.0f, "2", "Digit2", a);
	test_roll_stress(fonts, directory, a, b);
	test_roll_glide(fonts, directory, a, b);
	if (getenv("ASYNC_SCROLL_NO_GPU") == NULL) {
		test_roll_gpu(fonts, directory, "gpu-ahead", roll_plain);
		test_roll_gpu(fonts, directory, "gpu-sticky", roll_sticky);
		test_roll_gpu(fonts, directory, "gpu-round", roll_round);
		test_roll_gpu(fonts, directory, "gpu-layers", roll_layers);
	}
	free(a);
	free(b);
	free(c);
}

/* No band has the color of a thing the pages move (a picture that shows nothing of it could not tell). */
static void
check_colors(void)
{
	unsigned index;
	int band;
	int clash;

	clash = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		for (band = 0; band < BANDS; band++)
			if (band_color(band) == cases[index].color)
				clash = 1;
	check(!clash, "no band has the color of what a page moves");
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char plain[1024];
	char fixed[1024];
	char transition[1024];
	unsigned index;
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
	snprintf(transition, sizeof(transition), "%s/vt.html", argv[1]);
	if (write_page(plain, 0) != 0 || write_page(fixed, 1) != 0 || write_transition(transition) != 0) {
		printf("FAIL: the pages were not written\n");
		return 2;
	}
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		if (write_case(argv[1], cases[index].name, cases[index].write) != 0) {
			printf("FAIL: the page %s was not written\n", cases[index].name);
			return 2;
		}
	}
	if (write_case(argv[1], "frame", page_frame_inside) != 0) {
		printf("FAIL: the page of the frame was not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	check_colors();
	test_plain(&fonts, plain);
	test_fixed(&fonts, fixed);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		test_case(&fonts, argv[1], &cases[index]);
	test_transition(&fonts, transition);
	test_inner(&fonts, argv[1]);
	test_roll(&fonts, argv[1]);
	if (getenv("ASYNC_SCROLL_NO_GPU") == NULL)
		test_gpu(&fonts, argv[1]);

	printf("browser-view-async-scroll-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
