/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of dropping the page's selected text into the same page: the
 * program takes the drag (drag_text) and, as a compositor would, moves it
 * over the view, drops it and ends it.  A drop into a textarea or an input
 * takes the text at the point and tells insertFromDrop; a selection of an
 * editing host is moved (deleteByDrag then insertFromDrop), or copied when
 * the deletion is canceled or Ctrl is held; an editing host keeps the bold of
 * what comes; nothing takes a drop inside the selection, on plain text, in a
 * read-only or disabled field, from another program or after the drag ended;
 * and a frame of the same agent takes it, and gives it from another one.
 *
 * Run from the repository's root by tests/browser-page-drop-host-test.sh,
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
 * The page.  Each block's top is written out.  A keyup of "eval:..." tells
 * what the script evaluates to (the frame's keyups ask the page).  L lists
 * the edits the page heard, and keep=1 keeps a move's text where it was.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"p,div,iframe,input,textarea{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden;resize:none}"
	"</style></head><body>"
	"<p id=a style=\"top:0\">alpha beta gamma</p>"
	"<textarea id=t style=\"top:40px;height:40px\">abcd</textarea>"
	"<input id=i style=\"top:100px\" value=\"xy\">"
	"<input id=r readonly style=\"top:140px\" value=\"ro\">"
	"<input id=d disabled style=\"top:180px\" value=\"di\">"
	"<div id=c contenteditable style=\"top:220px\">onetwothree</div>"
	"<div id=k contenteditable style=\"top:260px\">aaa bbb ccc</div>"
	"<div id=b contenteditable style=\"top:300px\">x</div>"
	"<p id=bp style=\"top:340px\">pre <b>bold</b> post</p>"
	"<p id=n style=\"top:380px;height:40px;white-space:pre\">li\nne</p>"
	"<iframe id=f style=\"top:440px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}"
	"textarea{position:absolute;left:0;top:0;width:300px;height:30px;border:0;font:16px/20px monospace}</style>"
	"<textarea id=it></textarea>"
	"<script>addEventListener('keyup',function(e){if(e.key.indexOf('eval:')===0)console.log('R '+parent.eval(e.key.substring(5)))},true)</script>\"></iframe>"
	"<iframe id=g sandbox=\"allow-scripts\" style=\"top:500px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style>"
	"<p id=q>another agent here</p><script>getSelection().selectAllChildren(q)</script>\"></iframe>"
	"<script>var L=[],keep=0;"
	"function heard(e){L.push(e.type+':'+e.inputType+':'+e.target.id)}"
	"addEventListener('beforeinput',function(e){heard(e);if(keep&&e.inputType==='deleteByDrag')e.preventDefault()},true);"
	"addEventListener('input',heard,true);"
	"function spaced(s){return s.split('\\u00a0').join(' ')}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The last value ("R ...") the page told, the drags and the last answer about one. */
static char result_line[512];
static int drag_calls;
static unsigned last_answer;
static int answers;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void drag_text(void *context, struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
static void drag_answer(void *context, struct browser_view *view, unsigned action);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void expect_answer(const char *what, unsigned wanted);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void select_all(struct browser_view *view, const char *script);
static int take(struct browser_view *view, float x, float y);
static void over(struct browser_view *view, float x, float y, uint32_t modifiers, unsigned flags);
static void drop(struct browser_view *view, float x, float y, uint32_t modifiers);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view, int threaded);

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
}

/* Counts a drag of the selection; the case moves it over the view itself. */
static void
drag_text(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_item *items,
	size_t count)
{
	(void)context;
	(void)view;
	(void)items;
	(void)count;

	drag_calls++;
}

/* Keeps the answer about the drag. */
static void
drag_answer(
	void *context,
	struct browser_view *view,
	unsigned action)
{
	(void)context;
	(void)view;

	last_answer = action;
	answers++;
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

/* Checks the last answer about the drag. */
static void
expect_answer(
	const char *what,
	unsigned wanted)
{
	char got[32];
	char expected[32];

	snprintf(got, sizeof(got), "%u", last_answer);
	snprintf(expected, sizeof(expected), "%u", wanted);
	check(last_answer == wanted, what, got, expected);
}

/* Selects by a script, and forgets the edits heard. */
static void
select_all(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, script);
	(void)value_of(view, "L.length=0");
	wait_ms(view, 600);
}

/* Presses inside the selection and moves from it: the program takes the drag (1 when it did). */
static int
take(
	struct browser_view *view,
	float x,
	float y)
{
	drag_calls = 0;
	(void)browser_view_pointer_move(view, x, y, 0);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	turn(view);
	(void)browser_view_pointer_move(view, x + 12, y, 0);
	turn(view);
	return drag_calls == 1;
}

/* Moves the drag over the view and waits for the answer. */
static void
over(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	/* A leave first, so that the same answer as before is told again. */
	(void)browser_view_drag_leave(view);
	last_answer = 99;
	(void)browser_view_drag_over(view, x, y, modifiers, flags);
	turn(view);
}

/* Drops the drag at a place and ends it, then waits for the page. */
static void
drop(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	(void)browser_view_drag_drop(view, x, y, modifiers, BROWSER_DRAG_OWN);
	(void)browser_view_drag_end(view, BROWSER_DRAG_COPY);
	wait_ms(view, 600);
}

/* Makes a view of the page. */
static int
make(
	int threaded,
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
	callbacks.drag_text = drag_text;
	callbacks.drag_answer = drag_answer;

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
	wait_ms(*out, 800);

	/* Succeeded: the page is shown. */
	return 0;
}

/* The cases. */
static void
cases(
	struct browser_view *view,
	int threaded)
{
	int taken;

	/* "beta" of the paragraph into the textarea between "ab" and "cd". */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	taken = take(view, 65, 10);
	check(taken, "the program takes the paragraph's selection", "0", "1");
	over(view, 20, 50, 0, BROWSER_DRAG_OWN);
	expect_answer("over a textarea a drop copies", BROWSER_DRAG_COPY);
	drop(view, 20, 50, 0);
	expect_value(view, "the textarea has the text at the point", "t.value", "abbetacd");
	expect_value(view, "which is selected", "t.value.substring(t.selectionStart,t.selectionEnd)", "beta");
	expect_value(view, "and focused", "document.activeElement.id", "t");
	expect_value(view, "beforeinput and input tell insertFromDrop", "L.join()",
	    "beforeinput:insertFromDrop:t,input:insertFromDrop:t");
	expect_value(view, "the paragraph keeps its words", "a.textContent", "alpha beta gamma");

	/* Line breaks into an input become spaces. */
	select_all(view, "getSelection().selectAllChildren(n)");
	taken = take(view, 5, 390);
	check(taken, "the lines are taken", "0", "1");
	over(view, 0, 110, 0, BROWSER_DRAG_OWN);
	drop(view, 0, 110, 0);
	expect_value(view, "an input gets a space for the line break", "i.value", "li nexy");

	/* A read-only and a disabled field take nothing. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	taken = take(view, 65, 10);
	over(view, 10, 150, 0, BROWSER_DRAG_OWN);
	expect_answer("a read-only input takes nothing", BROWSER_DRAG_NONE);
	over(view, 10, 190, 0, BROWSER_DRAG_OWN);
	expect_answer("a disabled input takes nothing", BROWSER_DRAG_NONE);
	over(view, 100, 10, 0, BROWSER_DRAG_OWN);
	expect_answer("plain text takes nothing", BROWSER_DRAG_NONE);
	over(view, 20, 50, 0, 0);
	expect_answer("another program's drag is not taken yet", BROWSER_DRAG_NONE);
	drop(view, 10, 150, 0);
	expect_value(view, "the read-only input stays", "r.value+d.value", "rodi");
	over(view, 20, 50, 0, BROWSER_DRAG_OWN);
	expect_answer("after the end nothing is dragged", BROWSER_DRAG_NONE);

	/* A leave and an end change nothing. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	taken = take(view, 65, 10);
	over(view, 20, 50, 0, BROWSER_DRAG_OWN);
	(void)browser_view_drag_leave(view);
	(void)browser_view_drag_end(view, BROWSER_DRAG_NONE);
	wait_ms(view, 600);
	expect_value(view, "a drag that left and ended changes nothing", "t.value+L.length", "abbetacd0");

	/* A move inside an editing host: "two" from the middle to the end. */
	select_all(view, "c.focus();getSelection().setBaseAndExtent(c.firstChild,3,c.firstChild,6)");
	taken = take(view, 33, 230);
	check(taken, "the host's selection is taken", "0", "1");
	over(view, 42, 230, 0, BROWSER_DRAG_OWN);
	expect_answer("inside the selection nothing takes it", BROWSER_DRAG_NONE);
	over(view, 200, 230, BROWSER_MOD_CTRL, BROWSER_DRAG_OWN);
	expect_answer("Ctrl copies", BROWSER_DRAG_COPY);
	over(view, 200, 230, 0, BROWSER_DRAG_OWN);
	expect_answer("the host's selection moves", BROWSER_DRAG_MOVE);
	drop(view, 200, 230, 0);
	expect_value(view, "the word moved to the end", "spaced(c.textContent)", "onethreetwo");
	expect_value(view, "deleteByDrag then insertFromDrop", "L.join()",
	    "beforeinput:deleteByDrag:c,input:deleteByDrag:c,beforeinput:insertFromDrop:c,input:insertFromDrop:c");
	expect_value(view, "what went in is selected", "getSelection().toString()", "two");

	/* A canceled deleteByDrag copies. */
	select_all(view, "keep=1;k.focus();getSelection().setBaseAndExtent(k.firstChild,4,k.firstChild,7)");
	taken = take(view, 42, 270);
	over(view, 300, 270, 0, BROWSER_DRAG_OWN);
	drop(view, 300, 270, 0);
	expect_value(view, "a canceled deletion keeps the text", "spaced(k.textContent)", "aaa bbb cccbbb");
	expect_value(view, "beforeinput of the move, then the drop", "L.join()",
	    "beforeinput:deleteByDrag:k,beforeinput:insertFromDrop:k,input:insertFromDrop:k");
	(void)value_of(view, "keep=0");

	/* The bold of what comes stays bold in a host. */
	select_all(view, "getSelection().setBaseAndExtent(bp.firstChild,0,bp.lastChild,5)");
	taken = take(view, 40, 350);
	over(view, 100, 310, 0, BROWSER_DRAG_OWN);
	drop(view, 100, 310, 0);
	expect_value(view, "the host keeps the bold", "String(b.querySelector('b,strong')!==null&&b.querySelector('b,strong').textContent==='bold')", "true");
	expect_value(view, "after its own text", "spaced(b.textContent)", "xpre bold post");

	/* A frame of the same agent takes it. */
	select_all(view, "getSelection().setBaseAndExtent(a.firstChild,11,a.firstChild,16)");
	taken = take(view, 110, 10);
	over(view, 10, 450, 0, BROWSER_DRAG_OWN);
	expect_answer("a frame's textarea takes it", BROWSER_DRAG_COPY);
	drop(view, 10, 450, 0);
	expect_value(view, "the frame's textarea has it", "f.contentDocument.getElementById('it').value", "gamma");

	/* A frame of another agent gives its selection, which a textarea of the page takes. */
	if (threaded) {
		(void)value_of(view, "t.focus();t.value=''");
		wait_ms(view, 600);
		taken = take(view, 30, 510);
		check(taken, "a frame of another agent's selection is taken", "0", "1");
		over(view, 5, 50, 0, BROWSER_DRAG_OWN);
		expect_answer("a textarea takes it", BROWSER_DRAG_COPY);
		drop(view, 5, 50, 0);
		expect_value(view, "and has it", "t.value", "another agent here");
	}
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
		error = make(threaded, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases(view, threaded);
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
