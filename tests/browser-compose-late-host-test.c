/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for an input method's text that comes after the page ended the
 * composing it was made for (see browser-compose-late-host-test.sh, which
 * writes the pages and serves them from two origins).  The test stands for
 * the program: it composes, lets the page end the composing without reading
 * what the view published, and sends one more composed text, a commit or a
 * deletion of the session it knows.  The fields must end as they do when
 * nothing late is sent, and take the next composing.  A fast typist's texts
 * in one field, sent without reading in between, are all taken.
 *
 *   browser-compose-late-host-test http://127.0.0.1:PORT/
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long a condition is waited for, how long the view is pumped to rest, and how long the page is given to end the composing unseen. */
#define WAIT_MS		5000.0
#define REST_MS		250.0
#define UNSEEN_US	300000

/* The largest URL and the largest line of the fields' values. */
#define URL_MAX		256
#define STATE_MAX	256

/* The texts composed and committed in a row by a fast typist. */
#define TYPED		20U

/* What is sent late. */
enum late {
	LATE_NOTHING,
	LATE_COMPOSE,
	LATE_COMMIT,
	LATE_DELETE,
	LATE_KINDS
};

/* The fields' values as the page wrote them last. */
static char state[STATE_MAX];

/* The view under test and the pages' server. */
static struct browser_view *view;
static const char *base;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static double now_ms(void);
static void pump(double ms);
static int wait_state(const char *text);
static int wait_target(void);
static void click(float x, float y);
static void truth(const char *label, const char *where, int holds);
static unsigned count_of(const char *text);
static void run(const char *place, const char *kind, const char *how, enum late late, char *final);
static void compare(const char *place, const char *kind, const char *how);
static void typing(const char *place, const char *kind);

int
main(
	int argc,
	char **argv)
{
	static const char *const kinds[] = { "input", "textarea", "host" };
	static const char *const hows[] = { "value", "focus", "again", "press" };
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	void *stack_base;
	size_t kind;
	size_t how;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires the pages' server. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-compose-late-host-test URL\n");
		return 2;
	}
	base = argv[1];
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Initializes the POSIX thread hooks for libbrowser. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* A view of its own threads, as the browser's. */
	memset(&callbacks, 0, sizeof(callbacks));
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	callbacks.console = console_cb;
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 400;
	options.height = 300;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: browser_view_create (%d)\n", error);
		return 2;
	}
	(void)browser_view_focus(view, 1);

	/* Each kind of field in the page (an editing host has no value to set), then an input in an iframe of the same and of another origin. */
	for (how = 0; how < sizeof(hows) / sizeof(hows[0]); how++) {
		for (kind = 0; kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
			if (how != 0 || kind != 2)
				compare("field.html", kinds[kind], hows[how]);
		}
		compare("same.html", "input", hows[how]);
		compare("other.html", "input", hows[how]);
	}

	/* A fast typist in each. */
	for (kind = 0; kind < sizeof(kinds) / sizeof(kinds[0]); kind++)
		typing("field.html", kinds[kind]);
	typing("same.html", "input");
	typing("other.html", "input");
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-compose-late-host-test: %s (%u of %u failed)\n", failures == 0U ? "PASS" : "FAIL", failures, checks);
	if (failures != 0U)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Keeps the fields' values of a page's console line. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)source;
	(void)level;

	/* Only the lines of the values. */
	if (length < 2U || length >= sizeof(state) || memcmp(text, "S ", 2U) != 0)
		return;
	memcpy(state, text, length);
	state[length] = '\0';
}

/* The monotonic clock in milliseconds. */
static double
now_ms(void)
{
	struct timespec time;

	/* Reads the clock. */
	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

/* Takes what the view's threads publish for a while, as a program does. */
static void
pump(
	double ms)
{
	double end;

	/* Round after round until the time is up. */
	end = now_ms() + ms;
	while (now_ms() < end) {
		browser_view_process(view);
		usleep(5000);
	}
}

/* Waits for the fields' values to hold a text. */
static int
wait_state(
	const char *text)
{
	double end;

	end = now_ms() + WAIT_MS;
	while (strstr(state, text) == NULL) {
		if (now_ms() >= end)
			return 0;
		browser_view_process(view);
		usleep(5000);
	}
	return 1;
}

/* Waits until the program is told that a field takes text. */
static int
wait_target(void)
{
	float caret[4];
	double end;
	int target;

	end = now_ms() + WAIT_MS;
	for (;;) {
		browser_view_process(view);
		target = browser_view_text_target(view, caret);
		if (target == 1)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Presses and releases the primary button at a place of the view. */
static void
click(
	float x,
	float y)
{
	/* The pointer there, then down and up. */
	(void)browser_view_pointer_move(view, x, y, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 0, 0U);
}

/* Counts one check, and reports a failure with the fields' values. */
static void
truth(
	const char *label,
	const char *where,
	int holds)
{
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s: %s: %s\n", where, label, state);
}

/* Counts the places of a text in the fields' values. */
static unsigned
count_of(
	const char *text)
{
	const char *at;
	unsigned count;

	count = 0U;
	for (at = strstr(state, text); at != NULL; at = strstr(at + 1, text))
		count++;
	return count;
}

/*
 * Composes in the field, lets the page end the composing unseen, sends one
 * text late, and composes and commits once more for what the program is then
 * told.  final gets the fields' values at the end.
 */
static void
run(
	const char *place,
	const char *kind,
	const char *how,
	enum late late,
	char *final)
{
	char url[URL_MAX];
	char where[URL_MAX];
	uint64_t session;
	int order;
	int found;

	/* The page, its field pressed after its text. */
	snprintf(where, sizeof(where), "%s %s %s late=%d", place, kind, how, (int)late);
	snprintf(url, sizeof(url), "%s%s?kind=%s&how=%s&late=%d", base, place, kind, how, (int)late);
	state[0] = '\0';
	(void)browser_view_load(view, url);
	found = wait_state("t=xy b=B");
	truth("loaded", where, found);
	pump(REST_MS);
	click(150.0f, 20.0f);
	found = wait_target();
	truth("focused", where, found);
	pump(REST_MS);

	/* The session the program knows, and two composed texts, the second of which sets the page's script going. */
	session = browser_view_text_session(view);
	(void)browser_view_compose(view, "か", 3, 3);
	(void)browser_view_compose(view, "かん", 6, 6);
	order = strcmp(how, "press");
	if (order == 0)
		click(150.0f, 70.0f);
	usleep(UNSEEN_US);

	/* The late text, sent before anything the view published is read. */
	if (late == LATE_COMPOSE)
		(void)browser_view_compose(view, "かんじ", 9, 9);
	if (late == LATE_COMMIT)
		(void)browser_view_commit_text_in(view, session, "漢字", 0U, 0U);
	if (late == LATE_DELETE)
		(void)browser_view_commit_text_in(view, session, "", 3U, 0U);
	pump(REST_MS);

	/* Nothing of it is in the fields, and what was composed is there once at most. */
	truth("no late commit", where, count_of("漢字") == 0U);
	truth("no late composing", where, count_of("かんじ") == 0U);
	truth("composed once", where, count_of("かん") <= 1U);
	session = browser_view_text_session(view);

	/* The next composing goes on in the field that has the focus. */
	(void)browser_view_compose(view, "あ", 3, 3);
	pump(REST_MS);
	(void)browser_view_commit_text_in(view, session, "亜", 0U, 0U);
	found = wait_state("亜");
	truth("the next commit", where, found);
	pump(REST_MS);
	truth("the next commit once", where, count_of("亜") == 1U && count_of("あ") == 0U);
	snprintf(final, STATE_MAX, "%s", state);
}

/* Compares the fields after each late text with the ones after none. */
static void
compare(
	const char *place,
	const char *kind,
	const char *how)
{
	char expected[STATE_MAX];
	char final[STATE_MAX];
	char where[URL_MAX];
	int late;
	int order;

	/* Without a late text. */
	run(place, kind, how, LATE_NOTHING, expected);
	printf("%s %s %s: %s\n", place, kind, how, expected);

	/* With each. */
	for (late = LATE_COMPOSE; late < LATE_KINDS; late++) {
		run(place, kind, how, (enum late)late, final);
		snprintf(where, sizeof(where), "%s %s %s late=%d", place, kind, how, late);
		order = strcmp(final, expected);
		truth("the fields as without it", where, order == 0);
	}
}

/* Composes and commits texts in a row in one field for the session the program knows, reading nothing in between: none is lost. */
static void
typing(
	const char *place,
	const char *kind)
{
	char url[URL_MAX];
	char where[URL_MAX];
	uint64_t session;
	double end;
	unsigned index;
	unsigned count;
	int found;

	/* The page, its field pressed after its text. */
	snprintf(where, sizeof(where), "%s %s typing", place, kind);
	snprintf(url, sizeof(url), "%s%s?kind=%s&how=nothing", base, place, kind);
	state[0] = '\0';
	(void)browser_view_load(view, url);
	found = wait_state("t=xy b=B");
	truth("loaded", where, found);
	pump(REST_MS);
	click(150.0f, 20.0f);
	found = wait_target();
	truth("focused", where, found);
	pump(REST_MS);

	/* The texts, then the values they end at. */
	session = browser_view_text_session(view);
	for (index = 0U; index < TYPED; index++) {
		(void)browser_view_compose(view, "あ", 3, 3);
		(void)browser_view_commit_text_in(view, session, "亜", 0U, 0U);
	}
	end = now_ms() + WAIT_MS;
	do {
		pump(REST_MS);
		count = count_of("亜");
	} while (count < TYPED && now_ms() < end);
	truth("every text", where, count == TYPED && count_of("あ") == 0U);

	/* The session is the one the program knew. */
	truth("the same session", where, browser_view_text_session(view) == session);
}
