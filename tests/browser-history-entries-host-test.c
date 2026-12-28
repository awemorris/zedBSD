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
 * step past them goes to the other document; a full history lets go of its
 * oldest step, and of others when a replaced document's entries become steps
 * of their own.  The pages are a.html, b.html and k.html of the server whose
 * address is the argument; the lines they write on the console tell what
 * happened.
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
static int test_open(struct test_view *test, int threading, const void *stack_base);
static void test_run(const char *base, int threading, const void *stack_base);
static void test_pages(struct test_view *test, const char *base, int first, int last);
static void test_full_newest(const char *base, int threading, const void *stack_base);
static void test_full_replaced_newest(const char *base, int threading, const void *stack_base);
static void test_full_replaced_oldest(const char *base, int threading, const void *stack_base);
static void test_full_replaced_middle(const char *base, int threading, const void *stack_base);

/*
 * Runs the checks in a view of the caller's thread, then in one of its own threads.
 */
int
main(
	int argc,
	char **argv)
{
	int stack = 0;
	int threading;
	int error;
	int i;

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
	for (i = 0; i < 2; i++) {
		threading = i == 0 ? BROWSER_THREADING_CALLER : BROWSER_THREADING_OWN;
		test_run(argv[1], threading, &stack);
		test_full_newest(argv[1], threading, &stack);
	}

	/*
	 * A full history and a replaced document's entries: in a view of its own threads only, as a view of the caller's
	 * thread gives an http page loaded again none of its entries (where a redirect ends is not known before it).
	 */
	test_full_replaced_newest(argv[1], BROWSER_THREADING_OWN, &stack);
	test_full_replaced_oldest(argv[1], BROWSER_THREADING_OWN, &stack);
	test_full_replaced_middle(argv[1], BROWSER_THREADING_OWN, &stack);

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

/* Makes a view of one kind for a test; returns 0 when it cannot, which counts as a failure. */
static int
test_open(
	struct test_view *test,
	int threading,
	const void *stack_base)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	int error;

	/* What the view tells the test. */
	memset(test, 0, sizeof(*test));
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.context = test;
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
	error = browser_view_create(&options, &test->view);
	if (error != 0) {
		printf("FAIL create: %d\n", error);
		test_failures++;
		return 0;
	}

	/* Succeeded: the view is made. */
	return 1;
}

/* Runs the checks of the entries in one kind of view. */
static void
test_run(
	const char *base,
	int threading,
	const void *stack_base)
{
	struct test_view test;
	char location[512];
	int made;

	/* The view. */
	printf("-- %s\n", threading == BROWSER_THREADING_OWN ? "own threads" : "caller's thread");
	made = test_open(&test, threading, stack_base);
	if (!made)
		return;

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

/* Loads k.html with each number from first to last as its query, one step each, waiting for each to run. */
static void
test_pages(
	struct test_view *test,
	const char *base,
	int first,
	int last)
{
	char location[512];
	char ran[32];
	const char *found;
	int number;
	int waited;

	/* Each page in turn. */
	for (number = first; number <= last; number++) {
		snprintf(location, sizeof(location), "%s/k.html?%d", base, number);
		snprintf(ran, sizeof(ran), "k ?%d script ", number);
		(void)browser_view_load(test->view, location);
		test_turn(test);

		/* A view of its own threads may still be loading it. */
		for (waited = 0; ; waited++) {
			found = strstr(test->log, ran);
			if (found != NULL || waited == TEST_WAITS)
				break;
			(void)usleep(50000);
			test_turn(test);
		}
		if (found == NULL) {
			printf("FAIL load ?%d: log [%s]\n", number, test->log);
			test_failures++;
		}
		test->log[0] = '\0';
	}
}

/*
 * One step more than the history holds: the oldest goes, and the pages kept stay with their steps.  A page reports at most
 * 50 entries, as browsers do, in this and the tests of a full history below.
 */
static void
test_full_newest(
	const char *base,
	int threading,
	const void *stack_base)
{
	struct test_view test;
	char location[512];
	int made;

	/* The view. */
	made = test_open(&test, threading, stack_base);
	if (!made)
		return;

	/* 65 steps: the history holds 64. */
	test_pages(&test, base, 1, 64);
	snprintf(location, sizeof(location), "%s/k.html?65", base);
	(void)browser_view_load(test.view, location);
	test_turn(&test);
	test_check(&test, "full: the 65th step", 1, 0, "?65", "k ?65 script null 50\n");

	/* The three pages left last are kept, at their steps. */
	test_go(&test, -1);
	test_check(&test, "full: back to a kept page", 1, 1, "?64", "k ?64 shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full: back to the next kept page", 1, 1, "?63", "k ?63 shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full: back to the last kept page", 1, 1, "?62", "k ?62 shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full: back to a page not kept", 1, 1, "?61", "k ?61 script null 50\n");

	/* The first step is the second page; there is nothing before it. */
	test_go(&test, -59);
	test_check(&test, "full: the first step", 0, 1, "?2", "k ?2 script null 50\n");
	test_go(&test, -1);
	test_check(&test, "full: nothing before it", 0, 1, "?2", "");
	test_go(&test, 63);
	test_check(&test, "full: the last step again", 1, 0, "?65", "k ?65 script null 50\n");

	/* The view goes with its history full. */
	browser_view_destroy(test.view);
}

/* The newest of a full history's documents replaces one of its entries: the ones around it take the oldest steps' places. */
static void
test_full_replaced_newest(
	const char *base,
	int threading,
	const void *stack_base)
{
	struct test_view test;
	int made;

	/* The view. */
	made = test_open(&test, threading, stack_base);
	if (!made)
		return;

	/* 64 steps, the newest document with three entries, shown at its second. */
	test_pages(&test, base, 1, 64);
	test_key(&test, "s");
	test_key(&test, "s");
	test_turn(&test);
	test.log[0] = '\0';
	test_go(&test, -1);
	test_check(&test, "full, newest: the second entry", 1, 1, "?64&p=1", "k ?64&p=1 popstate one 50\n");

	/* The replacement: the two entries around it become steps, and the two oldest go. */
	test_key(&test, "r");
	test_turn(&test);
	test_check(&test, "full, newest: location.replace", 1, 1, "?64r", "k ?64r script null 50\n");
	test_go(&test, -2);
	test_check(&test, "full, newest: two back to a kept page", 1, 1, "?63", "k ?63 shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full, newest: another kept page", 1, 1, "?62", "k ?62 shown null 50\n");
	test_go(&test, 2);
	test_check(&test, "full, newest: the entry before", 1, 1, "?64", "k ?64 script null 50\n");
	test_go(&test, 1);
	test_check(&test, "full, newest: the new document", 1, 1, "?64r", "k ?64r shown null 50\n");
	test_go(&test, 1);
	test_check(&test, "full, newest: the entry after", 1, 0, "?64&p=2", "k ?64&p=2 script two 50\n");
	test_go(&test, -2);
	test_check(&test, "full, newest: two back again", 1, 1, "?64", "k ?64 shown null 50\n");

	/* The view goes with its history full. */
	browser_view_destroy(test.view);
}

/* The oldest of a full history's documents replaces one of its entries: the newest steps go. */
static void
test_full_replaced_oldest(
	const char *base,
	int threading,
	const void *stack_base)
{
	struct test_view test;
	int made;

	/* The view. */
	made = test_open(&test, threading, stack_base);
	if (!made)
		return;

	/* 64 steps, the oldest document with three entries, shown again at its second. */
	test_pages(&test, base, 1, 1);
	test_key(&test, "s");
	test_key(&test, "s");
	test_turn(&test);
	test.log[0] = '\0';
	test_pages(&test, base, 2, 64);
	test_go(&test, -64);
	test_check(&test, "full, oldest: the second entry", 1, 1, "?1&p=1", "k ?1&p=1 script one 50\n");

	/* The replacement: the two newest steps go, and the page kept for the third newest moves to the end. */
	test_key(&test, "r");
	test_turn(&test);
	test_check(&test, "full, oldest: location.replace", 1, 1, "?1r", "k ?1r script null 50\n");
	test_go(&test, 62);
	test_check(&test, "full, oldest: the last step, kept", 1, 0, "?62", "k ?62 shown null 50\n");
	test_go(&test, -62);
	test_check(&test, "full, oldest: back to the new document", 1, 1, "?1r", "k ?1r shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full, oldest: the entry before", 0, 1, "?1", "k ?1 script null 50\n");
	test_go(&test, 2);
	test_check(&test, "full, oldest: the entry after", 1, 1, "?1&p=2", "k ?1&p=2 script two 50\n");
	test_go(&test, 1);
	test_check(&test, "full, oldest: the next document", 1, 1, "?2", "k ?2 script null 50\n");

	/* The view goes with its history full. */
	browser_view_destroy(test.view);
}

/* A document in the middle of a full history replaces one of its entries: the two oldest steps go. */
static void
test_full_replaced_middle(
	const char *base,
	int threading,
	const void *stack_base)
{
	struct test_view test;
	int made;

	/* The view. */
	made = test_open(&test, threading, stack_base);
	if (!made)
		return;

	/* 64 steps, the 32nd document with three entries, shown again at its second. */
	test_pages(&test, base, 1, 32);
	test_key(&test, "s");
	test_key(&test, "s");
	test_turn(&test);
	test.log[0] = '\0';
	test_pages(&test, base, 33, 64);
	test_go(&test, -33);
	test_check(&test, "full, middle: the second entry", 1, 1, "?32&p=1", "k ?32&p=1 script one 50\n");

	/* The replacement: the two oldest steps go; the pages kept after it stay with theirs. */
	test_key(&test, "r");
	test_turn(&test);
	test_check(&test, "full, middle: location.replace", 1, 1, "?32r", "k ?32r script null 50\n");
	test_go(&test, 33);
	test_check(&test, "full, middle: the last step, kept", 1, 0, "?64", "k ?64 shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full, middle: the kept page before it", 1, 1, "?63", "k ?63 shown null 50\n");
	test_go(&test, -1);
	test_check(&test, "full, middle: the kept page before that", 1, 1, "?62", "k ?62 shown null 50\n");
	test_go(&test, -32);
	test_check(&test, "full, middle: the entry before", 1, 1, "?32", "k ?32 script null 50\n");
	test_go(&test, -29);
	test_check(&test, "full, middle: the first step", 0, 1, "?3", "k ?3 script null 50\n");
	test_go(&test, 31);
	test_check(&test, "full, middle: the entry after", 1, 1, "?32&p=2", "k ?32&p=2 script two 50\n");

	/* The view goes with its history full. */
	browser_view_destroy(test.view);
}
