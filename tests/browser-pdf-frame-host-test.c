/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a PDF in an iframe (the view's public calls, pages served on 127.0.0.1 by the shell script): where
 * the viewer shows, where it does not, what the page around it reaches, and that a frame's box follows its width.
 * The served PDF paints its pages red, so a shown frame has red pages on the viewer's grey ground.
 *
 *   host-pdf-frame HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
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

/* The viewer shows in the frame at (x, y) of 390 x 290: a red page below the bar, the grey ground beside it. */
static void
expect_viewer(struct browser_view *view, const char *name, int x, int y)
{
	CHECK(wait_pixel(view, x + 195, y + 150, RED), "%s: page pixel %06x", name, pixel(x + 195, y + 150));
	CHECK(pixel(x + 3, y + 150) == GROUND, "%s: ground pixel %06x", name, pixel(x + 3, y + 150));
}

/* Nothing of a viewer in the frame at (x, y). */
static void
expect_none(const char *name, int x, int y)
{
	CHECK(pixel(x + 195, y + 150) != RED && pixel(x + 3, y + 150) != GROUND,
	    "%s: viewer (%06x %06x)", name, pixel(x + 195, y + 150), pixel(x + 3, y + 150));
}

static void
test_shown(struct browser_view *view)
{
	printf("shown\n");
	load(view, "/shown");
	CHECK(wait_logged(view, "same load null null SecurityError"), "same: %s", console);
	CHECK(wait_logged(view, "cross load null null SecurityError"), "cross: %s", console);
	CHECK(wait_logged(view, "sandbox load null null SecurityError"), "sandbox: %s", console);
	expect_viewer(view, "same", 0, 0);
	expect_viewer(view, "cross", 400, 0);
	expect_viewer(view, "sandbox", 0, 300);

	printf("inner\n");
	load(view, "/inner");
	CHECK(wait_logged(view, "redirect load null null SecurityError"), "redirect: %s", console);
	expect_viewer(view, "srcdoc inner", 0, 0);
	expect_viewer(view, "redirect", 400, 0);
	expect_viewer(view, "404", 0, 300);

	printf("remote\n");
	load(view, "/remote");
	expect_viewer(view, "in a frame of another origin", 0, 0);
}

static void
test_refused(struct browser_view *view)
{
	printf("refused\n");
	load(view, "/refused");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	run_for(view, 1.0);
	expect_none("xfo deny", 0, 0);
	expect_none("attachment", 400, 0);
	expect_none("204", 0, 300);
	expect_none("zip", 400, 300);
	CHECK(strstr(console, "Downloads are not supported yet") != NULL, "attachment line: %s", console);

	printf("policies\n");
	load(view, "/policies");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	run_for(view, 1.0);
	expect_none("frame-ancestors", 0, 0);
	expect_none("cross SAMEORIGIN", 400, 0);
	load(view, "/framesrc");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	run_for(view, 1.0);
	expect_none("frame-src", 0, 0);
}

/* A frame made narrower by its page arranges its pages again, at 300 - 16 px wide. */
static void
test_width(struct browser_view *view)
{
	printf("width\n");
	load(view, "/width");
	CHECK(wait_pixel(view, 500, 100, RED), "wide: %06x", pixel(500, 100));
	CHECK(wait_logged(view, "narrow"), "narrow: %s", console);
	CHECK(wait_pixel(view, 297, 100, GROUND), "narrow ground: %06x", pixel(297, 100));
	CHECK(wait_pixel(view, 150, 100, RED), "narrow page: %06x", pixel(150, 100));
	CHECK(pixel(290, 100) == RED, "narrow page edge: %06x", pixel(290, 100));
}

/* The frame pointed elsewhere, then taken out, lets its viewer go. */
static void
test_leave(struct browser_view *view)
{
	printf("leave\n");
	load(view, "/leave");
	expect_viewer(view, "before", 0, 0);
	CHECK(wait_logged(view, "other load"), "other: %s", console);
	CHECK(wait_pixel(view, 195, 150, 0x008000U), "green: %06x", pixel(195, 150));
	CHECK(wait_logged(view, "removed"), "removed: %s", console);
	run_for(view, 0.3);
	expect_none("removed", 0, 0);
}

/* What the page and a frame of it are told of the viewer: pdfViewerEnabled, plugins and mimeTypes. */
static void
test_navigator(struct browser_view *view, const char *expected)
{
	char line[64];

	printf("navigator\n");
	load(view, "/navigator");
	snprintf(line, sizeof(line), "page %s", expected);
	CHECK(wait_logged(view, line), "page: %s", console);
	snprintf(line, sizeof(line), "frame %s", expected);
	CHECK(wait_logged(view, line), "frame: %s", console);
}

/* Where the reader cannot be started a PDF in a frame is not shown. */
static void
test_absent(struct browser_view *view)
{
	printf("absent\n");
	load(view, "/plain");
	CHECK(wait_logged(view, "done"), "done: %s", console);
	run_for(view, 1.0);
	expect_none("no reader", 0, 0);
	CHECK(strstr(console, "cannot be shown") != NULL, "no reader line: %s", console);
}

/* Six frames, three of them far below the screen: the three on the screen all show. */
static void
test_many(struct browser_view *view)
{
	printf("many\n");
	load(view, "/many");
	expect_viewer(view, "first", 0, 0);
	expect_viewer(view, "second", 400, 0);
	expect_viewer(view, "third", 0, 300);
}

int
main(int argc, char **argv)
{
	const char *stack = (const char *)PORTABLE_FRAME_ADDRESS();
	struct browser_view *view;
	struct wb_pdf_limits limits;
	static char helper[1024];
	int absent;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 4)
		return 2;
	stack_base = stack;
	snprintf(helper, sizeof(helper), "%s", argv[1]);
	snprintf(base, sizeof(base), "http://127.0.0.1:%s", argv[2]);
	threads = strcmp(argv[3], "threads") == 0;
	absent = strcmp(argv[3], "absent") == 0;
	if (browser_threads_set(shell_threads()) != 0)
		return 2;
	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	wb_pdf_client_set_limits(&limits);

	view = view_new();
	if (absent) {
		test_navigator(view, "false 0 0");
		test_absent(view);
	} else {
		test_navigator(view, "true 5 2");
		test_shown(view);
		test_refused(view);
		test_width(view);
		test_leave(view);
		test_many(view);
	}
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}
