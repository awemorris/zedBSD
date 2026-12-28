/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for an input method's text in an iframe of another origin (see
 * browser-remote-frame-compose-host-test.sh, which writes the pages and
 * serves them from two origins).  The test stands for the program's text
 * input as a shell does: it reads the target, the value around the caret and
 * the session the view publishes, composes, and commits for the session it
 * read.  The positions expected are those of the pages' style sheets and a
 * 16px monospaced font (9.6px a character).
 *
 *   browser-remote-frame-compose-host-test http://127.0.0.1:PORT/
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

/* How long a condition is waited for and how long the view is pumped to rest, in milliseconds. */
#define WAIT_MS		5000.0
#define REST_MS		600.0

/* The view's size, which the pixel checks draw at. */
#define VIEW_WIDTH	400
#define VIEW_HEIGHT	400

/* The grounds composed text stands on over a light field: the reading's and the converted part's. */
#define GROUND		0xffb6d2f5U
#define FOCUS_GROUND	0xff2563ebU

/* The largest log of console lines and the largest URL. */
#define LOG_MAX		65536
#define URL_MAX		256

/* Console lines of every document, each ended by a new line, and the bytes used. */
static char console_log[LOG_MAX];
static size_t console_used;

/* The view under test and the pages' server. */
static struct browser_view *view;
static const char *base;

/* The pixels the view was drawn into last. */
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static double now_ms(void);
static void pump(double ms);
static void truth(const char *label, int holds);
static void load(const char *name, const char *ready);
static void click(float x, float y);
static void type(const char *text);
static void ime(const char *text, int begin, int cursor);
static void commit(const char *text);
static int context_is(const char *text);
static int wait_context(const char *text);
static int wait_log(const char *text);
static int wait_pixels(uint32_t color, int some);
static size_t count_pixels(uint32_t color);
static void frame_lines(size_t from, char *lines, size_t size);
static int log_holds(size_t from, const char *prefix, const char *text);
static void test_events(void);
static void test_pixels(void);
static void test_session(void);
static void test_late(void);
static void test_password(void);
static void test_quiet(void);
static void test_inner_frame(void);
static void test_from_frame(void);

int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	void *stack_base;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires the pages' server. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-remote-frame-compose-host-test URL\n");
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

	/* A view of its own threads, which frames of other agents need. */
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
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: browser_view_create (%d)\n", error);
		return 2;
	}
	(void)browser_view_focus(view, 1);

	/* The suites. */
	test_events();
	test_pixels();
	test_session();
	test_late();
	test_password();
	test_quiet();
	test_inner_frame();
	test_from_frame();
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-remote-frame-compose-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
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

/* Counts one check. */
static void
truth(
	const char *label,
	int holds)
{
	/* Reports a failure with the log, which tells what the documents heard. */
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s\n", label);
}

/* Loads a page and waits until the frame's says it is there. */
static void
load(
	const char *name,
	const char *ready)
{
	char url[URL_MAX];
	int arrived;

	/* A clean log, the page and the frame. */
	console_used = 0;
	console_log[0] = '\0';
	snprintf(url, sizeof(url), "%s%s", base, name);
	(void)browser_view_load(view, url);
	arrived = wait_log(ready);
	truth("page-loaded", arrived);
	pump(REST_MS);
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

/* Types a key that writes its own name. */
static void
type(
	const char *text)
{
	(void)browser_view_key(view, text, text, text, 1, 0, 0U);
	(void)browser_view_key(view, text, text, NULL, 0, 0, 0U);
	pump(REST_MS);
}

/* Shows an input method's composition. */
static void
ime(
	const char *text,
	int begin,
	int cursor)
{
	(void)browser_view_compose(view, text, begin, cursor);
	pump(REST_MS);
}

/* Commits text for the session the program sees. */
static void
commit(
	const char *text)
{
	uint64_t session;

	session = browser_view_text_session(view);
	(void)browser_view_commit_text_in(view, session, text, 0U, 0U);
	pump(REST_MS);
}

/* Tells whether the value around the caret that the program is told is a text. */
static int
context_is(
	const char *text)
{
	char value[1024];
	size_t cursor;
	int purpose;
	unsigned hints;
	int found;
	int order;

	found = browser_view_text_context(view, value, sizeof(value), &cursor, &purpose, &hints);
	if (!found)
		return 0;
	order = strcmp(value, text);
	return order == 0;
}

/* Waits for the value around the caret to be a text. */
static int
wait_context(
	const char *text)
{
	double end;
	int same;

	end = now_ms() + WAIT_MS;
	for (;;) {
		browser_view_process(view);
		same = context_is(text);
		if (same)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Waits for a text in the console log. */
static int
wait_log(
	const char *text)
{
	double end;

	end = now_ms() + WAIT_MS;
	for (;;) {
		browser_view_process(view);
		if (strstr(console_log, text) != NULL)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Waits until the drawn view has pixels of a color (some), or none. */
static int
wait_pixels(
	uint32_t color,
	int some)
{
	double end;
	size_t found;
	int has;

	end = now_ms() + WAIT_MS;
	for (;;) {
		browser_view_process(view);
		found = count_pixels(color);
		has = 0;
		if (found > 0)
			has = 1;
		if (has == some)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Counts the pixels of a color in the view as it is drawn now. */
static size_t
count_pixels(
	uint32_t color)
{
	size_t index;
	size_t found;
	int error;

	error = browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * sizeof(uint32_t));
	if (error != 0)
		return 0;
	found = 0;
	for (index = 0; index < VIEW_WIDTH * VIEW_HEIGHT; index++) {
		if (pixels[index] == color)
			found++;
	}
	return found;
}

/* Copies the frame's lines of the log from a place, without their mark, joined by '|'. */
static void
frame_lines(
	size_t from,
	char *lines,
	size_t size)
{
	const char *at;
	const char *end;
	size_t used;
	size_t length;

	used = 0;
	lines[0] = '\0';
	for (at = console_log + from; *at != '\0'; at = end + 1) {
		end = strchr(at, '\n');
		if (end == NULL)
			break;
		if (strncmp(at, "F ", 2) != 0 || strncmp(at, "F ready", 7) == 0)
			continue;
		length = (size_t)(end - at) - 2U;
		if (used + length + 2U > size)
			break;
		memcpy(lines + used, at + 2, length);
		used += length;
		lines[used++] = '|';
		lines[used] = '\0';
	}
}

/* Tells whether a line of the log from a place that begins with a prefix holds a text. */
static int
log_holds(
	size_t from,
	const char *prefix,
	const char *text)
{
	const char *at;
	const char *end;
	const char *found;
	size_t length;
	int order;

	length = strlen(prefix);
	for (at = console_log + from; *at != '\0'; at = end + 1) {
		end = strchr(at, '\n');
		if (end == NULL)
			break;
		order = strncmp(at, prefix, length);
		if (order != 0)
			continue;
		found = strstr(at, text);
		if (found != NULL && found < end)
			return 1;
	}
	return 0;
}

/* The focus, the composing and the commit: the field's events and values in the order Chromium gives them. */
static void
test_events(void)
{
	static const char expected[] =
		"compositionstart@p \"\" v=xy|compositionupdate@p \"か\" v=xy|beforeinput@p \"か\" v=xy|input@p \"か\" v=xyか|"
		"compositionupdate@p \"かん\" v=xyか|beforeinput@p \"かん\" v=xyか|input@p \"かん\" v=xyかん|"
		"compositionupdate@p \"漢字\" v=xyかん|beforeinput@p \"漢字\" v=xyかん|textInput@p \"漢字\" v=xyかん|"
		"input@p \"漢字\" v=xy漢字|compositionend@p \"漢字\" v=xy漢字|"
		"keydown@p z v=xy漢字|keypress@p z v=xy漢字|beforeinput@p \"z\" v=xy漢字|textInput@p \"z\" v=xy漢字|"
		"input@p \"z\" v=xy漢字z|keyup@p z v=xy漢字z|";
	float caret[4];
	char lines[4096];
	size_t from;
	int target;
	int found;

	/* A press at the field's right end: the field has the focus, with its value and caret. */
	load("top.html", "F ready");
	click(150.0f, 80.0f);
	found = wait_context("xy");
	truth("events-context", found);
	target = browser_view_text_target(view, caret);
	truth("events-target", target == 1);

	/* The caret after "xy": the iframe's place, the field's place in it and two characters. */
	truth("events-caret-x", caret[0] > 48.2f && caret[0] < 50.2f);
	truth("events-caret-y", caret[1] >= 69.0f && caret[1] <= 75.0f);
	truth("events-caret-height", caret[3] > 10.0f && caret[3] <= 22.0f);

	/* Two compositions, a commit and a key. */
	from = console_used;
	ime("か", 3, 3);
	ime("かん", 6, 6);
	commit("漢字");
	found = wait_context("xy漢字");
	truth("events-committed-context", found);
	type("z");
	found = wait_context("xy漢字z");
	truth("events-typed-context", found);
	frame_lines(from, lines, sizeof(lines));
	found = strcmp(lines, expected) == 0;
	truth("events-order", found);
	if (!found)
		printf("got:  %s\nwant: %s\n", lines, expected);
}

/* The grounds of the composing are drawn in the frame, and are gone after the commit. */
static void
test_pixels(void)
{
	int seen;

	load("top.html", "F ready");
	click(150.0f, 80.0f);
	seen = wait_context("xy");
	truth("pixels-context", seen);

	/* The last character converted: the reading's ground and the converted part's. */
	ime("かんじ", 6, 9);
	seen = wait_pixels(GROUND, 1);
	truth("pixels-ground", seen);
	seen = wait_pixels(FOCUS_GROUND, 1);
	truth("pixels-focus-ground", seen);

	/* The commit takes them away. */
	commit("漢字");
	seen = wait_pixels(GROUND, 0);
	truth("pixels-ground-gone", seen);
	seen = wait_pixels(FOCUS_GROUND, 0);
	truth("pixels-focus-ground-gone", seen);
}

/* The session changes with the field and the document that has the keys, and not with the composing's own updates. */
static void
test_session(void)
{
	uint64_t field;
	uint64_t area;
	uint64_t parent;
	uint64_t again;
	uint64_t now;
	int found;

	load("top.html", "F ready");
	click(150.0f, 80.0f);
	found = wait_context("xy");
	truth("session-context", found);
	field = browser_view_text_session(view);

	/* An update and a commit keep it. */
	ime("か", 3, 3);
	now = browser_view_text_session(view);
	truth("session-update-keeps", now == field);
	commit("蚊");
	found = wait_context("xy蚊");
	truth("session-committed", found);
	now = browser_view_text_session(view);
	truth("session-commit-keeps", now == field);

	/* Another field of the frame, the parent's and the frame's again are each another session. */
	click(150.0f, 105.0f);
	found = wait_context("");
	truth("session-area-context", found);
	area = browser_view_text_session(view);
	truth("session-area", area != field);
	click(50.0f, 10.0f);
	found = wait_context("A");
	truth("session-parent-context", found);
	parent = browser_view_text_session(view);
	truth("session-parent", parent != area && parent != field);
	click(150.0f, 80.0f);
	found = wait_context("xy蚊");
	truth("session-again-context", found);
	again = browser_view_text_session(view);
	truth("session-again", again != parent && again != area && again != field);
}

/*
 * A composition the program sends for the parent's field after a press went
 * into the frame's: at once, and after the frame's answer came but before the
 * program heard of it.  The parent's composed text stays in the parent's
 * field, once, and the frame's field takes nothing.
 */
static void
test_late(void)
{
	size_t from;
	int found;
	int taken;
	int pass;

	for (pass = 0; pass < 2; pass++) {
		load("top.html", "F ready");
		click(50.0f, 10.0f);
		found = wait_context("A");
		truth("late-parent-context", found);
		ime("かん", 6, 6);
		from = console_used;

		/* The press, and the composition that follows it with nothing read in between. */
		click(150.0f, 80.0f);
		if (pass != 0)
			usleep(500000);
		(void)browser_view_compose(view, "かんじ", 9, 9);
		pump(REST_MS);
		found = wait_context("xy");
		truth("late-frame-context", found);
		taken = log_holds(from, "F ", "compositionstart");
		truth("late-frame-takes-nothing", !taken);
		taken = log_holds(0, "T input@a", "v=Aかんかんじ");
		truth("late-parent-once", !taken);
		taken = log_holds(0, "T input@a", "v=Aかん");
		truth("late-parent-kept", taken);
	}
}

/* A password field takes committed text and no composing, and tells nothing of its value. */
static void
test_password(void)
{
	float caret[4];
	size_t from;
	int target;
	int found;
	int composed;

	load("top.html", "F ready");
	click(180.0f, 190.0f);
	found = wait_context("");
	truth("password-context", found);
	target = browser_view_text_target(view, caret);
	truth("password-target", target == BROWSER_TEXT_TARGET_SECRET);
	from = console_used;
	ime("か", 3, 3);
	composed = log_holds(from, "F ", "composition");
	truth("password-no-composing", !composed);
	commit("p");
	found = wait_log("F input@w \"p\" v=secretp");
	truth("password-commit", found);
}

/* The parent's page hears nothing of what was typed in the frame: not its value, keys or composing. */
static void
test_quiet(void)
{
	size_t from;
	int found;
	int heard;

	load("top.html", "F ready");
	click(150.0f, 80.0f);
	found = wait_context("xy");
	truth("quiet-context", found);
	from = console_used;
	ime("ひみつ", 9, 9);
	commit("秘密");
	type("q");
	found = wait_context("xy秘密q");
	truth("quiet-typed", found);
	heard = log_holds(0, "T ", "秘");
	truth("quiet-no-commit", !heard);
	heard = log_holds(0, "T ", "ひ");
	truth("quiet-no-composing", !heard);
	heard = log_holds(from, "T ", "q");
	truth("quiet-no-key", !heard);
	heard = log_holds(0, "T ", "message");
	truth("quiet-no-message", !heard);
	heard = log_holds(0, "T blur", "active=f");
	truth("quiet-only-the-iframe", heard);
}

/*
 * In the frame's page, an iframe of its own origin whose script sets the
 * value while it is composed, then a press in the frame's page's field: a new
 * session each time, and the text of the old one goes to neither field.
 */
static void
test_inner_frame(void)
{
	uint64_t first;
	uint64_t composed;
	uint64_t outer;
	size_t from;
	int found;
	int taken;

	load("nest.html", "F ready");
	click(60.0f, 135.0f);
	found = wait_context("xy");
	truth("inner-context", found);
	first = browser_view_text_session(view);
	ime("kn", 2, 2);
	found = wait_context("xy");
	truth("inner-script-value", found);
	composed = browser_view_text_session(view);
	truth("inner-session-script", composed != first);
	click(60.0f, 80.0f);
	found = wait_context("A");
	truth("inner-outer-context", found);
	outer = browser_view_text_session(view);
	truth("inner-session-outer", outer != composed && outer != first);
	from = console_used;
	(void)browser_view_commit_text_in(view, composed, "H", 0U, 0U);
	pump(REST_MS);
	taken = log_holds(from, "F ", "H");
	truth("inner-old-commit", !taken);
	found = context_is("A");
	truth("inner-outer-kept", found);
}

/*
 * A field of the parent's own-origin iframe whose value a script sets three
 * times while it is composed, then a press in the field of the frame of
 * another origin: a new session, and the old commit goes into nothing there.
 */
static void
test_from_frame(void)
{
	uint64_t composed;
	uint64_t frame;
	size_t from;
	int found;
	int taken;

	load("two.html", "F ready");
	click(70.0f, 300.0f);
	found = wait_context("xy");
	truth("from-context", found);
	ime("a", 1, 1);
	ime("ab", 2, 2);
	ime("abc", 3, 3);
	composed = browser_view_text_session(view);
	click(150.0f, 80.0f);
	found = wait_context("xy");
	truth("from-frame-context", found);
	pump(REST_MS);
	frame = browser_view_text_session(view);
	truth("from-session", frame != composed);
	from = console_used;
	(void)browser_view_commit_text_in(view, composed, "H", 0U, 0U);
	pump(REST_MS);
	taken = log_holds(from, "F ", "H");
	truth("from-old-commit", !taken);
}
