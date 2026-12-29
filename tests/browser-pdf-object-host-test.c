/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a PDF in an object or embed (the view's public calls, pages served on 127.0.0.1 by the shell script):
 * where the viewer shows and takes input, where it does not, and that the page cannot tell another origin's answers
 * apart.  The served PDF paints its pages red, so a shown viewer has red pages on its grey ground.
 *
 *   host-pdf-object HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
 */

#include "browser/browser.h"
#include "pdf/pdf-client.h"
#include "shell/shell.h"
#include "userland/desktop/portable.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600
#define GROUND		0x525659U
#define RED		0xff0000U

static int failures;
static unsigned long checks;
static char console[65536];
static size_t console_length;
static const char *stack_base;
static char base[64];
static int threads;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];
static atomic_int woken;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void
pause_ms(long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

static double
now_s(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

static void
on_console(void *context, struct browser_view *view, int level, const char *text, size_t length)
{
	(void)context;
	(void)view;
	(void)level;
	if (console_length + length + 2 >= sizeof(console))
		return;
	memcpy(console + console_length, text, length);
	console_length += length;
	console[console_length++] = '\n';
	console[console_length] = '\0';
}

static void
on_wake(void *context)
{
	(void)context;
	atomic_fetch_add(&woken, 1);
}

static struct browser_view *
view_new(void)
{
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	static struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = on_console;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threads ? BROWSER_THREADING_OWN : BROWSER_THREADING_CALLER;
	options.wake = on_wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("view %d\n", error);
		exit(2);
	}
	return view;
}

/* Runs the view for a time, drawing it so that the viewers come up to the screen. */
static void
run_for(struct browser_view *view, double seconds)
{
	double end;

	end = now_s() + seconds;
	do {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4);
		pause_ms(10);
	} while (now_s() < end);
}

static unsigned
pixel(int x, int y)
{
	return pixels[y * VIEW_WIDTH + x] & 0xffffffU;
}

/* Loads a page and runs until a pixel takes a colour (at most 20 s). */
static int
wait_pixel(struct browser_view *view, int x, int y, unsigned color)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		run_for(view, 0.05);
		if (pixel(x, y) == color)
			return 1;
	}
	return 0;
}

static void
load(struct browser_view *view, const char *path)
{
	char url[256];
	int error;

	console_length = 0;
	console[0] = '\0';
	snprintf(url, sizeof(url), "%s%s", base, path);
	error = browser_view_load(view, url);
	CHECK(error == 0, "load %s: %d", url, error);
}

static int
logged(const char *line)
{
	const char *at;
	size_t length;

	length = strlen(line);
	for (at = console; (at = strstr(at, line)) != NULL; at++) {
		if ((at == console || at[-1] == '\n') && (at[length] == '\n' || at[length] == '\0'))
			return 1;
	}
	return 0;
}

static int
wait_logged(struct browser_view *view, const char *line)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		if (logged(line))
			return 1;
		run_for(view, 0.05);
	}
	return 0;
}

/* The viewer shows in the box at (x, y) of 390 x 290: a red page below the bar, the grey ground beside it. */
static void
expect_viewer(struct browser_view *view, const char *name, int x, int y)
{
	CHECK(wait_pixel(view, x + 195, y + 150, RED), "%s: page pixel %06x", name, pixel(x + 195, y + 150));
	CHECK(pixel(x + 3, y + 150) == GROUND, "%s: ground pixel %06x", name, pixel(x + 3, y + 150));
}

/* Nothing of a viewer in the box at (x, y). */
static void
expect_none(const char *name, int x, int y)
{
	CHECK(pixel(x + 195, y + 150) != RED && pixel(x + 3, y + 150) != GROUND,
	    "%s: viewer (%06x %06x)", name, pixel(x + 195, y + 150), pixel(x + 3, y + 150));
}

static void
expect_none_anywhere(const char *name)
{
	expect_none(name, 0, 0);
	expect_none(name, 400, 0);
	expect_none(name, 0, 300);
	expect_none(name, 400, 300);
}

static void
test_shown(struct browser_view *view)
{
	printf("shown\n");
	load(view, "/shown");
	CHECK(wait_logged(view, "a load null null"), "object: %s", console);
	CHECK(wait_logged(view, "b load none none"), "embed: %s", console);
	CHECK(wait_logged(view, "c load null null"), "cross object: %s", console);
	expect_viewer(view, "object", 0, 0);
	expect_viewer(view, "embed", 400, 0);
	expect_viewer(view, "cross object", 0, 300);

	printf("redirect\n");
	load(view, "/redirect");
	expect_viewer(view, "object to another origin", 0, 0);
	expect_viewer(view, "embed of another origin back", 400, 0);
}

/* A press in a viewer gives it the focus, and then its zoom keys reach it. */
static void
press_and_zoom(struct browser_view *view, const char *path, const char *name)
{
	load(view, path);
	CHECK(wait_pixel(view, 195, 150, RED), "%s: %06x", name, pixel(195, 150));
	CHECK(pixel(3, 150) == GROUND, "%s: ground %06x", name, pixel(3, 150));
	(void)browser_view_pointer_button(view, 195.0f, 150.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, 195.0f, 150.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.3);
	(void)browser_view_key(view, "+", "+", NULL, 1, 0, BROWSER_MOD_CTRL);
	(void)browser_view_key(view, "+", "+", NULL, 0, 0, BROWSER_MOD_CTRL);
	CHECK(wait_pixel(view, 3, 150, RED), "%s: zoomed %06x", name, pixel(3, 150));
}

static void
test_input(struct browser_view *view)
{
	printf("input\n");
	press_and_zoom(view, "/click-object", "object");
	press_and_zoom(view, "/click-embed", "cross embed");
}

/* Whether a line of the console starts with a text and ends with another. */
static int
line_ends(const char *start, const char *end)
{
	const char *at;
	const char *stop;
	size_t length;

	length = strlen(end);
	for (at = console; (at = strstr(at, start)) != NULL; at++) {
		if (at != console && at[-1] != '\n')
			continue;
		stop = strchr(at, '\n');
		if (stop != NULL && (size_t)(stop - at) >= length && memcmp(stop - length, end, length) == 0)
			return 1;
	}
	return 0;
}

/*
 * Another origin's answers that show nothing: an object hears error of each; an embed hears load of a load that
 * failed and nothing of data of a type that is not shown or sent as an attachment.
 */
static void
test_failures(struct browser_view *view)
{
	static const char *const names[] = { "missing", "refused", "xfo", "ancestors", "zip", "attach", "octet" };
	static const size_t failed_loads = 4;
	char line[128];
	size_t index;

	printf("failures\n");
	load(view, "/failures");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		snprintf(line, sizeof(line), "object-%s error null null", names[index]);
		CHECK(logged(line), "%s: %s", line, console);
		snprintf(line, sizeof(line), "object-%s load ", names[index]);
		CHECK(strstr(console, line) == NULL, "%s", line);
		snprintf(line, sizeof(line), "object-%s box ", names[index]);
		CHECK(line_ends(line, " fallback true"), "%s: %s", line, console);
		if (index < failed_loads) {
			snprintf(line, sizeof(line), "embed-%s load none none", names[index]);
			CHECK(logged(line), "%s: %s", line, console);
		} else {
			snprintf(line, sizeof(line), "embed-%s load ", names[index]);
			CHECK(strstr(console, line) == NULL, "%s", line);
		}
		snprintf(line, sizeof(line), "embed-%s error ", names[index]);
		CHECK(strstr(console, line) == NULL, "%s", line);
		snprintf(line, sizeof(line), "embed-%s box 300x150", names[index]);
		CHECK(logged(line), "%s: %s", line, console);
	}
}

static void
test_refused(struct browser_view *view)
{
	printf("refused\n");
	load(view, "/same-refused");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	run_for(view, 1.0);
	expect_none_anywhere("same origin refused");
}

static void
test_policies(struct browser_view *view)
{
	static const char *const paths[] = { "/object-none", "/default-none" };
	size_t index;

	for (index = 0; index < sizeof(paths) / sizeof(paths[0]); index++) {
		printf("%s\n", paths[index]);
		load(view, paths[index]);
		CHECK(wait_logged(view, "done"), "done: %s", console);
		run_for(view, 1.0);
		expect_none_anywhere(paths[index]);
	}

	/* A redirect out of what object-src allows ends nothing shown. */
	printf("/hop\n");
	load(view, "/hop");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	run_for(view, 1.0);
	expect_none_anywhere("hop");

	/* frame-src says nothing about an object or embed. */
	printf("/frame-none\n");
	load(view, "/frame-none");
	expect_viewer(view, "object under frame-src", 0, 0);
	expect_viewer(view, "embed under frame-src", 400, 0);
}

/* Data changed lets the viewer go, and so does taking the element out. */
static void
test_change(struct browser_view *view)
{
	printf("change\n");
	load(view, "/change");
	expect_viewer(view, "object before", 0, 0);
	expect_viewer(view, "embed before", 400, 0);
	CHECK(wait_pixel(view, 195, 150, 0x008000U), "object after: %06x", pixel(195, 150));
	run_for(view, 0.5);
	expect_none("embed after", 400, 0);
	CHECK(wait_logged(view, "removed"), "removed: %s", console);
	run_for(view, 0.3);
	CHECK(pixel(195, 150) == 0xffffffU, "removed: %06x", pixel(195, 150));
}

int
main(int argc, char **argv)
{
	const char *stack = (const char *)PORTABLE_FRAME_ADDRESS();
	struct browser_view *view;
	struct wb_pdf_limits limits;
	static char helper[1024];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 4)
		return 2;
	stack_base = stack;
	snprintf(helper, sizeof(helper), "%s", argv[1]);
	snprintf(base, sizeof(base), "http://127.0.0.1:%s", argv[2]);
	threads = strcmp(argv[3], "threads") == 0;
	if (browser_threads_set(shell_threads()) != 0)
		return 2;
	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	wb_pdf_client_set_limits(&limits);

	view = view_new();
	test_shown(view);
	test_input(view);
	test_failures(view);
	test_refused(view);
	test_policies(view);
	test_change(view);
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}
