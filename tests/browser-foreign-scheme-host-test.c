/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a page that goes to a URL of a scheme the browser does
 * not open (mailto:, tel:, an application's own): by a link, a script or a
 * form the page stays, hears beforeunload and nothing more, and its console
 * has one line; for a new window the program is asked for none; and a page
 * whose script asks for it while the page is read is shown all the same.
 *
 * Run from the repository's root by tests/browser-foreign-scheme-host-test.sh,
 * which builds libbrowser first and serves the pages over HTTP; the argument
 * is the server's address.  Prints one line per check that failed and a
 * summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* One page of the test, clicked with a button and the modifiers held, and what comes of it. */
struct scheme_case {
	const char *page;
	int button;
	uint32_t modifiers;
	int opens;
	int refused;
	int unloads;
};

/* What was told since a case began: new windows, loads that failed, refusals on the console, and beforeunload events. */
static int opens;
static int failed;
static int refused;
static int unloads;

static unsigned checks;
static unsigned failures;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int open_window(void *context, struct browser_view *view, const struct browser_open_request *request);
static void load_told(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static void wake(void *context);
static void wait_ms(struct browser_view *view, int ms);
static void begin(void);
static void expect(const char *page, const char *what, int got, int wanted);
static void expect_url(struct browser_view *view, const char *origin, const char *page);
static int make(int threaded, void *stack_base, struct browser_view **out);
static void run(struct browser_view *view, const char *origin);

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	int threaded;
	int error;

	/* The server's address. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s ORIGIN\n", argv[0]);
		return 2;
	}
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, &argc, &view);
		if (error != 0) {
			printf("no view (%d)\nFAIL\n", error);
			return 1;
		}
		run(view, argv[1]);
		browser_view_destroy(view);
	}

	/* The summary. */
	printf("%u of %u checks failed\n%s\n", failures, checks, failures == 0U ? "PASS" : "FAIL");
	return failures == 0U ? 0 : 1;
}

/* Runs every case in a view. */
static void
run(
	struct browser_view *view,
	const char *origin)
{
	static const struct scheme_case cases[] = {
		{ "link.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 1 },
		{ "tel.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 1 },
		{ "href.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 1 },
		{ "replace.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 1 },
		{ "get.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 1 },
		{ "post.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 1 },
		{ "blank.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 0 },
		{ "open.html", BROWSER_BUTTON_PRIMARY, 0U, 0, 1, 0 },
		{ "link.html", BROWSER_BUTTON_PRIMARY, BROWSER_MOD_CTRL, 0, 1, 0 },
		{ "link.html", BROWSER_BUTTON_MIDDLE, 0U, 0, 1, 0 },
		{ "window.html", BROWSER_BUTTON_PRIMARY, 0U, 1, 0, 0 },
	};
	const struct scheme_case *now;
	char address[256];
	size_t index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		/* The page, and a click on it. */
		now = &cases[index];
		snprintf(address, sizeof(address), "%s%s", origin, now->page);
		(void)browser_view_load(view, address);
		wait_ms(view, 700);
		begin();
		(void)browser_view_pointer_move(view, 10.0F, 10.0F, now->modifiers);
		(void)browser_view_pointer_button(view, 10.0F, 10.0F, now->button, 1, now->modifiers);
		(void)browser_view_pointer_button(view, 10.0F, 10.0F, now->button, 0, now->modifiers);
		wait_ms(view, 400);

		/* The page is still the one shown, and nothing but the console says more. */
		expect_url(view, origin, now->page);
		expect(now->page, "new windows", opens, now->opens);
		expect(now->page, "failed loads", failed, 0);
		expect(now->page, "refusals", refused, now->refused);
		expect(now->page, "beforeunload events", unloads, now->unloads);
	}

	/* A page that asks for one while it is read is shown whole, by its own load and by a link's. */
	begin();
	snprintf(address, sizeof(address), "%s%s", origin, "parse.html");
	(void)browser_view_load(view, address);
	wait_ms(view, 700);
	expect_url(view, origin, "parse.html");
	expect("parse.html", "the rest of the page", strcmp(browser_view_title(view), "whole") == 0, 1);
	expect("parse.html", "refusals", refused, 1);
	expect("parse.html", "failed loads", failed, 0);
}

/* Keeps how often the console refused a scheme, and how often a page heard beforeunload. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	static const char refusal[] = "Failed to launch '";
	static const char event[] = "beforeunload";

	(void)context;
	(void)view;
	(void)level;
	if (length >= sizeof(refusal) - 1U && memcmp(text, refusal, sizeof(refusal) - 1U) == 0)
		refused++;
	if (length == sizeof(event) - 1U && memcmp(text, event, length) == 0)
		unloads++;
}

/* Counts a new window asked for, which is not opened. */
static int
open_window(
	void *context,
	struct browser_view *view,
	const struct browser_open_request *request)
{
	(void)context;
	(void)view;
	(void)request;
	opens++;
	return -1;
}

/* Counts the loads that failed. */
static void
load_told(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	(void)context;
	(void)view;
	(void)url;
	(void)error;
	(void)reason;
	if (state == BROWSER_LOAD_FAILED)
		failed++;
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
}

/* Runs the view for a while, as the program's loop does. */
static void
wait_ms(
	struct browser_view *view,
	int ms)
{
	int passed;

	for (passed = 0; passed < ms; passed += 10) {
		(void)browser_view_settle(view, 10, BROWSER_SETTLE_LAYOUT);
		browser_view_process(view);
		usleep(10000);
	}
}

/* Forgets what was told before. */
static void
begin(void)
{
	opens = 0;
	failed = 0;
	refused = 0;
	unloads = 0;
}

/* Checks a count, and says what a wrong one was of. */
static void
expect(
	const char *page,
	const char *what,
	int got,
	int wanted)
{
	checks++;
	if (got == wanted)
		return;
	failures++;
	printf("FAIL: %s: %s: %d, expected %d\n", page, what, got, wanted);
}

/* Checks that a page is the one shown. */
static void
expect_url(
	struct browser_view *view,
	const char *origin,
	const char *page)
{
	char wanted[256];
	const char *got;

	checks++;
	snprintf(wanted, sizeof(wanted), "%s%s", origin, page);
	got = browser_view_url(view);
	if (got != NULL && strcmp(got, wanted) == 0)
		return;
	failures++;
	printf("FAIL: %s: the page shown is %s\n", page, got != NULL ? got : "none");
}

/* Makes a view whose web pages come without blocking. */
static int
make(
	int threaded,
	void *stack_base,
	struct browser_view **out)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The callbacks, which the view keeps a copy of. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_line;
	callbacks.open_window = open_window;
	callbacks.load = load_told;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 400;
	options.height = 300;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	if (threaded) {
		options.threading = BROWSER_THREADING_OWN;
		options.wake = wake;
		options.frame_wake = wake;
	}
	error = browser_view_create(&options, out);
	if (error != 0)
		return error;
	(void)browser_view_focus(*out, 1);

	/* Succeeded: the view waits for its first page. */
	return 0;
}
