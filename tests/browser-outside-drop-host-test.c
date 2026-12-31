/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a drag from outside the view's page: the names of its
 * types told as it comes over the view, what was dropped told before the drop,
 * the events the page hears and what they read, the text a field or an editing
 * host takes, the drag leaving and coming back, and what ends it.  The test is
 * the program: it gives the view what another program's drag brings
 * (browser_view_drag_offer) and where it is (browser_view_drag_*).
 *
 * Run from the repository's root by tests/browser-outside-drop-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page
 * (with the font web.ttf in it).  The page's face is the tree's JetBrains
 * Mono.  Prints one line per check and a summary; the last line is PASS or
 * FAIL.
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

/* The places of the page's blocks, a point in each. */
#define CARD_Y		10
#define TA_Y		110
#define IN_Y		150
#define RO_Y		180
#define HOST_Y		210
#define ZONE_Y		310

/*
 * The page.  L lists each event of a drag and its target, V the types and the
 * values of dragenter, dragover and drop, I the edits.  The zone takes every
 * drop and reads it.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"div,textarea,input{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden;resize:none}"
	"</style></head><body>"
	"<div id=card draggable=true style=\"top:0\">card one</div>"
	"<textarea id=ta style=\"top:100px\"></textarea>"
	"<input id=in style=\"top:140px\">"
	"<input id=ro readonly style=\"top:170px\">"
	"<div id=k contenteditable style=\"top:200px\">start</div>"
	"<div id=zone style=\"top:300px;height:40px\">zone here</div>"
	"<script>var L=[],V=[],I=[],got='';"
	"function $(i){return document.getElementById(i)}"
	"var C=$('card'),Z=$('zone'),T=$('ta'),N=$('in'),R=$('ro'),K=$('k');"
	"function nm(n){return n?(n.id||n.nodeName):'null'}"
	"function rec(e){var d=e.dataTransfer,t=e.type;L.push(t+':'+nm(e.target));"
	"if(d&&(t==='dragenter'||t==='dragover'||t==='drop'))"
	"V.push([t,d.effectAllowed,d.types.join(),d.getData('text/plain'),d.getData('text/html'),d.items.length].join('|'))}"
	"['dragstart','drag','dragenter','dragleave','dragover','drop','dragend'].forEach(function(t){addEventListener(t,rec,true)});"
	"C.addEventListener('dragstart',function(e){e.dataTransfer.setData('text/plain','k1')});"
	"Z.addEventListener('dragover',function(e){e.preventDefault()});"
	"Z.addEventListener('drop',function(e){e.preventDefault();var d=e.dataTransfer;"
	"got=[d.types.join(),d.getData('text/plain'),d.getData('text/html'),d.getData('text/uri-list'),"
	"d.getData('application/x-card'),d.getData('x/unknown')].join('|')});"
	"function edit(e){I.push(e.type+':'+e.inputType+':'+nm(e.target))}"
	"document.addEventListener('beforeinput',edit,true);document.addEventListener('input',edit,true);"
	"function s(){var r=L.join(' ');L.length=0;return r}"
	"function count(n){return L.filter(function(t){return t.indexOf(n+':')===0}).length}"
	"function reset(){L.length=V.length=I.length=0;got='';T.value=N.value=R.value='';K.textContent='start';"
	"getSelection().removeAllRanges()}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script>"
	"</body></html>";

/* The text and the HTML another program drags, under the names it offers them as. */
static const char *const text_types[] = { "text/plain;charset=utf-8", "text/html" };
static const struct browser_clipboard_item text_items[] = {
	{ "text/plain;charset=utf-8", "hello", 5U },
	{ "text/html", "<b>x</b> y", 10U }
};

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
static void offer_types(struct browser_view *view, const char *const *types, size_t count);
static void offer_items(struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
static void over(struct browser_view *view, float x, float y);
static void drop(struct browser_view *view, float x, float y);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases_fields(struct browser_view *view);
static void cases_zone(struct browser_view *view);
static void cases_leave(struct browser_view *view);
static void cases_refused(struct browser_view *view);
static void cases_text(struct browser_view *view);
static void cases_states(struct browser_view *view, const char *path);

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

/* Gives the view the names of the types of a drag that comes over it. */
static void
offer_types(
	struct browser_view *view,
	const char *const *types,
	size_t count)
{
	struct browser_drop offer;
	int error;

	memset(&offer, 0, sizeof(offer));
	offer.types = types;
	offer.type_count = count;
	error = browser_view_drag_offer(view, &offer);
	check(error == 0, "the types are told", error == 0 ? "0" : "an error", "0");
	turn(view);
}

/* Gives the view what was dropped. */
static void
offer_items(
	struct browser_view *view,
	const struct browser_clipboard_item *items,
	size_t count)
{
	struct browser_drop offer;
	int error;

	memset(&offer, 0, sizeof(offer));
	offer.items = items;
	offer.count = count;
	error = browser_view_drag_offer(view, &offer);
	check(error == 0, "what was dropped is told", error == 0 ? "0" : "an error", "0");
	turn(view);
}

/* The drag from outside is over a place. */
static void
over(
	struct browser_view *view,
	float x,
	float y)
{
	last_answer = 99;
	(void)browser_view_drag_over(view, x, y, 0, 0);
	turn(view);
}

/* The drag from outside is dropped at a place. */
static void
drop(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_drag_drop(view, x, y, 0, 0);
	turn(view);
}

/* T1: text and HTML into the fields and the editing host. */
static void
cases_fields(
	struct browser_view *view)
{
	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 20, TA_Y);
	expect_answer("a textarea takes a copy", BROWSER_DRAG_COPY);
	offer_items(view, text_items, 2U);
	drop(view, 20, TA_Y);
	expect_value(view, "which gets the text", "T.value", "hello");
	expect_value(view, "as an insert from a drop", "I.join()", "beforeinput:insertFromDrop:ta,input:insertFromDrop:ta");

	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 20, IN_Y);
	expect_answer("an input takes a copy", BROWSER_DRAG_COPY);
	offer_items(view, text_items, 2U);
	drop(view, 20, IN_Y);
	expect_value(view, "which gets the text", "N.value", "hello");

	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 20, RO_Y);
	expect_answer("a readonly field takes nothing", BROWSER_DRAG_NONE);
	offer_items(view, text_items, 2U);
	drop(view, 20, RO_Y);
	expect_value(view, "and gets nothing", "R.value+','+I.join()", ",");

	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 200, HOST_Y);
	expect_answer("an editing host takes a copy", BROWSER_DRAG_COPY);
	offer_items(view, text_items, 2U);
	drop(view, 200, HOST_Y);
	expect_value(view, "the HTML goes in", "K.querySelector('b')?K.querySelector('b').textContent:'no b'", "x");
	expect_value(view, "after the text there", "K.textContent", "startx y");
	expect_value(view, "one input of a drop", "I.filter(function(i){return i==='input:insertFromDrop:k'}).length", "1");
}

/* T2: every type, as the page sees it while the drag is over it and once dropped. */
static void
cases_zone(
	struct browser_view *view)
{
	static const char *const types[] = {
		"text/plain;charset=utf-8", "text/plain", "text/html", "text/uri-list", "x/unknown", "application/x-keiland-web-data"
	};
	static const char web[] = "{\"event\":{\"application/x-card\":\"C\",\"text/plain\":\"other\"}}";
	static const struct browser_clipboard_item items[] = {
		{ "application/x-keiland-web-data", web, sizeof(web) - 1U },
		{ "text/plain;charset=utf-8", "T", 1U },
		{ "text/plain", "second", 6U },
		{ "text/html", "<i>h</i>", 8U },
		{ "text/uri-list", "https://u/", 10U },
		{ "x/unknown", "zz", 2U }
	};

	prepare(view, "0");
	offer_types(view, types, 6U);
	over(view, 20, ZONE_Y);
	expect_answer("the zone takes a copy", BROWSER_DRAG_COPY);
	expect_value(view, "the types while over, and no data", "V.join(' ; ')",
	    "dragenter|all|text/plain,text/html,text/uri-list,Files|||4 ; dragover|all|text/plain,text/html,text/uri-list,Files|||4");
	offer_items(view, items, 6U);
	(void)value_of(view, "V.length=0");
	drop(view, 20, ZONE_Y);
	expect_value(view, "the drop reads them", "got", "text/plain,text/html,text/uri-list,application/x-card|T|<i>h</i>|https://u/|C|");
	expect_value(view, "with effectAllowed all", "V[0].split('|')[1]", "all");
	expect_value(view, "no drag and no dragend", "count('drag')+count('dragend')", "0");
}

/* T3: the drag leaves the view and comes back, and leaves the page's place on the way to the zone. */
static void
cases_leave(
	struct browser_view *view)
{
	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 20, ZONE_Y);
	(void)value_of(view, "s()");
	(void)browser_view_drag_leave(view);
	turn(view);
	expect_value(view, "leaving is one dragleave", "s()", "dragleave:zone");
	over(view, 20, ZONE_Y);
	expect_value(view, "the drag is over after it left", "s()", "");
	expect_answer("and nothing takes it", BROWSER_DRAG_NONE);

	offer_types(view, text_types, 2U);
	over(view, 20, ZONE_Y);
	expect_value(view, "a new offer enters anew", "s()", "dragenter:zone dragover:zone");
	over(view, -5, ZONE_Y);
	expect_value(view, "off the page it leaves", "s()", "dragleave:zone");
	over(view, 20, ZONE_Y);
	expect_value(view, "and comes back in the same drag", "s()", "dragenter:zone dragover:zone");
	offer_items(view, text_items, 2U);
	drop(view, 20, ZONE_Y);
	expect_value(view, "and is dropped", "s()+','+got.split('|')[1]", "drop:zone,hello");
}

/* T4: a drag the page is not given, and the calls that do not match it. */
static void
cases_refused(
	struct browser_view *view)
{
	static const char *const unknown[] = { "x/unknown", "image/png" };
	struct browser_drop offer;
	int error;

	prepare(view, "0");
	offer_types(view, unknown, 2U);
	over(view, 20, ZONE_Y);
	expect_value(view, "types the page is not given: no event", "s()", "");
	expect_answer("and nothing takes it", BROWSER_DRAG_NONE);

	/* A view of its own threads tells an answer only when it changes, so the one told stays. */
	(void)browser_view_drag_over(view, 20, ZONE_Y, 0, 0);
	turn(view);
	expect_answer("an over with no offer takes nothing", BROWSER_DRAG_NONE);
	expect_value(view, "and fires nothing", "s()", "");

	offer_types(view, text_types, 2U);
	last_answer = 99;
	(void)browser_view_drag_over(view, 20, ZONE_Y, 0, BROWSER_DRAG_OWN);
	turn(view);
	expect_answer("an over as the view's own takes nothing", BROWSER_DRAG_NONE);
	expect_value(view, "and fires nothing", "s()", "");
	(void)browser_view_drag_leave(view);
	turn(view);

	memset(&offer, 0, sizeof(offer));
	offer.type_count = 1U;
	error = browser_view_drag_offer(view, &offer);
	check(error == EINVAL, "a NULL list with a count is refused", error == EINVAL ? "EINVAL" : "other", "EINVAL");
}

/* T5: text that is not UTF-8 and holds a NUL, and URLs alone. */
static void
cases_text(
	struct browser_view *view)
{
	static const char *const plain[] = { "UTF8_STRING" };
	static const struct browser_clipboard_item broken[] = { { "UTF8_STRING", "x\xffy\0z", 5U } };
	static const char *const links[] = { "text/uri-list" };
	static const char list[] = "#c\r\nhttps://a/\r\n\r\nhttps://b/\r\n";
	static const struct browser_clipboard_item urls[] = { { "text/uri-list", list, sizeof(list) - 1U } };

	prepare(view, "0");
	offer_types(view, plain, 1U);
	over(view, 20, TA_Y);
	offer_items(view, broken, 1U);
	drop(view, 20, TA_Y);
	expect_value(view, "a bad byte is U+FFFD and no NUL", "T.value==='x\\ufffdyz'", "true");

	prepare(view, "0");
	offer_types(view, links, 1U);
	over(view, 20, TA_Y);
	expect_answer("URLs go into a textarea", BROWSER_DRAG_COPY);
	offer_items(view, urls, 1U);
	(void)value_of(view, "V.length=0");
	drop(view, 20, TA_Y);
	expect_value(view, "as their lines", "T.value.split('\\n').join(' ')", "https://a/ https://b/");
	expect_value(view, "and no text/plain is given", "V[0].split('|')[2]", "text/uri-list");
}

/* T6: a drag offered while the page's own is under way, a page replaced before the drop, and a second drop. */
static void
cases_states(
	struct browser_view *view,
	const char *path)
{
	prepare(view, "0");
	take(view, 20, CARD_Y);
	(void)browser_view_drag_over(view, 20, ZONE_Y, 0, BROWSER_DRAG_OWN);
	turn(view);
	(void)value_of(view, "s()");
	offer_types(view, text_types, 2U);
	expect_value(view, "the page's own drag ends first", "s()", "dragend:card");
	over(view, 20, ZONE_Y);
	expect_value(view, "then the one offered", "s()", "dragenter:zone dragover:zone");
	expect_answer("which takes a copy", BROWSER_DRAG_COPY);
	(void)browser_view_drag_leave(view);
	turn(view);

	prepare(view, "0");
	offer_types(view, text_types, 2U);
	offer_items(view, text_items, 2U);
	drop(view, 20, TA_Y);
	expect_value(view, "a drop with no move over the page puts nothing in", "T.value+','+count('drop')", ",0");

	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 20, TA_Y);
	offer_items(view, text_items, 2U);
	drop(view, 20, TA_Y);
	drop(view, 20, TA_Y);
	expect_value(view, "a second drop puts nothing more in", "T.value+','+count('drop')", "hello,1");

	prepare(view, "0");
	offer_types(view, text_types, 2U);
	over(view, 20, TA_Y);
	(void)browser_view_load(view, path);
	wait_ms(view, 800);
	offer_items(view, text_items, 2U);
	drop(view, 20, TA_Y);
	expect_value(view, "a page shown since takes nothing", "T.value+','+L.length", ",0");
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
		cases_fields(view);
		cases_zone(view);
		cases_leave(view);
		cases_refused(view);
		cases_text(view);
		cases_states(view, path);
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
