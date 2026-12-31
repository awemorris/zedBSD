/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the keys that ask for the search in a page: Control+F,
 * Control+G, F3 and those with Shift tell the program (the find_ask callback)
 * when the page did not take the key, with the focus on the body, in a text
 * field, an editing host, a frame and, in a view of its own threads, a frame of
 * another origin; other keys, keys the page cancels, keys an open select picker
 * takes and the release of a key tell nothing; a program without the callback
 * hears nothing.
 *
 * Run from the repository's root by tests/browser-find-keys-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * (with the font web.ttf in it) and, served over HTTP, the address of the page
 * that holds the frame of another origin.  Prints one line per check and a
 * summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The modifiers a case holds. */
#define CTRL		BROWSER_MOD_CTRL
#define SHIFT		BROWSER_MOD_SHIFT
#define ALT		BROWSER_MOD_ALT
#define META		BROWSER_MOD_META

/*
 * The page: a paragraph, a text field, an editing host, a select and a frame
 * of the same origin.  A keydown is canceled while cancel is set (the frame's
 * while the page's frameCancel is), and a keyup of "eval:..." tells what the
 * script evaluates to.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0;border:0}body,input,select{font:16px/20px W}"
	"p,div,input,select,iframe{display:block;position:absolute;left:0;width:400px;height:20px}"
	"</style></head><body>"
	"<p id=p style=\"top:0\">alpha beta gamma</p>"
	"<input id=i style=\"top:40px\" value=\"one two three\">"
	"<div id=c contenteditable style=\"top:80px\">red green blue</div>"
	"<select id=s style=\"top:120px\"><option>first</option><option>second</option></select>"
	"<iframe id=f style=\"top:200px;height:60px\" srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style>"
	"<p>inner words here</p><script>addEventListener('keydown',function(e){if(parent.frameCancel)e.preventDefault()})</script>\"></iframe>"
	"<script>var cancel=false,frameCancel=false;"
	"addEventListener('keydown',function(e){if(cancel)e.preventDefault()});"
	"addEventListener('keyup',function(kev){if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The last value ("R ...") the page told. */
static char result_line[512];

/* Whether the frame of another origin said that it is loaded. */
static int frame_ready;

/* What the find_ask callback was told last, and how many times since a case began. */
static int ask_calls;
static int ask_step;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void find_ask(void *context, struct browser_view *view, int step);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void check(int ok, const char *what);
static void press(struct browser_view *view, const char *key, uint32_t modifiers);
static void expect(struct browser_view *view, const char *what, const char *key, uint32_t modifiers, int calls, int step);
static void click(struct browser_view *view, float x, float y);
static const char *value_of(struct browser_view *view, const char *script);
static void set(struct browser_view *view, const char *script);
static int make(int threaded, int asked, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view);
static void remote_cases(struct browser_view *view);

/* Keeps what the page writes to its console. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)view;
	(void)level;

	if (length >= 2 && text[0] == 'R' && text[1] == ' ') {
		length -= 2;
		if (length >= sizeof(result_line))
			length = sizeof(result_line) - 1;
		memcpy(result_line, text + 2, length);
		result_line[length] = '\0';
	}
	if (length == 7 && memcmp(text, "F READY", 7) == 0)
		frame_ready = 1;
}

/* Keeps what the program is asked. */
static void
find_ask(
	void *context,
	struct browser_view *view,
	int step)
{
	(void)context;
	(void)view;

	ask_calls++;
	ask_step = step;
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

/* Presses and releases a key, forgetting what was asked before. */
static void
press(
	struct browser_view *view,
	const char *key,
	uint32_t modifiers)
{
	ask_calls = 0;
	ask_step = 100;
	(void)browser_view_key(view, key, "", "", 1, 0, modifiers);
	turn(view);
	(void)browser_view_key(view, key, "", "", 0, 0, modifiers);
	turn(view);
}

/* Presses a key and checks how often the program was asked and with which step. */
static void
expect(
	struct browser_view *view,
	const char *what,
	const char *key,
	uint32_t modifiers,
	int calls,
	int step)
{
	char name[256];

	press(view, key, modifiers);
	snprintf(name, sizeof(name), "%s (asked %d times, step %d; expected %d, step %d)", what, ask_calls, ask_step, calls, step);
	check(ask_calls == calls && (calls == 0 || ask_step == step), name);
}

/* A click of the primary button. */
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
	turn(view);
}

/* Asks the page for the value of an expression. */
static const char *
value_of(
	struct browser_view *view,
	const char *script)
{
	char name[1024];
	int round;

	result_line[0] = '\0';
	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	for (round = 0; round < 200 && result_line[0] == '\0'; round++) {
		browser_view_process(view);
		usleep(2000);
	}
	return result_line;
}

/* Runs a statement in the page. */
static void
set(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, script);
}

/* Makes a view of a page; asked says whether the program has the callback. */
static int
make(
	int threaded,
	int asked,
	const char *path,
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
	if (asked)
		callbacks.find_ask = find_ask;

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
	error = browser_view_load(*out, path);
	if (error != 0)
		return error;
	wait_ms(*out, 1000);

	/* Succeeded: the page is shown. */
	return 0;
}

/* The keys on the page, in its fields, with a picker open and in a frame of its own origin. */
static void
cases(
	struct browser_view *view)
{
	/* The keys that ask. */
	expect(view, "Control+F", "f", CTRL, 1, 0);
	expect(view, "Control+F with Caps Lock", "F", CTRL, 1, 0);
	expect(view, "Control+G", "g", CTRL, 1, 1);
	expect(view, "F3", "F3", 0, 1, 1);
	expect(view, "Control+Shift+G", "G", CTRL | SHIFT, 1, -1);
	expect(view, "Shift+F3", "F3", SHIFT, 1, -1);

	/* The keys that do not. */
	expect(view, "Control+Alt+F", "f", CTRL | ALT, 0, 0);
	expect(view, "Control+Meta+F", "f", CTRL | META, 0, 0);
	expect(view, "Control+Shift+F", "F", CTRL | SHIFT, 0, 0);
	expect(view, "Control+F3", "F3", CTRL, 0, 0);
	expect(view, "Alt+F3", "F3", ALT, 0, 0);
	expect(view, "F alone", "f", 0, 0, 0);
	expect(view, "Control+E", "e", CTRL, 0, 0);

	/* The release alone asks nothing. */
	ask_calls = 0;
	(void)browser_view_key(view, "f", "", "", 0, 0, CTRL);
	turn(view);
	check(ask_calls == 0, "the release of Control+F asks nothing");

	/* A page that cancels the key. */
	set(view, "cancel=true;1");
	expect(view, "canceled Control+F", "f", CTRL, 0, 0);
	expect(view, "canceled F3", "F3", 0, 0, 0);
	set(view, "cancel=false;1");

	/* In a text field and an editing host. */
	set(view, "i.focus();1");
	expect(view, "in a text field", "f", CTRL, 1, 0);
	set(view, "c.focus();1");
	expect(view, "in an editing host", "g", CTRL, 1, 1);
	set(view, "c.blur();1");

	/* An open select picker takes every key. */
	click(view, 10, 130);
	expect(view, "with a select picker open", "f", CTRL, 0, 0);
	press(view, "Escape", 0);
	expect(view, "with the picker closed again", "f", CTRL, 1, 0);

	/* A frame of the same origin. */
	click(view, 10, 210);
	expect(view, "in a frame", "f", CTRL, 1, 0);
	click(view, 10, 10);
	set(view, "frameCancel=true;1");
	click(view, 10, 210);
	expect(view, "canceled in a frame", "f", CTRL, 0, 0);
	click(view, 10, 10);
	set(view, "frameCancel=false;1");
}

/* The keys in a frame of another origin, whose agent is its own. */
static void
remote_cases(
	struct browser_view *view)
{
	check(frame_ready, "the frame of another origin is loaded");
	click(view, 10, 350);
	expect(view, "in a frame of another origin", "f", CTRL, 1, 0);
	expect(view, "F3 in a frame of another origin", "F3", 0, 1, 1);
	expect(view, "Shift+F3 in a frame of another origin", "F3", SHIFT, 1, -1);
	expect(view, "canceled in a frame of another origin", "g", CTRL, 0, 0);
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	char path[1024];
	FILE *page;
	int error;
	int threaded;

	/* The page. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s BUILD_DIR REMOTE_URL\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	snprintf(path, sizeof(path), "%s/page.html", argv[1]);
	page = fopen(path, "w");
	if (page == NULL || fwrite(page_text, 1, sizeof(page_text) - 1, page) != sizeof(page_text) - 1 || fclose(page) != 0) {
		printf("FAIL (the page)\n");
		return 1;
	}
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, 1, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases(view);
		browser_view_destroy(view);

		/* A program without the callback. */
		error = make(threaded, 0, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		expect(view, "without the callback", "f", CTRL, 0, 0);
		browser_view_destroy(view);
	}

	/* A frame of another origin, which only a view of its own threads gives an agent of its own. */
	printf("-- a frame of another origin\n");
	error = make(1, 1, argv[2], __builtin_frame_address(0), &view);
	if (error != 0) {
		printf("FAIL (view of the remote page %d)\n", error);
		return 1;
	}
	remote_cases(view);
	browser_view_destroy(view);

	/* The summary. */
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
