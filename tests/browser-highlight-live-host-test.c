/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the repainting of ::highlight() ranges that change after
 * the page was drawn (libbrowser).  Each line of BUILD_DIR/cases.txt names a
 * page of BUILD_DIR and a colour:
 *
 *   color PAGE RRGGBB     drawn at 200 ms and at 1300 ms (the page's script
 *                         changes a highlight at 800 ms), after which the
 *                         pixel at (40,40) has this colour, which it did not
 *                         have at first
 *
 *   browser-highlight-live-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-highlight-live-host-test.sh,
 * which builds libbrowser and writes the pages first.  Prints one line per
 * failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COLOR_SIDE	100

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

/* A view of the caller's thread with the page loaded. */
static struct browser_view *
open_page(const struct browser_fonts *fonts, const char *path)
{
	struct browser_view_options options;
	struct browser_view *view;
	int error;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = COLOR_SIDE;
	options.height = COLOR_SIDE;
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
draw_at(struct browser_view *view, double time_ms, uint32_t *pixels)
{
	int error;

	error = browser_view_settle(view, time_ms, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;
	return browser_view_draw_pixels(view, pixels, COLOR_SIDE, COLOR_SIDE, (size_t)COLOR_SIDE * 4U);
}

/* The colour of the pixel at (40,40), as six hexadecimal digits. */
static void
pixel_text(const uint32_t *pixels, char found[8])
{
	snprintf(found, 8, "%06x", (unsigned)(pixels[40 * COLOR_SIDE + 40] & 0xffffffU));
}

static void
test_color(const struct browser_fonts *fonts, const char *path, const char *page, const char *expected)
{
	struct browser_view *view;
	uint32_t *pixels;
	char first[8];
	char found[8];
	int error;

	pixels = calloc((size_t)COLOR_SIDE * COLOR_SIDE, sizeof(*pixels));
	view = open_page(fonts, path);
	check(view != NULL && pixels != NULL, page, "loads");
	if (view == NULL || pixels == NULL) {
		free(pixels);
		return;
	}
	error = draw_at(view, 200.0, pixels);
	pixel_text(pixels, first);
	if (error == 0)
		error = draw_at(view, 1300.0, pixels);
	check(error == 0, page, "is drawn");
	pixel_text(pixels, found);
	if (strcmp(found, expected) != 0)
		printf("%s: %s, expected %s\n", page, found, expected);
	check(strcmp(found, expected) == 0, page, "the colour after the change");
	check(strcmp(first, expected) != 0, page, "the change shows");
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

	if (argc != 2) {
		fprintf(stderr, "usage: browser-highlight-live-host-test BUILD_DIR\n");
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
		fields = sscanf(line, "%15s %63s %15s", kind, page, value);
		if (fields < 3 || strcmp(kind, "color") != 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s.html", argv[1], page);
		test_color(&fonts, path, page, value);
	}
	fclose(file);

	printf("browser-highlight-live-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0 || checks == 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
