/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the repainting of ::target-text rules that come to apply
 * or change after the page was drawn (libbrowser).  Each line of BUILD_DIR/cases.txt names a
 * page of BUILD_DIR, the fragment it is loaded with ("-" for none), a colour
 * and what a change does:
 *
 *   PAGE FRAGMENT RRGGBB redraw  drawn after 300 ms and after 1500 ms (the
 *                                page's script changes a rule at 800 ms),
 *                                after which the pixel at (40,20) has this colour,
 *                                which it did not have at first, and the page
 *                                was painted again
 *   PAGE FRAGMENT RRGGBB still   the same, but the pixel keeps its colour and
 *                                nothing was painted again (the display list
 *                                is the same)
 *
 *   browser-target-text-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-target-text-host-test.sh,
 * which builds libbrowser and writes the pages first.  Prints one line per
 * failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define COLOR_SIDE	100

static unsigned checks;
static unsigned failures;
static unsigned redraws;

static void
check(int condition, const char *page, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", page, what);
	}
}

/* The time the engine has spent making display lists, which grows with each painting. */
static int64_t
paint_time(const struct browser_view *view)
{
	static struct browser_stats stats;
	unsigned index;
	int same;
	int error;

	stats.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats);
	if (error != 0)
		return -1;
	for (index = 0; index < stats.count; index++) {
		same = strcmp(stats.items[index].name, "paint.us");
		if (same == 0)
			return stats.items[index].value;
	}

	/* No painting was counted. */
	return 0;
}

/* Counts the times the view asks to be drawn again. */
static void
redraw_count(void *context, struct browser_view *view)
{
	(void)context;
	(void)view;
	redraws++;
}

/* A view of the caller's thread with the page loaded. */
static struct browser_view *
open_page(const struct browser_fonts *fonts, const char *url)
{
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_view *view;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.redraw = redraw_count;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = COLOR_SIDE;
	options.height = COLOR_SIDE;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_CALLER;
	error = browser_view_create(&options, &view);
	if (error != 0)
		return NULL;
	error = browser_view_load(view, url);
	if (error != 0) {
		browser_view_destroy(view);
		return NULL;
	}
	return view;
}

/* The monotonic clock in milliseconds. */
static uint64_t
now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Runs the page as a program's loop does, for a time, and draws it; 0 when the drawing worked. */
static int
draw_after(struct browser_view *view, unsigned time_ms, uint32_t *pixels)
{
	struct timespec rest;
	unsigned asked;
	uint64_t end;
	int error;

	end = now_ms() + time_ms;
	rest.tv_sec = 0;
	rest.tv_nsec = 5000000L;
	while (now_ms() < end) {
		/* What is asked for is drawn at once, so that only a new change asks again. */
		asked = redraws;
		browser_view_process(view);
		if (redraws != asked) {
			error = browser_view_draw_pixels(view, pixels, COLOR_SIDE, COLOR_SIDE, (size_t)COLOR_SIDE * 4U);
			if (error != 0)
				return error;
		}

		nanosleep(&rest, NULL);
	}
	return browser_view_draw_pixels(view, pixels, COLOR_SIDE, COLOR_SIDE, (size_t)COLOR_SIDE * 4U);
}

/* The colour of the pixel at (40,20), as six hexadecimal digits. */
static void
pixel_text(const uint32_t *pixels, char found[8])
{
	snprintf(found, 8, "%06x", (unsigned)(pixels[20 * COLOR_SIDE + 40] & 0xffffffU));
}

static void
test_change(const struct browser_fonts *fonts, const char *url, const char *page, const char *expected, int still)
{
	struct browser_view *view;
	uint32_t *pixels;
	int64_t painted;
	int64_t painted_after;
	char first[8];
	char found[8];
	int error;

	pixels = calloc((size_t)COLOR_SIDE * COLOR_SIDE, sizeof(*pixels));
	view = open_page(fonts, url);
	check(view != NULL && pixels != NULL, page, "loads");
	if (view == NULL || pixels == NULL) {
		free(pixels);
		return;
	}
	error = draw_after(view, 300U, pixels);
	pixel_text(pixels, first);
	painted = paint_time(view);
	if (error == 0)
		error = draw_after(view, 1200U, pixels);
	check(error == 0, page, "is drawn");
	pixel_text(pixels, found);
	painted_after = paint_time(view);
	check(painted > 0 && painted_after >= painted, page, "paintings are counted");
	if (strcmp(found, expected) != 0)
		printf("%s: %s, expected %s\n", page, found, expected);
	check(strcmp(found, expected) == 0, page, "the colour after the change");
	if (still) {
		check(painted_after == painted, page, "nothing is painted again");
	} else {
		check(strcmp(first, expected) != 0, page, "the change shows");
		check(painted_after != painted, page, "the page is painted again");
	}
	browser_view_destroy(view);
	free(pixels);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char list[1024];
	char url[2048];
	char fragment[128];
	char page[64];
	char value[16];
	char kind[16];
	char line[256];
	FILE *file;
	int fields;
	int error;

	if (argc != 2) {
		fprintf(stderr, "usage: browser-target-text-host-test BUILD_DIR\n");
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
		fields = sscanf(line, "%63s %127s %15s %15s", page, fragment, value, kind);
		if (fields != 4)
			continue;
		if (strcmp(fragment, "-") == 0)
			snprintf(url, sizeof(url), "file://%s/%s.html", argv[1], page);
		else
			snprintf(url, sizeof(url), "file://%s/%s.html#%s", argv[1], page, fragment);
		test_change(&fonts, url, page, value, strcmp(kind, "still") == 0);
	}
	fclose(file);

	printf("browser-target-text-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0 || checks == 0)
		return 1;
	return 0;
}
