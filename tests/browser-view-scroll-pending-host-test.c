/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of browser_view_scroll_pending (libbrowser): in a view of
 * its own threads, a scroll the program placed is pending from the call
 * until the view's thread has run it and the program has taken the state
 * it published, however long the page's script holds the thread up
 * meanwhile (a click's handler that spins for 400 ms is queued ahead of
 * the scroll).  Until then the scroll the program reads is the old one;
 * after, it is the one placed.  A scroll to the same place is pending
 * until it is run too.  A view of the caller's thread has nothing pending.
 *
 *   browser-view-scroll-pending-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-scroll-pending-
 * host-test.sh, which builds libbrowser first and passes it a directory
 * for its page and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SPIN_MS		400
#define SHOWN_LIMIT_MS	15000.0
#define DONE_LIMIT_MS	15000.0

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

static int
write_page(const char *path)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><html><body style=\"margin:0\">"
	    "<div id=\"c\" style=\"height:100px;background:#c00\" onclick=\"var t=Date.now();while(Date.now()-t<%d);\"></div>"
	    "<div style=\"height:6000px\"></div></body></html>\n", SPIN_MS);
	return fclose(file);
}

static int
make_view(struct browser_view **view, const struct browser_fonts *fonts, int threading)
{
	struct browser_view_options options;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = 600;
	options.height = 400;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = threading;
	return browser_view_create(&options, view);
}

/* A view of its own threads, with the page's handler holding the view's thread up while the scrolls are queued. */
static void
test_own(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	double start;
	double polled;
	int error;
	int stayed;

	error = make_view(&view, fonts, BROWSER_THREADING_OWN);
	check(error == 0, "own view: made");
	if (error != 0)
		return;
	error = browser_view_load(view, page);
	check(error == 0, "own view: loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "own view: the page is shown");
	(void)wait_for(view, scroll_done, 1000.0);
	check(browser_view_scroll_pending(view) == 0, "own view: nothing pending before a scroll");
	check(browser_view_scroll_y(view) == 0.0, "own view: starts at the top");

	/* The click that spins, and the scroll queued behind it. */
	(void)browser_view_pointer_move(view, 20.0f, 20.0f, 0);
	(void)browser_view_pointer_button(view, 20.0f, 20.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, 20.0f, 20.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	start = now_ms();
	error = browser_view_scroll_to(view, 0.0, 321.0);
	check(error == 0, "own view: the scroll is queued");
	check(browser_view_scroll_pending(view) == 1, "own view: pending at once");

	/* Held up: still pending, the scroll still the old one, for about the spin. */
	stayed = 1;
	for (;;) {
		polled = now_ms() - start;
		if (polled > SPIN_MS / 2)
			break;
		browser_view_process(view);
		if (browser_view_scroll_pending(view) != 1 || browser_view_scroll_y(view) != 0.0)
			stayed = 0;
		usleep(2000);
	}
	check(stayed, "own view: pending, and the old scroll read, while the view's thread is held up");

	/* Run: no longer pending, the scroll read is the one placed. */
	check(wait_for(view, scroll_done, DONE_LIMIT_MS), "own view: the scroll is no longer pending once run");
	check(now_ms() - start >= SPIN_MS * 0.8, "own view: not before the handler was done");
	check(browser_view_scroll_y(view) == 321.0, "own view: the scroll read is the one placed");

	/* The same place again: pending until it is run, then not (the state is the same but the scroll's run is told). */
	error = browser_view_scroll_to(view, 0.0, 321.0);
	check(error == 0, "own view: the same scroll is queued");
	check(browser_view_scroll_pending(view) == 1, "own view: the same scroll is pending at once");
	check(wait_for(view, scroll_done, DONE_LIMIT_MS), "own view: the same scroll is no longer pending once run");
	check(browser_view_scroll_y(view) == 321.0, "own view: and stays there");

	/* Two in a row. */
	(void)browser_view_scroll_to(view, 0.0, 100.0);
	(void)browser_view_scroll_to(view, 0.0, 200.0);
	check(browser_view_scroll_pending(view) == 1, "own view: two are pending at once");
	check(wait_for(view, scroll_done, DONE_LIMIT_MS), "own view: two are no longer pending once run");
	check(browser_view_scroll_y(view) == 200.0, "own view: the last of two is the one read");
	browser_view_destroy(view);
}

/* A view of the caller's thread runs the scroll in the call. */
static void
test_caller(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	int error;

	error = make_view(&view, fonts, BROWSER_THREADING_CALLER);
	check(error == 0, "caller view: made");
	if (error != 0)
		return;
	error = browser_view_load(view, page);
	check(error == 0, "caller view: loads");
	(void)browser_view_settle(view, 1000.0, BROWSER_SETTLE_LAYOUT);
	check(browser_view_scroll_pending(view) == 0, "caller view: nothing pending");
	error = browser_view_scroll_to(view, 0.0, 150.0);
	check(error == 0, "caller view: the scroll is placed");
	check(browser_view_scroll_pending(view) == 0, "caller view: never pending");
	check(browser_view_scroll_y(view) == 150.0, "caller view: the scroll is the one placed");
	browser_view_destroy(view);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char page[1024];

	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-scroll-pending-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(page, sizeof(page), "%s/scroll-pending.html", argv[1]);
	if (write_page(page) != 0) {
		printf("FAIL: the page was not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	test_own(&fonts, page);
	test_caller(&fonts, page);

	printf("browser-view-scroll-pending-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
