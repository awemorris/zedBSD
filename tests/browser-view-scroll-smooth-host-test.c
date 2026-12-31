/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a page that scrolls smoothly by itself while the person
 * scrolls it (libbrowser): a wheel, a key and a scroll the program places
 * take the page over, which stays where they put it and has one scrollend.
 *
 *   browser-view-scroll-smooth-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-scroll-smooth-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * page and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LIMIT_MS	15000.0
#define WIDTH	600U
#define HEIGHT	400U

static uint32_t pixels[WIDTH * HEIGHT];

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

/* Brings the view's state up to date, drawing it as a window does (its frames wait for the presents), until the condition holds or the time is out. */
static int
wait_for(struct browser_view *view, int (*done)(struct browser_view *view), double limit_ms)
{
	double end;

	end = now_ms() + limit_ms;
	for (;;) {
		browser_view_process(view);
		if (browser_view_render_pixels(view, pixels, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t)) == 0)
			browser_view_presented(view, 0U);
		if (done != NULL && done(view))
			return 1;
		if (now_ms() > end)
			return 0;
		usleep(8000);
	}
}

/* The page is parsed and laid out (its script set the title). */
static int
page_ready(struct browser_view *view)
{
	const char *title;

	title = browser_view_title(view);
	return title != NULL && strcmp(title, "0") == 0;
}

/* The page is well on its way down. */
static int
on_its_way(struct browser_view *view)
{
	return browser_view_scroll_y(view) > 2000.0;
}

static int
write_page(const char *path)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><title>0</title><body style=\"margin:0\"><div style=\"height:100000px\"></div><script>\n"
	    "let ends = 0;\n"
	    "addEventListener('scrollend', () => { document.title = ++ends; });\n"
	    "addEventListener('keydown', e => {\n"
	    "	if (e.key === 'a')\n"
	    "		scrollTo({ top: 50000, behavior: 'smooth' });\n"
	    "	if (e.key === 'z') {\n"
	    "		ends = -1;\n"
	    "		scrollTo({ top: 5, behavior: 'instant' });\n"
	    "		scrollTo({ top: 0, behavior: 'instant' });\n"
	    "	}\n"
	    "});\n"
	    "</script>\n");
	return fclose(file);
}

/* Has the page start its smooth scroll, gives it the person's input kind (0 a wheel down, 1 a wheel up, 2 an arrow key, 3 a place), and checks where it stays. */
static void
person(struct browser_view *view, int kind, const char *what)
{
	char text[128];
	double y;
	int error;

	/* At the top, with no scrollend counted. */
	(void)browser_view_key(view, "z", "", "", 1, 0, 0U);
	(void)browser_view_key(view, "z", "", "", 0, 0, 0U);
	(void)wait_for(view, page_ready, LIMIT_MS);
	(void)wait_for(view, NULL, 100.0);

	/* On its way. */
	(void)browser_view_key(view, "a", "", "", 1, 0, 0U);
	(void)browser_view_key(view, "a", "", "", 0, 0, 0U);
	snprintf(text, sizeof(text), "%s: it moves", what);
	check(wait_for(view, on_its_way, LIMIT_MS), text);

	/* The input. */
	error = 0;
	if (kind == 0)
		error = browser_view_wheel(view, 300.0f, 200.0f, 0.0f, 100.0f, 0U);
	else if (kind == 1)
		error = browser_view_wheel(view, 300.0f, 200.0f, 0.0f, -100.0f, 0U);
	else if (kind == 2)
		error = browser_view_key(view, "ArrowDown", "", "", 1, 0, 0U);
	else
		error = browser_view_scroll_to(view, 0.0, browser_view_scroll_y(view) + 30.0);
	snprintf(text, sizeof(text), "%s: the input is taken", what);
	check(error == 0, text);

	/* It stays, well short of the place it went to. */
	(void)wait_for(view, NULL, 500.0);
	y = browser_view_scroll_y(view);
	(void)wait_for(view, NULL, 1500.0);
	snprintf(text, sizeof(text), "%s: it stays where it was stopped (%.0f, then %.0f)", what, y, browser_view_scroll_y(view));
	check(y < 49000.0 && browser_view_scroll_y(view) == y, text);
	snprintf(text, sizeof(text), "%s: one scrollend (%s)", what, browser_view_title(view));
	check(strcmp(browser_view_title(view), "1") == 0, text);
}

int
main(int argc, char **argv)
{
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
	char page[1024];
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-scroll-smooth-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(page, sizeof(page), "%s/scroll-smooth.html", argv[1]);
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
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	check(error == 0, "view: made");
	if (error != 0)
		return 1;
	error = browser_view_load(view, page);
	check(error == 0, "view: loads");
	check(wait_for(view, page_ready, LIMIT_MS), "view: the page is shown");

	person(view, 0, "a wheel down");
	person(view, 1, "a wheel up");
	person(view, 2, "an arrow key");
	person(view, 3, "a place of the program's");

	browser_view_destroy(view);
	printf("browser-view-scroll-smooth-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
