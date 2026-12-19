/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the scroll entries a round of the view's thread takes
 * (libbrowser): in a view of its own threads, scrolls the program queued
 * while the page's script held the thread up are run as one when only the
 * shifts past an end (overscroll) lie between them, and each is run when
 * another entry (a focus) lies between, which sees the page where the
 * scroll put it.  Either way the last scroll is the one read, and the
 * scrolls count as done (browser_view_scroll_pending falls to 0).  The
 * entries run are counted by the view's task count (browser_view_stats).
 *
 *   browser-view-scroll-merge-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-scroll-merge-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * page and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SPIN_MS		400
#define BURST		20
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

/* The view's tasks run so far, or -1. */
static long long
tasks_of(struct browser_view *view)
{
	struct browser_stats stats;
	unsigned index;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	if (browser_view_stats(view, &stats) != 0)
		return -1;
	for (index = 0; index < stats.count; index++)
		if (strcmp(stats.items[index].name, "task.count") == 0)
			return (long long)stats.items[index].value;
	return -1;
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
make_view(struct browser_view **view, const struct browser_fonts *fonts)
{
	struct browser_view_options options;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = 600;
	options.height = 400;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	return browser_view_create(&options, view);
}

/*
 * A click whose handler spins holds the view's thread up while BURST
 * scrolls are queued, each followed by the entry between them (a shift past
 * an end, or a focus).  Returns the tasks the view's thread ran from the
 * click to the last scroll's being done, or -1 when the scroll did not
 * finish or is not the last placed.
 */
static long long
burst(struct browser_view *view, int shift_between, double top)
{
	long long before;
	long long after;
	int index;

	before = tasks_of(view);
	(void)browser_view_pointer_move(view, 20.0f, 20.0f, 0);
	(void)browser_view_pointer_button(view, 20.0f, 20.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, 20.0f, 20.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	usleep(100000);
	for (index = 0; index < BURST; index++) {
		(void)browser_view_scroll_to(view, 0.0, top + (double)(index + 1) * 10.0);
		if (shift_between)
			(void)browser_view_set_overscroll(view, 0.0, 0.0);
		else
			(void)browser_view_focus(view, index & 1);
	}
	if (browser_view_scroll_pending(view) != 1)
		return -1;
	if (!wait_for(view, scroll_done, DONE_LIMIT_MS))
		return -1;
	if (browser_view_scroll_y(view) != top + (double)BURST * 10.0)
		return -1;
	after = tasks_of(view);
	return after - before;
}

static void
test_merge(const struct browser_fonts *fonts, const char *page)
{
	struct browser_view *view;
	long long merged;
	long long kept;
	int error;

	error = make_view(&view, fonts);
	check(error == 0, "view: made");
	if (error != 0)
		return;
	error = browser_view_load(view, page);
	check(error == 0, "view: loads");
	check(wait_for(view, page_shown, SHOWN_LIMIT_MS), "view: the page is shown");
	(void)wait_for(view, scroll_done, 1000.0);
	check(browser_view_scroll_pending(view) == 0, "view: nothing pending before a scroll");

	/* Scrolls with only shifts between: the last is run, the others counted done. */
	merged = burst(view, 1, 0.0);
	check(merged >= 0, "shifts between: the last scroll is the one read, and nothing is pending");

	/* Scrolls with a focus between: each is run. */
	kept = burst(view, 0, 1000.0);
	check(kept >= 0, "focus between: the last scroll is the one read, and nothing is pending");

	/* Merged: BURST shifts, one scroll, and the rounds; kept: BURST scrolls and BURST focuses at least. */
	printf("tasks: shifts between %lld, focus between %lld\n", merged, kept);
	check(kept >= 2 * BURST, "focus between: every entry is run");
	check(merged < BURST * 2, "shifts between: the scrolls but the last are not run");
	check(merged + BURST - 5 <= kept, "shifts between: far fewer tasks than with a focus between");

	/* A scroll alone is still run. */
	(void)browser_view_scroll_to(view, 0.0, 77.0);
	check(wait_for(view, scroll_done, DONE_LIMIT_MS), "single: no longer pending once run");
	check(browser_view_scroll_y(view) == 77.0, "single: the scroll is run");
	browser_view_destroy(view);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char page[1024];
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-scroll-merge-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(page, sizeof(page), "%s/scroll-merge.html", argv[1]);
	if (write_page(page) != 0) {
		printf("FAIL: the page was not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	test_merge(&fonts, page);

	printf("browser-view-scroll-merge-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
