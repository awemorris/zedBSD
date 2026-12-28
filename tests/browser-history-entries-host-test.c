/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the program's Back and Forward (browser_view_go and
 * browser_view_can_go) over the entries of the session history, in a view
 * of the caller's thread and in one of its own threads: an entry a page
 * pushed without changing its location can be gone back to, a step among a
 * document's entries loads nothing and stops none of the page's work, and a
 * step past them goes to the other document.  The pages are a.html and
 * b.html of the server whose address is the argument; the lines they write
 * on the console tell what happened.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest the console's lines of a step are kept. */
#define TEST_LOG_SIZE	8192U

/* The time given to the page to come to rest, in milliseconds. */
#define TEST_SETTLE_MS	500.0

/* How many more times a check waits, a twentieth of a second each, for a view of its own threads to show what is expected. */
#define TEST_WAITS	40

/* What a test keeps of one view: the console's lines since they were last looked at, and whether a load failed. */
struct test_view {
	struct browser_view *view;
	char log[TEST_LOG_SIZE];
	int failed;
};

/* The number of the checks that failed. */
static int test_failures;

static void test_console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void test_load(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static enum browser_policy test_link(void *context, struct browser_view *view, const char *href);
static void test_turn(struct test_view *test);
static void test_key(struct test_view *test, const char *key);
static void test_go(struct test_view *test, int steps);
static void test_check(struct test_view *test, const char *what, int can_back, int can_forward, const char *url_end, const char *logged);
static void test_run(const char *base, int threading, const void *stack_base);

/*
 * Runs the checks in a view of the caller's thread, then in one of its own threads.
 */
int
main(
	int argc,
	char **argv)
{
	int stack = 0;
	int error;

	/* The server's address. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s BASE-URL\n", argv[0]);
		return 2;
	}

	/* The threads the engine runs on. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("view: FAIL (the engine refused the threads: %d)\n", error);
		return 1;
	}

	/* Each kind of view. */
	test_run(argv[1], BROWSER_THREADING_CALLER, &stack);
	test_run(argv[1], BROWSER_THREADING_OWN, &stack);

	/* The report. */
	if (test_failures != 0) {
		printf("view: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("view: PASS\n");
	return 0;
}

/* Keeps a line of the console. */
static void
test_console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct test_view *test;
	size_t used;

	(void)view;
	(void)level;

	/* The line, ended with a newline, while there is room. */
	test = context;
	used = strlen(test->log);
	if (used + length + 2U > sizeof(test->log))
		return;
	memcpy(test->log + used, text, length);
	test->log[used + length] = '\n';
	test->log[used + length + 1U] = '\0';
}

/* Notes a load that failed. */
static void
test_load(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	struct test_view *test;

	(void)view;
	(void)reason;

	/* Only a failure matters. */
	test = context;
	if (state != BROWSER_LOAD_FAILED)
		return;
	test->failed = 1;
	fprintf(stderr, "load failed: %s (%d)\n", url != NULL ? url : "", error);
}

/* Lets every navigation of a page's scripts through. */
static enum browser_policy
test_link(
	void *context,
	struct browser_view *view,
	const char *href)
{
	(void)context;
	(void)view;
	(void)href;

	/* Followed. */
	return BROWSER_POLICY_ALLOW;
}

/* Lets the view come to rest, its queued calls and the navigations of its scripts carried out. */
static void
test_turn(
	struct test_view *test)
{
	int round;

	/* Twice: a round carries out what the settle before it asked for. */
	for (round = 0; round < 2; round++) {
		(void)browser_view_settle(test->view, TEST_SETTLE_MS, 0U);
		browser_view_process(test->view);
	}
}

/* Presses and lets go of a letter's key. */
static void
test_key(
	struct test_view *test,
	const char *key)
{
	char code[5];

	/* The code of a letter is Key and its capital. */
	snprintf(code, sizeof(code), "Key%c", key[0] - 'a' + 'A');
	(void)browser_view_key(test->view, key, code, key, 1, 0, 0U);
	(void)browser_view_key(test->view, key, code, key, 0, 0, 0U);
}

/* Goes some entries back or forward as the program's buttons do, and lets the view come to rest. */
static void
test_go(
	struct test_view *test,
	int steps)
{
	int error;

	/* The step, then the page at rest. */
	error = browser_view_go(test->view, steps);
	if (error != 0) {
		printf("FAIL go(%d): %d\n", steps, error);
		test_failures++;
	}
	test_turn(test);
}

/*
 * Checks what the buttons can do, what the location ends with, and that the console's lines since the last check are
 * those expected; the lines are then forgotten.  A view of its own threads tells its state as it goes, so the check
 * waits a while for what is expected before it fails.
 */
static void
test_check(
	struct test_view *test,
	const char *what,
	int can_back,
	int can_forward,
	const char *url_end,
	const char *logged)
{
	const char *url;
	size_t url_length;
	size_t end_length;
	int back;
	int forward;
	int ended;
	int order;
	int matched;
	int waited;

	/* What the view says, looked at until it is what is expected or the waits run out. */
	for (waited = 0; ; waited++) {
		back = browser_view_can_go(test->view, -1);
		forward = browser_view_can_go(test->view, 1);
		url = browser_view_url(test->view);
		if (url == NULL)
			url = "";

		/* The location's end. */
		url_length = strlen(url);
		end_length = strlen(url_end);
		ended = 0;
		if (url_length >= end_length)
			ended = strcmp(url + url_length - end_length, url_end) == 0;

		/* The check. */
		order = strcmp(test->log, logged);
		matched = back == can_back && forward == can_forward && ended && order == 0 && !test->failed;
		if (matched || waited == TEST_WAITS)
			break;

		(void)usleep(50000);
		test_turn(test);
	}

	if (matched) {
		printf("PASS %s\n", what);
	} else {
		printf("FAIL %s: back %d (%d) forward %d (%d) url %s (%s) log [%s] ([%s])\n",
		       what, back, can_back, forward, can_forward, url, url_end, test->log, logged);
		test_failures++;
	}
	test->log[0] = '\0';
}

/* Runs the checks in one kind of view. */
static void
test_run(
	const char *base,
	int threading,
	const void *stack_base)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct test_view test;
	char location[512];
	int error;

	/* The view. */
	printf("-- %s\n", threading == BROWSER_THREADING_OWN ? "own threads" : "caller's thread");
	memset(&test, 0, sizeof(test));
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.context = &test;
	callbacks.console = test_console;
	callbacks.load = test_load;
	if (threading == BROWSER_THREADING_OWN)
		callbacks.link = test_link;
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 480U;
	options.height = 360U;
	options.threading = threading;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (threading == BROWSER_THREADING_OWN)
		options.fetch = BROWSER_FETCH_BACKGROUND;
	error = browser_view_create(&options, &test.view);
	if (error != 0) {
		printf("FAIL create: %d\n", error);
		test_failures++;
		return;
	}

	/* The first page: nothing before its only entry. */
	snprintf(location, sizeof(location), "%s/a.html", base);
	(void)browser_view_load(test.view, location);
	test_turn(&test);
	test_check(&test, "first entry", 0, 0, "/a.html", "a script null\n");

	/* A push that leaves the location as it was is an entry Back goes to. */
	test_key(&test, "s");
	test_turn(&test);
	test_check(&test, "push of the same URL", 1, 0, "/a.html", "");

	/* Back and Forward among the document's own entries fire popstate and load nothing. */
	test_go(&test, -1);
	test_check(&test, "back within the document", 0, 1, "/a.html", "a popstate null\n");
	test_go(&test, 1);
	test_check(&test, "forward within the document", 1, 0, "/a.html", "a popstate same\n");

	/* Back from another document goes to the entry before it, then to the one before that. */
	test_key(&test, "n");
	test_turn(&test);
	test_check(&test, "another document", 1, 0, "/b.html", "b script null\n");
	test_go(&test, -1);
	test_check(&test, "back to the document before", 1, 1, "/a.html", "a shown same\n");
	test_go(&test, -1);
	test_check(&test, "back to its first entry", 0, 1, "/a.html", "a popstate null\n");

	/* Two entries forward: the document's other entry, then the next document. */
	test_go(&test, 2);
	test_check(&test, "two entries forward", 1, 0, "/b.html", "b shown null\n");

	/* Two entries back: the first entry of the document before, kept as it was left. */
	test_go(&test, -2);
	test_check(&test, "two entries back", 0, 1, "/a.html", "a shown null\n");
	test_go(&test, 1);
	test_check(&test, "forward again", 1, 1, "/a.html", "a popstate same\n");

	/* A step among the document's entries leaves the page's work going (a task of a view of its own threads). */
	if (threading == BROWSER_THREADING_OWN) {
		test_key(&test, "w");
		(void)usleep(150000);
		test_go(&test, -1);
		test_check(&test, "back while the page works", 0, 1, "/a.html", "a done\na popstate null\n");
	}

	browser_view_destroy(test.view);
}
