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
 * read.  Keys, compositions and commits are also queued without waiting, to
 * meet a page or a frame that has not answered yet.  The positions expected
 * are those of the pages' style sheets and a 16px monospaced font (9.6px a
 * character).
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
static int count_lines(size_t from, const char *prefix, const char *text);
static void load_acts(void);
static void enter(const char *label, float x, float y, const char *value);
static void commit_old(uint64_t session, const char *text);
static void commit_around(const char *text, uint32_t before, uint32_t after);
static void press_key(const char *key, const char *code, uint32_t modifiers);
static void check_caret(const char *label, const char *page, float x, float y, const char *value, float left, float top, float height);
static void test_gone(void);
static void test_focus_window(void);
static void test_moved(void);
static void test_waiting(void);
static void test_declined(void);
static void test_queued(void);
static void test_editing(void);
static void test_kinds(void);
static void test_script_value(void);
static void test_nested(void);
static void test_carets(void);
static void test_release(void);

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
	test_gone();
	test_focus_window();
	test_moved();
	test_waiting();
	test_declined();
	test_queued();
	test_editing();
	test_kinds();
	test_script_value();
	test_nested();
	test_carets();
	test_release();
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
	/* Reports a failure by the check's name. */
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

/* Counts the lines of the log from a place that begin with a prefix and hold a text. */
static int
count_lines(
	size_t from,
	const char *prefix,
	const char *text)
{
	const char *at;
	const char *end;
	const char *found;
	size_t length;
	int order;
	int count;

	count = 0;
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
			count++;
	}
	return count;
}

/* Loads the page of the fields and its two other frames. */
static void
load_acts(void)
{
	int ready;

	load("acts.html", "F ready");
	ready = wait_log("G ready");
	truth("acts-side", ready);
	ready = wait_log("H ready");
	truth("acts-side-two", ready);
	pump(REST_MS);
}

/* Presses a place and waits for the value around the caret there. */
static void
enter(
	const char *label,
	float x,
	float y,
	const char *value)
{
	int found;

	click(x, y);
	found = wait_context(value);
	truth(label, found);
}

/* Commits text for a session that is not the one now, and waits. */
static void
commit_old(
	uint64_t session,
	const char *text)
{
	(void)browser_view_commit_text_in(view, session, text, 0U, 0U);
	pump(REST_MS);
}

/* Commits text, deleting around the caret, for the session the program sees. */
static void
commit_around(
	const char *text,
	uint32_t before,
	uint32_t after)
{
	uint64_t session;

	session = browser_view_text_session(view);
	(void)browser_view_commit_text_in(view, session, text, before, after);
	pump(REST_MS);
}

/* Presses and releases a key that types nothing, with modifiers. */
static void
press_key(
	const char *key,
	const char *code,
	uint32_t modifiers)
{
	(void)browser_view_key(view, key, code, NULL, 1, 0, modifiers);
	(void)browser_view_key(view, key, code, NULL, 0, 0, modifiers);
	pump(REST_MS);
}

/*
 * The frame's page goes away while a text is composed in it: the iframe
 * removed, another page of its own origin or of the parent's shown in it, or
 * the parent's page itself replaced.  What the input method sends after that
 * goes into no field.
 */
static void
test_gone(void)
{
	static const char *const actions[] = { "act:remove", "act:same", "act:cross", "act:away" };
	static const char *const waits[] = { "T message remove", "O ready", "O ready", "B ready" };
	uint64_t session;
	size_t from;
	size_t index;
	int found;
	int length;
	int heard;

	for (index = 0; index < sizeof(actions) / sizeof(actions[0]); index++) {
		load_acts();
		enter("gone-field", 150.0f, 80.0f, "xy");
		session = browser_view_text_session(view);
		length = (int)strlen(actions[index]);
		ime(actions[index], length, length);
		found = wait_log(waits[index]);
		truth("gone-action", found);
		pump(REST_MS);
		from = console_used;

		/* The old session's commit, and the composing that follows it. */
		commit_old(session, "漢");
		ime("", 0, 0);
		heard = count_lines(from, "", "漢");
		truth("gone-old-text", heard == 0);
		heard = count_lines(from, "", "compositionstart");
		truth("gone-no-composition", heard == 0);
	}
}

/* The window loses the focus while a text is composed in the frame: it stays once, and nothing is added when the focus comes back. */
static void
test_focus_window(void)
{
	size_t from;
	int found;
	int heard;

	load_acts();
	enter("window-field", 150.0f, 80.0f, "xy");
	ime("かん", 6, 6);
	from = console_used;
	(void)browser_view_focus(view, 0);
	pump(REST_MS);
	heard = count_lines(from, "F compositionend@p", "v=xyかん");
	truth("window-ended-once", heard == 1);

	/* The input method's tidy-up, then the focus back and a key. */
	ime("", 0, 0);
	(void)browser_view_focus(view, 1);
	pump(REST_MS);
	type("z");
	found = wait_context("xyかんz");
	truth("window-value", found);
}

/* A text is composed in a field and the person presses another: the parent's, another frame's of another origin, another of the frame's origin. */
static void
test_moved(void)
{
	static const float places[3][2] = { { 50.0f, 10.0f }, { 60.0f, 295.0f }, { 60.0f, 355.0f } };
	static const char *const values[] = { "A", "side", "two" };
	uint64_t session;
	size_t from;
	size_t index;
	int found;
	int heard;

	for (index = 0; index < 3; index++) {
		load_acts();
		enter("moved-field", 150.0f, 80.0f, "xy");
		session = browser_view_text_session(view);
		from = console_used;
		ime("かん", 6, 6);
		enter("moved-target", places[index][0], places[index][1], values[index]);
		heard = count_lines(from, "F compositionend@p", "v=xyかん");
		truth("moved-ended-once", heard == 1);

		/* The old session's commit goes nowhere, and the new field takes what is composed there. */
		from = console_used;
		commit_old(session, "漢");
		heard = count_lines(from, "", "漢");
		truth("moved-old-text", heard == 0);
		commit("字");
		found = count_lines(from, "", "字");
		truth("moved-new-text", found > 0);
		enter("moved-back", 150.0f, 80.0f, "xyかん");
	}
}

/*
 * A press is waiting for the answer of a page or a frame whose mousedown
 * takes long, and the input method sends text meanwhile.  What was composed
 * where the program was told ends there, once; the text sent meanwhile goes
 * into no field.
 */
static void
test_waiting(void)
{
	uint64_t session;
	size_t from;
	int pass;
	int found;
	int heard;

	/* The parent's field composes, the press goes into the frame's slow field; the second pass cancels, then commits. */
	for (pass = 0; pass < 2; pass++) {
		load_acts();
		enter("waiting-parent", 50.0f, 10.0f, "A");
		ime("かん", 6, 6);
		session = browser_view_text_session(view);
		from = console_used;
		click(150.0f, 235.0f);
		usleep(50000);
		if (pass != 0)
			(void)browser_view_compose(view, "", 0, 0);
		else
			(void)browser_view_compose(view, "かんじ", 9, 9);
		(void)browser_view_commit_text_in(view, session, "漢", 0U, 0U);
		pump(REST_MS);
		found = wait_context("S");
		truth("waiting-frame-field", found);
		heard = count_lines(from, "T compositionend@a", "v=Aかん");
		truth("waiting-parent-ended", heard == 1);
		heard = count_lines(from, "", "漢");
		truth("waiting-commit-dropped", heard == 0);
		heard = count_lines(from, "F ", "composition");
		truth("waiting-frame-nothing", heard == 0);
		heard = count_lines(from, "", "かんじ");
		truth("waiting-composing-dropped", heard == 0);
	}

	/* The frame's field composes, the press goes into the parent's slow field. */
	load_acts();
	enter("waiting-frame", 150.0f, 80.0f, "xy");
	ime("か", 3, 3);
	session = browser_view_text_session(view);
	from = console_used;
	click(160.0f, 10.0f);
	usleep(50000);
	(void)browser_view_compose(view, "かんじ", 9, 9);
	(void)browser_view_commit_text_in(view, session, "漢", 0U, 0U);
	pump(REST_MS);
	found = wait_context("M");
	truth("waiting-parent-field", found);
	heard = count_lines(from, "F compositionend@p", "v=xyか");
	truth("waiting-frame-ended", heard == 1);
	heard = count_lines(from, "", "漢");
	truth("waiting-frame-commit-dropped", heard == 0);
	heard = count_lines(from, "T ", "composition");
	truth("waiting-parent-nothing", heard == 0);
}

/* A press the frame refuses (preventDefault) keeps the parent's composing going when the input method sends nothing meanwhile. */
static void
test_declined(void)
{
	size_t from;
	int found;
	int heard;

	load_acts();
	enter("declined-parent", 50.0f, 10.0f, "A");
	ime("かん", 6, 6);
	from = console_used;
	click(270.0f, 80.0f);
	pump(REST_MS);
	ime("かんじ", 9, 9);
	commit("漢字");
	found = wait_context("A漢字");
	truth("declined-value", found);
	heard = count_lines(from, "T compositionstart", "");
	truth("declined-no-restart", heard == 0);
}

/*
 * Keys, a composition and a commit queued with nothing read in between keep
 * their order in the frame; after a commit the value around the caret is not
 * told until the frame answered it.
 */
static void
test_queued(void)
{
	const char *composed;
	const char *tabbed;
	const char *typed;
	uint64_t session;
	double end;
	int found;
	int stale;

	load_acts();
	enter("queued-field", 150.0f, 80.0f, "xy");
	session = browser_view_text_session(view);
	(void)browser_view_key(view, "a", "KeyA", "a", 1, 0, 0U);
	(void)browser_view_key(view, "a", "KeyA", NULL, 0, 0, 0U);
	(void)browser_view_compose(view, "か", 3, 3);
	(void)browser_view_commit_text_in(view, session, "蚊", 0U, 0U);
	(void)browser_view_key(view, "Tab", "Tab", NULL, 1, 0, 0U);
	(void)browser_view_key(view, "Tab", "Tab", NULL, 0, 0, 0U);
	(void)browser_view_key(view, "b", "KeyB", "b", 1, 0, 0U);
	(void)browser_view_key(view, "b", "KeyB", NULL, 0, 0, 0U);
	pump(REST_MS);
	found = wait_context("b");
	truth("queued-second-field", found);
	composed = strstr(console_log, "F compositionend@p \"蚊\" v=xya蚊");
	truth("queued-composed", composed != NULL);
	tabbed = strstr(console_log, "F keydown@p Tab");
	truth("queued-tab-after", composed != NULL && tabbed != NULL && composed < tabbed);
	typed = strstr(console_log, "F input@q \"b\" v=b");
	truth("queued-typed-after", tabbed != NULL && typed != NULL && tabbed < typed);

	/* The frame's answer takes long (a listener of the commit): no value is told until it came. */
	session = browser_view_text_session(view);
	(void)browser_view_commit_text_in(view, session, "W", 0U, 0U);
	stale = 0;
	end = now_ms() + 150.0;
	while (now_ms() < end) {
		browser_view_process(view);
		found = context_is("b");
		if (found)
			stale = 1;
		usleep(5000);
	}
	truth("queued-context-held", !stale);
	found = wait_context("bW");
	truth("queued-context-after", found);
}

/* The deletion around the caret and a selection replaced, in a text field. */
static void
test_editing(void)
{
	int found;

	load_acts();
	enter("editing-field", 150.0f, 80.0f, "xy");
	commit_around("z", 1U, 0U);
	found = wait_context("xz");
	truth("editing-before", found);
	press_key("ArrowLeft", "ArrowLeft", 0U);
	commit_around("", 0U, 1U);
	found = wait_context("x");
	truth("editing-after", found);
	commit("yz");
	found = wait_context("xyz");
	truth("editing-typed", found);
	press_key("ArrowLeft", "ArrowLeft", BROWSER_MOD_SHIFT);
	press_key("ArrowLeft", "ArrowLeft", BROWSER_MOD_SHIFT);
	commit("Q");
	found = wait_context("xQ");
	truth("editing-selection", found);
}

/* A textarea, an editing host and a number field take compositions and commits. */
static void
test_kinds(void)
{
	float caret[4];
	int target;
	int found;

	load_acts();
	enter("kinds-textarea", 150.0f, 140.0f, "ab");
	ime("か", 3, 3);
	commit("蚊");
	found = wait_context("ab蚊");
	truth("kinds-textarea-value", found);

	/* An editing host tells no value around the caret; its events carry what it holds. */
	click(150.0f, 185.0f);
	pump(REST_MS);
	target = browser_view_text_target(view, caret);
	truth("kinds-editing-target", target == 1);
	ime("か", 3, 3);
	commit("蚊");
	found = wait_log("F compositionend@c \"蚊\" v=ce蚊");
	truth("kinds-editing-value", found);
	commit_around("", 3U, 0U);
	found = wait_log("F input@c null v=ce\n");
	truth("kinds-editing-delete", found);

	click(150.0f, 210.0f);
	pump(REST_MS);
	found = wait_context("");
	truth("kinds-number-context", found);
	target = browser_view_text_target(view, caret);
	truth("kinds-number-target", target == 1);
	commit("12");
	found = wait_log("F input@n \"12\" v=12");
	truth("kinds-number-value", found);
}

/* A script that replaces the value starts a new session: the old one's text is dropped. */
static void
test_script_value(void)
{
	uint64_t session;
	size_t from;
	int found;
	int heard;

	load_acts();
	enter("script-field", 150.0f, 80.0f, "xy");
	session = browser_view_text_session(view);
	ime("Z", 1, 1);
	found = wait_context("reset");
	truth("script-value", found);
	from = console_used;
	commit_old(session, "漢");
	heard = count_lines(from, "F ", "漢");
	truth("script-old-text", heard == 0);
	commit("字");
	found = wait_context("reset字");
	truth("script-new-text", found);
}

/* A frame of another origin inside the frame's page takes the composing and tells its place. */
static void
test_nested(void)
{
	float caret[4];
	int target;
	int found;

	load("three.html", "L ready");
	enter("nested-field", 100.0f, 120.0f, "leaf");
	target = browser_view_text_target(view, caret);
	truth("nested-target", target == 1);
	truth("nested-caret-x", caret[0] > 77.4f && caret[0] < 79.4f);
	truth("nested-caret-y", caret[1] >= 109.0f && caret[1] <= 115.0f);
	ime("か", 3, 3);
	commit("蚊");
	found = wait_context("leaf蚊");
	truth("nested-value", found);
}

/* Checks the caret told for the field a press finds on a page: its left edge, top and height, in the view. */
static void
check_caret(
	const char *label,
	const char *page,
	float x,
	float y,
	const char *value,
	float left,
	float top,
	float height)
{
	float caret[4];
	unsigned before;
	int target;
	int found;

	before = failures;
	load(page, "F ready");
	click(x, y);
	pump(REST_MS);
	if (value != NULL) {
		found = wait_context(value);
		truth(label, found);
	}
	target = browser_view_text_target(view, caret);
	truth(label, target == 1);
	truth(label, caret[0] > left - 1.0f && caret[0] < left + 1.0f);
	truth(label, caret[1] >= top - 1.0f && caret[1] <= top + 5.0f * height / 20.0f);
	truth(label, caret[3] > height / 2.0f && caret[3] <= height * 1.1f);
	if (failures != before)
		printf("%s: caret %.2f %.2f %.2f %.2f\n", label, caret[0], caret[1], caret[2], caret[3]);
}

/* The caret's place in the view follows the parent's scroll, the frame's own scroll and the iframe's box. */
static void
test_carets(void)
{
	/* The field at (10, 10) of the frame, or (10, 40) scrolled by 30, holds "xy" (19.2px). */
	check_caret("caret-parent-scroll", "scrolled.html", 150.0f, 50.0f, "xy", 49.2f, 40.0f, 20.0f);
	check_caret("caret-frame-scroll", "down.html", 150.0f, 80.0f, "xy", 49.2f, 70.0f, 20.0f);
	check_caret("caret-frame-scroll-editing", "down.html", 150.0f, 120.0f, NULL, 49.2f, 110.0f, 20.0f);
	check_caret("caret-translated", "moved.html", 150.0f, 80.0f, "xy", 49.2f, 70.0f, 20.0f);
	check_caret("caret-scaled", "scaled.html", 150.0f, 120.0f, "xy", 109.6f, 115.0f, 10.0f);
	check_caret("caret-bordered", "bordered.html", 150.0f, 92.0f, "xy", 61.2f, 82.0f, 20.0f);
	check_caret("caret-wrapped", "wrapped.html", 180.0f, 100.0f, "xy", 79.2f, 90.0f, 20.0f);
}

/*
 * A release that waited while the focus moved reaches the document that heard
 * the key go down: the parent's page, whose keydown listener took long and
 * moved the focus into the frame, and a frame whose key the parent answered
 * by taking the focus back.  It reaches no document of another origin that the
 * frame's iframe was given meanwhile, whoever had the keys then.
 */
static void
test_release(void)
{
	size_t from;
	int found;
	int heard;
	int pass;

	/* The parent's field; the second pass holds the key, whose repeat waited too. */
	for (pass = 0; pass < 2; pass++) {
		load("slow.html", "T ready");
		found = wait_log("F ready");
		truth("release-frame", found);
		enter("release-parent", 50.0f, 10.0f, "A");
		from = console_used;
		(void)browser_view_key(view, "a", "KeyA", "a", 1, 0, 0U);
		if (pass != 0)
			(void)browser_view_key(view, "a", "KeyA", "a", 1, 1, 0U);
		(void)browser_view_key(view, "a", "KeyA", NULL, 0, 0, 0U);
		pump(REST_MS);
		heard = count_lines(from, "T keyup@", " a ");
		truth("release-parent-once", heard == 1);
		heard = count_lines(from, "F keyup@", "");
		truth("release-parent-not-frame", heard == 0);
	}

	/* The frame's field: the release is sent while the parent's page takes long before it takes the focus. */
	load_acts();
	enter("release-field", 150.0f, 80.0f, "xy");
	from = console_used;
	(void)browser_view_key(view, "K", "KeyK", NULL, 1, 0, 0U);
	pump(150.0);
	(void)browser_view_key(view, "K", "KeyK", NULL, 0, 0, 0U);
	pump(REST_MS * 2.0);
	heard = count_lines(from, "F keyup@", " K ");
	truth("release-frame-once", heard == 1);
	heard = count_lines(from, "T keyup@", "");
	truth("release-frame-not-parent", heard == 0);

	/*
	 * The frame's field again, but the iframe is given another origin's page
	 * while the parent has the keys, and the release is sent while the parent
	 * takes long before it moves the focus on to another frame.
	 */
	load("swap.html", "T ready");
	found = wait_log("F ready");
	truth("release-swap-frame", found);
	found = wait_log("G ready");
	truth("release-swap-side", found);
	enter("release-swap-field", 150.0f, 80.0f, "xy");
	from = console_used;
	(void)browser_view_key(view, "K", "KeyK", NULL, 1, 0, 0U);
	found = wait_log("T busy");
	truth("release-swap-busy", found);
	pump(100.0);
	(void)browser_view_key(view, "K", "KeyK", NULL, 0, 0, 0U);
	pump(REST_MS * 2.0);
	found = wait_log("T moved");
	truth("release-swap-moved", found);
	heard = count_lines(from, "N keyup@", "");
	truth("release-swap-not-new", heard == 0);
	heard = count_lines(from, "G keyup@", "");
	truth("release-swap-not-side", heard == 0);
}
