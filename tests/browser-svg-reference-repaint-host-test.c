/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the repainting of inline svg pictures that name elements
 * of other parts of the document by id (libbrowser).  Each line of
 * BUILD_DIR/cases.txt names a page of BUILD_DIR and what to check of it:
 *
 *   color PAGE RRGGBB     drawn at 200 ms and at 1300 ms, after which the
 *                         pixel at (40,40) has this colour (the page's script
 *                         changed a definition at 800 ms)
 *   few PAGE LIMIT        redrawn after each change its script makes, each
 *                         drawing rasterizes at most LIMIT pixels
 *   half PAGE             a change of one definition has half of the pictures
 *                         of the first drawing drawn again
 *
 *   browser-svg-reference-repaint-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-svg-reference-repaint-
 * host-test.sh, which builds libbrowser and writes the pages first.  Prints
 * one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COLOR_SIDE	100
#define BIG_WIDTH	1000
#define BIG_HEIGHT	1040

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

/* The pixels the inline svg drawings have rasterized in all; -1 when the view tells none. */
static long long
rasterized(struct browser_view *view)
{
	static struct browser_stats stats;
	unsigned index;
	int error;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats);
	if (error != 0)
		return -1;
	for (index = 0; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, "svg.raster.pixels") == 0)
			return (long long)stats.items[index].value;
	}
	return -1;
}

/* A view of the caller's thread with the page loaded. */
static struct browser_view *
open_page(const struct browser_fonts *fonts, const char *path, int width, int height)
{
	struct browser_view_options options;
	struct browser_view *view;
	int error;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = width;
	options.height = height;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_CALLER;
	error = browser_view_create(&options, &view);
	if (error != 0)
		return NULL;
	error = browser_view_load(view, path);
	if (error != 0) {
		browser_view_destroy(view);
		return NULL;
	}
	return view;
}

/* Runs the page to a time and draws it; 0 when both worked. */
static int
draw_at(struct browser_view *view, double time_ms, uint32_t *pixels, int width, int height)
{
	int error;

	error = browser_view_settle(view, time_ms, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;
	return browser_view_draw_pixels(view, pixels, width, height, (size_t)width * 4U);
}

static void
test_color(const struct browser_fonts *fonts, const char *path, const char *page, const char *expected)
{
	struct browser_view *view;
	uint32_t *pixels;
	char found[8];
	int error;

	pixels = calloc((size_t)COLOR_SIDE * COLOR_SIDE, sizeof(*pixels));
	view = open_page(fonts, path, COLOR_SIDE, COLOR_SIDE);
	check(view != NULL && pixels != NULL, page, "loads");
	if (view == NULL || pixels == NULL) {
		free(pixels);
		return;
	}
	error = draw_at(view, 200.0, pixels, COLOR_SIDE, COLOR_SIDE);
	if (error == 0)
		error = draw_at(view, 1300.0, pixels, COLOR_SIDE, COLOR_SIDE);
	check(error == 0, page, "is drawn");
	snprintf(found, sizeof(found), "%06x", (unsigned)(pixels[40 * COLOR_SIDE + 40] & 0xffffffU));
	if (strcmp(found, expected) != 0)
		printf("%s: %s, expected %s\n", page, found, expected);
	check(strcmp(found, expected) == 0, page, "the colour after the change");
	browser_view_destroy(view);
	free(pixels);
}

static void
test_few(const struct browser_fonts *fonts, const char *path, const char *page, long long limit)
{
	static const double times[] = { 1101.0, 1202.0, 1303.0 };
	struct browser_view *view;
	uint32_t *pixels;
	long long before;
	long long after;
	unsigned index;
	int error;
	int drew;

	pixels = calloc((size_t)BIG_WIDTH * BIG_HEIGHT, sizeof(*pixels));
	view = open_page(fonts, path, BIG_WIDTH, BIG_HEIGHT);
	check(view != NULL && pixels != NULL, page, "loads");
	if (view == NULL || pixels == NULL) {
		free(pixels);
		return;
	}
	error = draw_at(view, 1000.0, pixels, BIG_WIDTH, BIG_HEIGHT);
	if (error == 0)
		error = draw_at(view, 1040.0, pixels, BIG_WIDTH, BIG_HEIGHT);
	check(error == 0, page, "is drawn");
	drew = 0;
	for (index = 0; index < sizeof(times) / sizeof(times[0]); index++) {
		before = rasterized(view);
		error = draw_at(view, times[index], pixels, BIG_WIDTH, BIG_HEIGHT);
		after = rasterized(view);
		check(error == 0 && before >= 0 && after >= 0, page, "is drawn again");
		if (after - before > limit)
			printf("%s: %lld pixels at %g ms\n", page, after - before, times[index]);
		check(after - before <= limit, page, "only the changed picture is drawn again");
		if (after > before)
			drew = 1;
	}
	check(drew, page, "the changed picture is drawn");
	browser_view_destroy(view);
	free(pixels);
}

static void
test_half(const struct browser_fonts *fonts, const char *path, const char *page)
{
	struct browser_view *view;
	uint32_t *pixels;
	long long start;
	long long first;
	long long again;
	int error;

	pixels = calloc((size_t)400 * 100, sizeof(*pixels));
	view = open_page(fonts, path, 400, 100);
	check(view != NULL && pixels != NULL, page, "loads");
	if (view == NULL || pixels == NULL) {
		free(pixels);
		return;
	}
	start = rasterized(view);
	error = draw_at(view, 200.0, pixels, 400, 100);
	first = rasterized(view) - start;
	start = rasterized(view);
	if (error == 0)
		error = draw_at(view, 1300.0, pixels, 400, 100);
	again = rasterized(view) - start;
	check(error == 0 && first > 0, page, "is drawn");
	if (again * 2 != first)
		printf("%s: %lld pixels first, %lld after the change\n", page, first, again);
	check(again * 2 == first, page, "only the pictures that name the definition are drawn again");
	browser_view_destroy(view);
	free(pixels);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char list[1024];
	char path[1024];
	char kind[16];
	char page[64];
	char value[16];
	char line[160];
	FILE *file;
	int fields;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-svg-reference-repaint-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	memset(&fonts, 0, sizeof(fonts));
	snprintf(list, sizeof(list), "%s/cases.txt", argv[1]);
	file = fopen(list, "r");
	if (file == NULL) {
		printf("FAIL: the list of cases was not read\n");
		return 2;
	}
	while (fgets(line, sizeof(line), file) != NULL) {
		value[0] = '\0';
		fields = sscanf(line, "%15s %63s %15s", kind, page, value);
		if (fields < 2)
			continue;
		snprintf(path, sizeof(path), "%s/%s.html", argv[1], page);
		if (strcmp(kind, "color") == 0)
			test_color(&fonts, path, page, value);
		else if (strcmp(kind, "few") == 0)
			test_few(&fonts, path, page, strtoll(value, NULL, 10));
		else
			test_half(&fonts, path, page);
	}
	fclose(file);

	printf("browser-svg-reference-repaint-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0 || checks == 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
