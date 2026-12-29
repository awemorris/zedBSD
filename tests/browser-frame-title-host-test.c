/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the title a page's tab is told when the title changes by
 * the scripts of an iframe, which run on a thread of their own, while the
 * window's thread hands the view a pointer move and calls
 * browser_view_process every 2 ms: the move looks for what is under the
 * pointer and lays the page out before the view looks at its title.  The
 * title is written at once after the load and after a while, several times
 * over, by the iframe and by the page's own script; a title that is emptied
 * leaves the page's location as its title.  The title also tells what the
 * page reads of the length of a frame of another origin when a message from
 * it arrives: the frames that frame's window has by then, as it gains one and
 * loses it.
 *
 *   browser-frame-title-host-test BUILD_DIR URL OTHER_URL
 *
 * Run from the repository's root by tests/browser-frame-title-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * and the two origins a server on this machine serves it at.
 * Prints one line per check and a summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The longest a page's title is waited for, in ms. */
#define WAIT_MS		1500

/* How many times a title written at a delay is tried: whether the move lays the page out first is a matter of timing. */
#define ROUNDS		6

/* The room for a path of a test page and for a title. */
#define PATH_LEN	1024

/* The last title the view told its caller of. */
static char told_title[PATH_LEN];

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* The directory the pages are written in. */
static const char *page_dir;

static long long now_ms(void);
static void title_call(void *context, struct browser_view *view, const char *title);
static void quiet_wake(void *context);
static void write_page(char *path, size_t size, const char *name, const char *body);
static int make_view(struct browser_view **view);
static void pump(struct browser_view *view, int ms, const char *title);
static void check_title(const char *what, const char *name, const char *body, int emptied, const char *wanted);
static void check_loaded(const char *what, const char *location, int emptied, const char *wanted);
static void check_length(const char *url, const char *other);

/* Runs the checks and prints the summary. */
int
main(
	int argc,
	char **argv)
{
	static const int delays[] = { 0, 100, 300 };
	char what[128];
	char name[64];
	char body[1024];
	unsigned at;
	int round;
	int error;

	/* Needs a directory for the pages and the two origins it is served at. */
	if (argc < 4) {
		fprintf(stderr, "usage: %s BUILD_DIR URL OTHER_URL\n", argv[0]);
		return 2;
	}
	page_dir = argv[1];
	setvbuf(stdout, NULL, _IOLBF, 0);
	setenv("XDG_DATA_HOME", page_dir, 1);

	/* Gives the engine the POSIX threads. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* A title an iframe writes in its parent, at each delay, several times. */
	for (at = 0; at < sizeof(delays) / sizeof(delays[0]); at++) {
		for (round = 0; round < ROUNDS; round++) {
			snprintf(what, sizeof(what), "an iframe's title after %d ms (round %d)", delays[at], round);
			snprintf(name, sizeof(name), "frame-%d-%d.html", delays[at], round);
			snprintf(body, sizeof(body), "<!DOCTYPE html><title>before</title><p>text</p><iframe srcdoc=\""
			    "<script>setTimeout(function () { parent.document.title = 'after'; }, %d);</script>\"></iframe>", delays[at]);
			check_title(what, name, body, 0, "after");
		}
	}

	/* A title the page's own script writes. */
	check_title("the page's own title", "own.html",
	    "<!DOCTYPE html><title>before</title><p>text<script>setTimeout(function () { document.title = 'after'; }, 0);</script>", 0, "after");

	/* A title emptied, by the page and by its iframe, leaves the location. */
	check_title("an emptied title", "empty-own.html",
	    "<!DOCTYPE html><title>before</title><p>text<script>setTimeout(function () { document.title = ''; }, 100);</script>", 1, NULL);
	check_title("an emptied title of an iframe's script", "empty-frame.html",
	    "<!DOCTYPE html><title>before</title><p>text</p><iframe srcdoc=\""
	    "<script>setTimeout(function () { parent.document.title = ''; }, 100);</script>\"></iframe>", 1, NULL);

	/* The length of another origin's window at each of its messages. */
	check_length(argv[2], argv[3]);

	/* Reports the summary. */
	printf("browser-frame-title-host-test: %s (%u of %u failed)\n", failures == 0 ? "PASS" : "FAIL", failures, checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Reports the monotonic clock in ms. */
static long long
now_ms(
	void)
{
	struct timespec at;

	/* Reads the clock. */
	clock_gettime(CLOCK_MONOTONIC, &at);

	/* Succeeded: reports it in milliseconds. */
	return (long long)at.tv_sec * 1000LL + at.tv_nsec / 1000000LL;
}

/* Keeps the last title the view told. */
static void
title_call(
	void *context,
	struct browser_view *view,
	const char *title)
{
	(void)context;
	(void)view;

	/* Keeps a copy of it. */
	snprintf(told_title, sizeof(told_title), "%s", title);
}

/* The view's wake and new frames: the loop polls, so nothing is needed. */
static void
quiet_wake(
	void *context)
{
	(void)context;
}

/* Writes a page and gives its absolute path. */
static void
write_page(
	char *path,
	size_t size,
	const char *name,
	const char *body)
{
	FILE *file;

	/* Writes the body under the test's directory. */
	snprintf(path, size, "%s/%s", page_dir, name);
	file = fopen(path, "wb");
	if (file == NULL) {
		printf("FAIL: cannot write %s\n", path);
		exit(2);
	}
	(void)fputs(body, file);
	(void)fclose(file);
}

/* Makes a view of its own threads. */
static int
make_view(
	struct browser_view **view)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The fonts of the tree, and the title the view tells. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.title = title_call;

	/* A view of 800 by 600 whose pages run on threads of its own. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = 800U;
	options.height = 600U;
	options.wake = quiet_wake;
	options.frame_wake = quiet_wake;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, view);
	if (error != 0)
		return error;

	/* Succeeded: the view is made. */
	return 0;
}

/* Runs the window's loop for a while, or until the view shows the title (when given): a pointer move and a round every 2 ms. */
static void
pump(
	struct browser_view *view,
	int ms,
	const char *title)
{
	const char *shown;
	long long end;
	int differs;

	/* Moves the pointer and processes until the time is up or the title shows. */
	end = now_ms() + ms;
	while (now_ms() < end) {
		(void)browser_view_pointer_move(view, 40.0f, 20.0f, 0);
		browser_view_process(view);
		if (title != NULL) {
			shown = browser_view_title(view);
			differs = 1;
			if (shown != NULL)
				differs = strcmp(shown, title);
			if (differs == 0)
				break;
		}
		usleep(2000);
	}
}

/* Writes a page and checks the title it comes to, loaded by its path. */
static void
check_title(
	const char *what,
	const char *name,
	const char *body,
	int emptied,
	const char *wanted)
{
	char path[PATH_LEN];

	/* Writes the page and loads it. */
	write_page(path, sizeof(path), name, body);
	check_loaded(what, path, emptied, wanted);
}

/*
 * Loads a page and checks that the title it comes to is the one wanted, both
 * shown and told.  An emptied title is waited for longer than its timer, and
 * the one wanted is the page's location.
 */
static void
check_loaded(
	const char *what,
	const char *location,
	int emptied,
	const char *wanted)
{
	struct browser_view *view;
	const char *shown;
	int error;
	int good;

	/* Loads the page in a view of its own. */
	told_title[0] = '\0';
	error = make_view(&view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		failures++;
		checks++;
		return;
	}
	(void)browser_view_load(view, location);

	/* The location is the title of a page whose title is emptied. */
	if (emptied) {
		wanted = location;
		pump(view, 600, NULL);
	} else {
		pump(view, WAIT_MS, wanted);
		pump(view, 50, NULL);
	}

	/* Both the state and the last call of the title say the wanted one. */
	shown = browser_view_title(view);
	if (shown == NULL)
		shown = "";
	good = 0;
	if (strcmp(shown, wanted) == 0 && strcmp(told_title, wanted) == 0)
		good = 1;
	checks++;
	if (good) {
		printf("ok: %s\n", what);
	} else {
		failures++;
		printf("FAIL: %s (shown \"%s\", told \"%s\", expected \"%s\")\n", what, shown, told_title, wanted);
	}
	browser_view_destroy(view);
}

/*
 * The page reads the length of its other origin's frame as each message from it
 * arrives: with the frame's one iframe, with two, and with one again.  The
 * frame's script goes on for a while after each message, so that the page
 * reads before the frame's task ends.
 */
static void
check_length(
	const char *url,
	const char *other)
{
	char path[PATH_LEN];
	char location[PATH_LEN];
	char body[2048];

	/* The frame's page, which gains and loses an iframe as its parent asks. */
	write_page(path, sizeof(path), "length-kid.html",
	    "<!DOCTYPE html><title>kid</title><iframe srcdoc='x'></iframe><script>var added;"
	    "function tell(word) { var from = Date.now(); parent.postMessage(word, '*'); while (Date.now() - from < 300) {} }"
	    "onmessage = function (e) { if (e.data === 'more') { added = document.body.appendChild(document.createElement('iframe'));"
	    " tell('two'); } else { added.remove(); tell('three'); } };"
	    "onload = function () { tell('one'); };</script>");

	/* The page, which tells what it read by its title. */
	snprintf(body, sizeof(body), "<!DOCTYPE html><title>before</title><script>var seen = [];"
	    "onmessage = function (e) { var w = document.querySelector('iframe').contentWindow; seen.push(w.length);"
	    " if (e.data === 'one') w.postMessage('more', '*'); else if (e.data === 'two') w.postMessage('less', '*');"
	    " else document.title = 'length ' + seen.join(' '); };</script><iframe src='%s/length-kid.html'></iframe>", other);
	write_page(path, sizeof(path), "length.html", body);
	snprintf(location, sizeof(location), "%s/length.html", url);
	check_loaded("another origin's length at its messages", location, 0, "length 1 2 1");
}
