/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the focus_left callback: Tab past the last element of a
 * page, or Shift+Tab past its first, tells the program (which may give the
 * keyboard to a control of its own), in a view on the caller's thread and in
 * one of its own threads, through an iframe of the page's origin and of
 * another origin.  Nothing is told when the page takes the keydown, and a
 * program without the callback sees what it saw before: the next Tab starts
 * from that end of the page.  A program that takes the keyboard says so with
 * browser_view_focus, and the page hears its window lose and regain it.
 *
 *   browser-focus-leave-host-test http://127.0.0.1:PORT/
 *
 * Run by tests/browser-focus-leave-host-test.sh, which writes the pages and
 * serves them from two origins.  Prints one line per check that fails and a
 * summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long a condition is waited for and how long the view is pumped to rest, in milliseconds. */
#define WAIT_MS		5000.0
#define REST_MS		300.0

/* The view's size. */
#define VIEW_WIDTH	400
#define VIEW_HEIGHT	400

/* The largest log of console lines and the largest URL. */
#define LOG_MAX		65536
#define URL_MAX		256

/* What the callback heard of one view: how often, which way last, whether it was on the program's thread with its view. */
struct heard {
	unsigned count;
	int backward;
	int right_thread;
	int right_view;
};

/* Console lines of every document, each ended by a new line, and the bytes used. */
static char console_log[LOG_MAX];
static size_t console_used;

/* The view under test, the pages' server and the thread the program runs on. */
static struct browser_view *view;
static const char *base;
static pthread_t program_thread;

/* What focus_left told of the view under test. */
static struct heard heard;

/* Set while the focus_left callback itself is to take the keyboard from the page. */
static int callback_takes;

/* The kind of view under test, for the messages. */
static const char *kind;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static void focus_left_cb(void *context, struct browser_view *source, int backward);
static double now_ms(void);
static void pump(double ms);
static void truth(const char *label, int holds);
static void load(const char *name);
static void tab(int backward);
static unsigned count_lines(const char *line);
static void expect_focus(const char *label, const char *line, unsigned times);
static void expect_left(const char *label, unsigned count, int backward);
static void test_end(void);
static void test_start(void);
static void test_empty(void);
static void test_canceled(void);
static void test_keyboard_back(void);
static void test_callback_takes_focus(void);
static void test_same_origin(void);
static void test_other_origin(void);
static void test_without(void);
static int view_make(int threading, int callback, void *stack_base);

int
main(
	int argc,
	char **argv)
{
	static const int threadings[2] = { BROWSER_THREADING_CALLER, BROWSER_THREADING_OWN };
	static const char *const names[2] = { "caller", "own" };
	void *stack_base;
	unsigned index;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires the pages' server. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-focus-leave-host-test URL\n");
		return 2;
	}
	base = argv[1];
	program_thread = pthread_self();
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Initializes the POSIX thread hooks for libbrowser. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* A view of each kind with the callback, then without it. */
	for (index = 0; index < 2U; index++) {
		kind = names[index];
		error = view_make(threadings[index], 1, stack_base);
		if (error != 0)
			return 2;
		test_end();
		test_start();
		test_empty();
		test_canceled();
		test_keyboard_back();
		test_callback_takes_focus();
		test_same_origin();

		/* A frame of another origin is shown by a view of its own threads only. */
		if (threadings[index] == BROWSER_THREADING_OWN)
			test_other_origin();
		browser_view_destroy(view);

		error = view_make(threadings[index], 0, stack_base);
		if (error != 0)
			return 2;
		test_without();
		browser_view_destroy(view);
	}

	/* Reports summary and exit status. */
	printf("browser-focus-leave-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Makes the view under test of a threading, with or without the focus_left callback, and gives it the focus. */
static int
view_make(
	int threading,
	int callback,
	void *stack_base)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The callbacks and the fonts. */
	memset(&callbacks, 0, sizeof(callbacks));
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	callbacks.console = console_cb;
	if (callback)
		callbacks.focus_left = focus_left_cb;
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The view. */
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threading;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: browser_view_create (%d)\n", error);
		return error;
	}
	(void)browser_view_focus(view, 1);

	/* Succeeded: the view under test is made. */
	return 0;
}

/* Keeps a console line of any document. */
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

	/* The line and its end, while they fit. */
	if (console_used + length + 2U > sizeof(console_log))
		return;
	memcpy(console_log + console_used, text, length);
	console_used += length;
	console_log[console_used++] = '\n';
	console_log[console_used] = '\0';
}

/* Notes that the focus left the page. */
static void
focus_left_cb(
	void *context,
	struct browser_view *source,
	int backward)
{
	(void)context;

	/* What was told, and where. */
	heard.count++;
	heard.backward = backward;
	heard.right_thread = pthread_equal(pthread_self(), program_thread) != 0;
	heard.right_view = source == view;

	/* Takes the keyboard from the page inside the callback, as a program's control does. */
	if (callback_takes)
		(void)browser_view_focus(source, 0);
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

/* Takes what the view publishes for a while, as a program does. */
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

/* Counts one check. */
static void
truth(
	const char *label,
	int holds)
{
	/* Reports a failure by the kind of view and the check's name. */
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s %s\n", kind, label);
}

/* Loads a page, waits until it says it is there (and its frame, when it has one) and lets it rest. */
static void
load(
	const char *name)
{
	char url[URL_MAX];
	double end;

	/* A clean log and a clean count. */
	console_used = 0;
	console_log[0] = '\0';
	memset(&heard, 0, sizeof(heard));
	snprintf(url, sizeof(url), "%s%s", base, name);
	(void)browser_view_load(view, url);

	/* The page says "ready" from its load event, which waits for its frames. */
	end = now_ms() + WAIT_MS;
	while (count_lines("ready") == 0U && now_ms() < end)
		pump(20.0);
	truth("page-loaded", count_lines("ready") == 1U);
	pump(REST_MS);
}

/* Presses and releases Tab, or Shift+Tab, and lets what it does happen. */
static void
tab(
	int backward)
{
	uint32_t modifiers;

	/* The modifiers held. */
	modifiers = 0U;
	if (backward)
		modifiers = BROWSER_MOD_SHIFT;

	/* The key down and up. */
	(void)browser_view_key(view, "Tab", "Tab", NULL, 1, 0, modifiers);
	(void)browser_view_key(view, "Tab", "Tab", NULL, 0, 0, modifiers);
	pump(REST_MS);
}

/* Counts the console lines that are a text. */
static unsigned
count_lines(
	const char *line)
{
	const char *at;
	const char *end;
	size_t length;
	unsigned found;
	int order;

	/* Line after line. */
	length = strlen(line);
	found = 0U;
	for (at = console_log; *at != '\0'; at = end + 1) {
		end = strchr(at, '\n');
		if (end == NULL)
			break;
		if ((size_t)(end - at) != length)
			continue;
		order = strncmp(at, line, length);
		if (order == 0)
			found++;
	}
	return found;
}

/* Checks how often the pages have written a line. */
static void
expect_focus(
	const char *label,
	const char *line,
	unsigned times)
{
	unsigned found;

	/* The lines so far. */
	found = count_lines(line);
	truth(label, found == times);
	if (found != times)
		printf("  '%s' %u times, want %u; log:\n%s", line, found, times, console_log);
}

/* Checks how often the program was told, the way last told, and where. */
static void
expect_left(
	const char *label,
	unsigned count,
	int backward)
{
	/* How often. */
	truth(label, heard.count == count);
	if (heard.count != count) {
		printf("  focus_left %u times, want %u\n", heard.count, count);
		return;
	}

	/* The way, the thread and the view. */
	if (count == 0U)
		return;
	truth(label, heard.backward == backward);
	truth(label, heard.right_thread == 1);
	truth(label, heard.right_view == 1);
}

/* Tab past the last element tells the program, once; the next Tab starts from the first. */
static void
test_end(void)
{
	load("two.html");
	tab(0);
	expect_focus("end-first", "focus a", 1U);
	expect_left("end-first-left", 0U, 0);
	tab(0);
	expect_focus("end-second", "focus b", 1U);
	expect_left("end-second-left", 0U, 0);
	tab(0);
	expect_left("end-past-left", 1U, 0);
	tab(0);
	expect_focus("end-again", "focus a", 2U);
	expect_left("end-again-left", 1U, 0);
}

/* Shift+Tab past the first element tells the program backward, once; the next starts from the last. */
static void
test_start(void)
{
	load("two.html");
	tab(0);
	expect_focus("start-first", "focus a", 1U);
	tab(1);
	expect_left("start-past-left", 1U, 1);
	tab(1);
	expect_focus("start-again", "focus b", 1U);
	expect_left("start-again-left", 1U, 1);
}

/* A page with nothing to stop at tells the program at the first Tab. */
static void
test_empty(void)
{
	load("empty.html");
	tab(0);
	expect_left("empty-left", 1U, 0);
}

/* A page that takes the keydown keeps the keyboard. */
static void
test_canceled(void)
{
	load("cancel.html");
	tab(0);
	tab(0);
	tab(1);
	expect_left("canceled-left", 0U, 0);
}

/* The program takes the keyboard and gives it back: the window's blur and focus are heard, and Tab starts from the first. */
static void
test_keyboard_back(void)
{
	load("two.html");
	tab(0);
	tab(0);
	tab(0);
	expect_left("keyboard-left", 1U, 0);
	(void)browser_view_focus(view, 0);
	pump(REST_MS);
	expect_focus("keyboard-blur", "window blur", 1U);
	(void)browser_view_focus(view, 1);
	pump(REST_MS);
	expect_focus("keyboard-focus", "window focus", 1U);
	tab(0);
	expect_focus("keyboard-next", "focus a", 2U);
	expect_left("keyboard-next-left", 1U, 0);
}

/* The program may take the keyboard inside the callback: the page's window blurs, and Tab works again after it is given back. */
static void
test_callback_takes_focus(void)
{
	load("two.html");
	tab(0);
	tab(0);
	callback_takes = 1;
	tab(0);
	callback_takes = 0;
	expect_left("takes-left", 1U, 0);
	expect_focus("takes-blur", "window blur", 1U);
	(void)browser_view_focus(view, 1);
	pump(REST_MS);
	expect_focus("takes-back", "window focus", 1U);
	tab(0);
	expect_focus("takes-next", "focus a", 2U);
}

/* The document of an iframe of the page's origin stands in the page's order: past its last element is past the page's. */
static void
test_same_origin(void)
{
	load("same.html");
	tab(0);
	tab(0);
	expect_focus("same-frame", "focus f", 1U);
	expect_left("same-frame-left", 0U, 0);
	tab(0);
	expect_left("same-past-left", 1U, 0);
}

/* A frame of another origin hands the focus back to the page, which tells the program when it is past its end. */
static void
test_other_origin(void)
{
	/* The frame's last element is the page's last: forward. */
	load("last.html");
	tab(0);
	expect_focus("other-before", "focus a", 1U);
	tab(0);
	expect_focus("other-frame", "focus f", 1U);
	expect_left("other-frame-left", 0U, 0);
	tab(0);
	expect_left("other-past-left", 1U, 0);
	tab(0);
	expect_focus("other-again", "focus a", 2U);
	expect_left("other-again-left", 1U, 0);

	/* The frame first: Shift+Tab goes through the last element, then the frame, then out. */
	load("first.html");
	tab(1);
	expect_focus("back-last", "focus b", 1U);
	tab(1);
	expect_focus("back-frame", "focus f", 1U);
	expect_left("back-frame-left", 0U, 0);
	tab(1);
	expect_left("back-past-left", 1U, 1);

	/* A frame with nothing to stop at, last: the focus goes through it and out. */
	load("hollow.html");
	tab(0);
	expect_focus("hollow-before", "focus a", 1U);
	tab(0);
	expect_left("hollow-past-left", 1U, 0);
}

/* Without the callback nothing changes: past the end, the next Tab starts from the first element. */
static void
test_without(void)
{
	load("two.html");
	tab(0);
	tab(0);
	tab(0);
	tab(0);
	expect_focus("without-again", "focus a", 2U);
	expect_left("without-left", 0U, 0);
}
