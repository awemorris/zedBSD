/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a new color scheme and the window's full screen reach
 * the documents of the iframes a page has already (see
 * browser-frame-environment-host-test.sh, which writes the pages and serves
 * them from two origins).  Each document writes a line to the console as it
 * is made and at each change it hears of; the lines are waited for by name.
 *
 *   browser-frame-environment-host-test http://127.0.0.1:PORT/top
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The view's size. */
#define VIEW_WIDTH	640
#define VIEW_HEIGHT	480

/* How many seconds a line is waited for. */
#define WAIT_SECONDS	4

/* The console lines of every document, each ended by a new line, and the bytes used. */
static char console_log[65536];
static size_t console_used;

/* The pixels the view is drawn into, as a program that shows it does. */
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];

/* The documents of the page and its iframes. */
static const char *const names[] = { "top", "same", "inner", "none", "other", "within", "away" };

/* How many checks failed. */
static unsigned failures;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static void expect(struct browser_view *view, const char *name, const char *told);
static void expect_all(struct browser_view *view, const char *told);

int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
	void *stack_base;
	int error;

	/* The engine's threads, and the page's address. */
	stack_base = PORTABLE_FRAME_ADDRESS();
	if (argc < 2)
		return 2;
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;

	/* A view of its own threads, which frames of other agents need. */
	memset(&callbacks, 0, sizeof(callbacks));
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	callbacks.console = console_cb;
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	if (error != 0)
		return 2;

	/* The documents as they are made. */
	(void)browser_view_load(view, argv[1]);
	expect_all(view, "made dark=false full=false rgb(1, 1, 1) 1");

	/* The dark scheme, the full screen, and both back. */
	browser_view_set_color_scheme(view, BROWSER_COLOR_SCHEME_DARK);
	expect_all(view, "scheme dark=true full=false rgb(2, 2, 2) 1");
	browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_WINDOW);

	/* The page adds an iframe of another origin when it hears of the full screen. */
	expect(view, "late", "made dark=true full=true rgb(2, 2, 2) 0.5");
	expect_all(view, "display dark=true full=true rgb(2, 2, 2) 0.5");
	browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_NONE);
	expect_all(view, "display dark=true full=false rgb(2, 2, 2) 1");
	browser_view_set_color_scheme(view, BROWSER_COLOR_SCHEME_LIGHT);
	expect_all(view, "scheme dark=false full=false rgb(1, 1, 1) 1");
	browser_view_destroy(view);

	/* Reports a failure. */
	if (failures != 0)
		return 1;

	/* Succeeded: every document heard of each change. */
	return 0;
}

/* Keeps a console line of any document. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)source;
	(void)level;

	/* The line and its end, while they fit. */
	if (console_used + length + 2U > sizeof(console_log))
		return;
	memcpy(console_log + console_used, text, length);
	console_used += length;
	console_log[console_used++] = '\n';
	console_log[console_used] = '\0';
}

/* Waits for a line of a document, drawing the view meanwhile. */
static void
expect(
	struct browser_view *view,
	const char *name,
	const char *told)
{
	char line[256];
	const char *found;
	time_t end;
	time_t now;
	int error;

	/* Round after round until the line is there. */
	snprintf(line, sizeof(line), "ENV %s %s\n", name, told);
	now = time(NULL);
	end = now + WAIT_SECONDS;
	while (now <= end) {
		found = strstr(console_log, line);
		if (found != NULL)
			return;
		browser_view_process(view);
		error = browser_view_render_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, (size_t)VIEW_WIDTH * sizeof(uint32_t));
		if (error == 0)
			browser_view_presented(view, 0U);
		usleep(5000);
		now = time(NULL);
	}

	/* It never came. */
	failures++;
	printf("FAIL: no line: %s", line);
	fflush(stdout);
}

/* Waits for a line of each document, then forgets the lines there are. */
static void
expect_all(
	struct browser_view *view,
	const char *told)
{
	size_t index;

	/* Each document in turn. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++)
		expect(view, names[index], told);
	console_used = 0;
	console_log[0] = '\0';
}
