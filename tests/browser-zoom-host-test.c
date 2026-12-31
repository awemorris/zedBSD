/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the page's zoom: Control with the plus, the minus or the
 * zero, and Control with the wheel, ask the program (the zoom callback) for
 * the page larger, smaller or at its own size unless the page's scripts or a
 * PDF's viewer took them; a program without the callback hears nothing and
 * the wheel scrolls as before.
 *
 * Run from the repository's root by tests/browser-zoom-host-test.sh, which
 * builds libbrowser first and serves the pages over HTTP; the argument is the
 * origin's address.  Prints one line per check and a summary; the last line
 * is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The most steps one case keeps. */
#define STEPS_MAX	16

/* The steps asked for since a case began, and how many (more than kept when they overflow). */
static int steps[STEPS_MAX];
static int step_count;

/* The last value ("R ...") the page told. */
static char result_line[512];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

/* The page's address. */
static const char *page_origin;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void zoom_asked(void *context, struct browser_view *view, int step);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void start(struct browser_view *view, const char *script);
static void stroke(struct browser_view *view, const char *key, const char *code, uint32_t modifiers);
static void wheel(struct browser_view *view, float x, float y, float delta_y, uint32_t modifiers);
static void click(struct browser_view *view, float x, float y);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_steps(const char *what, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static int make(int threaded, int zooms, const char *page, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view, int threaded);
static void alone_cases(struct browser_view *view);
static void pdf_cases(struct browser_view *view);
static void pdf_frame_cases(struct browser_view *view);

/* Keeps the values the page tells. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t kept;

	(void)context;
	(void)view;
	(void)level;

	/* Only a value the page told. */
	if (length < 2U || text[0] != 'R' || text[1] != ' ')
		return;
	kept = length - 2U;
	if (kept >= sizeof(result_line))
		kept = sizeof(result_line) - 1U;
	memcpy(result_line, text + 2, kept);
	result_line[kept] = '\0';
}

/* Keeps a step asked of the program. */
static void
zoom_asked(
	void *context,
	struct browser_view *view,
	int step)
{
	(void)context;
	(void)view;

	if (step_count < STEPS_MAX)
		steps[step_count] = step;
	step_count++;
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

/* Runs a script of the case's own and forgets the steps of before. */
static void
start(
	struct browser_view *view,
	const char *script)
{
	wait_ms(view, 100);
	if (script != NULL)
		(void)value_of(view, script);
	step_count = 0;
}

/* Presses a key and lets it go. */
static void
stroke(
	struct browser_view *view,
	const char *key,
	const char *code,
	uint32_t modifiers)
{
	(void)browser_view_key(view, key, code, "", 1, 0, modifiers);
	turn(view);
	(void)browser_view_key(view, key, code, "", 0, 0, modifiers);
	turn(view);
}

/* Turns the wheel at a place. */
static void
wheel(
	struct browser_view *view,
	float x,
	float y,
	float delta_y,
	uint32_t modifiers)
{
	(void)browser_view_pointer_move(view, x, y, modifiers);
	(void)browser_view_wheel(view, x, y, 0.0f, delta_y, modifiers);
	wait_ms(view, 200);
}

/* Clicks the main button at a place, which gives what is there the focus. */
static void
click(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	turn(view);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0);
	turn(view);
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

/* Checks the steps asked, written as their signs ("+", "-", "0"). */
static void
expect_steps(
	const char *what,
	const char *wanted)
{
	char got[STEPS_MAX + 2];
	char name[512];
	int index;

	for (index = 0; index < step_count && index < STEPS_MAX; index++) {
		if (steps[index] > 0)
			got[index] = '+';
		else if (steps[index] < 0)
			got[index] = '-';
		else
			got[index] = '0';
	}
	got[index] = '\0';
	snprintf(name, sizeof(name), "%s: the steps are \"%s\"", what, wanted);
	check(strcmp(got, wanted) == 0, name, got, wanted);
}

/* Checks the value of an expression. */
static void
expect_value(
	struct browser_view *view,
	const char *what,
	const char *script,
	const char *wanted)
{
	const char *got;

	got = value_of(view, script);
	check(strcmp(got, wanted) == 0, what, got, wanted);
}

/* Makes a view of a page, with or without a program that zooms. */
static int
make(
	int threaded,
	int zooms,
	const char *page,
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
	if (zooms)
		callbacks.zoom = zoom_asked;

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
	snprintf(address, sizeof(address), "%s%s", page_origin, page);
	error = browser_view_load(*out, address);
	if (error != 0)
		return error;
	wait_ms(*out, 1500);

	/* Succeeded: the page is shown. */
	return 0;
}

/* The keys and the wheel of a view whose program zooms. */
static void
cases(
	struct browser_view *view,
	int threaded)
{
	const uint32_t ctrl = BROWSER_MOD_CTRL;
	const uint32_t shift = BROWSER_MOD_SHIFT;
	int turns;

	/* The keys, with and without Shift; a release asks nothing. */
	start(view, NULL);
	stroke(view, "+", "Equal", ctrl | shift);
	stroke(view, "=", "Equal", ctrl);
	stroke(view, "-", "Minus", ctrl);
	stroke(view, "0", "Digit0", ctrl);
	expect_steps("keys", "++-0");

	/* Alt or Meta held, or no Control: nothing. */
	start(view, NULL);
	stroke(view, "+", "Equal", ctrl | BROWSER_MOD_ALT);
	stroke(view, "-", "Minus", ctrl | BROWSER_MOD_META);
	stroke(view, "+", "Equal", 0);
	expect_steps("other modifiers", "");

	/* The page that cancels keydown keeps its keys. */
	start(view, "cancelKeys=true");
	stroke(view, "+", "Equal", ctrl);
	stroke(view, "0", "Digit0", ctrl);
	expect_steps("canceled keydown", "");
	start(view, "cancelKeys=false");

	/* The wheel: down is smaller, up larger, nothing vertical nothing; the page does not scroll. */
	start(view, "scrollTo(0,0)");
	wheel(view, 10, 100, 100, ctrl);
	wheel(view, 10, 100, -100, ctrl);
	wheel(view, 10, 100, 0, ctrl);
	expect_steps("wheel", "-+");
	expect_value(view, "wheel: the page did not scroll", "String(scrollY)", "0");
	start(view, "scrollTo(0,0)");
	wheel(view, 10, 100, 100, ctrl | BROWSER_MOD_ALT);
	expect_steps("wheel with Alt", "");

	/* Parts of a notch are gathered to one step a notch; a turn the other way starts again. */
	start(view, "scrollTo(0,0)");
	for (turns = 0; turns < 4; turns++)
		wheel(view, 10, 100, 25, ctrl);
	expect_steps("a notch in parts", "-");
	start(view, "scrollTo(0,0)");
	for (turns = 0; turns < 3; turns++)
		wheel(view, 10, 100, 25, ctrl);
	for (turns = 0; turns < 3; turns++)
		wheel(view, 10, 100, -25, ctrl);
	expect_steps("less than a notch each way", "");
	wheel(view, 10, 100, -25, ctrl);
	expect_steps("less than a notch each way, then the rest", "+");

	/* A wheel the page cancels is the page's. */
	start(view, "cancelWheel=true;scrollTo(0,0)");
	wheel(view, 10, 100, 100, ctrl);
	expect_steps("canceled wheel", "");
	start(view, "cancelWheel=false");

	/* A frame of the page's origin. */
	start(view, "scrollTo(0,0)");
	wheel(view, 10, 410, -100, ctrl);
	expect_steps("frame wheel", "+");
	click(view, 10, 410);
	start(view, NULL);
	stroke(view, "-", "Minus", ctrl);
	expect_steps("frame keys", "-");

	/* A frame of another origin, in an agent of its own: its keys ask the view; its wheel scrolls as before. */
	if (threaded) {
		start(view, "scrollTo(0,0)");
		click(view, 10, 490);
		start(view, NULL);
		stroke(view, "+", "Equal", ctrl);
		stroke(view, "0", "Digit0", ctrl);
		expect_steps("other origin keys", "+0");
		start(view, "scrollTo(0,0)");
		wheel(view, 10, 490, 100, ctrl);
		expect_steps("other origin wheel", "");
	}
}

/* A view whose program does not zoom: the keys do nothing and the wheel scrolls. */
static void
alone_cases(
	struct browser_view *view)
{
	start(view, "scrollTo(0,0)");
	stroke(view, "+", "Equal", BROWSER_MOD_CTRL);
	wheel(view, 10, 100, 60, BROWSER_MOD_CTRL);
	expect_value(view, "no zoom callback: the wheel scrolls", "String(scrollY>0)", "true");
}

/* A PDF as the view's page: its viewer takes the zoom keys and the wheel. */
static void
pdf_cases(
	struct browser_view *view)
{
	start(view, NULL);
	stroke(view, "+", "Equal", BROWSER_MOD_CTRL);
	stroke(view, "-", "Minus", BROWSER_MOD_CTRL);
	stroke(view, "0", "Digit0", BROWSER_MOD_CTRL);
	expect_steps("PDF keys", "");
	start(view, NULL);
	wheel(view, 100, 200, -60, BROWSER_MOD_CTRL);
	expect_steps("PDF wheel", "");
}

/* A PDF in a frame of another origin that has the focus: its viewer takes the keys. */
static void
pdf_frame_cases(
	struct browser_view *view)
{
	click(view, 100, 200);
	start(view, NULL);
	stroke(view, "+", "Equal", BROWSER_MOD_CTRL);
	expect_steps("PDF frame keys", "");
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	const char *stack;
	int error;
	int threaded;

	/* The origin. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s PAGE_ORIGIN\n", argv[0]);
		return 2;
	}
	page_origin = argv[1];
	stack = __builtin_frame_address(0);
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, 1, "page.html", (void *)stack, &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases(view, threaded);
		browser_view_destroy(view);

		error = make(threaded, 0, "page.html", (void *)stack, &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		alone_cases(view);
		browser_view_destroy(view);

		error = make(threaded, 1, "doc.pdf", (void *)stack, &view);
		if (error != 0) {
			printf("FAIL (view of the PDF %d)\n", error);
			return 1;
		}
		pdf_cases(view);
		browser_view_destroy(view);
	}

	/* A PDF in a frame of another origin, which only a view of its own threads loads. */
	printf("-- a PDF frame of another origin\n");
	error = make(1, 1, "pdfframe.html", (void *)stack, &view);
	if (error != 0) {
		printf("FAIL (view of the PDF frame %d)\n", error);
		return 1;
	}
	pdf_frame_cases(view);
	browser_view_destroy(view);

	/* The summary. */
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
