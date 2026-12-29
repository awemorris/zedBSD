/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of dragging the page's selected text out: a press inside the
 * selection and a move from it give the program the text and HTML a copy
 * gives, once (the drag_text callback); a press outside selects anew, a
 * release near the press empties the selection, a selection the page changed,
 * Shift and a finger give none; in a paragraph, an editing host, a shadow
 * tree, a frame and, in a view of its own threads, a frame of another agent;
 * and without the callback a press inside the selection begins a new one as
 * before.
 *
 * Run from the repository's root by tests/browser-selection-drag-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * (with the font web.ttf in it).  The page's face is the tree's JetBrains
 * Mono, 9.6px a character at 16px, on lines 20px high.  Prints one line per
 * check and a summary; the last line is PASS or FAIL.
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

/*
 * The page.  Each block's top is written out; the frames' pages select their
 * words when they load.  A keyup of "eval:..." tells what the script
 * evaluates to.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"p,div,iframe{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap}"
	"</style></head><body>"
	"<p id=a style=\"top:0\">alpha <b>beta</b> gamma</p>"
	"<p id=u style=\"top:40px\">one <span style=\"user-select:none\">two</span> three</p>"
	"<div id=c contenteditable style=\"top:80px\">edit words here</div>"
	"<div id=y style=\"top:120px\"></div>"
	"<iframe id=f style=\"top:160px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style>"
	"<p id=q>inside the frame</p><script>getSelection().selectAllChildren(q)</script>\"></iframe>"
	"<iframe id=g sandbox=\"allow-scripts\" style=\"top:220px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style>"
	"<p id=q>another agent here</p><script>getSelection().selectAllChildren(q)</script>\"></iframe>"
	"<script>var Y=y.attachShadow({mode:'open'});Y.innerHTML='<p style=\"margin:0\">deep words here</p>';"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The last value ("R ...") the page told, the last copy and the last drag. */
static char result_line[512];
static char clipboard_plain[512];
static char clipboard_html[2048];
static char drag_plain[512];
static char drag_html[2048];
static int drag_calls;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_call(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void drag_text(void *context, struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
static void keep(char *to, size_t size, const void *data, size_t length);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void down(struct browser_view *view, float x, float y, uint32_t modifiers);
static void move(struct browser_view *view, float x, float y, uint32_t modifiers);
static void up(struct browser_view *view, float x, float y, uint32_t modifiers);
static void drag(struct browser_view *view, float x, float y, float to_x, float to_y);
static void copy(struct browser_view *view);
static const char *value_of(struct browser_view *view, const char *script);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void check_calls(const char *what, int wanted);
static void select_all(struct browser_view *view, const char *script);
static int make(int threaded, int with_drag, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view, int threaded);
static void old_behaviour(struct browser_view *view);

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

	if (length >= 2 && text[0] == 'R' && text[1] == ' ')
		keep(result_line, sizeof(result_line), text + 2, length - 2);
}

/* Takes what is written to the clipboard and answers that it is done. */
static int
clipboard_call(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	size_t index;

	(void)context;

	if (request->operation != BROWSER_CLIPBOARD_WRITE)
		return ENOTSUP;
	clipboard_plain[0] = '\0';
	clipboard_html[0] = '\0';
	for (index = 0; index < request->item_count; index++) {
		if (strcmp(request->items[index].type, "text/plain") == 0)
			keep(clipboard_plain, sizeof(clipboard_plain), request->items[index].data, request->items[index].length);
		if (strcmp(request->items[index].type, "text/html") == 0)
			keep(clipboard_html, sizeof(clipboard_html), request->items[index].data, request->items[index].length);
	}
	(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
	return 0;
}

/* Keeps the forms of a drag of the selection. */
static void
drag_text(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_item *items,
	size_t count)
{
	size_t index;

	(void)context;
	(void)view;

	drag_calls++;
	drag_plain[0] = '\0';
	drag_html[0] = '\0';
	for (index = 0; index < count; index++) {
		if (strcmp(items[index].type, "text/plain") == 0)
			keep(drag_plain, sizeof(drag_plain), items[index].data, items[index].length);
		if (strcmp(items[index].type, "text/html") == 0)
			keep(drag_html, sizeof(drag_html), items[index].data, items[index].length);
	}
}

/* Copies bytes into a string, cut to its size. */
static void
keep(
	char *to,
	size_t size,
	const void *data,
	size_t length)
{
	if (length >= size)
		length = size - 1;
	memcpy(to, data, length);
	to[length] = '\0';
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

/* Presses the main button at a place. */
static void
down(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	(void)browser_view_pointer_move(view, x, y, modifiers);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, modifiers);
	turn(view);
}

/* Moves the pointer. */
static void
move(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	(void)browser_view_pointer_move(view, x, y, modifiers);
	turn(view);
}

/* Lets the main button go at a place. */
static void
up(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, modifiers);
	turn(view);
}

/* Drags from a place to another, then waits for the clicks in a row to end. */
static void
drag(
	struct browser_view *view,
	float x,
	float y,
	float to_x,
	float to_y)
{
	drag_calls = 0;
	drag_plain[0] = '\0';
	drag_html[0] = '\0';
	down(view, x, y, 0);
	move(view, to_x, to_y, 0);
	up(view, to_x, to_y, 0);
	wait_ms(view, 600);
}

/* Copies the selection with Ctrl+C. */
static void
copy(
	struct browser_view *view)
{
	clipboard_plain[0] = '\0';
	clipboard_html[0] = '\0';
	(void)browser_view_key(view, "c", "KeyC", "", 1, 0, BROWSER_MOD_CTRL);
	(void)browser_view_key(view, "c", "KeyC", "", 0, 0, BROWSER_MOD_CTRL);
	turn(view);
}

/* Asks the page for the value of an expression. */
static const char *
value_of(
	struct browser_view *view,
	const char *script)
{
	char name[1024];

	result_line[0] = '\0';
	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	turn(view);
	return result_line;
}

/* Counts one check. */
static void
check(
	int ok,
	const char *what,
	const char *got,
	const char *wanted)
{
	checks++;
	if (ok) {
		printf("ok: %s\n", what);
		return;
	}
	failures++;
	printf("FAIL: %s (got \"%s\", expected \"%s\")\n", what, got, wanted);
}

/* Checks how many drags were told. */
static void
check_calls(
	const char *what,
	int wanted)
{
	char got[32];
	char expected[32];

	snprintf(got, sizeof(got), "%d", drag_calls);
	snprintf(expected, sizeof(expected), "%d", wanted);
	check(drag_calls == wanted, what, got, expected);
}

/* Checks the value of an expression. */
static void
expect_value(
	struct browser_view *view,
	const char *what,
	const char *script,
	const char *wanted)
{
	const char *got;

	got = value_of(view, script);
	check(strcmp(got, wanted) == 0, what, got, wanted);
}

/* Selects by a script, with the focus where the selection is. */
static void
select_all(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, script);
	wait_ms(view, 600);
}

/* Makes a view of a page, with or without the drag callback. */
static int
make(
	int threaded,
	int with_drag,
	const char *path,
	void *stack_base,
	struct browser_view **out)
{
	static struct browser_callbacks callbacks[2];
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The callbacks, which the view keeps a copy of. */
	memset(&callbacks[with_drag], 0, sizeof(callbacks[with_drag]));
	callbacks[with_drag].console = console_line;
	callbacks[with_drag].clipboard = clipboard_call;
	if (with_drag)
		callbacks[with_drag].drag_text = drag_text;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks[with_drag];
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
	wait_ms(*out, 800);

	/* Succeeded: the page is shown. */
	return 0;
}

/* The cases of a view with the callback. */
static void
cases(
	struct browser_view *view,
	int threaded)
{
	char copied_plain[512];
	char copied_html[2048];

	/* The whole paragraph selected: a press inside and a move gives the text and HTML a copy gives. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	copy(view);
	memcpy(copied_plain, clipboard_plain, sizeof(copied_plain));
	memcpy(copied_html, clipboard_html, sizeof(copied_html));
	check(strcmp(copied_plain, "alpha beta gamma") == 0, "the copy gives the words", copied_plain, "alpha beta gamma");
	drag_calls = 0;
	drag_plain[0] = '\0';
	drag_html[0] = '\0';
	down(view, 30, 10, 0);
	move(view, 60, 10, 0);
	check_calls("a press inside the selection and a move tells a drag", 1);
	check(strcmp(drag_plain, copied_plain) == 0, "the drag's text is the copy's", drag_plain, copied_plain);
	check(strcmp(drag_html, copied_html) == 0 && drag_html[0] != '\0', "the drag's HTML is the copy's", drag_html, copied_html);
	move(view, 100, 10, 0);
	check_calls("a later move tells nothing", 1);
	expect_value(view, "the selection stays", "getSelection().toString()", "alpha beta gamma");
	up(view, 100, 10, 0);
	expect_value(view, "the release leaves it", "getSelection().toString()", "alpha beta gamma");
	wait_ms(view, 600);

	/* A press outside the selection selects anew. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.firstChild,5)");
	drag(view, 100, 10, 140, 10);
	check_calls("a press outside the selection tells nothing", 0);
	expect_value(view, "it selects from the press", "String(getSelection().toString()!=='alpha')", "true");

	/* A release near the press empties the selection. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	drag(view, 30, 10, 33, 11);
	check_calls("a release near the press tells nothing", 0);
	expect_value(view, "it empties the selection", "getSelection().toString()", "");

	/* A selection the page changed after the press is not dragged. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	drag_calls = 0;
	down(view, 30, 10, 0);
	(void)value_of(view, "getSelection().selectAllChildren(a.parentNode.querySelector('#u'))");
	move(view, 60, 10, 0);
	up(view, 60, 10, 0);
	check_calls("a selection the page changed tells nothing", 0);
	wait_ms(view, 600);

	/* Emptied after the press. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	drag_calls = 0;
	down(view, 30, 10, 0);
	(void)value_of(view, "getSelection().removeAllRanges()");
	move(view, 60, 10, 0);
	up(view, 60, 10, 0);
	check_calls("a selection the page emptied tells nothing", 0);
	wait_ms(view, 600);

	/* Shift with a press extends the selection instead. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	drag_calls = 0;
	down(view, 30, 10, BROWSER_MOD_SHIFT);
	move(view, 60, 10, BROWSER_MOD_SHIFT);
	up(view, 60, 10, BROWSER_MOD_SHIFT);
	check_calls("Shift with a press tells nothing", 0);
	wait_ms(view, 600);

	/* A finger does not drag the text. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	drag_calls = 0;
	(void)browser_view_touch(view, BROWSER_TOUCH_DOWN, 1, 30, 10, 0);
	turn(view);
	(void)browser_view_touch(view, BROWSER_TOUCH_MOVE, 1, 60, 10, 0);
	turn(view);
	(void)browser_view_touch(view, BROWSER_TOUCH_UP, 1, 60, 10, 0);
	turn(view);
	check_calls("a finger tells nothing", 0);
	wait_ms(view, 600);

	/* Text kept from being selected is left out, as in a copy. */
	select_all(view, "getSelection().selectAllChildren(u)");
	copy(view);
	memcpy(copied_plain, clipboard_plain, sizeof(copied_plain));
	drag(view, 10, 50, 50, 50);
	check_calls("a selection with unselectable text drags", 1);
	check(strcmp(drag_plain, copied_plain) == 0, "without the unselectable text", drag_plain, copied_plain);

	/* An editing host. */
	select_all(view, "c.focus();getSelection().setBaseAndExtent(c.firstChild,0,c.firstChild,10)");
	drag(view, 30, 90, 60, 90);
	check_calls("an editing host's selection drags", 1);
	check(strcmp(drag_plain, "edit words") == 0, "its words", drag_plain, "edit words");
	expect_value(view, "the host keeps them", "c.textContent", "edit words here");

	/* A shadow tree. */
	select_all(view, "getSelection().setBaseAndExtent(Y.firstChild.firstChild,0,Y.firstChild.firstChild,10)");
	drag(view, 30, 130, 60, 130);
	check_calls("a shadow tree's selection drags", 1);
	check(strcmp(drag_plain, "deep words") == 0, "its words", drag_plain, "deep words");

	/* A frame of the page's own agent. */
	drag(view, 30, 170, 60, 170);
	check_calls("a frame's selection drags", 1);
	check(strcmp(drag_plain, "inside the frame") == 0, "its words", drag_plain, "inside the frame");

	/* A frame of another agent, which only a view of its own threads has. */
	if (threaded) {
		drag(view, 30, 230, 60, 230);
		check_calls("a frame of another agent's selection drags", 1);
		check(strcmp(drag_plain, "another agent here") == 0, "its words", drag_plain, "another agent here");
	}
}

/* A view without the callback begins a new selection from a press inside the selection. */
static void
old_behaviour(
	struct browser_view *view)
{
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,0,a.lastChild,6)");
	drag(view, 30, 10, 90, 10);
	check_calls("without the callback nothing is told", 0);
	expect_value(view, "and a new selection begins", "String(getSelection().toString()!=='alpha beta gamma'&&getSelection().toString()!=='')", "true");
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
	if (argc < 2) {
		fprintf(stderr, "usage: %s BUILD_DIR\n", argv[0]);
		return 2;
	}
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
		cases(view, threaded);
		browser_view_destroy(view);
		error = make(threaded, 0, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view without the callback %d)\n", error);
			return 1;
		}
		old_behaviour(view);
		browser_view_destroy(view);
	}

	/* The summary. */
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
