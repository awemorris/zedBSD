/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the reload of a first load that was stopped before the view
 * showed any page, in a view of the caller's thread and in one of its own
 * threads.  PORT is that of a server on the loopback whose /slow answers a
 * while after it was asked, with a page titled "slow".  A view of its own
 * threads also shows an empty page in the program's color scheme after the
 * stop.
 *
 *   browser-stopped-load-host-test PORT
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The longest wait for a state of a load, in rounds of 10 milliseconds. */
#define WAIT_ROUNDS	500

/* The size of the view whose empty page is drawn, in pixels. */
#define EMPTY_WIDTH	40U
#define EMPTY_HEIGHT	30U

/* How often each state of a load was told, and how often a page was shown. */
static int started;
static int stopped;
static int committed;

/* The location the last state told of. */
static char told[256];

/* Counts of the checks made and failed. */
static unsigned checks;
static unsigned failures;

static void test_view(const char *port, const char *kind, int threading, void *stack_base);
static void test_empty(const char *port, void *stack_base);
static void wait_pixel(struct browser_view *view, uint32_t wanted, const char *label);
static void committed_cb(void *context, struct browser_view *view);
static void load_cb(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static void wait_for(struct browser_view *view, const int *count, int wanted);
static void check(int condition, const char *kind, const char *label);

int
main(
	int argc,
	char **argv)
{
	void *stack_base;
	int error;

	/* The port of the server. */
	stack_base = PORTABLE_FRAME_ADDRESS();
	if (argc != 2) {
		fprintf(stderr, "usage: browser-stopped-load-host-test PORT\n");
		return 2;
	}

	/* The threads the library runs on. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Both kinds of view. */
	test_view(argv[1], "caller's thread", BROWSER_THREADING_CALLER, stack_base);
	test_view(argv[1], "own threads", BROWSER_THREADING_OWN, stack_base);

	/* What the program draws while there is no page. */
	test_empty(argv[1], stack_base);

	/* The result. */
	if (failures != 0) {
		printf("browser-stopped-load-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}
	printf("browser-stopped-load-host-test: PASS (%u)\n", checks);
	return 0;
}

/* Stops the first load of a view twice and reloads it each time, then stops a later load. */
static void
test_view(
	const char *port,
	const char *kind,
	int threading,
	void *stack_base)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	char slow[128];
	char other[128];
	const char *title;
	const char *url;
	int possible;
	int differs;
	int error;

	/* The locations. */
	snprintf(slow, sizeof(slow), "http://127.0.0.1:%s/slow", port);
	snprintf(other, sizeof(other), "http://127.0.0.1:%s/slow?other", port);

	/* The view, which fetches without blocking. */
	started = 0;
	stopped = 0;
	committed = 0;
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.committed = committed_cb;
	callbacks.load = load_cb;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 400U;
	options.height = 300U;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threading;
	error = browser_view_create(&options, &view);
	check(error == 0, kind, "the view is made");
	if (error != 0)
		return;

	/* Nothing was asked for yet, so there is nothing to reload. */
	possible = browser_view_can_go(view, 0);
	check(!possible, kind, "a view with no load has no reload");

	/* The first load, stopped while the server has not answered. */
	(void)browser_view_load(view, slow);
	wait_for(view, &started, 1);
	browser_view_stop(view);
	wait_for(view, &stopped, 1);
	check(stopped == 1 && committed == 0, kind, "the first load is stopped");
	possible = browser_view_can_go(view, 0);
	check(possible, kind, "the stopped load can be reloaded");

	/* The reload asks for it again, and can be stopped as well. */
	(void)browser_view_go(view, 0);
	wait_for(view, &started, 2);
	check(started == 2, kind, "the reload starts the load again");
	differs = strcmp(told, slow);
	check(differs == 0, kind, "the reload asks for the same location");
	browser_view_stop(view);
	wait_for(view, &stopped, 2);
	check(stopped == 2, kind, "the reload is stopped");

	/* The next reload shows the page. */
	(void)browser_view_go(view, 0);
	wait_for(view, &committed, 1);
	check(committed == 1, kind, "the page is shown");
	title = browser_view_title(view);
	if (title == NULL)
		title = "";
	differs = strcmp(title, "slow");
	check(differs == 0, kind, "the page is the one asked for");

	/* A later load that is stopped leaves the reload to the page shown. */
	(void)browser_view_load(view, other);
	wait_for(view, &started, 4);
	browser_view_stop(view);
	wait_for(view, &stopped, 3);
	(void)browser_view_go(view, 0);
	wait_for(view, &committed, 2);
	url = browser_view_url(view);
	if (url == NULL)
		url = "";
	differs = strcmp(url, slow);
	check(committed == 2 && differs == 0, kind, "a reload after a later load was stopped shows the page shown before");

	/* The view goes. */
	browser_view_destroy(view);
}

/* Draws a view whose only load was stopped: an empty page, in the dark scheme and then in the light one. */
static void
test_empty(
	const char *port,
	void *stack_base)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_view *view;
	char slow[128];
	int error;

	/* The view, which fetches without blocking. */
	snprintf(slow, sizeof(slow), "http://127.0.0.1:%s/slow", port);
	started = 0;
	stopped = 0;
	committed = 0;
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.committed = committed_cb;
	callbacks.load = load_cb;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = EMPTY_WIDTH;
	options.height = EMPTY_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	check(error == 0, "empty", "the view is made");
	if (error != 0)
		return;

	/* The dark scheme, and the load stopped while the server has not answered. */
	browser_view_set_color_scheme(view, BROWSER_COLOR_SCHEME_DARK);
	(void)browser_view_load(view, slow);
	wait_for(view, &started, 1);
	browser_view_stop(view);
	wait_for(view, &stopped, 1);

	/* The empty page, and the one of the other scheme. */
	wait_pixel(view, 0xff121212U, "the dark scheme's empty page is drawn");
	browser_view_set_color_scheme(view, BROWSER_COLOR_SCHEME_LIGHT);
	wait_pixel(view, 0xffffffffU, "the light scheme's empty page is drawn");
	check(committed == 0, "empty", "no page was told of");

	/* The view goes. */
	browser_view_destroy(view);
}

/* Draws the view until its last pixel has a color, or the longest wait is over, and records the check. */
static void
wait_pixel(
	struct browser_view *view,
	uint32_t wanted,
	const char *label)
{
	static uint32_t pixels[EMPTY_WIDTH * EMPTY_HEIGHT];
	int round;
	int drawn;
	int error;

	/* A drawing each 10 milliseconds. */
	drawn = 0;
	for (round = 0; round < WAIT_ROUNDS && !drawn; round++) {
		(void)browser_view_process(view);
		error = browser_view_render_pixels(view, pixels, EMPTY_WIDTH, EMPTY_HEIGHT, EMPTY_WIDTH * sizeof(pixels[0]));
		if (error == 0 && pixels[EMPTY_WIDTH * EMPTY_HEIGHT - 1U] == wanted)
			drawn = 1;
		if (!drawn)
			usleep(10000);
	}

	/* The color came. */
	check(drawn, "empty", label);
}

/* Counts a page that became the one shown. */
static void
committed_cb(
	void *context,
	struct browser_view *view)
{
	(void)context;
	(void)view;
	committed++;
}

/* Counts a state of a load, and keeps its location. */
static void
load_cb(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	(void)context;
	(void)view;
	(void)error;
	(void)reason;

	/* The state. */
	if (state == BROWSER_LOAD_STARTED)
		started++;
	if (state == BROWSER_LOAD_STOPPED)
		stopped++;

	/* The location. */
	if (url != NULL)
		snprintf(told, sizeof(told), "%s", url);
}

/* Runs the view until a count is reached, or the longest wait is over. */
static void
wait_for(
	struct browser_view *view,
	const int *count,
	int wanted)
{
	int round;

	/* A round each 10 milliseconds. */
	for (round = 0; round < WAIT_ROUNDS && *count < wanted; round++) {
		(void)browser_view_process(view);
		usleep(10000);
	}

	/* What the last round left to tell. */
	(void)browser_view_process(view);
}

/* Records a check, and prints one that failed. */
static void
check(
	int condition,
	const char *kind,
	const char *label)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s: %s\n", kind, label);
}
