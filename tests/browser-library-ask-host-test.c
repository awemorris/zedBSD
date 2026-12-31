/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the engine tells a program about its history: the
 * number that changes when the view comes to a new entry
 * (browser_view_visit), and the keys that ask for the history and bookmarks
 * (the library_ask callback) when the page's scripts did not take them.
 *
 * Run from the repository's root by tests/browser-library-ask-host-test.sh,
 * which builds libbrowser first and serves the pages over HTTP; the argument
 * is the origin's address.  Prints one line per check and a summary; the last
 * line is PASS or FAIL.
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

/* The most asks one case keeps. */
#define ASKS_MAX	16

/* The asks since a case began, and how many (more than kept when they overflow). */
static int asks[ASKS_MAX];
static int ask_count;

/* The last value ("R ...") the page told. */
static char result_line[512];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

/* The page's address. */
static const char *page_origin;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void library_asked(void *context, struct browser_view *view, int what);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void run(struct browser_view *view, const char *script);
static void stroke(struct browser_view *view, const char *key, const char *code, uint32_t modifiers);
static void hold(struct browser_view *view, const char *key, const char *code, uint32_t modifiers);
static void click(struct browser_view *view, float x, float y);
static void check(int ok, const char *what);
static void expect_asks(const char *what, const char *wanted);
static void expect_changed(struct browser_view *view, uint64_t *visit, const char *what);
static void expect_same(struct browser_view *view, uint64_t *visit, const char *what);
static int make(int threaded, int asks_wanted, const char *page, void *stack_base, struct browser_view **out);
static void visit_cases(struct browser_view *view);
static void history_cases(struct browser_view *view);
static void key_cases(struct browser_view *view, int threaded);
static void alone_cases(struct browser_view *view);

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

/* Keeps what was asked of the program. */
static void
library_asked(
	void *context,
	struct browser_view *view,
	int what)
{
	(void)context;
	(void)view;

	if (ask_count < ASKS_MAX)
		asks[ask_count] = what;
	ask_count++;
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

/* Runs a script in the page and waits for what it starts. */
static void
run(
	struct browser_view *view,
	const char *script)
{
	char name[1024];

	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	wait_ms(view, 800);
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

/* Holds a key down over three of its repeats and lets it go. */
static void
hold(
	struct browser_view *view,
	const char *key,
	const char *code,
	uint32_t modifiers)
{
	int repeat;

	for (repeat = 0; repeat < 4; repeat++) {
		(void)browser_view_key(view, key, code, "", 1, repeat != 0, modifiers);
		turn(view);
	}
	(void)browser_view_key(view, key, code, "", 0, 0, modifiers);
	turn(view);
}

/* Clicks the main button at a place. */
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
	wait_ms(view, 800);
}

/* Counts one check. */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok) {
		printf("ok: %s\n", what);
		return;
	}
	failures++;
	printf("FAIL: %s\n", what);
}

/* Checks what was asked, as digits of the BROWSER_LIBRARY_ values in order. */
static void
expect_asks(
	const char *what,
	const char *wanted)
{
	char got[ASKS_MAX + 2];
	char name[512];
	int index;
	int same;

	for (index = 0; index < ask_count && index < ASKS_MAX; index++)
		got[index] = (char)('0' + asks[index]);
	got[index] = '\0';
	snprintf(name, sizeof(name), "%s (got \"%s\", expected \"%s\")", what, got, wanted);
	same = strcmp(got, wanted);
	check(same == 0, name);
}

/* Checks that the view's visit number moved on since *visit, and keeps the new one. */
static void
expect_changed(
	struct browser_view *view,
	uint64_t *visit,
	const char *what)
{
	uint64_t now;

	now = browser_view_visit(view);
	check(now != *visit, what);
	*visit = now;
}

/* Checks that the view's visit number stayed. */
static void
expect_same(
	struct browser_view *view,
	uint64_t *visit,
	const char *what)
{
	uint64_t now;

	now = browser_view_visit(view);
	check(now == *visit, what);
	*visit = now;
}

/* Makes a view of a page, with or without a program that is asked. */
static int
make(
	int threaded,
	int asks_wanted,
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
	if (asks_wanted)
		callbacks.library_ask = library_asked;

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

/* The number of the entry the view came to. */
static void
visit_cases(
	struct browser_view *view)
{
	uint64_t visit;

	/* The first page. */
	visit = 0U;
	expect_changed(view, &visit, "1 the first page");

	/* A link to another page, and location.href. */
	click(view, 10, 50);
	expect_changed(view, &visit, "2 a link to another page");
	run(view, "location.href='third.html'");
	expect_changed(view, &visit, "2 location.href");

	/* location.replace and the page's move at its load. */
	run(view, "location.replace('second.html')");
	expect_changed(view, &visit, "3 location.replace");
	run(view, "location.href='onload.html'");
	expect_changed(view, &visit, "3 a move at the page's load");

	/* pushState and a fragment's link. */
	run(view, "location.href='page.html'");
	expect_changed(view, &visit, "4 back to the first page");
	run(view, "history.pushState(null,'','pushed.html')");
	expect_changed(view, &visit, "4 history.pushState");
	run(view, "location.href='page.html'");
	expect_changed(view, &visit, "4 the first page again");
	click(view, 10, 10);
	expect_changed(view, &visit, "4 a fragment's link");

	/* replaceState, reload and Back and Forward. */
	run(view, "history.replaceState(null,'','replaced.html')");
	expect_same(view, &visit, "5 history.replaceState");
	run(view, "location.href='page.html'");
	expect_changed(view, &visit, "5 a page to reload");
	run(view, "location.reload()");
	expect_same(view, &visit, "6 location.reload");
	(void)browser_view_go(view, 0);
	wait_ms(view, 800);
	expect_same(view, &visit, "6 the reload of the program");

	/* A title and a scroll. */
	run(view, "document.title='Other';scrollTo(0,200)");
	expect_same(view, &visit, "8 a title and a scroll");
}

/* Back and Forward between documents and within one: the number stays. */
static void
history_cases(
	struct browser_view *view)
{
	const char *url;
	uint64_t visit;
	size_t length;

	/* Another document, by a click, and Back and Forward between the two. */
	visit = browser_view_visit(view);
	click(view, 10, 50);
	expect_changed(view, &visit, "7 a second document");
	(void)browser_view_go(view, -1);
	wait_ms(view, 800);
	url = browser_view_url(view);
	length = strlen(url);
	check(length > 10U && strcmp(url + length - 10U, "plain.html") == 0, "7 Back reached the first document");
	expect_same(view, &visit, "7 Back to another document");
	(void)browser_view_go(view, 1);
	wait_ms(view, 800);
	url = browser_view_url(view);
	length = strlen(url);
	check(length > 11U && strcmp(url + length - 11U, "second.html") == 0, "7 Forward reached the second document");
	expect_same(view, &visit, "7 Forward to another document");

	/* A fragment and Back and Forward within its document. */
	(void)browser_view_go(view, -1);
	wait_ms(view, 800);
	expect_same(view, &visit, "7 Back again");
	click(view, 10, 10);
	expect_changed(view, &visit, "7 the fragment");
	(void)browser_view_go(view, -1);
	wait_ms(view, 800);
	expect_same(view, &visit, "7 Back within a document");
	(void)browser_view_go(view, 1);
	wait_ms(view, 800);
	expect_same(view, &visit, "7 Forward within a document");
}

/* The keys that ask for the history and the bookmarks. */
static void
key_cases(
	struct browser_view *view,
	int threaded)
{
	const uint32_t ctrl = BROWSER_MOD_CTRL;
	const uint32_t shift = BROWSER_MOD_SHIFT;

	ask_count = 0;
	stroke(view, "h", "KeyH", ctrl);
	expect_asks("9 Ctrl+H", "1");

	ask_count = 0;
	stroke(view, "d", "KeyD", ctrl);
	expect_asks("10 Ctrl+D", "2");

	ask_count = 0;
	stroke(view, "O", "KeyO", ctrl | shift);
	expect_asks("11 Ctrl+Shift+O", "3");

	ask_count = 0;
	stroke(view, "B", "KeyB", ctrl | shift);
	expect_asks("12 Ctrl+Shift+B", "4");

	/* A key held down asks once, however often it repeats. */
	ask_count = 0;
	hold(view, "h", "KeyH", ctrl);
	hold(view, "d", "KeyD", ctrl);
	hold(view, "O", "KeyO", ctrl | shift);
	hold(view, "B", "KeyB", ctrl | shift);
	expect_asks("17 keys held down", "1234");

	/* A page that cancels keydown keeps its keys. */
	run(view, "cancelKeys=true");
	ask_count = 0;
	stroke(view, "h", "KeyH", ctrl);
	stroke(view, "d", "KeyD", ctrl);
	stroke(view, "O", "KeyO", ctrl | shift);
	stroke(view, "B", "KeyB", ctrl | shift);
	expect_asks("13 a canceled keydown", "");
	run(view, "cancelKeys=false");

	/* A text field and a frame of another origin that have the focus. */
	click(view, 10, 90);
	ask_count = 0;
	stroke(view, "h", "KeyH", ctrl);
	stroke(view, "d", "KeyD", ctrl);
	expect_asks("14 keys in a text field", "12");
	if (threaded) {
		click(view, 10, 490);
		ask_count = 0;
		stroke(view, "h", "KeyH", ctrl);
		stroke(view, "B", "KeyB", ctrl | shift);
		expect_asks("14 keys in a frame of another origin", "14");
		ask_count = 0;
		hold(view, "d", "KeyD", ctrl);
		hold(view, "B", "KeyB", ctrl | shift);
		expect_asks("17 keys held down in a frame of another origin", "24");
	}

	/* Keys that ask for nothing. */
	ask_count = 0;
	stroke(view, "H", "KeyH", ctrl | shift);
	stroke(view, "d", "KeyD", ctrl | BROWSER_MOD_ALT);
	stroke(view, "h", "KeyH", 0);
	stroke(view, "h", "KeyH", ctrl | BROWSER_MOD_META);
	stroke(view, "o", "KeyO", ctrl);
	expect_asks("16 other modifiers", "");
}

/* A program that is not asked hears nothing and nothing breaks. */
static void
alone_cases(
	struct browser_view *view)
{
	ask_count = 0;
	stroke(view, "h", "KeyH", BROWSER_MOD_CTRL);
	stroke(view, "d", "KeyD", BROWSER_MOD_CTRL);
	expect_asks("15 no callback", "");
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
		visit_cases(view);
		browser_view_destroy(view);

		error = make(threaded, 1, "plain.html", (void *)stack, &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		history_cases(view);
		browser_view_destroy(view);

		error = make(threaded, 1, "page.html", (void *)stack, &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		key_cases(view, threaded);
		browser_view_destroy(view);

		error = make(threaded, 0, "page.html", (void *)stack, &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		alone_cases(view);
		browser_view_destroy(view);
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
