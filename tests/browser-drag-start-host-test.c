/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the events at the start and the end of a drag of the
 * page's selected text: dragstart, then pointercancel, the program's drag
 * (drag_text) and dragend; what their listeners read, a canceled dragstart,
 * data a listener replaced or removed, a source taken out of the document, no
 * input reaching the page while the drag is under way, a drag the program
 * never ended, and a frame of the same agent with and without a capture.
 *
 * Run from the repository's root by tests/browser-drag-start-host-test.sh,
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

/* What the page hears from a press inside the selection and the move that drags it. */
#define STARTED		"pointerdown,mousedown,pointermove,mousemove,dragstart,pointercancel"

/*
 * The page.  Each block's top is written out.  A keyup of "eval:..." tells
 * what the script evaluates to (the frame's keyups ask the page, which has
 * no focus after a press in the frame).  L lists the types of the events heard by the
 * window and by the frame's, S, C and E what dragstart, pointercancel and
 * dragend told; act is run by dragstart, and cap makes a press capture the
 * pointer.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"p,div,iframe,textarea{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden;resize:none}"
	"</style></head><body>"
	"<p id=a style=\"top:0\">alpha beta gamma</p>"
	"<textarea id=t style=\"top:40px;height:40px\"></textarea>"
	"<div id=c contenteditable style=\"top:100px\">onetwothree</div>"
	"<div id=box style=\"top:140px\"></div>"
	"<script>var L=[],S='',C='',E='',W=null,K=null,act=null,cap=false,A=document.getElementById('a');"
	"function rec(e){L.push(e.type);var d=e.dataTransfer;"
	"if(e.type==='dragstart'){W=e.target;K=d;S=[e.target.nodeName,e.clientX,e.clientY,e.button,e.buttons,e.cancelable,"
	"d.types.join('+'),d.getData('text/plain'),d.effectAllowed,d.dropEffect].join();if(act)act(e)}"
	"if(e.type==='pointercancel')C=[e.target.id,e.button,e.buttons,e.cancelable].join();"
	"if(e.type==='dragend')E=[e.target===W,e.buttons,e.cancelable,d.types.join('+'),d.getData('text/plain'),d.dropEffect].join();"
	"if(cap&&e.type==='pointerdown')e.target.setPointerCapture(e.pointerId)}"
	"function watch(w){['pointerdown','pointermove','pointerup','pointercancel','mousedown','mousemove','mouseup','click',"
	"'dragstart','dragend','beforeinput','input','lostpointercapture'].forEach(function(t){w.addEventListener(t,rec,true)})}"
	"watch(window);"
	"function seq(){var r=[],i;for(i=0;i<L.length;i++)if(r[r.length-1]!==L[i])r.push(L[i]);return r.join()}"
	"function count(n){return L.filter(function(t){return t===n}).length}"
	"function reset(){L.length=0;S=C=E='';act=null;cap=false}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script>"
	"<iframe id=f style=\"left:100px;top:200px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}"
	"body{font:16px/20px monospace}</style><p id=q>inside the frame</p><script>parent.watch(window);"
	"addEventListener('keyup',function(e){if(e.key.indexOf('eval:')===0)console.log('R '+parent.eval(e.key.substring(5)))},true)</script>\"></iframe>"
	"</body></html>";

/* The last value ("R ...") the page told, and the drags with their forms. */
static char result_line[512];
static int drag_calls;
static char drag_plain[512];
static char drag_html[2048];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void drag_text(void *context, struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
static void keep(char *to, size_t size, const void *data, size_t length);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void expect_calls(const char *what, int wanted);
static void prepare(struct browser_view *view, const char *script);
static void press(struct browser_view *view, float x, float y);
static void move(struct browser_view *view, float x, float y);
static void release(struct browser_view *view, float x, float y);
static void take(struct browser_view *view, float x, float y);
static void drop(struct browser_view *view, float x, float y);
static void end(struct browser_view *view);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view);
static void cases_start(struct browser_view *view);
static void cases_listeners(struct browser_view *view);
static void cases_session(struct browser_view *view);
static void cases_frame(struct browser_view *view);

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

/* Keeps the forms of a drag of the selection; the case moves it over the view itself. */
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

/* Checks how many drags the program was told of. */
static void
expect_calls(
	const char *what,
	int wanted)
{
	char got[32];
	char expected[32];

	snprintf(got, sizeof(got), "%d", drag_calls);
	snprintf(expected, sizeof(expected), "%d", wanted);
	check(drag_calls == wanted, what, got, expected);
}

/* Forgets what was heard, selects by a script and waits for the clicks in a row to end. */
static void
prepare(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, "reset()");
	(void)value_of(view, script);
	wait_ms(view, 600);
}

/* Presses the main button at a place. */
static void
press(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	turn(view);
}

/* Moves the pointer. */
static void
move(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0);
	turn(view);
}

/* Lets the main button go. */
static void
release(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0);
	turn(view);
}

/* Presses at a place and moves from it, hearing the events from the press on. */
static void
take(
	struct browser_view *view,
	float x,
	float y)
{
	drag_calls = 0;
	drag_plain[0] = '\0';
	drag_html[0] = '\0';
	move(view, x, y);
	(void)value_of(view, "L.length=0");
	press(view, x, y);
	move(view, x + 12, y);
}

/* Drops the drag at a place, as a compositor does, and ends it. */
static void
drop(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_drag_over(view, x, y, 0, BROWSER_DRAG_OWN);
	turn(view);
	(void)browser_view_drag_drop(view, x, y, 0, BROWSER_DRAG_OWN);
	(void)browser_view_drag_end(view, BROWSER_DRAG_COPY);
	wait_ms(view, 600);
}

/* Ends a drag that was dropped nowhere. */
static void
end(
	struct browser_view *view)
{
	(void)browser_view_drag_end(view, BROWSER_DRAG_NONE);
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
	struct browser_view *view)
{
	cases_start(view);
	cases_listeners(view);
	cases_session(view);
	cases_frame(view);
}

/* The events of a drag that starts and is dropped, and what their listeners read. */
static void
cases_start(
	struct browser_view *view)
{
	/* "beta" of the paragraph dragged into the textarea. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	take(view, 65, 10);
	expect_calls("the program takes the drag", 1);
	expect_value(view, "dragstart, then pointercancel", "seq()", STARTED);
	expect_value(view, "what dragstart told", "S", "#text,65,10,0,1,true,text/plain+text/html,beta,uninitialized,none");
	expect_value(view, "what pointercancel told", "C", "a,0,0,false");
	drop(view, 20, 50);
	expect_value(view, "the textarea has the text", "t.value", "beta");
	expect_value(view, "the drop, then dragend", "seq()", STARTED ",beforeinput,input,dragend");
	expect_value(view, "one dragend", "count('dragend')", "1");
	expect_value(view, "what dragend told", "E", "true,0,false,text/plain+text/html,,copy");
	expect_value(view, "the data is gone after it", "K.types.length", "0");

	/* A move out of an editing host. */
	prepare(view, "c.focus();getSelection().setBaseAndExtent(c.firstChild,3,c.firstChild,6)");
	take(view, 33, 110);
	expect_calls("the host's selection is taken", 1);
	drop(view, 200, 110);
	expect_value(view, "the word moved", "c.textContent", "onethreetwo");
	expect_value(view, "dragend tells a move", "E", "true,0,false,text/plain+text/html,,move");

	/* A move of the pointer that stays near the press drags nothing. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	drag_calls = 0;
	move(view, 65, 10);
	(void)value_of(view, "L.length=0");
	press(view, 65, 10);
	move(view, 69, 10);
	expect_calls("4 px drag nothing", 0);
	expect_value(view, "and fire no dragstart", "count('dragstart')", "0");
	release(view, 69, 10);
	wait_ms(view, 600);
}

/* What a listener of dragstart may do, and a source taken out of the document. */
static void
cases_listeners(
	struct browser_view *view)
{
	/* A canceled dragstart starts no drag, and the move selects anew. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10);act=function(e){e.preventDefault()}");
	take(view, 65, 10);
	expect_calls("a canceled dragstart drags nothing", 0);
	expect_value(view, "no pointercancel and no dragend", "count('pointercancel')+','+count('dragend')", "0,0");
	expect_value(view, "a new selection begins", "String(getSelection().toString()!=='beta')", "true");
	release(view, 77, 10);
	wait_ms(view, 600);

	/* The data replaced. */
	prepare(view, "t.value='';getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10);"
	    "act=function(e){e.dataTransfer.clearData();e.dataTransfer.setData('text/plain','zz')}");
	take(view, 65, 10);
	expect_calls("the program takes the replaced data", 1);
	check(strcmp(drag_plain, "zz") == 0, "its text is the listener's", drag_plain, "zz");
	check(drag_html[0] == '\0', "and there is no HTML", drag_html, "");
	drop(view, 20, 50);
	expect_value(view, "the textarea gets it", "t.value", "zz");

	/* No data left: no drag for the program, and dragend tells none. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10);act=function(e){e.dataTransfer.clearData()}");
	take(view, 65, 10);
	expect_calls("no data drags nothing", 0);
	expect_value(view, "dragend at once", "count('dragend')+','+E", "1,true,0,false,,,none");
	release(view, 77, 10);
	wait_ms(view, 600);

	/* The source taken out by dragstart itself. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10);act=function(){A.remove()}");
	take(view, 65, 10);
	expect_calls("a source removed by dragstart drags nothing", 0);
	expect_value(view, "and has no dragend", "count('dragend')", "0");
	release(view, 77, 10);
	(void)value_of(view, "document.body.appendChild(A)");
	wait_ms(view, 600);

	/* The source taken out during the drag. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	take(view, 65, 10);
	expect_calls("the program takes the drag of a source removed later", 1);
	(void)value_of(view, "A.remove()");
	end(view);
	expect_value(view, "no dragend for a removed source", "count('dragend')", "0");
	(void)value_of(view, "document.body.appendChild(A)");

	/* The source only moved elsewhere. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	take(view, 65, 10);
	(void)value_of(view, "box.appendChild(A)");
	end(view);
	expect_value(view, "dragend for a source moved elsewhere", "count('dragend')", "1");
	(void)value_of(view, "document.body.appendChild(A)");
}

/* The input while a drag is under way, and a drag the program never ended. */
static void
cases_session(
	struct browser_view *view)
{
	/* An old move and the release reach the page no more. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	take(view, 65, 10);
	(void)value_of(view, "L.length=0");
	move(view, 100, 10);
	release(view, 100, 10);
	expect_value(view, "the page hears nothing while dragging", "L.join()", "");
	end(view);
	expect_value(view, "then dragend", "L.join()", "dragend");

	/* The next press ends a drag the program did not end. */
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	take(view, 65, 10);
	(void)value_of(view, "L.length=0");
	press(view, 300, 300);
	expect_value(view, "dragend before the next press", "String(L.indexOf('dragend')===0&&L.indexOf('mousedown')>0)", "true");
	expect_value(view, "it tells none", "E", "true,0,false,text/plain+text/html,,none");
	release(view, 300, 300);
	wait_ms(view, 600);
	prepare(view, "getSelection().setBaseAndExtent(a.firstChild,6,a.firstChild,10)");
	take(view, 65, 10);
	expect_calls("another drag starts after it", 1);
	end(view);
}

/* A drag in a frame of the page's own agent. */
static void
cases_frame(
	struct browser_view *view)
{
	const char *select;

	select = "f.contentWindow.getSelection().selectAllChildren(f.contentDocument.getElementById('q'))";

	/* The frame's events, in the frame's coordinates. */
	prepare(view, select);
	take(view, 130, 210);
	expect_calls("the frame's selection is taken", 1);
	expect_value(view, "the frame's dragstart", "S", "#text,30,10,0,1,true,text/plain+text/html,inside the frame,uninitialized,none");
	expect_value(view, "the frame's order", "seq()", STARTED);
	end(view);
	expect_value(view, "the frame's dragend", "E", "true,0,false,text/plain+text/html,,none");

	/* A captured pointer loses its capture after pointercancel. */
	prepare(view, select);
	(void)value_of(view, "cap=true");
	take(view, 130, 210);
	expect_value(view, "the capture is lost after pointercancel", "seq()", STARTED ",lostpointercapture");
	end(view);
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
		cases(view);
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
