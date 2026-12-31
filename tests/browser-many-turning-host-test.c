/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of pages where many boxes turn at once (libbrowser): in a
 * view of its own threads, the boxes of a page turn along its scroll, and
 * the scene of the page's list is made again of them (paint.reframe.count)
 * instead of the page being painted whole, for more than a hundred of them
 * too.  The program runs with BROWSER_LAYOUT_CACHE=off (every step is laid
 * out and painted whole; the pictures are written), without it (the pictures
 * are compared, pixel by pixel) and with it set to verify (each scene is
 * compared with the page painted whole; the script looks for differences).
 *
 *   browser-many-turning-host-test BUILD_DIR off|on|verify
 *
 * Run from the repository's root by tests/browser-many-turning-host-test.sh,
 * which builds libbrowser first.  Prints one line per failed check and a
 * summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		600U
#define HEIGHT		400U
/* Enough rows that the boxes that fade are less than half of what a page paints. */
#define ROWS		700
#define LIMIT_MS	20000.0
#define PIXELS		(WIDTH * HEIGHT)

/* A page: its name, how many boxes turn along the scroll and how many fade, how the boxes' block is placed, and whether the scene is made again. */
struct page_case {
	const char *name;
	int turning;
	int fading;
	const char *place;
	int remade;
};

/* A scene holds 256 runs painted again: with more boxes that fade the page is painted whole, whatever turns beside them. */
static const struct page_case cases[] = {
	{ "turn1", 1, 0, "relative", 1 },
	{ "turn64", 64, 0, "relative", 1 },
	{ "turn65", 65, 0, "relative", 1 },
	{ "turn300", 300, 0, "relative", 1 },
	{ "turn100fixed", 100, 0, "fixed", 0 },
	{ "turn100fade64", 100, 64, "relative", 1 },
	{ "turn100fade65", 100, 65, "relative", 1 },
	{ "turn100fade256", 100, 256, "relative", 1 },
	{ "turn100fade257", 100, 257, "relative", 0 }
};

/* The scrolls a page is put to, in order. */
static const double scrolls[] = { 20.0, 40.0, 75.0, 110.0, 60.0, 160.0 };

#define SCROLLS		(sizeof(scrolls) / sizeof(scrolls[0]))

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

	(void)clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

static void
frame_wake(void *context)
{
	(void)context;
}

/* A counter of the process's, 0 when it is not told. */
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
		return 0;
	for (index = 0; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	}
	return 0;
}

/* Runs the view, drawing it and telling of each present, until its page is shown, its scroll is run and its thread commits no more frames; reports whether it came to that. */
static int
settle(struct browser_view *view, uint32_t *picture)
{
	long long before;
	long long after;
	double end;

	end = now_ms() + LIMIT_MS;
	while (now_ms() < end) {
		before = stat_of(view, "commit.count");
		(void)browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
		browser_view_presented(view, 0U);
		usleep(100000);
		browser_view_process(view);
		after = stat_of(view, "commit.count");
		if (before == after && browser_view_url(view) != NULL && !browser_view_scroll_pending(view))
			return 1;
	}
	return 0;
}

/* Writes a page: the boxes that turn and fade along the scroll, and rows of text. */
static int
write_page(const char *path, const struct page_case *page)
{
	FILE *file;
	int index;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:14px sans-serif}"
	    "@keyframes t{to{transform:rotate(1turn)}}@keyframes f{to{opacity:0}}"
	    "#h{position:%s;top:0;display:flex;flex-wrap:wrap;width:600px;height:320px;align-content:start;padding-top:170px;box-sizing:border-box}"
	    "i{width:14px;height:10px;margin:2px;background:#36c;animation:t linear;animation-timeline:scroll();animation-range:0 800px}"
	    "i.f{animation-name:f}</style><div id=h>", page->place);
	for (index = 0; index < page->turning; index++)
		fprintf(file, "<i></i>");
	for (index = 0; index < page->fading; index++)
		fprintf(file, "<i class=f></i>");
	fprintf(file, "</div>");
	for (index = 0; index < ROWS; index++)
		fprintf(file, "<div>row %d <b>of text</b></div>", index);
	return fclose(file);
}

/* Draws the view; the run that paints every step whole writes the picture, the others compare theirs with it. */
static void
picture_of(struct browser_view *view, const char *directory, const char *page, unsigned step, int whole, uint32_t *picture, uint32_t *expected)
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
	snprintf(path, sizeof(path), "%s/%s-%u.raw", directory, page, step);
	file = fopen(path, whole ? "w" : "r");
	items = 0;
	if (file != NULL) {
		if (whole)
			items = fwrite(picture, sizeof(uint32_t), PIXELS, file);
		else
			items = fread(expected, sizeof(uint32_t), PIXELS, file);
		(void)fclose(file);
	}
	snprintf(text, sizeof(text), "step %u: the picture painted whole is kept", step);
	check(items == PIXELS, page, text);
	if (whole)
		return;
	differ = 0;
	for (index = 0; index < PIXELS; index++) {
		if (picture[index] != expected[index])
			differ++;
	}
	snprintf(text, sizeof(text), "step %u: the same picture as painted whole (%u pixels differ)", step, differ);
	check(differ == 0, page, text);
}

/* Loads a page in a new view and scrolls it. */
static void
test_case(const struct browser_fonts *fonts, const char *directory, const struct page_case *page, const char *mode, uint32_t *picture, uint32_t *expected)
{
	struct browser_view_options options;
	struct browser_view *view;
	char path[1100];
	char text[256];
	long long remade;
	unsigned step;
	int error;
	int held;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = frame_wake;
	error = browser_view_create(&options, &view);
	check(error == 0, page->name, "the view is made");
	if (error != 0)
		return;
	snprintf(path, sizeof(path), "%s/%s.html", directory, page->name);
	error = browser_view_load(view, path);
	check(error == 0, page->name, "the view loads");
	held = settle(view, picture);
	check(held, page->name, "the page is shown");

	/* The scrolls, one after another. */
	remade = stat_of(view, "paint.reframe.count");
	for (step = 0; step < SCROLLS; step++) {
		(void)browser_view_scroll_to(view, 0.0, scrolls[step]);
		held = settle(view, picture);
		snprintf(text, sizeof(text), "step %u: the scroll is run", step);
		check(held, page->name, text);
		picture_of(view, directory, page->name, step, strcmp(mode, "off") == 0, picture, expected);
	}

	/* The scene made again at each step (the list may still be the page's at the first), or never. */
	remade = stat_of(view, "paint.reframe.count") - remade;
	if (strcmp(mode, "on") == 0) {
		snprintf(text, sizeof(text), "the scene is%s made again (paint.reframe.count %lld)", page->remade ? "" : " not", remade);
		check(page->remade ? remade >= (long long)SCROLLS - 1 : remade == 0, page->name, text);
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
	int error;

	if (argc < 3) {
		fprintf(stderr, "usage: browser-many-turning-host-test BUILD_DIR off|on|verify\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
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
		test_case(&fonts, argv[1], &cases[index], argv[2], picture, expected);
	}
	free(picture);
	free(expected);

	printf("browser-many-turning-host-test (%s): %u checks, %u failed\n", argv[2], checks, failures);
	if (failures != 0)
		return 1;
	return 0;
}
