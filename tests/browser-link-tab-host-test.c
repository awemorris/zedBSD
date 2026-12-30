/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of opening a link in a window behind the page: Control with
 * the click and the middle button's click ask the program for a window with
 * the request's background set, leave the page where it was, and keep what
 * the page's scripts, sandbox and policies say; a program that opens no
 * window has nothing opened and its page stays.
 *
 * Run from the repository's root by tests/browser-link-tab-host-test.sh,
 * which builds libbrowser first and serves the pages over HTTP from two
 * servers; the arguments are the two origins' addresses.  Prints one line per
 * check and a summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The most new windows one case keeps. */
#define OPENS_MAX	8

/* What one new window asked of the program. */
struct opened {
	char url[512];
	char referrer[512];
	int background;
};

/* The new windows asked for since a case began, and how many (more than kept when they overflow). */
static struct opened opens[OPENS_MAX];
static int open_count;

/* The last value ("R ...") the page told. */
static char result_line[512];

/* How many console lines refused a popup or a local file since a case began. */
static int popup_lines;
static int local_lines;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

/* The page's address and the other origin's. */
static const char *page_origin;
static const char *frame_origin;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void start(struct browser_view *view);
static void press(struct browser_view *view, float x, float y, int button, uint32_t modifiers);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_stays(struct browser_view *view, const char *what);
static void expect_opened(const char *what, int index, const char *path, const char *origin);
static void expect_count(const char *what, int wanted);
static int make(int threaded, int windows, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view, int threaded);
static void alone_cases(struct browser_view *view);

/* Keeps what the page writes to its console, and counts the refusals. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	char line[1024];
	size_t kept;

	(void)context;
	(void)view;
	(void)level;

	/* The line as a string. */
	kept = length;
	if (kept >= sizeof(line))
		kept = sizeof(line) - 1U;
	memcpy(line, text, kept);
	line[kept] = '\0';

	/* A value the page told, or a refusal. */
	if (strncmp(line, "R ", 2U) == 0) {
		snprintf(result_line, sizeof(result_line), "%.500s", line + 2);
		return;
	}
	if (strstr(line, "allow-popups") != NULL)
		popup_lines++;
	if (strstr(line, "Not allowed to load local resource") != NULL)
		local_lines++;
}

/* Keeps what a new window asks, and answers that it is opened. */
static int
open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct opened *kept;

	(void)context;
	(void)view;

	if (open_count < OPENS_MAX) {
		kept = &opens[open_count];
		snprintf(kept->url, sizeof(kept->url), "%.500s", request->url);
		snprintf(kept->referrer, sizeof(kept->referrer), "%.500s", request->referrer != NULL ? request->referrer : "");
		kept->background = request->background;
	}
	open_count++;
	return 0;
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
}

/* Lets the page's tasks run, as the program's loop does over a short time, and draws it. */
static void
turn(
	struct browser_view *view)
{
	int round;

	for (round = 0; round < 4; round++) {
		(void)browser_view_settle(view, 30, BROWSER_SETTLE_LAYOUT);
		usleep(10000);
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
	}
}

/* Runs the view's timers and draws it for a while. */
static void
wait_ms(
	struct browser_view *view,
	int ms)
{
	int passed;

	for (passed = 0; passed < ms; passed += 20) {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		usleep(20000);
	}
	turn(view);
}

/* Forgets the calls of before, far enough from the last press that the next is a click of its own. */
static void
start(
	struct browser_view *view)
{
	wait_ms(view, 600);
	open_count = 0;
	popup_lines = 0;
	local_lines = 0;
}

/* Presses a button at a place with the modifiers held and lets it go there. */
static void
press(
	struct browser_view *view,
	float x,
	float y,
	int button,
	uint32_t modifiers)
{
	(void)browser_view_pointer_move(view, x, y, modifiers);
	(void)browser_view_pointer_button(view, x, y, button, 1, modifiers);
	turn(view);
	(void)browser_view_pointer_button(view, x, y, button, 0, modifiers);
	wait_ms(view, 300);
}

/* Asks the page for the value of an expression. */
static const char *
value_of(
	struct browser_view *view,
	const char *script)
{
	char name[1024];

	result_line[0] = '\0';
	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	turn(view);
	return result_line;
}

/* Counts one check. */
static void
check(
	int ok,
	const char *what,
	const char *got,
	const char *wanted)
{
	checks++;
	if (ok) {
		printf("ok: %s\n", what);
		return;
	}
	failures++;
	printf("FAIL: %s (got \"%s\", expected \"%s\")\n", what, got, wanted);
}

/* Checks that the view still shows the page. */
static void
expect_stays(
	struct browser_view *view,
	const char *what)
{
	char wanted[600];
	char name[600];
	const char *got;

	snprintf(wanted, sizeof(wanted), "%spage.html", page_origin);
	snprintf(name, sizeof(name), "%s: the page stays", what);
	got = browser_view_url(view);
	check(strcmp(got, wanted) == 0, name, got, wanted);
}

/* Checks how many new windows were asked for. */
static void
expect_count(
	const char *what,
	int wanted)
{
	char got[32];
	char expected[32];
	char name[600];

	snprintf(got, sizeof(got), "%d", open_count);
	snprintf(expected, sizeof(expected), "%d", wanted);
	snprintf(name, sizeof(name), "%s: %d new windows", what, wanted);
	check(open_count == wanted, name, got, expected);
}

/* Checks that the window at index was asked for behind the page, at a path of an origin. */
static void
expect_opened(
	const char *what,
	int index,
	const char *path,
	const char *origin)
{
	char wanted[1200];
	char got[1200];
	char name[600];

	snprintf(wanted, sizeof(wanted), "%s%s behind", origin, path);
	if (index >= open_count || index >= OPENS_MAX)
		snprintf(got, sizeof(got), "nothing");
	else
		snprintf(got, sizeof(got), "%s %s", opens[index].url, opens[index].background ? "behind" : "in front");
	snprintf(name, sizeof(name), "%s: window %d is %s", what, index, path);
	check(strcmp(got, wanted) == 0, name, got, wanted);
}

/* Makes a view of the page, with or without a program that opens windows. */
static int
make(
	int threaded,
	int windows,
	void *stack_base,
	struct browser_view **out)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	char address[600];
	int error;

	/* The callbacks, which the view keeps a copy of. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_line;
	if (windows)
		callbacks.open_window = open_window;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (threaded) {
		options.threading = BROWSER_THREADING_OWN;
		options.fetch = BROWSER_FETCH_BACKGROUND;
		options.wake = wake;
		options.frame_wake = wake;
	}
	error = browser_view_create(&options, out);
	if (error != 0)
		return error;
	(void)browser_view_focus(*out, 1);
	snprintf(address, sizeof(address), "%spage.html", page_origin);
	error = browser_view_load(*out, address);
	if (error != 0)
		return error;
	wait_ms(*out, 1500);

	/* Succeeded: the page is shown. */
	return 0;
}

/* The cases of a view whose program opens windows. */
static void
cases(
	struct browser_view *view,
	int threaded)
{
	const uint32_t ctrl = BROWSER_MOD_CTRL;
	const char *got;
	char wanted[600];

	/* Control with the click and the middle button's click open behind the page. */
	start(view);
	press(view, 10, 10, BROWSER_BUTTON_PRIMARY, ctrl);
	expect_count("Control-click", 1);
	expect_opened("Control-click", 0, "one.html", page_origin);
	snprintf(wanted, sizeof(wanted), "%spage.html", page_origin);
	check(strcmp(opens[0].referrer, wanted) == 0, "Control-click: the referrer", opens[0].referrer, wanted);
	expect_stays(view, "Control-click");

	start(view);
	press(view, 10, 10, BROWSER_BUTTON_MIDDLE, 0);
	expect_count("middle click", 1);
	expect_opened("middle click", 0, "one.html", page_origin);
	expect_stays(view, "middle click");

	/* A target, a download and a named target make no difference. */
	start(view);
	press(view, 10, 50, BROWSER_BUTTON_PRIMARY, ctrl);
	press(view, 10, 90, BROWSER_BUTTON_PRIMARY, ctrl);
	press(view, 10, 130, BROWSER_BUTTON_MIDDLE, 0);
	expect_count("target, download, name", 3);
	expect_opened("_blank", 0, "two.html", page_origin);
	expect_opened("download", 1, "three.html", page_origin);
	expect_opened("named target", 2, "four.html", page_origin);
	expect_stays(view, "target, download, name");

	/* noreferrer sends no referrer. */
	start(view);
	press(view, 10, 170, BROWSER_BUTTON_PRIMARY, ctrl);
	expect_count("noreferrer", 1);
	expect_opened("noreferrer", 0, "five.html", page_origin);
	check(opens[0].referrer[0] == '\0', "noreferrer: no referrer", opens[0].referrer, "");

	/* A script URL does nothing. */
	start(view);
	press(view, 10, 210, BROWSER_BUTTON_PRIMARY, ctrl);
	press(view, 10, 210, BROWSER_BUTTON_MIDDLE, 0);
	expect_count("javascript:", 0);
	got = value_of(view, "String(window.ran)");
	check(strcmp(got, "undefined") == 0, "javascript: it did not run", got, "undefined");

	/* No link, and a click the page canceled. */
	start(view);
	press(view, 10, 250, BROWSER_BUTTON_MIDDLE, 0);
	press(view, 10, 250, BROWSER_BUTTON_PRIMARY, ctrl);
	expect_count("no link", 0);
	start(view);
	press(view, 10, 290, BROWSER_BUTTON_PRIMARY, ctrl);
	press(view, 10, 290, BROWSER_BUTTON_MIDDLE, 0);
	expect_count("canceled", 0);
	expect_stays(view, "canceled");

	/* A checkbox is clicked as it always is. */
	start(view);
	press(view, 10, 330, BROWSER_BUTTON_PRIMARY, ctrl);
	expect_count("checkbox", 0);
	got = value_of(view, "String(document.getElementById('cb').checked)");
	check(strcmp(got, "true") == 0, "checkbox: it is checked", got, "true");

	/* A local file is not opened from a page of the web. */
	start(view);
	press(view, 10, 370, BROWSER_BUTTON_PRIMARY, ctrl);
	expect_count("file:", 0);
	check(local_lines == 1, "file: one console line", local_lines == 0 ? "none" : "more", "one");
	expect_stays(view, "file:");

	/* A link of a frame of the page's origin. */
	start(view);
	press(view, 10, 410, BROWSER_BUTTON_PRIMARY, ctrl);
	press(view, 10, 410, BROWSER_BUTTON_MIDDLE, 0);
	expect_count("frame", 2);
	expect_opened("frame Control-click", 0, "inner.html", page_origin);
	expect_opened("frame middle click", 1, "inner.html", page_origin);
	expect_stays(view, "frame");

	/* A sandboxed frame without allow-popups opens nothing and says so. */
	start(view);
	press(view, 10, 450, BROWSER_BUTTON_PRIMARY, ctrl);
	expect_count("sandboxed frame", 0);
	check(popup_lines == 1, "sandboxed frame: one console line", popup_lines == 0 ? "none" : "more", "one");
	expect_stays(view, "sandboxed frame");

	/* A frame of another origin, which only a view of its own threads gives an agent of its own (and loads over HTTP). */
	if (threaded) {
		start(view);
		press(view, 10, 490, BROWSER_BUTTON_PRIMARY, ctrl);
		press(view, 10, 490, BROWSER_BUTTON_MIDDLE, 0);
		expect_count("other origin", 2);
		expect_opened("other origin Control-click", 0, "inner.html", frame_origin);
		expect_opened("other origin middle click", 1, "inner.html", frame_origin);
		expect_stays(view, "other origin");
	}

	/* A plain click still navigates, and asks for no window. */
	start(view);
	press(view, 10, 10, BROWSER_BUTTON_PRIMARY, 0);
	expect_count("plain click", 0);
	snprintf(wanted, sizeof(wanted), "%sone.html", page_origin);
	got = browser_view_url(view);
	check(strcmp(got, wanted) == 0, "plain click: it navigates", got, wanted);
}

/* The cases of a view whose program opens no window: nothing is opened and the page stays. */
static void
alone_cases(
	struct browser_view *view)
{
	start(view);
	press(view, 10, 10, BROWSER_BUTTON_PRIMARY, BROWSER_MOD_CTRL);
	expect_stays(view, "no window, Control-click");
	start(view);
	press(view, 10, 50, BROWSER_BUTTON_MIDDLE, 0);
	expect_stays(view, "no window, middle click");
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	int error;
	int threaded;
	int windows;

	/* The two origins. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s PAGE_ORIGIN FRAME_ORIGIN\n", argv[0]);
		return 2;
	}
	page_origin = argv[1];
	frame_origin = argv[2];
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads; with and without a program that opens windows. */
	for (threaded = 0; threaded < 2; threaded++) {
		for (windows = 1; windows >= 0; windows--) {
			printf("-- %s, %s\n", threaded ? "own threads" : "caller's thread", windows ? "windows" : "no windows");
			error = make(threaded, windows, __builtin_frame_address(0), &view);
			if (error != 0) {
				printf("FAIL (view %d)\n", error);
				return 1;
			}
			if (windows)
				cases(view, threaded);
			else
				alone_cases(view);
			browser_view_destroy(view);
		}
	}

	/* The summary. */
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
