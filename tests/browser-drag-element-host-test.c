/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of drags of draggable elements and images and the program's
 * drag_start: which element is dragged, what the program is given (items,
 * allowed operations, and for an image its picture), a selection that wins
 * over an element, an image or a link,
 * canceled mousedown, pointerdown and dragstart, a program that takes no
 * drag, what reaches the page after the press was given up, a program that
 * only has drag_text, and frames of the same and of another agent.
 *
 * Run from the repository's root by tests/browser-drag-element-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * (with the font web.ttf in it; the test writes pic.svg beside them).  The page's face is the tree's JetBrains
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

/* What the page hears from a press on an element and the move that drags it. */
#define STARTED		"pointerdown,mousedown,pointermove,mousemove,dragstart,pointercancel"

/* The picture of one pixel. */
#define PIXEL		"data:image/gif;base64,R0lGODlhAQABAIAAAP///wAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw=="

/* The picture of a file of the page's origin, 40 by 20 and red. */
static const char picture_text[] =
	"<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'><rect width='40' height='20' fill='red'/></svg>";

/*
 * The page.  Each block's top is written out.  A keyup of "eval:..." tells
 * what the script evaluates to (the frame's keyups ask the page, which has
 * no focus after a press in the frame).  L lists the types of the events
 * heard by the window and by the same agent's frame, M the buttons of each
 * mousemove, S and E what dragstart and dragend told; act is run by
 * dragstart and prevent names the event whose default is prevented.  The
 * frame of another agent (of another origin, from the test's second server;
 * %d is its port) logs "F type" for each event of the mouse, and hands its
 * keyups to the page by a message.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"div,iframe,textarea,input{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden;resize:none}"
	"img{vertical-align:top}a{color:blue}"
	"</style></head><body>"
	"<div id=card draggable=true style=\"top:0\">card one</div>"
	"<div id=outer draggable=true style=\"top:40px\"><span draggable=false>inner text</span></div>"
	"<div id=imgc draggable=true style=\"top:80px\"><img id=im src=\"" PIXEL "\" width=80 height=20></div>"
	"<div id=linkc draggable=true style=\"top:120px\"><a id=ln href=\"#x\">link here</a></div>"
	"<div id=noimg draggable=true style=\"top:160px\"><img draggable=false src=\"" PIXEL "\" width=80 height=20></div>"
	"<div id=fc draggable=true style=\"top:200px;height:40px\">"
	"<input id=in value=\"some words here\" style=\"width:150px\">"
	"<textarea id=ta style=\"left:200px;width:150px\">more words</textarea></div>"
	"<div id=plain style=\"top:260px\">plain words</div>"
	"<div id=relc style=\"top:420px\"><img id=rel src=pic.svg width=80 height=20></div>"
	"<div id=alc style=\"top:460px\"><a href=\"#y\"><img id=lim src=pic.svg width=80 height=20></a></div>"
	"<div id=dic style=\"top:500px\"><img id=dim draggable=true src=pic.svg width=80 height=20></div>"
	"<div id=brk style=\"top:540px\"><img src=none.gif width=80 height=20></div>"
	"<div id=mix style=\"top:580px\">words <img src=pic.svg width=80 height=20></div>"
	"<script>var L=[],M=[],S='',E='',act=null,prevent='',ea='',captured=false,ua='',ta='';"
	"function rec(e){L.push(e.type);var d=e.dataTransfer;"
	"if(captured&&e.type==='pointerdown')e.target.setPointerCapture(e.pointerId);"
	"if(e.type==='mousemove')M.push(e.buttons);"
	"if(e.type==='dragstart'){S=[e.target.nodeName,e.target.id||'',d.types.join('+'),d.effectAllowed].join();if(act)act(e)}"
	"if(e.type==='dragend')E=d.dropEffect;"
	"if(prevent===e.type)e.preventDefault()}"
	"function give(e){var d=e.dataTransfer;d.setData('text/plain','k1');d.setData('application/x-card','C');"
	"d.effectAllowed='move'}"
	"function watch(w){['pointerdown','pointermove','pointerup','pointercancel','mousedown','mousemove','mouseup','click',"
	"'dragstart','dragend'].forEach(function(t){w.addEventListener(t,rec,true)})}"
	"watch(window);"
	"function seq(){var r=[],i;for(i=0;i<L.length;i++)if(r[r.length-1]!==L[i])r.push(L[i]);return r.join()}"
	"function count(n){return L.filter(function(t){return t===n}).length}"
	"function ups(){return [count('pointerup'),count('mouseup'),count('click')].join()}"
	"function reset(){L.length=0;M.length=0;S=E='';act=null;prevent='';ea='';captured=false;ua=ta='';getSelection().removeAllRanges()}"
	"function told(e){ua=e.dataTransfer.getData('text/uri-list');ta=e.dataTransfer.getData('text/plain')}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"addEventListener('message',function(m){console.log('R '+eval(m.data))});"
	"</script>"
	"<iframe id=f style=\"left:100px;top:300px;height:40px\" srcdoc=\"<style>*{margin:0;padding:0}"
	"body{font:16px/20px monospace}</style><div id=fcard draggable=true>framed card</div><script>parent.watch(window);"
	"addEventListener('keyup',function(e){if(e.key.indexOf('eval:')===0)console.log('R '+parent.eval(e.key.substring(5)))},true)</script>\"></iframe>"
	"<iframe id=g src=\"http://127.0.0.1:%d/frame.html\" style=\"top:360px;height:40px\"></iframe>"
	"</body></html>";

/* The page of the frame of another agent. */
static const char frame_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>*{margin:0;padding:0}body{font:16px/20px monospace}</style></head><body>"
	"<p id=q>another agent here</p><script>getSelection().selectAllChildren(q);"
	"['pointerup','pointercancel','mousedown','mouseup','click'].forEach(function(t){addEventListener(t,function(){console.log('F '+t)},true)});"
	"addEventListener('keyup',function(e){if(e.key.indexOf('eval:')===0)parent.postMessage(e.key.substring(5),'*')},true);"
	"console.log('F READY')</script></body></html>";

/* The last value ("R ...") the page told, and what the frame of another agent logged. */
static char result_line[512];
static char frame_log[1024];

/* The drags of the program: the calls of drag_start and drag_text, the last one's items, operations and picture, and what drag_start answers. */
static int start_calls;
static int text_calls;
static size_t drag_count;
static char drag_plain[1024];
static char drag_web[1024];
static unsigned drag_actions;
static int drag_pictured;
static int start_result;

/* The picture of the last drag_start (0 by 0 for none): its size, the point under the pointer, its first pixel and its URL. */
static int picture_width;
static int picture_height;
static int picture_hot_x;
static int picture_hot_y;
static uint32_t picture_pixel;
static char picture_url[1024];

/* The URL of pic.svg on the page's origin. */
static char file_url[128];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void keep(char *to, size_t size, const struct browser_clipboard_item *item);
static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int drag_start(void *context, struct browser_view *view, const struct browser_drag *drag);
static void drag_text(void *context, struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void expect_number(const char *what, long got, long wanted);
static void expect_string(const char *what, const char *got, const char *wanted);
static void prepare(struct browser_view *view, const char *script);
static void press(struct browser_view *view, float x, float y);
static void move(struct browser_view *view, float x, float y);
static void release(struct browser_view *view, float x, float y);
static void take(struct browser_view *view, float x, float y);
static void end(struct browser_view *view, unsigned action);
static void nothing_taken(struct browser_view *view, const char *what, float x, float y);
static int make(int threaded, int starts, const char *path, void *stack_base, struct browser_view **out);
static void cases_start(struct browser_view *view);
static void cases_source(struct browser_view *view);
static void cases_image(struct browser_view *view);
static void cases_effects(struct browser_view *view);
static void cases_canceled(struct browser_view *view);
static void cases_given_up(struct browser_view *view);
static void cases_frame(struct browser_view *view, int threaded);
static void cases_text_only(struct browser_view *view);

/* Keeps what the page writes to its console. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t used;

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
	if (length >= 2 && text[0] == 'F' && text[1] == ' ') {
		used = strlen(frame_log);
		snprintf(frame_log + used, sizeof(frame_log) - used, "%.*s,", (int)length - 2, text + 2);
	}
}

/* Keeps a drag_start and answers what the case set. */
static int
drag_start(
	void *context,
	struct browser_view *view,
	const struct browser_drag *drag)
{
	size_t index;

	(void)context;
	(void)view;

	start_calls++;
	drag_count = drag->count;
	drag_actions = drag->actions;
	drag_pictured = drag->picture != NULL;
	picture_width = 0;
	picture_height = 0;
	picture_hot_x = 0;
	picture_hot_y = 0;
	picture_pixel = 0;
	picture_url[0] = '\0';
	if (drag->picture != NULL) {
		picture_width = drag->picture->width;
		picture_height = drag->picture->height;
		picture_hot_x = drag->hot_x;
		picture_hot_y = drag->hot_y;
		picture_pixel = drag->picture->pixels[0];
		if (drag->picture->url != NULL)
			snprintf(picture_url, sizeof(picture_url), "%s", drag->picture->url);
	}
	drag_plain[0] = '\0';
	drag_web[0] = '\0';
	for (index = 0; index < drag->count; index++) {
		if (strcmp(drag->items[index].type, "text/plain") == 0)
			keep(drag_plain, sizeof(drag_plain), &drag->items[index]);
		if (strcmp(drag->items[index].type, "application/x-keiland-web-data") == 0)
			keep(drag_web, sizeof(drag_web), &drag->items[index]);
	}
	return start_result;
}

/* Copies a form's bytes into a string, cut to its size. */
static void
keep(
	char *to,
	size_t size,
	const struct browser_clipboard_item *item)
{
	size_t length;

	length = item->length;
	if (length >= size)
		length = size - 1;
	memcpy(to, item->data, length);
	to[length] = '\0';
}

/* Keeps a drag_text. */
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

	text_calls++;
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

/* Checks a number. */
static void
expect_number(
	const char *what,
	long got,
	long wanted)
{
	char text[32];
	char expected[32];

	snprintf(text, sizeof(text), "%ld", got);
	snprintf(expected, sizeof(expected), "%ld", wanted);
	check(got == wanted, what, text, expected);
}

/* Checks a string. */
static void
expect_string(
	const char *what,
	const char *got,
	const char *wanted)
{
	check(strcmp(got, wanted) == 0, what, got, wanted);
}

/* Forgets what was heard, selects by a script and waits for the clicks in a row to end. */
static void
prepare(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, "reset()");
	frame_log[0] = '\0';
	start_calls = 0;
	text_calls = 0;
	start_result = 0;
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

/* Presses at a place and moves 12 px from it, hearing the events from the press on. */
static void
take(
	struct browser_view *view,
	float x,
	float y)
{
	move(view, x, y);
	(void)value_of(view, "L.length=0,M.length=0");
	press(view, x, y);
	move(view, x + 12, y);
}

/* Ends a drag with the operation done. */
static void
end(
	struct browser_view *view,
	unsigned action)
{
	(void)browser_view_drag_end(view, action);
	wait_ms(view, 600);
}

/* Drags from a place and checks that no drag of the page's began, then lets the button go. */
static void
nothing_taken(
	struct browser_view *view,
	const char *what,
	float x,
	float y)
{
	take(view, x, y);
	check(start_calls == 0, what, start_calls == 0 ? "no drag_start" : "drag_start", "no drag_start");
	expect_value(view, "and no dragstart", "count('dragstart')+','+count('pointercancel')", "0,0");
	release(view, x + 12, y);
	wait_ms(view, 600);
}

/* Makes a view of the page: starts 1 for a program with drag_start, else one with drag_text alone. */
static int
make(
	int threaded,
	int starts,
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
	if (starts)
		callbacks.drag_start = drag_start;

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

/* The drag of a card: its events, what the program is given, and dragend. */
static void
cases_start(
	struct browser_view *view)
{
	prepare(view, "act=give");
	take(view, 20, 10);
	expect_number("the program takes the card", start_calls, 1);
	expect_value(view, "dragstart, then pointercancel", "seq()", STARTED);
	expect_value(view, "dragstart is at the card, with no types yet", "S", "DIV,card,,uninitialized");
	expect_number("two items", (long)drag_count, 2);
	expect_string("its text", drag_plain, "k1");
	expect_string("and the page's own type", drag_web, "{\"event\":{\"application/x-card\":\"C\"}}");
	expect_number("move is allowed", (long)drag_actions, BROWSER_DRAG_MOVE);
	expect_number("no picture", drag_pictured, 0);
	end(view, BROWSER_DRAG_MOVE);
	expect_value(view, "dragend tells a move", "count('dragend')+','+E", "1,move");

	/* A card with no data goes on, with no item. */
	prepare(view, "0");
	take(view, 20, 10);
	expect_number("a card with no data is dragged", start_calls, 1);
	expect_number("with no item", (long)drag_count, 0);
	expect_number("and every operation allowed", (long)drag_actions, BROWSER_DRAG_COPY | BROWSER_DRAG_MOVE | BROWSER_DRAG_LINK);
	end(view, BROWSER_DRAG_NONE);
}

/* Which element is the source, and when a selection is. */
static void
cases_source(
	struct browser_view *view)
{
	prepare(view, "0");
	take(view, 20, 50);
	expect_number("past a draggable=false child", start_calls, 1);
	expect_value(view, "the outer element is the source", "S", "DIV,outer,,uninitialized");
	end(view, BROWSER_DRAG_NONE);

	/* An image in a card is dragged itself, with its picture. */
	prepare(view, "act=told");
	take(view, 20, 90);
	expect_number("an image in a card is dragged", start_calls, 1);
	expect_value(view, "dragstart, then pointercancel", "seq()", STARTED);
	expect_value(view, "the image is the source", "S", "IMG,im,text/uri-list,uninitialized");
	expect_value(view, "its URL, and no plain text", "ua+'|'+ta", PIXEL "|");
	expect_number("with a picture one wide", picture_width, 1);
	expect_number("and one high", picture_height, 1);
	expect_string("and the picture's URL", picture_url, PIXEL);
	end(view, BROWSER_DRAG_COPY);
	expect_value(view, "then dragend", "count('dragend')+','+E", "1,copy");

	prepare(view, "0");
	nothing_taken(view, "a link with no attribute drags nothing of the page's", 20, 130);

	prepare(view, "0");
	take(view, 20, 170);
	expect_number("an image with draggable=false", start_calls, 1);
	expect_value(view, "its card is the source", "S", "DIV,noimg,,uninitialized");
	end(view, BROWSER_DRAG_NONE);

	/* A selection wins over the card and over a link; its forms are the drag's. */
	prepare(view, "getSelection().setBaseAndExtent(card.firstChild,0,card.firstChild,4)");
	take(view, 10, 10);
	expect_number("a selection in a card is taken", start_calls, 1);
	expect_value(view, "at its text", "S", "#text,,text/plain+text/html,uninitialized");
	expect_string("with its text", drag_plain, "card");
	end(view, BROWSER_DRAG_NONE);

	prepare(view, "getSelection().selectAllChildren(ln)");
	take(view, 20, 130);
	expect_number("a selected link is taken as its text", start_calls, 1);
	expect_value(view, "at its text", "S", "#text,,text/plain+text/html,uninitialized");
	expect_string("with the text", drag_plain, "link here");
	end(view, BROWSER_DRAG_NONE);

	/* A selection of text and an image, pressed on the image, wins: the selection is dragged, with no picture of the image's. */
	prepare(view, "getSelection().selectAllChildren(mix)");
	take(view, 80, 590);
	expect_number("an image in a selection is dragged as the selection", start_calls, 1);
	expect_value(view, "with the selection's types", "S", "IMG,,text/plain+text/html,uninitialized");
	expect_number("and no picture", drag_pictured, 0);
	end(view, BROWSER_DRAG_NONE);

	/* A field's press is the field's. */
	prepare(view, "0");
	nothing_taken(view, "a press in an input selects in it", 20, 210);
	prepare(view, "0");
	nothing_taken(view, "a press in a textarea selects in it", 220, 210);
}

/* The images: what the program is given of one, a canceled dragstart, an image in a link or with draggable, and one with no picture. */
static void
cases_image(
	struct browser_view *view)
{
	char web[256];

	/* A file of the page's origin: its absolute URL, and its picture at its own size with the pointer in the middle. */
	prepare(view, "act=told");
	take(view, 20, 430);
	expect_number("an image is dragged", start_calls, 1);
	expect_value(view, "at itself", "S", "IMG,rel,text/uri-list,uninitialized");
	expect_value(view, "its absolute URL, and no plain text", "ua+'|'+ta==location.origin+'/pic.svg|'", "true");
	expect_number("one item", (long)drag_count, 1);
	snprintf(web, sizeof(web), "{\"event\":{\"text/uri-list\":\"%s\"}}", file_url);
	expect_string("the web data of its URL", drag_web, web);
	expect_number("the picture's width", picture_width, 40);
	expect_number("the picture's height", picture_height, 20);
	expect_number("the point under the pointer across", picture_hot_x, 20);
	expect_number("and down", picture_hot_y, 10);
	expect_number("the picture's pixels", (long)picture_pixel, (long)0xffff0000U);
	expect_string("the picture's URL", picture_url, file_url);
	end(view, BROWSER_DRAG_NONE);

	/* A canceled dragstart leaves an ordinary press: moves, then a click. */
	prepare(view, "prevent='dragstart'");
	take(view, 20, 90);
	move(view, 50, 90);
	move(view, 22, 90);
	release(view, 22, 90);
	expect_number("a canceled dragstart drags no image", start_calls, 0);
	expect_value(view, "one dragstart, no pointercancel", "count('dragstart')+','+count('pointercancel')+','+count('dragend')", "1,0,0");
	expect_value(view, "then mousemove, mouseup and click", "ups()+','+String(count('mousemove')>1)", "1,1,1,true");
	wait_ms(view, 600);

	prepare(view, "0");
	take(view, 20, 470);
	expect_number("an image in a link is dragged", start_calls, 1);
	expect_value(view, "at the image", "S", "IMG,lim,text/uri-list,uninitialized");
	expect_number("with its picture", picture_width, 40);
	end(view, BROWSER_DRAG_NONE);

	prepare(view, "0");
	take(view, 20, 510);
	expect_number("an image with draggable=true is dragged", start_calls, 1);
	expect_value(view, "at itself", "S", "IMG,dim,text/uri-list,uninitialized");
	expect_number("with its picture", picture_width, 40);
	end(view, BROWSER_DRAG_NONE);

	prepare(view, "0");
	nothing_taken(view, "an image with no picture drags nothing", 20, 550);
}

/* The operations each effectAllowed gives the program. */
static void
cases_effects(
	struct browser_view *view)
{
	static const struct {
		const char *value;
		unsigned actions;
	} rows[] = {
		{ "", 7 },
		{ "all", 7 },
		{ "copy", 1 },
		{ "move", 2 },
		{ "link", 4 },
		{ "copyLink", 5 },
		{ "copyMove", 3 },
		{ "linkMove", 6 },
		{ "none", 0 }
	};
	char script[160];
	char what[64];
	size_t index;

	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		snprintf(script, sizeof(script), "ea='%s';act=function(e){if(ea)e.dataTransfer.effectAllowed=ea}", rows[index].value);
		prepare(view, script);
		take(view, 20, 10);
		snprintf(what, sizeof(what), "effectAllowed '%s' starts", rows[index].value);
		expect_number(what, start_calls, 1);
		snprintf(what, sizeof(what), "effectAllowed '%s' gives its operations", rows[index].value);
		expect_number(what, (long)drag_actions, rows[index].actions);
		end(view, BROWSER_DRAG_NONE);
	}
}

/* A canceled mousedown, pointerdown or dragstart. */
static void
cases_canceled(
	struct browser_view *view)
{
	prepare(view, "prevent='mousedown'");
	take(view, 20, 10);
	expect_number("a canceled mousedown drags nothing", start_calls, 0);
	expect_value(view, "and fires no dragstart", "count('dragstart')", "0");
	release(view, 32, 10);
	wait_ms(view, 600);

	prepare(view, "prevent='pointerdown'");
	take(view, 20, 10);
	expect_number("a canceled pointerdown drags nothing", start_calls, 0);
	expect_value(view, "and fires no dragstart", "count('dragstart')", "0");
	release(view, 32, 10);
	wait_ms(view, 600);

	/* The press goes on as any other: moves, then a click. */
	prepare(view, "prevent='dragstart'");
	take(view, 20, 10);
	move(view, 50, 10);
	move(view, 80, 10);
	move(view, 22, 10);
	release(view, 22, 10);
	expect_number("a canceled dragstart drags nothing", start_calls, 0);
	expect_value(view, "one dragstart, no pointercancel", "count('dragstart')+','+count('pointercancel')+','+count('dragend')", "1,0,0");
	expect_value(view, "then mousemove, mouseup and click", "ups()+','+String(count('mousemove')>2)", "1,1,1,true");
	wait_ms(view, 600);

	/* A card that captured the pointer is no longer dragged, so its release far from the press clicks. */
	prepare(view, "prevent='dragstart';captured=true");
	take(view, 20, 10);
	move(view, 300, 10);
	release(view, 300, 10);
	expect_value(view, "a captured press released far away is a click", "count('click')", "1");
	wait_ms(view, 600);
}

/* A program that takes no drag, and what reaches the page of the press afterwards. */
static void
cases_given_up(
	struct browser_view *view)
{
	prepare(view, "0");
	start_result = EBUSY;
	take(view, 20, 10);
	expect_number("the program was asked", start_calls, 1);
	expect_value(view, "one dragend, of none", "count('dragend')+','+E", "1,none");
	release(view, 32, 10);
	expect_value(view, "the release reaches nothing", "ups()", "0,0,0");
	wait_ms(view, 600);

	prepare(view, "act=give");
	start_result = ENOTSUP;
	take(view, 20, 10);
	expect_value(view, "one dragend", "count('dragend')", "1");
	(void)value_of(view, "M.length=0");
	move(view, 60, 10);
	expect_value(view, "a move has no button held", "M.join()", "0");
	release(view, 60, 10);
	expect_value(view, "the release reaches nothing", "ups()", "0,0,0");
	wait_ms(view, 600);
	(void)value_of(view, "L.length=0");
	press(view, 20, 10);
	release(view, 20, 10);
	expect_value(view, "the next press is a click", "ups()", "1,1,1");
	wait_ms(view, 600);
}

/* A card in a frame of the page's agent, and the selection of a frame of another agent. */
static void
cases_frame(
	struct browser_view *view,
	int threaded)
{
	prepare(view, "0");
	take(view, 120, 310);
	expect_number("a card of a frame is dragged", start_calls, 1);
	expect_value(view, "at the frame's card", "S", "DIV,fcard,,uninitialized");
	expect_value(view, "the frame's order", "seq()", STARTED);
	end(view, BROWSER_DRAG_NONE);
	expect_value(view, "and its dragend", "count('dragend')", "1");

	/* A frame of another agent has its own thread. */
	if (!threaded)
		return;
	prepare(view, "0");
	take(view, 30, 370);
	expect_number("another agent's selection is taken", start_calls, 1);
	expect_number("to be copied", (long)drag_actions, BROWSER_DRAG_COPY);
	release(view, 42, 370);
	check(strstr(frame_log, "mouseup") == NULL && strstr(frame_log, "click") == NULL, "its release does not reach the frame",
	    frame_log, "no mouseup, no click");
	expect_value(view, "nor the page", "ups()", "0,0,0");
	end(view, BROWSER_DRAG_NONE);

	prepare(view, "0");
	start_result = ENOTSUP;
	take(view, 30, 370);
	expect_number("the program was asked", start_calls, 1);
	release(view, 42, 370);
	check(strstr(frame_log, "mouseup") == NULL && strstr(frame_log, "click") == NULL, "after a refused drag, no release in the frame",
	    frame_log, "no mouseup, no click");
	expect_value(view, "nor in the page", "ups()", "0,0,0");
	wait_ms(view, 600);
	frame_log[0] = '\0';
	press(view, 200, 370);
	release(view, 200, 370);
	check(strstr(frame_log, "mouseup") != NULL, "the next press reaches the frame", frame_log, "mouseup");
	wait_ms(view, 600);
}

/* A program with drag_text alone: a card is not dragged; a selection is. */
static void
cases_text_only(
	struct browser_view *view)
{
	prepare(view, "act=give");
	nothing_taken(view, "a card is not dragged", 20, 10);

	prepare(view, "getSelection().setBaseAndExtent(plain.firstChild,0,plain.firstChild,5)");
	take(view, 10, 270);
	expect_number("a selection is dragged", text_calls, 1);
	expect_value(view, "with its dragstart", "count('dragstart')", "1");
	end(view, BROWSER_DRAG_NONE);

	/* Data all cleared: no drag, and the press is not the page's. */
	prepare(view, "act=function(e){e.dataTransfer.clearData()}");
	(void)value_of(view, "getSelection().setBaseAndExtent(plain.firstChild,0,plain.firstChild,5)");
	take(view, 10, 270);
	expect_number("no data drags nothing", text_calls, 0);
	expect_value(view, "dragend at once", "count('dragend')+','+E", "1,none");
	(void)value_of(view, "M.length=0");
	move(view, 60, 270);
	expect_value(view, "a move has no button held", "M.join()", "0");
	release(view, 60, 270);
	expect_value(view, "the release reaches nothing", "ups()", "0,0,0");
	wait_ms(view, 600);
	(void)value_of(view, "L.length=0");
	press(view, 200, 270);
	release(view, 200, 270);
	expect_value(view, "the next press is a click", "ups()", "1,1,1");
	wait_ms(view, 600);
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

	/* The page and the frame the servers give. */
	if (argc < 4) {
		fprintf(stderr, "usage: %s BUILD_DIR PORT FRAME_PORT\n", argv[0]);
		return 2;
	}
	snprintf(path, sizeof(path), "%s/frame.html", argv[1]);
	page = fopen(path, "w");
	if (page == NULL || fputs(frame_text, page) < 0 || fclose(page) != 0) {
		printf("FAIL (the frame's page)\n");
		return 1;
	}
	snprintf(path, sizeof(path), "%s/pic.svg", argv[1]);
	page = fopen(path, "w");
	if (page == NULL || fputs(picture_text, page) < 0 || fclose(page) != 0) {
		printf("FAIL (the picture)\n");
		return 1;
	}
	snprintf(file_url, sizeof(file_url), "http://127.0.0.1:%d/pic.svg", atoi(argv[2]));
	snprintf(path, sizeof(path), "%s/page.html", argv[1]);
	page = fopen(path, "w");
	if (page == NULL || fprintf(page, page_text, atoi(argv[3])) < 0 || fclose(page) != 0) {
		printf("FAIL (the page)\n");
		return 1;
	}
	snprintf(path, sizeof(path), "http://127.0.0.1:%d/page.html", atoi(argv[2]));
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads; each with drag_start, then with drag_text alone. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, 1, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases_start(view);
		cases_source(view);
		cases_image(view);
		cases_effects(view);
		cases_canceled(view);
		cases_given_up(view);
		cases_frame(view, threaded);
		browser_view_destroy(view);

		error = make(threaded, 0, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases_text_only(view);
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
