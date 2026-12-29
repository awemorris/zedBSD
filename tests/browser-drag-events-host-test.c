/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the events a page hears while its own drag moves over it
 * and drops: drag, dragenter, dragover, dragleave, drop and dragend, their
 * order and values, the operation answered to the program, the insertion a
 * drop not canceled does, a move's deletion of what was dragged at the start,
 * a list reordered by dragover, the modifiers, and a frame of the same agent.
 * The test is the program: it takes the drag (drag_start) and gives back
 * where it is (browser_view_drag_*).
 *
 * Run from the repository's root by tests/browser-drag-events-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page
 * (with the font web.ttf in it).  The page's face is the tree's JetBrains
 * Mono, 9.6px a character at 16px, on lines 20px high.  Prints one line per
 * check and a summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The types a card with data gives. */
#define TYPES		"text/plain,application/x-card"

/*
 * The page.  Each block's top is written out.  A keyup of "eval:..." tells
 * what the script evaluates to.  L lists each event of a drag and its target,
 * V the values of each (but dragstart and dragend), B the button of each, P
 * its client point, I the edits; click counts mouseup and click; act is run
 * by dragstart and prevent names the event whose default is prevented.  arm
 * says what a listener does once: "ta" cancels the textarea's drop, "gone"
 * takes the element gone out at dragover, "reselect" and "replace" change the
 * editing host's selection or text at dragover.  The zone takes every drop;
 * the list moves its dragged row where it is dragged over.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"div,iframe,textarea{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden;resize:none}"
	".row{position:static}"
	"</style></head><body>"
	"<div id=card draggable=true style=\"top:0\">card one</div>"
	"<div id=zone style=\"top:60px;height:40px\">zone here</div>"
	"<div id=plain style=\"top:100px\">plain words</div>"
	"<div id=enter style=\"top:140px\">enter only</div>"
	"<textarea id=ta style=\"top:180px\"></textarea>"
	"<div id=k contenteditable style=\"top:220px\">aaa bbb ccc</div>"
	"<div id=gone style=\"top:260px\">goes away</div>"
	"<div id=list style=\"top:300px;height:60px\"><div class=row id=r1 draggable=true>1</div>"
	"<div class=row id=r2 draggable=true>2</div><div class=row id=r3 draggable=true>3</div></div>"
	"<script>var L=[],V=[],B=[],P=[],I=[],E='',got='',act=null,prevent='',arm='',onover=null,ondrop=null,kept=null,click=0;"
	"function $(i){return document.getElementById(i)}"
	"var C=$('card'),Z=$('zone'),T=$('ta'),K=$('k'),G=$('gone'),LI=$('list'),R1=$('r1'),R2=$('r2'),R3=$('r3');"
	"function nm(n){return n?(n.id||n.nodeName):'null'}"
	"function rec(e){var d=e.dataTransfer,t=e.type;"
	"if(t==='mouseup'||t==='click'){click++;return}"
	"L.push(t+':'+nm(e.target));"
	"if(d&&t!=='dragstart'&&t!=='dragend'){V.push([t,d.effectAllowed,d.dropEffect,e.buttons,e.cancelable,"
	"nm(e.relatedTarget),d.types.join(),d.getData('text/plain')].join('|'));B.push(e.button);"
	"P.push(t+':'+nm(e.target)+':'+e.clientX+','+e.clientY)}"
	"if(t==='dragover')kept=d;"
	"if(t==='dragstart'&&act)act(e);"
	"if(t==='dragend')E=d.dropEffect;"
	"if(prevent===t)e.preventDefault()}"
	"function give(e){var d=e.dataTransfer;d.setData('text/plain','k1');d.setData('application/x-card','C');"
	"d.effectAllowed='move'}"
	"function data(e){var d=e.dataTransfer;d.setData('text/plain','k1');d.setData('application/x-card','C')}"
	"function k1(e){e.dataTransfer.setData('text/plain','k1')}"
	"function all(e){k1(e);e.dataTransfer.effectAllowed='all'}"
	"function watch(w){['dragstart','drag','dragenter','dragleave','dragover','drop','dragend','pointercancel','mouseup','click']"
	".forEach(function(t){w.addEventListener(t,rec,true)})}"
	"watch(window);"
	"Z.addEventListener('dragover',function(e){if(onover)onover(e);e.preventDefault()});"
	"Z.addEventListener('drop',function(e){e.preventDefault();var d=e.dataTransfer;"
	"got=d.getData('application/x-card')+'/'+d.getData('text/plain');if(ondrop)ondrop(e)});"
	"$('enter').addEventListener('dragenter',function(e){e.preventDefault()});"
	"T.addEventListener('drop',function(e){if(arm==='ta')e.preventDefault()});"
	"G.addEventListener('dragover',function(e){if(arm==='gone'){arm='';G.remove();e.preventDefault()}});"
	"K.addEventListener('dragover',function(e){"
	"if(arm==='reselect'){arm='';getSelection().setBaseAndExtent(K.firstChild,0,K.firstChild,3)}"
	"else if(arm==='replace'){arm='';K.textContent='xyz'}});"
	"LI.addEventListener('dragover',function(e){e.preventDefault();var t=e.target;"
	"if(t.className==='row'&&t!==R1)LI.insertBefore(R1,e.clientY>t.getBoundingClientRect().top+10?t.nextSibling:t)});"
	"LI.addEventListener('drop',function(e){e.preventDefault()});"
	"function edit(e){I.push(e.type+':'+e.inputType+':'+nm(e.target))}"
	"document.addEventListener('beforeinput',edit,true);document.addEventListener('input',edit,true);"
	"function s(){var r=L.join(' ');L.length=0;return r}"
	"function count(n){return L.filter(function(t){return t.indexOf(n+':')===0}).length}"
	"function order(){return Array.prototype.map.call(LI.children,function(c){return c.id}).join()}"
	"function spaced(x){return x.split('\\u00a0').join(' ')}"
	"function reset(){L.length=V.length=B.length=P.length=I.length=0;E=got=prevent=arm='';act=onover=ondrop=kept=null;click=0;"
	"getSelection().removeAllRanges();document.body.insertBefore(C,document.body.firstChild);T.value='';"
	"K.textContent='aaa bbb ccc';LI.appendChild(R1);LI.appendChild(R2);LI.appendChild(R3);"
	"if(!G.isConnected)document.body.appendChild(G)}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script>"
	"<iframe id=f style=\"left:100px;top:380px;height:60px\" srcdoc=\"<style>*{margin:0;padding:0}"
	"body{font:16px/20px monospace}div{height:40px}</style><div id=fz>framed zone</div><script>parent.watch(window);"
	"fz.addEventListener('dragover',function(e){e.preventDefault()});"
	"fz.addEventListener('drop',function(e){e.preventDefault();parent.got=e.dataTransfer.getData('text/plain')});"
	"addEventListener('keyup',function(e){if(e.key.indexOf('eval:')===0)console.log('R '+parent.eval(e.key.substring(5)))},true)"
	"</script>\"></iframe>"
	"</body></html>";

/* The last value ("R ...") the page told. */
static char result_line[4096];

/* The drags of the program and the last answer about one. */
static int start_calls;
static unsigned last_answer;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int drag_start(void *context, struct browser_view *view, const struct browser_drag *drag);
static void drag_answer(void *context, struct browser_view *view, unsigned action);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void expect_answer(const char *what, unsigned wanted);
static void prepare(struct browser_view *view, const char *script);
static void take(struct browser_view *view, float x, float y);
static void over(struct browser_view *view, float x, float y, uint32_t modifiers);
static void drop(struct browser_view *view, float x, float y);
static void end(struct browser_view *view);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases_order(struct browser_view *view);
static void cases_values(struct browser_view *view);
static void cases_refused(struct browser_view *view);
static void cases_source_gone(struct browser_view *view);
static void cases_insert(struct browser_view *view);
static void cases_leave(struct browser_view *view);
static void cases_host(struct browser_view *view);
static void cases_list(struct browser_view *view);
static void cases_modifiers(struct browser_view *view);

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

/* Takes each drag the program is asked to run. */
static int
drag_start(
	void *context,
	struct browser_view *view,
	const struct browser_drag *drag)
{
	(void)context;
	(void)view;
	(void)drag;

	start_calls++;
	return 0;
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

/* Checks the operation last answered to the program. */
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

/* Resets the page, runs a script and waits for the clicks in a row to end. */
static void
prepare(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, "reset()");
	start_calls = 0;
	(void)value_of(view, script);
	wait_ms(view, 600);
}

/* Presses at a place and moves 12 px from it, which starts a drag; the events of the start are forgotten. */
static void
take(
	struct browser_view *view,
	float x,
	float y)
{
	last_answer = 99;
	(void)browser_view_pointer_move(view, x, y, 0);
	turn(view);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	turn(view);
	(void)browser_view_pointer_move(view, x + 12, y, 0);
	turn(view);
	check(start_calls == 1, "the drag starts", start_calls == 1 ? "one" : "not one", "one");
	(void)value_of(view, "s()");
}

/* The program's drag is over a place. */
static void
over(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	(void)browser_view_drag_over(view, x, y, modifiers, BROWSER_DRAG_OWN);
	turn(view);
}

/* The program's drag is dropped at a place, then ends. */
static void
drop(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_drag_drop(view, x, y, 0, BROWSER_DRAG_OWN);
	turn(view);
	(void)browser_view_drag_end(view, BROWSER_DRAG_NONE);
	wait_ms(view, 600);
}

/* Ends a drag that was not dropped. */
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
	callbacks.drag_start = drag_start;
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

/* A card moved over itself, nothing and the zone, and dropped there: the events in order. */
static void
cases_order(
	struct browser_view *view)
{
	prepare(view, "act=give");
	take(view, 20, 10);
	over(view, 20, 10, 0);
	expect_value(view, "over the card itself", "s()", "drag:card dragenter:card dragover:card");
	expect_answer("nothing takes it there", BROWSER_DRAG_NONE);
	over(view, 600, 30, 0);
	expect_value(view, "over nothing, the root", "s()", "drag:card dragenter:HTML dragleave:card dragover:HTML");
	expect_answer("nothing takes it", BROWSER_DRAG_NONE);
	over(view, 20, 70, 0);
	expect_value(view, "into the zone", "s()", "drag:card dragenter:zone dragleave:HTML dragover:zone");
	expect_answer("the zone takes a move", BROWSER_DRAG_MOVE);
	over(view, 200, 90, 0);
	expect_value(view, "on in the zone", "s()", "drag:card dragover:zone");
	expect_answer("still a move", BROWSER_DRAG_MOVE);
	drop(view, 200, 90);
	expect_value(view, "the drop", "s()", "drop:zone dragend:card");
	expect_value(view, "which reads the data", "got", "C/k1");
	expect_value(view, "dragend tells the move", "E", "move");
	expect_value(view, "no mouseup and no click", "click", "0");
}

/* The values of each event, with no effectAllowed set. */
static void
cases_values(
	struct browser_view *view)
{
	prepare(view, "act=data");
	take(view, 20, 10);
	over(view, 20, 10, 0);
	over(view, 20, 70, 0);
	expect_answer("the default operation is a copy", BROWSER_DRAG_COPY);
	expect_value(view, "the point of dragover", "P.filter(function(p){return p.indexOf('dragover:zone:')===0}).join()", "dragover:zone:20,70");
	(void)value_of(view, "window.saved=kept");
	drop(view, 20, 70);
	expect_value(view, "the values of the events", "V.join(' ; ')",
	    "drag|uninitialized|none|1|true|null|" TYPES "| ; "
	    "dragenter|all|copy|1|true|null|" TYPES "| ; "
	    "dragover|all|copy|1|true|null|" TYPES "| ; "
	    "drag|uninitialized|none|1|true|null|" TYPES "| ; "
	    "dragenter|all|copy|1|true|card|" TYPES "| ; "
	    "dragleave|all|none|1|false|zone|" TYPES "| ; "
	    "dragover|all|copy|1|true|null|" TYPES "| ; "
	    "drop|uninitialized|copy|1|true|null|" TYPES "|k1");
	expect_value(view, "the main button in each", "B.join()", "0,0,0,0,0,0,0,0");
	expect_value(view, "a kept dataTransfer is empty", "saved.types.length", "0");
}

/* A card with no data, and the places that take nothing. */
static void
cases_refused(
	struct browser_view *view)
{
	prepare(view, "0");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	expect_answer("a card with no data can go to the zone", BROWSER_DRAG_COPY);
	drop(view, 20, 70);
	expect_value(view, "and is dropped", "count('drop')+','+E", "1,copy");

	prepare(view, "act=give;onover=function(e){e.dataTransfer.dropEffect='copy'}");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	expect_answer("a dropEffect not allowed takes nothing", BROWSER_DRAG_NONE);
	(void)value_of(view, "s()");
	drop(view, 20, 70);
	expect_value(view, "leaves and ends", "s()", "dragleave:zone dragend:card");
	expect_value(view, "of none", "E+','+got", "none,");

	prepare(view, "act=give");
	take(view, 20, 10);
	over(view, 20, 110, 0);
	expect_answer("a place with no preventDefault takes nothing", BROWSER_DRAG_NONE);
	(void)value_of(view, "s()");
	drop(view, 20, 110);
	expect_value(view, "leaves and ends", "s()+','+E", "dragleave:plain dragend:card,none");

	prepare(view, "act=give");
	take(view, 20, 10);
	over(view, 20, 150, 0);
	expect_value(view, "dragenter canceled alone", "s()", "drag:card dragenter:enter dragover:enter");
	expect_answer("takes nothing", BROWSER_DRAG_NONE);
	drop(view, 20, 150);
	expect_value(view, "leaves and ends", "s()+','+E", "dragleave:enter dragend:card,none");

	prepare(view, "act=give");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	expect_answer("a move in the zone", BROWSER_DRAG_MOVE);
	(void)value_of(view, "s(),prevent='drag'");
	over(view, 20, 70, 0);
	expect_value(view, "a canceled drag", "s()", "drag:card");
	expect_answer("takes nothing", BROWSER_DRAG_NONE);
	drop(view, 20, 70);
	expect_value(view, "leaves and ends", "s()+','+E", "dragleave:zone dragend:card,none");
}

/* A drop whose listener moves the card or takes it out, and a target its listener takes out. */
static void
cases_source_gone(
	struct browser_view *view)
{
	prepare(view, "act=give;ondrop=function(){Z.appendChild(C)}");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	(void)value_of(view, "s()");
	drop(view, 20, 70);
	expect_value(view, "a card moved hears dragend", "s()", "drop:zone dragend:card");

	prepare(view, "act=give;ondrop=function(){C.remove()}");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	(void)value_of(view, "s()");
	drop(view, 20, 70);
	expect_value(view, "a card removed hears none", "s()", "drop:zone");

	prepare(view, "act=give;arm='gone'");
	take(view, 20, 10);
	over(view, 20, 270, 0);
	expect_value(view, "the target takes itself out", "s()", "drag:card dragenter:gone dragover:gone");
	expect_answer("nothing that round", BROWSER_DRAG_NONE);
	(void)value_of(view, "V.length=0");
	over(view, 20, 70, 0);
	expect_value(view, "the next over enters anew", "s()", "drag:card dragenter:zone dragover:zone");
	expect_value(view, "with no related target", "V[1]", "dragenter|move|move|1|true|null|" TYPES "|");
	end(view);
}

/* A card with text into a textarea, canceled and not, and dropped where the last over was not. */
static void
cases_insert(
	struct browser_view *view)
{
	prepare(view, "act=k1");
	take(view, 20, 10);
	over(view, 20, 190, 0);
	expect_answer("a textarea takes a copy", BROWSER_DRAG_COPY);
	drop(view, 20, 190);
	expect_value(view, "which gets the text", "T.value", "k1");
	expect_value(view, "as an insert from a drop", "I.join()", "beforeinput:insertFromDrop:ta,input:insertFromDrop:ta");

	prepare(view, "act=k1;arm='ta'");
	take(view, 20, 10);
	over(view, 20, 190, 0);
	drop(view, 20, 190);
	expect_value(view, "a canceled drop puts nothing in", "T.value+','+I.join()+','+count('drop')", ",,1");

	prepare(view, "act=k1");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	(void)value_of(view, "s()");
	drop(view, 20, 190);
	expect_value(view, "a drop elsewhere moves there first", "s()",
	    "drag:card dragenter:ta dragleave:zone dragover:ta drop:ta dragend:card");
	expect_value(view, "and the text goes in", "T.value", "k1");
}

/* The drag leaving the page, coming back, going into a frame of the same agent, and dropped outside. */
static void
cases_leave(
	struct browser_view *view)
{
	prepare(view, "act=k1");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	(void)value_of(view, "s(),V.length=0");
	(void)browser_view_drag_leave(view);
	turn(view);
	expect_value(view, "the drag leaves the view", "s()", "dragleave:zone");
	expect_value(view, "with no related target", "V.join()", "dragleave|all|none|1|false|null|text/plain|");
	over(view, 20, 70, 0);
	expect_value(view, "and comes back", "s()", "drag:card dragenter:zone dragover:zone");
	(void)browser_view_drag_over(view, 20, 70, 0, 0);
	turn(view);
	expect_value(view, "a drag not the view's own leaves", "s()", "dragleave:zone");
	expect_answer("and takes nothing", BROWSER_DRAG_NONE);
	over(view, 20, 70, 0);
	(void)value_of(view, "s()");
	over(view, -5, 70, 0);
	expect_value(view, "a point off the page leaves", "s()", "dragleave:zone");
	expect_answer("and takes nothing", BROWSER_DRAG_NONE);

	over(view, 20, 70, 0);
	(void)value_of(view, "s(),V.length=0,P.length=0");
	over(view, 110, 400, 0);
	expect_value(view, "into the frame's zone", "s()", "drag:card dragenter:fz dragleave:zone dragover:fz");
	expect_answer("which takes a copy", BROWSER_DRAG_COPY);
	expect_value(view, "at the frame's point", "P.filter(function(p){return p.indexOf('dragover:fz:')===0}).join()", "dragover:fz:10,20");
	expect_value(view, "no related target over documents", "V.map(function(v){return v.split('|')[5]}).join()", "null,null,null,null");
	drop(view, 110, 400);
	expect_value(view, "dropped there", "s()", "drop:fz dragend:card");
	expect_value(view, "where the data is read", "got", "k1");

	prepare(view, "act=k1");
	take(view, 20, 10);
	over(view, 20, 70, 0);
	(void)value_of(view, "s()");
	drop(view, -5, 70);
	expect_value(view, "a drop off the page", "s()+','+E", "dragleave:zone dragend:card,none");
}

/* A move inside an editing host takes out what was dragged, whatever the selection became. */
static void
cases_host(
	struct browser_view *view)
{
	prepare(view, "getSelection().setBaseAndExtent(K.firstChild,4,K.firstChild,7);arm='reselect'");
	take(view, 48, 230);
	over(view, 200, 230, 0);
	expect_answer("a move in the host", BROWSER_DRAG_MOVE);
	drop(view, 200, 230);
	expect_value(view, "takes out what was dragged", "spaced(K.textContent)", "aaa  cccbbb");

	prepare(view, "getSelection().setBaseAndExtent(K.firstChild,4,K.firstChild,7);arm='replace'");
	take(view, 48, 230);
	over(view, 200, 230, 0);
	drop(view, 200, 230);
	expect_value(view, "nothing else is lost", "['xyzbbb','xyz'].indexOf(spaced(K.textContent))>=0", "true");
	expect_value(view, "and nothing is deleted", "I.filter(function(i){return i.indexOf('deleteByDrag')>=0}).length", "0");
}

/* A list whose dragover moves the dragged row. */
static void
cases_list(
	struct browser_view *view)
{
	prepare(view, "0");
	take(view, 4, 310);
	over(view, 20, 335, 0);
	over(view, 20, 355, 0);
	drop(view, 20, 355);
	expect_value(view, "the first row went below the third", "order()", "r2,r3,r1");
}

/* The modifiers choose the operation. */
static void
cases_modifiers(
	struct browser_view *view)
{
	prepare(view, "act=all");
	take(view, 20, 10);
	over(view, 20, 70, BROWSER_MOD_CTRL);
	expect_answer("Ctrl copies", BROWSER_DRAG_COPY);
	over(view, 20, 70, BROWSER_MOD_SHIFT);
	expect_answer("Shift moves", BROWSER_DRAG_MOVE);
	over(view, 20, 70, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	expect_answer("Ctrl and Shift link", BROWSER_DRAG_LINK);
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
		cases_order(view);
		cases_values(view);
		cases_refused(view);
		cases_source_gone(view);
		cases_insert(view);
		cases_leave(view);
		cases_host(view);
		cases_list(view);
		cases_modifiers(view);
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
