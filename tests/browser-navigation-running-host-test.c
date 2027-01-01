/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a navigation the program asks for while a page's script
 * runs (libbrowser, a view of its own threads): the script ends by itself
 * before the page is asked to be left, as HTML has it, whether the page then
 * goes (another page, a step back, a reload) or stays (an answer with no
 * document, a file to save, a scheme the view does not show); and a script
 * that does not end, or waits for the network, is stopped, so that any page
 * can be left and any view ended.
 *
 *   browser-navigation-running-host-test BASE
 *
 * BASE is the server tests/browser-navigation-running-host-test.sh runs
 * (scheme, host and port).  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LOG_SIZE	16384U
#define URL_SIZE	1024U

/* How long a thing that is to happen is waited for, and how long a page that stays is watched, in milliseconds. */
#define WAIT_MS		20000.0
#define QUIET_MS	400.0

/* The longest a navigation waits for a script that does not end (a second, and what a loaded machine adds). */
#define LEAVE_MS	6000.0

/* The console's line of a script that was stopped. */
#define STOPPED		"A script was stopped"

/* A view and what its console said. */
struct window {
	struct browser_view *view;
	char log[LOG_SIZE];
};

static unsigned checks;
static unsigned failures;
static const char *base_url;
static const char *said_case;
static struct browser_fonts fonts;

static void check(int condition, const char *what);
static double now_ms(void);
static void console_said(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int open_page(struct window *window, struct browser_callbacks *callbacks, const char *path, const char *text);
static int run_until(struct window *window, const char *text, double limit_ms);
static void load(struct window *window, const char *path);
static int ordered(const struct window *window, const char *const *texts, size_t count);
static void test_stays(const char *what, const char *target);
static void test_leaves(const char *what, int steps);
static void test_stopped(const char *what, const char *path);
static void test_ended(void);

/* Counts a check, and says one that failed. */
static void
check(
	int condition,
	const char *what)
{
	/* The count, and the line of a failure. */
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", said_case, what);
	}
}

/* Reports the monotonic clock, in milliseconds. */
static double
now_ms(void)
{
	struct timespec time;

	/* The clock. */
	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

/* Keeps a line of the page's console. */
static void
console_said(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct window *window;
	size_t used;

	/* The line, after those before it. */
	(void)view;
	(void)level;
	window = context;
	used = strlen(window->log);
	if (used + length + 2U < LOG_SIZE)
		snprintf(window->log + used, LOG_SIZE - used, "%.*s\n", (int)length, text);
}

/* Makes a view of its own threads, loads a page in it and waits until the page says text; 1 when it did. */
static int
open_page(
	struct window *window,
	struct browser_callbacks *callbacks,
	const char *path,
	const char *text)
{
	struct browser_view_options options;
	int error;
	int found;

	/* The view. */
	memset(window, 0, sizeof(*window));
	memset(callbacks, 0, sizeof(*callbacks));
	callbacks->console = console_said;
	callbacks->context = window;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = 600;
	options.height = 400;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &window->view);
	check(error == 0, "the view is made");
	if (error != 0)
		return 0;

	/* The page. */
	load(window, path);
	found = run_until(window, text, WAIT_MS);
	check(found, "the page's script begins");
	return found;
}

/* Runs the view until the console holds text (NULL: for the whole time), 1 when it does. */
static int
run_until(
	struct window *window,
	const char *text,
	double limit_ms)
{
	const char *found;
	double end;
	double now;

	/* Round after round. */
	found = NULL;
	end = now_ms() + limit_ms;
	for (;;) {
		browser_view_process(window->view);
		if (text != NULL)
			found = strstr(window->log, text);
		if (found != NULL)
			return 1;

		/* The limit. */
		now = now_ms();
		if (now > end)
			return 0;
		usleep(2000);
	}
}

/* Loads a path of the server, or a URL of another scheme as it is. */
static void
load(
	struct window *window,
	const char *path)
{
	char url[URL_SIZE];
	int error;

	/* The URL. */
	if (path[0] == '/')
		snprintf(url, sizeof(url), "%s%s", base_url, path);
	else
		snprintf(url, sizeof(url), "%s", path);
	error = browser_view_load(window->view, url);
	check(error == 0, "the load is taken");
}

/* Tells whether the console holds each of the texts after the one before it. */
static int
ordered(
	const struct window *window,
	const char *const *texts,
	size_t count)
{
	const char *at;
	size_t index;

	/* One after the other. */
	at = window->log;
	for (index = 0; index < count; index++) {
		at = strstr(at, texts[index]);
		if (at == NULL)
			return 0;
		at += strlen(texts[index]);
	}
	return 1;
}

/* A navigation that brings no document: the script ends, the page is asked to be left, and it goes on. */
static void
test_stays(
	const char *what,
	const char *target)
{
	static const char *const expected[] = { "BEGIN\n", "FINALLY\n", "END\n", "MICROTASK\n", "BEFOREUNLOAD\n" };
	static struct window window;
	struct browser_callbacks callbacks;
	int began;

	/* The navigation, while the script runs. */
	said_case = what;
	began = open_page(&window, &callbacks, "/work?short", "BEGIN\n");
	if (began) {
		load(&window, target);
		check(run_until(&window, "BEFOREUNLOAD\n", WAIT_MS), "the page is asked to be left");
		check(run_until(&window, "FETCHED\n", WAIT_MS), "the page's fetch ends");
		(void)run_until(&window, NULL, QUIET_MS);
		check(ordered(&window, expected, sizeof(expected) / sizeof(expected[0])), "the script ends before the page is asked to be left");
		check(strstr(window.log, "TIMER\n") != NULL, "the page's timer runs");
		check(strstr(window.log, "PAGEHIDE\n") == NULL, "the page stays");
		check(strstr(window.log, STOPPED) == NULL, "no script is stopped");
	}
	browser_view_destroy(window.view);
}

/* A navigation that leaves the page (steps: -1 back, 0 a reload, 1 a load): the script ends, then the page hears that it is left. */
static void
test_leaves(
	const char *what,
	int steps)
{
	static const char *const expected[] = { "BEGIN\n", "FINALLY\n", "END\n", "MICROTASK\n", "BEFOREUNLOAD\n", "PAGEHIDE\n" };
	static struct window window;
	struct browser_callbacks callbacks;
	int began;

	/* A page to go back to, then the one whose script runs. */
	said_case = what;
	began = open_page(&window, &callbacks, "/plain", "PLAIN\n");
	if (began) {
		load(&window, "/work?short");
		began = run_until(&window, "BEGIN\n", WAIT_MS);
		check(began, "the page's script begins");
	}

	/* The navigation, while the script runs. */
	if (began) {
		if (steps == 1)
			load(&window, "/plain");
		else
			check(browser_view_go(window.view, steps) == 0, "the step is taken");
		check(run_until(&window, "PAGEHIDE\n", WAIT_MS), "the page hears that it is left");
		check(ordered(&window, expected, sizeof(expected) / sizeof(expected[0])), "the script ends before the page is left");
		check(strstr(window.log, STOPPED) == NULL, "no script is stopped");
	}
	browser_view_destroy(window.view);
}

/* A script that does not end, or waits for the network: it is stopped, and the page asked for comes. */
static void
test_stopped(
	const char *what,
	const char *path)
{
	static struct window window;
	struct browser_callbacks callbacks;
	double from;
	int began;

	/* Two navigations: the first brings no document, and the other does not wait for it. */
	said_case = what;
	began = open_page(&window, &callbacks, path, "BEGIN\n");
	if (began) {
		from = now_ms();
		load(&window, "/none");
		load(&window, "/plain");
		check(run_until(&window, "PLAIN\n", WAIT_MS), "the page asked for comes");
		check(now_ms() - from < LEAVE_MS, "it comes soon");
		check(strstr(window.log, "END\n") == NULL, "the script does not go on");
	}
	browser_view_destroy(window.view);
}

/* A view that ends while a navigation waits for a script that does not. */
static void
test_ended(void)
{
	static struct window window;
	struct browser_callbacks callbacks;
	double from;
	int began;

	/* The end, soon after the load. */
	said_case = "ended";
	began = open_page(&window, &callbacks, "/work?ever", "BEGIN\n");
	if (began) {
		load(&window, "/plain");
		(void)run_until(&window, NULL, 100.0);
	}
	from = now_ms();
	browser_view_destroy(window.view);
	check(now_ms() - from < LEAVE_MS, "the view ends soon");
}

/* Runs every case; returns 0 when all pass. */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The server. */
	if (argc != 2)
		return 2;
	base_url = argv[1];

	/* The threads and the fonts. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The page stays. */
	test_stays("no content", "/none");
	test_stays("a file", "/file");
	test_stays("mailto", "mailto:someone@example.com");

	/* The page goes. */
	test_leaves("another page", 1);
	test_leaves("back", -1);
	test_leaves("reload", 0);

	/* The script does not end by itself. */
	test_stopped("an endless script", "/work?ever");
	test_stopped("an endless script of a frame", "/frame");
	test_stopped("a script that waits", "/work?wait");
	test_ended();

	/* The summary. */
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0)
		return 1;
	return 0;
}
