/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the program's scroll across a change of the view's
 * scale (libbrowser): in a view of its own threads, the program counts the
 * device pixels of the scale it gave last, so the scroll it reads right
 * after the change, and a scroll it places then (from what it read), are in
 * those pixels and not in the ones the view had before, before the view's
 * thread has even run the change.
 *
 *   browser-view-scale-scroll-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-scale-scroll-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * page and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LIMIT_MS	15000.0

static unsigned checks;
static unsigned failures;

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

/* The view is at the scale it was given (its page is laid out at it). */
static int
at_scale(struct browser_view *view)
{
	double largest_x;
	double largest_y;

	/* The page is 6100 CSS pixels tall in a view of 400: the range is in device pixels. */
	if (browser_view_scroll_range(view, &largest_x, &largest_y) != 0)
		return 0;
	return largest_y > 11000.0 && !browser_view_scroll_pending(view);
}

static int
write_page(const char *path)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><html><body style=\"margin:0\"><div style=\"height:6100px\"></div></body></html>\n");
	return fclose(file);
}

int
main(int argc, char **argv)
{
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
	double largest_x;
	double largest_y;
	char page[1024];
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-scale-scroll-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(page, sizeof(page), "%s/scale-scroll.html", argv[1]);
	if (write_page(page) != 0) {
		printf("FAIL: the page was not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = 600;
	options.height = 400;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	check(error == 0, "view: made");
	if (error != 0)
		return 1;
	error = browser_view_load(view, page);
	check(error == 0, "view: loads");
	check(wait_for(view, page_shown, LIMIT_MS), "view: the page is shown");

	/* At scale 1, scrolled to 100. */
	check(browser_view_scroll_to(view, 0.0, 100.0) == 0, "scale 1: the scroll is queued");
	check(wait_for(view, scroll_done, LIMIT_MS), "scale 1: the scroll is run");
	check(browser_view_scroll_y(view) == 100.0, "scale 1: the scroll read is 100");

	/* The scale changes to 2: the program, which has not taken any news yet, reads the scroll in the new pixels. */
	error = browser_view_resize_scaled(view, 1200, 800, 2.0);
	check(error == 0, "scale 2: the size is queued");
	check(browser_view_scroll_y(view) == 200.0, "scale 2: the scroll read at once is 200");
	error = browser_view_scroll_range(view, &largest_x, &largest_y);
	check(error == 0 || error == ENOENT, "scale 2: the range is read");

	/* A scroll placed from what it read (200 + 50) moves the view by 50 of the new pixels, not 150. */
	check(browser_view_scroll_to(view, 0.0, 250.0) == 0, "scale 2: the scroll is queued");
	check(wait_for(view, scroll_done, LIMIT_MS), "scale 2: the scroll is run");
	check(wait_for(view, at_scale, LIMIT_MS), "scale 2: the page is laid out at it");
	check(browser_view_scroll_y(view) == 250.0, "scale 2: the scroll read is 250");

	/* Back to scale 1 and the same again: the scroll read at once is 125, a placement from it moves by 25. */
	error = browser_view_resize_scaled(view, 600, 400, 1.0);
	check(error == 0, "scale 1 again: the size is queued");
	check(browser_view_scroll_y(view) == 125.0, "scale 1 again: the scroll read at once is 125");
	check(browser_view_scroll_to(view, 0.0, 150.0) == 0, "scale 1 again: the scroll is queued");
	check(wait_for(view, scroll_done, LIMIT_MS), "scale 1 again: the scroll is run");
	(void)wait_for(view, scroll_done, 200.0);
	check(browser_view_scroll_y(view) == 150.0, "scale 1 again: the scroll read is 150");

	browser_view_destroy(view);
	printf("browser-view-scale-scroll-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
