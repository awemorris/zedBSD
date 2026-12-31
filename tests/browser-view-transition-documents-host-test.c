/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which navigations of the program's own give a view transition between two
 * documents: none for a location loaded or followed by the program (its
 * address field), nor for its reload, and one for its Back and Forward.  The
 * pages say what their pageswap and pagereveal carry on the console, which is
 * written to the standard output after a line naming the step.
 *
 *   browser-view-transition-documents-host-test http://127.0.0.1:PORT
 */

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <browser/browser.h>

#include "userland/tests/browser-threads/threads-posix.h"

/* The size of the view, in pixels, and the time a step is given. */
#define TEST_WIDTH 480U
#define TEST_HEIGHT 360U
#define TEST_BUDGET_MS 1500U

/* The drawing that stands for the window's: woken by each frame committed. */
struct test_drawer {
	struct browser_view *view;
	pthread_mutex_t lock;
	pthread_cond_t woken_cond;
	int woken;
	int ending;
};

static void test_console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void test_frame_wake(void *context);
static void *test_draw(void *argument);
static int test_step(struct browser_view *view, const char *name, int error);

int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct test_drawer drawer;
	struct browser_view *view;
	pthread_t thread;
	char first[256];
	char second[256];
	int failed;
	int error;
	int local;

	if (argc != 2) {
		fprintf(stderr, "usage: %s http://127.0.0.1:PORT\n", argv[0]);
		return 2;
	}
	(void)snprintf(first, sizeof(first), "%s/a", argv[1]);
	(void)snprintf(second, sizeof(second), "%s/b", argv[1]);

	/* The engine's threads are the test's. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		fprintf(stderr, "cannot set the threads: %d\n", error);
		return 1;
	}

	/* A view of its own threads, as the window's, drawn by a thread of the test. */
	memset(&drawer, 0, sizeof(drawer));
	pthread_mutex_init(&drawer.lock, NULL);
	pthread_cond_init(&drawer.woken_cond, NULL);
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = test_console;
	memset(&fonts, 0, sizeof(fonts));
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = &local;
	options.width = TEST_WIDTH;
	options.height = TEST_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = test_frame_wake;
	options.frame_wake_context = &drawer;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		fprintf(stderr, "cannot make a view: %d\n", error);
		return 1;
	}
	drawer.view = view;
	error = pthread_create(&thread, NULL, test_draw, &drawer);
	if (error != 0) {
		fprintf(stderr, "cannot start the drawing: %d\n", error);
		return 1;
	}

	/* Each navigation of the program's own, settled before the next. */
	failed = 0;
	failed |= test_step(view, "load a", browser_view_load(view, first));
	failed |= test_step(view, "load b", browser_view_load(view, second));
	failed |= test_step(view, "back", browser_view_go(view, -1));
	failed |= test_step(view, "forward", browser_view_go(view, 1));
	failed |= test_step(view, "reload", browser_view_go(view, 0));
	failed |= test_step(view, "follow a", browser_view_follow(view, first));
	failed |= test_step(view, "load a again", browser_view_load(view, first));

	/* The drawing ends before the view it draws. */
	pthread_mutex_lock(&drawer.lock);
	drawer.ending = 1;
	pthread_cond_signal(&drawer.woken_cond);
	pthread_mutex_unlock(&drawer.lock);
	pthread_join(thread, NULL);
	browser_view_destroy(view);
	return failed;
}

/* A console line of the page, on the standard output. */
static void
test_console(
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
	fflush(stdout);
}

/* A frame was committed: the drawing is woken. */
static void
test_frame_wake(
	void *context)
{
	struct test_drawer *drawer;

	drawer = context;
	pthread_mutex_lock(&drawer->lock);
	drawer->woken = 1;
	pthread_cond_signal(&drawer->woken_cond);
	pthread_mutex_unlock(&drawer->lock);
}

/* Draws and presents each frame committed, until the end. */
static void *
test_draw(
	void *argument)
{
	struct test_drawer *drawer;
	uint32_t *pixels;
	int ending;
	int error;

	drawer = argument;
	pixels = calloc(TEST_WIDTH * TEST_HEIGHT, sizeof(*pixels));
	for (;;) {
		pthread_mutex_lock(&drawer->lock);
		while (!drawer->woken && !drawer->ending)
			pthread_cond_wait(&drawer->woken_cond, &drawer->lock);
		drawer->woken = 0;
		ending = drawer->ending;
		pthread_mutex_unlock(&drawer->lock);
		if (ending)
			break;
		error = 0;
		if (pixels != NULL)
			error = browser_view_render_pixels(drawer->view, pixels, TEST_WIDTH, TEST_HEIGHT, TEST_WIDTH * sizeof(*pixels));
		if (error == 0)
			browser_view_presented(drawer->view, 0);
	}
	free(pixels);
	return NULL;
}

/* Names the step, lets the view settle after it and says whether it could be done. */
static int
test_step(
	struct browser_view *view,
	const char *name,
	int error)
{
	printf("-- %s\n", name);
	fflush(stdout);
	if (error == 0)
		error = browser_view_settle(view, TEST_BUDGET_MS, 0U);
	if (error != 0) {
		printf("error %d\n", error);
		return 1;
	}

	/* Succeeded: the view is at rest. */
	return 0;
}
