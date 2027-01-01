/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the display list kept across a scroll (libbrowser): in a
 * view of its own threads, with BROWSER_PAINT_FOLLOW=on, a scroll that only
 * moves the fixed and sticky boxes keeps the list, and the drawing moves the
 * boxes by their pins.  The program runs twice: first without the switch,
 * writing what it draws, then with it, comparing each picture with the one of
 * the first run, pixel by pixel.  Pages: a fixed header, a sticky header, a
 * sticky header inside a body drawn with opacity (whose list is not kept),
 * a sticky header with a box whose color the scroll sets (painted apart into
 * the kept list), a page whose script scrolls it on its own, and a fixed
 * header with a text area, whose pixels stay as at its first scroll (the run
 * without the switch draws it elsewhere at a fraction of a pixel, so it is
 * not compared).
 *
 *   browser-paint-follow-host-test BUILD_DIR off|on
 *
 * Run from the repository's root by tests/browser-paint-follow-host-test.sh,
 * which builds libbrowser first and passes it a directory for its pages and
 * pictures.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		600U
#define HEIGHT		400U
#define ROWS		200
#define CELLS		4
#define SHOWN_LIMIT_MS	15000.0
#define DONE_LIMIT_MS	15000.0
#define PIXELS		(WIDTH * HEIGHT)
/* The rows at the top a header's pixels are looked at in. */
#define TOP_ROWS	40U
#define HEADER		0xffdd88U

/* What a page's scrolls are to do with the list. */
enum expect {
	EXPECT_KEPT,
	EXPECT_PAINTED,
	EXPECT_SCRIPT,
	EXPECT_REGION,
	EXPECT_STILL
};

/* A page: its name, the style of its head, what is in the head, its script and what its scrolls are to do. */
struct page_case {
	const char *name;
	const char *style;
	const char *head;
	const char *script;
	enum expect expect;
};

static const struct page_case cases[] = {
	{ "fixed", "#h{position:fixed;top:0;left:0;right:0;background:#fd8;height:40px}", "head", "", EXPECT_KEPT },
	{ "sticky", "#h{position:sticky;top:0;background:#fd8;height:40px}", "head", "", EXPECT_KEPT },
	{ "opacity", "body{opacity:.9}#h{position:sticky;top:0;background:#fd8;height:40px}", "head", "", EXPECT_PAINTED },
	{ "script", "#h{position:fixed;top:0;left:0;right:0;background:#fd8;height:40px}", "head",
	    "setTimeout(function(){window.scrollTo(0,301)},200);", EXPECT_SCRIPT },
	{ "change", "#h{position:sticky;top:0;background:#fd8;height:40px}#b{position:relative;z-index:1;width:20px;height:20px;background:#36c}",
	    "head<div id=b></div>",
	    "window.onscroll=function(){document.getElementById('b').style.background='rgb('+(Math.floor(scrollY)%256)+',0,0)'};", EXPECT_REGION },
	{ "control", "#h{position:fixed;top:0;left:0;right:0;background:#fd8;height:40px}", "<textarea rows=1 cols=8>a</textarea>", "",
	    EXPECT_STILL }
};

/* The scrolls a page is put to, in order: up and down, a whole step and a fraction. */
static const double scrolls[] = { 37.0, 74.0, 111.0, 600.0, 333.5, 148.0, 0.0, 1000.0 };

static unsigned checks;
static unsigned failures;

static void
check(int condition, const char *page, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", page, what);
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
}

/* Brings the view's state up to date until the condition holds or the time is out. */
static int
wait_for(struct browser_view *view, int (*done)(struct browser_view *view), double limit_ms)
{
	double end;
	int held;

	end = now_ms() + limit_ms;
	for (;;) {
		browser_view_process(view);
		held = done(view);
		if (held)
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
script_scrolled(struct browser_view *view)
{
	double y;

	y = browser_view_scroll_y(view);
	return y == 301.0;
}

/* A counter of the view's, or -1. */
static long long
stat_of(struct browser_view *view, const char *name)
{
	struct browser_stats stats;
	unsigned index;
	int error;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats);
	if (error != 0)
		return -1;
	for (index = 0; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	}
	return -1;
}

/* How many scrolls have kept the list so far (the counter is the process's, not the view's). */
static long long
followed(struct browser_view *view)
{
	long long count;

	count = stat_of(view, "paint.follow.count");
	if (count < 0)
		return 0;
	return count;
}

/* Waits until the view's thread commits no more frames. */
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
		browser_view_process(view);
		after = stat_of(view, "commit.count");
		if (before == after || now_ms() > end)
			return;
	}
}

/* Writes a page: the style of the case, its header, rows of cells and its script. */
static int
write_page(const char *path, const struct page_case *page)
{
	FILE *file;
	int row;
	int cell;
	int error;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><html><head><meta charset=utf-8><style>html{scrollbar-width:none}body{margin:8px;font:14px sans-serif}"
	    ".r{display:flex;gap:6px;padding:3px;border-bottom:1px solid #ddd}.r span{flex:1}%s</style></head>"
	    "<body><div id=h>%s</div><div>", page->style, page->head);
	for (row = 0; row < ROWS; row++) {
		fprintf(file, "<div class=r><span>row %d</span>", row);
		for (cell = 0; cell < CELLS; cell++)
			fprintf(file, "<span>cell %d %d</span>", row, cell);
		fprintf(file, "</div>");
	}
	fprintf(file, "</div><script>%s</script></body></html>\n", page->script);
	error = fclose(file);
	return error;
}

static int
make_view(struct browser_view **view, const struct browser_fonts *fonts)
{
	struct browser_view_options options;
	int error;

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
	error = browser_view_create(&options, view);
	return error;
}

/* How many pixels of the header's color a picture has. */
static unsigned
header_pixels(const uint32_t *picture)
{
	unsigned count;
	unsigned index;

	count = 0;
	for (index = 0; index < PIXELS; index++) {
		if ((picture[index] & 0xFFFFFFU) == HEADER)
			count++;
	}
	return count;
}

/* Draws the view and compares the top rows with the first picture's, which the caller takes as the one at step 0. */
static void
still_picture(struct browser_view *view, const char *page, unsigned step, uint32_t *picture, uint32_t *first)
{
	char text[256];
	unsigned differ;
	unsigned index;
	int error;

	error = browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
	snprintf(text, sizeof(text), "step %u: the frame is drawn", step);
	check(error == 0, page, text);
	if (step == 0) {
		memcpy(first, picture, (size_t)PIXELS * sizeof(uint32_t));
		return;
	}
	differ = 0;
	for (index = 0; index < WIDTH * TOP_ROWS; index++) {
		if (picture[index] != first[index])
			differ++;
	}
	snprintf(text, sizeof(text), "step %u: the head is as at the first step (%u pixels differ)", step, differ);
	check(differ == 0, page, text);
}

/* Draws the view; the first run writes the picture, the second compares it with the first run's. */
static void
picture_of(struct browser_view *view, const char *directory, const char *page, unsigned step, int on, uint32_t *picture,
    uint32_t *expected)
{
	char path[1100];
	char text[256];
	FILE *file;
	unsigned differ;
	unsigned index;
	size_t items;
	int error;

	error = browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
	snprintf(text, sizeof(text), "step %u: the frame is drawn", step);
	check(error == 0, page, text);

	/* The first run keeps what it drew. */
	snprintf(path, sizeof(path), "%s/%s-%u.raw", directory, page, step);
	if (!on) {
		file = fopen(path, "w");
		items = 0;
		if (file != NULL) {
			items = fwrite(picture, sizeof(uint32_t), PIXELS, file);
			(void)fclose(file);
		}
		snprintf(text, sizeof(text), "step %u: the picture is written", step);
		check(items == PIXELS, page, text);
		return;
	}

	/* The second compares. */
	file = fopen(path, "r");
	items = 0;
	if (file != NULL) {
		items = fread(expected, sizeof(uint32_t), PIXELS, file);
		(void)fclose(file);
	}
	snprintf(text, sizeof(text), "step %u: the picture without the switch is read", step);
	check(items == PIXELS, page, text);
	differ = 0;
	for (index = 0; index < PIXELS; index++) {
		if (picture[index] != expected[index])
			differ++;
	}
	snprintf(text, sizeof(text), "step %u: the same picture as without the switch (%u pixels differ)", step, differ);
	check(differ == 0, page, text);
}

/* Loads a page in a new view and scrolls it. */
static void
test_case(const struct browser_fonts *fonts, const char *directory, const struct page_case *page, int on, uint32_t *picture,
    uint32_t *expected)
{
	struct browser_view *view;
	char path[1100];
	char text[256];
	long long follow;
	long long before;
	long long regions;
	long long refused;
	unsigned step;
	unsigned header;
	int error;
	int held;

	snprintf(path, sizeof(path), "%s/%s.html", directory, page->name);
	error = make_view(&view, fonts);
	check(error == 0, page->name, "the view is made");
	if (error != 0)
		return;
	error = browser_view_load(view, path);
	check(error == 0, page->name, "the view loads");
	held = wait_for(view, page_shown, SHOWN_LIMIT_MS);
	check(held, page->name, "the page is shown");
	quiesce(view);

	/* A page that scrolls on its own: what is drawn shows where it ended. */
	if (page->expect == EXPECT_SCRIPT) {
		held = wait_for(view, script_scrolled, DONE_LIMIT_MS);
		check(held, page->name, "the script's scroll is the view's");
		quiesce(view);
		picture_of(view, directory, page->name, 0, on, picture, expected);
		header = header_pixels(picture);
		check(header >= 1000U, page->name, "the header stays at the top after the script's scroll");
		browser_view_destroy(view);
		return;
	}

	/* The scrolls, one after another. */
	before = followed(view);
	regions = stat_of(view, "paint.region.count");
	refused = stat_of(view, "paint.region.refused.count");
	for (step = 0; step < sizeof(scrolls) / sizeof(scrolls[0]); step++) {
		(void)browser_view_scroll_to(view, 0.0, scrolls[step]);
		held = wait_for(view, scroll_done, DONE_LIMIT_MS);
		snprintf(text, sizeof(text), "step %u: the scroll is run", step);
		check(held, page->name, text);
		quiesce(view);
		if (page->expect != EXPECT_STILL)
			picture_of(view, directory, page->name, step, on, picture, expected);
		else if (on)
			still_picture(view, page->name, step, picture, expected);
		else
			(void)browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
		header = header_pixels(picture);
		snprintf(text, sizeof(text), "step %u: the header is at the top (%u pixels)", step, header);
		check(header >= 1000U || page->expect == EXPECT_PAINTED, page->name, text);
	}

	/* What the scrolls did with the list. */
	follow = followed(view) - before;
	if (on && page->expect == EXPECT_REGION) {
		regions = stat_of(view, "paint.region.count") - regions;
		refused = stat_of(view, "paint.region.refused.count") - refused;
		snprintf(text, sizeof(text), "the box is painted apart into the kept list (paint.region.count %lld, refused %lld)", regions, refused);
		check(regions >= 1 && refused == 0, page->name, text);
	}
	if (on && (page->expect == EXPECT_KEPT || page->expect == EXPECT_REGION || page->expect == EXPECT_STILL)) {
		snprintf(text, sizeof(text), "the list is kept across a scroll (paint.follow.count %lld)", follow);
		check(follow >= 1, page->name, text);
	} else {
		snprintf(text, sizeof(text), "the list is not kept (paint.follow.count %lld)", follow);
		check(follow == 0, page->name, text);
	}
	browser_view_destroy(view);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char path[1100];
	uint32_t *picture;
	uint32_t *expected;
	unsigned index;
	int on;
	int error;

	if (argc < 3) {
		fprintf(stderr, "usage: browser-paint-follow-host-test BUILD_DIR off|on\n");
		return 2;
	}
	on = strcmp(argv[2], "on") == 0;
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	picture = calloc(PIXELS, sizeof(uint32_t));
	expected = calloc(PIXELS, sizeof(uint32_t));
	if (picture == NULL || expected == NULL) {
		printf("FAIL: no memory for the pictures\n");
		return 2;
	}

	/* Each page, written and scrolled. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(path, sizeof(path), "%s/%s.html", argv[1], cases[index].name);
		error = write_page(path, &cases[index]);
		if (error != 0) {
			printf("FAIL: the page %s was not written\n", cases[index].name);
			return 2;
		}
		test_case(&fonts, argv[1], &cases[index], on, picture, expected);
	}
	free(picture);
	free(expected);

	printf("browser-paint-follow-host-test (%s): %u checks, %u failed\n", argv[2], checks, failures);
	if (failures != 0)
		return 1;
	return 0;
}
