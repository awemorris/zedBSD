/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the press that asks for a menu: a press of the secondary
 * button and a tap with it move the focus and the selection (a press inside
 * the selection keeps it, a finger takes the word there), and the program is
 * told the place and what can be done with the text (the context_menu
 * callback) unless the page canceled contextmenu; in a paragraph, a text
 * field, a read-only and a password field, an editing host, a button, a link,
 * a frame and, in a view of its own threads, a sandboxed frame and a frame of
 * another origin (which runs in an agent of its own).  The absolute URL of
 * the link a press landed on is told with it (none away from a link and in a
 * frame).
 *
 * Run from the repository's root by tests/browser-context-menu-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * (with the font web.ttf in it) and, served over HTTP, the address of the page
 * that holds the frame of another origin.  The page's face is the tree's JetBrains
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

/* The edits a case expects, by their first letters. */
#define C		BROWSER_EDIT_COPY
#define X		BROWSER_EDIT_CUT
#define V		BROWSER_EDIT_PASTE
#define A		BROWSER_EDIT_SELECT_ALL

/*
 * The page.  Each block's top is written out; the sandboxed frame selects its
 * words when it loads.  A keyup of "eval:..." tells what the
 * script evaluates to, and reset() puts the page back as a case begins it.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0;border:0}body,input,button{font:16px/20px W}"
	"p,div,input,button,a,iframe{display:block;position:absolute;left:0;width:400px;height:20px;white-space:nowrap}"
	"</style></head><body>"
	"<p id=p style=\"top:0\">alpha beta gamma</p>"
	"<input id=i style=\"top:40px\" value=\"one two three\">"
	"<div id=c contenteditable style=\"top:80px\">red green blue</div>"
	"<input id=ro readonly style=\"top:120px\" value=\"read only\">"
	"<input id=pw type=password style=\"top:160px\" value=\"secret\">"
	"<button id=b style=\"top:200px\">go</button>"
	"<a id=a href=\"#x\" style=\"top:240px\">link</a>"
	"<a id=a2 href=\"sub/next.html?q=1\" style=\"top:400px\"><b>bold link</b></a>"
	"<a id=a3 href=\"javascript:void(0)\" style=\"top:440px\">script link</a>"
	"<iframe id=f style=\"top:280px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style>"
	"<p id=q>inner words here</p><a href='#y'>frame link</a>\"></iframe>"
	"<iframe id=g sandbox=\"allow-scripts\" style=\"top:340px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style>"
	"<p id=q>inner words here</p><script>getSelection().selectAllChildren(q)</script>\"></iframe>"
	"<script>var cancelDown=false,cancelMenu=false,dropLink=false,starts=0;"
	"document.addEventListener('mousedown',function(e){if(cancelDown)e.preventDefault()});"
	"document.addEventListener('contextmenu',function(e){if(cancelMenu)e.preventDefault();if(dropLink)a.removeAttribute('href')});"
	"document.addEventListener('selectstart',function(){starts++});"
	"function reset(){if(document.activeElement)document.activeElement.blur();getSelection().removeAllRanges();"
	"i.setSelectionRange(0,0);ro.setSelectionRange(0,0);pw.setSelectionRange(0,0);"
	"cancelDown=false;cancelMenu=false;dropLink=false;starts=0;a.setAttribute('href','#x')}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The last value ("R ...") the page told and the last copy. */
static char result_line[512];
static char clipboard_plain[512];

/* Whether the frame of another origin said that it is loaded. */
static int frame_ready;

/* What the context_menu callback was told last, and how many times since a case began. */
static int menu_calls;
static float menu_x;
static float menu_y;
static unsigned menu_edits;
static char menu_link[512];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_call(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void context_menu(void *context, struct browser_view *view, float x, float y, unsigned edits, const char *link);
static void keep(char *to, size_t size, const void *data, size_t length);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void start(struct browser_view *view, const char *script);
static void right(struct browser_view *view, float x, float y);
static void middle(struct browser_view *view, float x, float y);
static void finger(struct browser_view *view, float x, float y);
static void expect_copy(struct browser_view *view, const char *what, const char *wanted);
static const char *value_of(struct browser_view *view, const char *script);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void expect_menu(const char *what, int calls, float x, float y, unsigned edits);
static void expect_link(const char *what, const char *start_of, const char *end_of);
static void check(int ok, const char *what, const char *got, const char *wanted);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view, int threaded);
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

	if (length >= 2 && text[0] == 'R' && text[1] == ' ')
		keep(result_line, sizeof(result_line), text + 2, length - 2);
	if (length == 7 && memcmp(text, "F READY", 7) == 0)
		frame_ready = 1;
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
	for (index = 0; index < request->item_count; index++) {
		if (strcmp(request->items[index].type, "text/plain") == 0)
			keep(clipboard_plain, sizeof(clipboard_plain), request->items[index].data, request->items[index].length);
	}
	(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
	return 0;
}

/* Keeps what the program is told of a press that asks for a menu. */
static void
context_menu(
	void *context,
	struct browser_view *view,
	float x,
	float y,
	unsigned edits,
	const char *link)
{
	(void)context;
	(void)view;

	menu_calls++;
	menu_x = x;
	menu_y = y;
	menu_edits = edits;
	snprintf(menu_link, sizeof(menu_link), "%s", link != NULL ? link : "(none)");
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

/* Puts the page back as a case begins it, runs the case's own script and forgets the calls of before. */
static void
start(
	struct browser_view *view,
	const char *script)
{
	wait_ms(view, 400);
	(void)value_of(view, "reset()");
	if (script != NULL)
		(void)value_of(view, script);
	menu_calls = 0;
	menu_x = 0.0f;
	menu_y = 0.0f;
	menu_edits = 0U;
	menu_link[0] = '\0';
}

/* Presses the secondary button at a place and lets it go there. */
static void
right(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_SECONDARY, 1, 0);
	turn(view);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_SECONDARY, 0, 0);
	turn(view);
}

/* Presses the middle button at a place and lets it go there. */
static void
middle(
	struct browser_view *view,
	float x,
	float y)
{
	/* The pointer goes there, and the button goes down. */
	(void)browser_view_pointer_move(view, x, y, 0);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_MIDDLE, 1, 0);
	turn(view);

	/* It comes up at the same place. */
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_MIDDLE, 0, 0);
	turn(view);
}

/* A finger's long press: the program tells it as a tap of the secondary button. */
static void
finger(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_touch_tap(view, 1, x, y, BROWSER_BUTTON_SECONDARY, 0);
	turn(view);
}

/* Copies with Control+C and checks the text written. */
static void
expect_copy(
	struct browser_view *view,
	const char *what,
	const char *wanted)
{
	clipboard_plain[0] = '\0';
	(void)browser_view_key(view, "c", "KeyC", "", 1, 0, BROWSER_MOD_CTRL);
	(void)browser_view_key(view, "c", "KeyC", "", 0, 0, BROWSER_MOD_CTRL);
	wait_ms(view, 400);
	check(strcmp(clipboard_plain, wanted) == 0, what, clipboard_plain, wanted);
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

/* Checks how often the program was told, where and of which edits (no place or edits when it was not told). */
static void
expect_menu(
	const char *what,
	int calls,
	float x,
	float y,
	unsigned edits)
{
	char got[128];
	char wanted[128];
	char name[256];

	if (calls == 0) {
		snprintf(got, sizeof(got), "%d calls", menu_calls);
		snprintf(wanted, sizeof(wanted), "0 calls");
	} else {
		snprintf(got, sizeof(got), "%d calls at %g,%g edits %u", menu_calls, menu_x, menu_y, menu_edits);
		snprintf(wanted, sizeof(wanted), "%d calls at %g,%g edits %u", calls, x, y, edits);
	}
	snprintf(name, sizeof(name), "%s: the program is told (%s)", what, wanted);
	check(strcmp(got, wanted) == 0, name, got, wanted);
}

/* Checks the link the program was told: how it starts and how it ends. */
static void
expect_link(
	const char *what,
	const char *start_of,
	const char *end_of)
{
	char name[640];
	char wanted[256];
	size_t length;
	size_t tail;
	int ok;

	length = strlen(menu_link);
	tail = strlen(end_of);
	ok = strncmp(menu_link, start_of, strlen(start_of)) == 0 && length >= tail && strcmp(menu_link + length - tail, end_of) == 0;
	snprintf(wanted, sizeof(wanted), "%s...%s", start_of, end_of);
	snprintf(name, sizeof(name), "%s: the link told is %s", what, wanted);
	check(ok, name, menu_link, wanted);
}

/* Makes a view of a page. */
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
	callbacks.clipboard = clipboard_call;
	callbacks.context_menu = context_menu;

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

/* The cases of one view. */
static void
cases(
	struct browser_view *view,
	int threaded)
{
	/* M1: on the letters with nothing selected, the press puts the caret there. */
	start(view, NULL);
	right(view, 70, 10);
	expect_menu("M1", 1, 70, 10, A);
	expect_value(view, "M1: a caret at the point", "getSelection().isCollapsed+','+getSelection().focusOffset", "true,7");
	expect_value(view, "M1: one selectstart", "starts", "1");

	/* M2: inside the selection, it stays. */
	start(view, "getSelection().setBaseAndExtent(p.firstChild,0,p.firstChild,5)");
	right(view, 22, 10);
	expect_menu("M2", 1, 22, 10, C | A);
	expect_value(view, "M2: the selection stays", "getSelection().toString()", "alpha");

	/* M3: outside the selection, a caret at the point. */
	start(view, "getSelection().setBaseAndExtent(p.firstChild,0,p.firstChild,5)");
	right(view, 118, 10);
	expect_menu("M3", 1, 118, 10, A);
	expect_value(view, "M3: a caret at the point", "getSelection().isCollapsed+','+getSelection().focusOffset", "true,12");

	/* M4: a field without the focus gets it, with its caret where the press was. */
	start(view, NULL);
	right(view, 51, 50);
	expect_menu("M4", 1, 51, 50, V | A);
	expect_value(view, "M4: the field has the focus and the caret", "document.activeElement.id+','+i.selectionStart+','+i.selectionEnd", "i,5,5");

	/* M5: the field's own selection stays, though it had lost the focus. */
	start(view, "i.focus();i.setSelectionRange(4,7);i.blur()");
	right(view, 51, 50);
	expect_menu("M5", 1, 51, 50, C | X | V | A);
	expect_value(view, "M5: the field keeps its selection", "document.activeElement.id+','+i.selectionStart+','+i.selectionEnd", "i,4,7");

	/* M6: outside the field's selection, a caret there. */
	start(view, "i.focus();i.setSelectionRange(0,3)");
	right(view, 51, 50);
	expect_menu("M6", 1, 51, 50, V | A);
	expect_value(view, "M6: the caret is at the point", "i.selectionStart+','+i.selectionEnd", "5,5");

	/* M7: an editing host, outside the selection. */
	start(view, "getSelection().setBaseAndExtent(c.firstChild,0,c.firstChild,3)");
	right(view, 61, 90);
	expect_menu("M7", 1, 61, 90, V | A);
	expect_value(view, "M7: a caret at the point, with the focus", "getSelection().isCollapsed+','+getSelection().focusOffset+','+document.activeElement.id", "true,6,c");

	/* M8: an editing host, inside the selection. */
	start(view, "getSelection().setBaseAndExtent(c.firstChild,4,c.firstChild,9)");
	right(view, 61, 90);
	expect_menu("M8", 1, 61, 90, C | X | V | A);
	expect_value(view, "M8: the selection stays", "getSelection().toString()", "green");

	/* M9: a read-only field copies but does not cut or paste. */
	start(view, "ro.focus();ro.setSelectionRange(0,4)");
	right(view, 22, 130);
	expect_menu("M9", 1, 22, 130, C | A);
	expect_value(view, "M9: the field keeps its selection", "ro.selectionStart+','+ro.selectionEnd", "0,4");

	/* M10: a password is neither copied nor cut. */
	start(view, "pw.focus();pw.setSelectionRange(0,6)");
	right(view, 22, 170);
	expect_menu("M10", 1, 22, 170, V | A);
	expect_value(view, "M10: the field keeps its selection", "pw.selectionStart+','+pw.selectionEnd", "0,6");

	/* M11: a button takes the focus and the paragraph's selection stays. */
	start(view, "getSelection().setBaseAndExtent(p.firstChild,0,p.firstChild,5)");
	right(view, 10, 210);
	expect_menu("M11", 1, 10, 210, C | A);
	expect_value(view, "M11: the focus and the selection", "document.activeElement.id+','+getSelection().toString()", "b,alpha");

	/* M12: a canceled mousedown moves neither, and the program is still told. */
	start(view, "cancelDown=true;getSelection().setBaseAndExtent(p.firstChild,0,p.firstChild,5)");
	right(view, 51, 50);
	expect_menu("M12", 1, 51, 50, C | A);
	expect_value(view, "M12: nothing moved", "document.activeElement.tagName+','+getSelection().toString()", "BODY,alpha");

	/* M13: a canceled contextmenu tells the program nothing. */
	start(view, "cancelMenu=true");
	right(view, 51, 50);
	expect_menu("M13", 0, 0, 0, 0);
	expect_value(view, "M13: the focus and the caret moved", "document.activeElement.id+','+i.selectionStart+','+i.selectionEnd", "i,5,5");

	/* M14: a finger takes the word. */
	start(view, NULL);
	finger(view, 70, 10);
	expect_menu("M14", 1, 70, 10, C | A);
	expect_value(view, "M14: the word at the point", "getSelection().toString()", "beta");

	/* M15: a finger on a field without the focus takes its word. */
	start(view, NULL);
	finger(view, 51, 50);
	expect_menu("M15", 1, 51, 50, C | X | V | A);
	expect_value(view, "M15: the field's word", "document.activeElement.id+','+i.selectionStart+','+i.selectionEnd", "i,4,7");

	/* M16: a finger inside the selection keeps it. */
	start(view, "getSelection().setBaseAndExtent(p.firstChild,0,p.firstChild,10)");
	finger(view, 22, 10);
	expect_menu("M16", 1, 22, 10, C | A);
	expect_value(view, "M16: the selection stays", "getSelection().toString()", "alpha beta");

	/* M17: a move with the button held does not extend the selection. */
	start(view, NULL);
	(void)browser_view_pointer_move(view, 70, 10, 0);
	(void)browser_view_pointer_button(view, 70, 10, BROWSER_BUTTON_SECONDARY, 1, 0);
	turn(view);
	(void)browser_view_pointer_move(view, 200, 10, 0);
	turn(view);
	(void)browser_view_pointer_button(view, 200, 10, BROWSER_BUTTON_SECONDARY, 0, 0);
	turn(view);
	expect_menu("M17", 1, 70, 10, A);
	expect_value(view, "M17: the caret stays", "getSelection().isCollapsed+','+getSelection().focusOffset", "true,7");

	/* M18: the main button's press is as before. */
	start(view, "getSelection().setBaseAndExtent(p.firstChild,0,p.firstChild,5)");
	(void)browser_view_pointer_move(view, 22, 10, 0);
	(void)browser_view_pointer_button(view, 22, 10, BROWSER_BUTTON_PRIMARY, 1, 0);
	turn(view);
	(void)browser_view_pointer_button(view, 22, 10, BROWSER_BUTTON_PRIMARY, 0, 0);
	turn(view);
	expect_menu("M18", 0, 0, 0, 0);
	expect_value(view, "M18: the release empties the selection", "getSelection().isCollapsed", "true");

	/* L1: a press on a link tells its absolute URL. */
	start(view, NULL);
	right(view, 10, 250);
	expect_link("L1", "file://", "/page.html#x");

	/* L2: so does a press on an element inside a link. */
	start(view, NULL);
	right(view, 22, 410);
	expect_link("L2", "file://", "/sub/next.html?q=1");

	/* L3: away from a link there is none. */
	start(view, NULL);
	right(view, 70, 10);
	expect_link("L3", "(none)", "");

	/* L4: a link of another scheme is told as written. */
	start(view, NULL);
	right(view, 22, 450);
	expect_link("L4", "javascript:void(0)", "");

	/* L5: the URL is the one at the press, though a listener takes the link away. */
	start(view, "dropLink=true");
	right(view, 10, 250);
	expect_link("L5", "file://", "/page.html#x");

	/* F1: a frame of the page's own agent. */
	start(view, "f.contentWindow.getSelection().selectAllChildren(f.contentDocument.getElementById('q'))");
	right(view, 22, 290);
	expect_menu("F1", 1, 22, 290, C | A);

	/* L6: a link in a frame's document is not told. */
	start(view, NULL);
	right(view, 22, 310);
	expect_link("L6", "(none)", "");

	/* G1 and G2: a sandboxed frame, in a view of its own threads; the keys go to it. */
	if (threaded) {
		start(view, NULL);
		right(view, 22, 350);
		expect_menu("G1", 1, 22, 350, C | A);
		expect_copy(view, "G2: Control+C copies the frame's selection", "inner words here");
	}
}

/* The cases of a frame of another origin, which the page holds at the place (0, 340); its agent is its own. */
static void
remote_cases(
	struct browser_view *view)
{
	check(frame_ready, "H: the frame of another origin is loaded", "not loaded", "loaded");

	/* H1 and H2: inside the frame's selection (its first word), which stays, and the keys go to the frame. */
	menu_calls = 0;
	right(view, 22, 350);
	expect_menu("H1", 1, 22, 350, C | A);
	expect_link("H1", "(none)", "");
	expect_copy(view, "H2: Control+C copies the frame's selection", "inner");

	/* H3: on the letters outside the selection, a caret there. */
	menu_calls = 0;
	right(view, 135, 350);
	expect_menu("H3", 1, 135, 350, A);

	/* H4: a finger takes the word in the frame. */
	menu_calls = 0;
	finger(view, 80, 350);
	expect_menu("H4", 1, 80, 350, C | A);
	expect_copy(view, "H4: the word at the point", "words");

	/* H5: the middle button outside the selection puts a caret there and asks for no menu. */
	menu_calls = 0;
	middle(view, 135, 350);
	expect_menu("H5", 0, 0, 0, 0);
	expect_copy(view, "H5: nothing is selected after the middle button's press", "");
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

	/* A frame of another origin, which only a view of its own threads gives an agent of its own. */
	printf("-- a frame of another origin\n");
	error = make(1, argv[2], __builtin_frame_address(0), &view);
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
