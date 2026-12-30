/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shows a page in a view and moves and presses the mouse, writing what the
 * page logs.  Each step (move:X,Y or click:X,Y) is followed by half a second
 * of the program's loop, in which the pointer rests.
 *
 * Built and run by tests/browser-pointer-layout-over-host-test.sh.
 *   PROGRAM own|caller PAGE STEP...
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		400
#define HEIGHT		400

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void wake(void *context);
static void rest(struct browser_view *view, int ms);

/* Writes a line the page logs. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)view;
	(void)level;

	printf("%.*s\n", (int)length, text);
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
}

/* Runs the view and draws it for a while. */
static void
rest(
	struct browser_view *view,
	int ms)
{
	int passed;

	for (passed = 0; passed < ms; passed += 10) {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		usleep(10000);
	}
}

/* Shows the page and carries out the steps. */
int
main(
	int argc,
	char **argv)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	struct browser_view *view;
	float x;
	float y;
	int index;
	int error;

	/* The view. */
	if (argc < 3)
		return 2;
	browser_threads_set(browser_threads_posix());
	callbacks.console = console_line;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (strcmp(argv[1], "own") == 0) {
		options.threading = BROWSER_THREADING_OWN;
		options.fetch = BROWSER_FETCH_BACKGROUND;
		options.wake = wake;
		options.frame_wake = wake;
	}
	error = browser_view_create(&options, &view);
	if (error == 0)
		error = browser_view_load(view, argv[2]);
	if (error != 0) {
		printf("view: %d\n", error);
		return 1;
	}
	rest(view, 800);

	/* The steps. */
	for (index = 3; index < argc; index++) {
		if (sscanf(argv[index], "%*[a-z]:%f,%f", &x, &y) != 2)
			return 2;
		(void)browser_view_pointer_move(view, x, y, 0U);
		if (strncmp(argv[index], "click:", 6) == 0) {
			(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0U);
			(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0U);
		}
		rest(view, 500);
	}
	browser_view_destroy(view);
	return 0;
}
