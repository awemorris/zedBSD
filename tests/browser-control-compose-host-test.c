/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for an input method composing in text controls (input and
 * textarea): the composed text stands in the value while it is composed, and
 * the events, the value and the selection at each, validity, undo, what the
 * input method reads and the drawing are checked.  The expected events and
 * states are those of Chromium for the same input, except where a comment
 * says the two differ.
 *
 *   browser-control-compose-host-test BUILD_DIR
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	1000.0
#define OUTPUT_MAX	8192
#define PATH_MAX_LEN	512
#define CONTEXT_MAX	256
#define RECTS_MAX	64

/* One rectangle of the display list. */
struct rect {
	float x;
	float y;
	float width;
	float height;
	char color[16];
};

/* Console lines captured since the last check, joined with '|'. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* The view under test and the directory its pages are written to. */
static struct browser_view *view;
static const char *page_dir;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;
static unsigned pages;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *source, const struct browser_clipboard_request *request);
static int create_view(void *stack_base);
static void load(const char *html, const char *setup);
static void settle(void);
static void press(const char *key, const char *code, const char *text, uint32_t mods);
static void type(const char *text);
static void named(const char *name);
static void undo(void);
static void redo(void);
static void ime(const char *text);
static void ime_at(const char *text, int begin, int cursor);
static void commit(const char *text);
static void click(float x, float y);
static void clear(void);
static void events(const char *label, const char *expected);
static void state(const char *label, const char *expected);
static void validity(const char *label, const char *expected);
static void truth(const char *label, int holds);
static void text_context(const char *label, const char *expected, size_t expected_cursor);
static size_t paint_rects(struct rect *rects);
static size_t count_rects(const struct rect *rects, size_t count, const char *color, float height, float width);
static void test_sequences(void);
static void test_selections(void);
static void test_endings(void);
static void test_window(void);
static void leave_window(const char *label, const char *html, const char *setup, const char *heard, const char *left, const char *typed);
static void test_maxlength(void);
static void test_maxlength_caret(void);
static void test_number(void);
static void test_forms(void);
static void test_script(void);
static void test_keys(void);
static void test_undo(void);
static void test_input_method(void);
static void test_painting(void);
static void test_candidates(void);
static float candidates_left(void);

/*
 * The page every case loads, around the case's controls and script.  The
 * control under test is the one of class h: every event it hears is written
 * with its value and selection (a number's selection is not readable).  F2
 * runs the case's next step, F3 writes the state and F4 the validity.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head>"
	"<body style='margin:0;font:16px/20px monospace'>";

static const char page_script[] =
	"<script>"
	"var h=document.querySelector('.h'),steps=[];"
	"var NAMES={compositionstart:'cs',compositionupdate:'cu',compositionend:'ce',beforeinput:'bi',input:'in',textInput:'ti',change:'ch',blur:'bl'};"
	"var TYPES={insertCompositionText:'C',insertText:'T',deleteContentBackward:'B',historyUndo:'U',historyRedo:'R'};"
	"function st(){"
	"  var v='('+h.value.split('\\n').join('/')+')';"
	"  if(typeof h.selectionStart!=='number')return v;"
	"  return v+h.selectionStart+','+h.selectionEnd+(h.selectionDirection==='backward'?'b':'');"
	"}"
	"function note(e){"
	"  if(e.type==='keydown'||e.type==='keyup'){if(e.keyCode===229)console.log(e.type==='keydown'?'kd':'ku');return;}"
	"  var s=NAMES[e.type];"
	"  if(e.type==='beforeinput'&&e.cancelable)s+='x';"
	"  if(e.inputType!==undefined)s+=':'+(TYPES[e.inputType]||e.inputType);"
	"  if(e.data!==undefined)s+='['+(e.data===null?'~':e.data)+']';"
	"  console.log(s+st());"
	"}"
	"function chk(){"
	"  var V=h.validity,f=h.form?new FormData(h.form).get(h.name):'-',b='';"
	"  if(V.tooLong)b+='L';if(V.tooShort)b+='S';if(V.patternMismatch)b+='P';if(V.valueMissing)b+='M';"
	"  if(V.typeMismatch)b+='T';if(V.badInput)b+='B';if(h.matches(':invalid'))b+='I';if(h.matches(':placeholder-shown'))b+='H';"
	"  return 'chk:'+f+':'+b+(h.textLength===undefined?'':':'+h.textLength);"
	"}"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F2'){e.preventDefault();steps.shift()();}"
	"  else if(e.key==='F3'){e.preventDefault();console.log(st());}"
	"  else if(e.key==='F4'){e.preventDefault();console.log(chk());}"
	"},true);"
	"h.focus();"
	"Object.keys(NAMES).concat(['keydown','keyup']).forEach(function(t){h.addEventListener(t,note)});";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* A button to click elsewhere. */
#define BUTTON	"<button style='position:absolute;left:300px;top:200px;width:100px;height:40px'>b</button>"

int
main(
	int argc,
	char **argv)
{
	void *stack_base;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires a scratch directory for temporary HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-control-compose-host-test BUILD_DIR\n");
		return 2;
	}
	page_dir = argv[1];
	setvbuf(stdout, NULL, _IOLBF, 0);
	setenv("XDG_DATA_HOME", page_dir, 1);

	/* Initializes the POSIX thread hooks for libbrowser. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Creates the view every case loads its page in. */
	error = create_view(stack_base);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* Runs the suites, each case in a page of its own. */
	test_sequences();
	test_selections();
	test_endings();
	test_window();
	test_maxlength();
	test_maxlength_caret();
	test_number();
	test_forms();
	test_script();
	test_keys();
	test_undo();
	test_input_method();
	test_painting();
	test_candidates();
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-control-compose-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Captures a console line written by the page. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	(void)context;
	(void)source;
	(void)level;

	/* Appends the line, separated from what is already there. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '|';
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Takes a write of the clipboard as done; nothing is read. */
static int
clipboard_cb(
	void *context,
	struct browser_view *source,
	const struct browser_clipboard_request *request)
{
	(void)context;

	/* Only a write is answered. */
	if (request->operation != BROWSER_CLIPBOARD_WRITE)
		return ENOTSUP;
	(void)browser_view_clipboard_answer(source, request->id, 0, NULL, 0);

	/* Succeeded: the write is done. */
	return 0;
}

/* Creates a focused headless view. */
static int
create_view(
	void *stack_base)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	int error;

	/* Names the fonts of the tree. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The console carries what the checks read, and the clipboard the cut. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;

	/* A small window with its fetches done at once. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;

	/* Creates the view and gives it the focus the keys need. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;
	browser_view_focus(view, 1);

	/* Succeeded: the view is ready. */
	return 0;
}

/* Writes the case's page and loads it: the controls, then the script, then the case's own lines of script. */
static void
load(
	const char *html,
	const char *setup)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	FILE *file;
	int error;

	/* Each case has a file of its own. */
	pages++;
	snprintf(path, sizeof(path), "%s/compose-%u.html", page_dir, pages);
	file = fopen(path, "wb");
	if (file == NULL) {
		failures++;
		printf("FAIL write %s\n", path);
		return;
	}
	(void)fputs(page_head, file);
	(void)fputs(html, file);
	(void)fputs(page_script, file);
	(void)fputs(setup, file);
	(void)fputs(page_tail, file);
	(void)fclose(file);

	/* Loads it by its file:// URL. */
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0) {
		failures++;
		printf("FAIL load %s (%d)\n", url, error);
		return;
	}
	settle();

	/* Lines the page wrote while it loaded are not a check's. */
	clear();
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Sends a key down and up and settles the view. */
static void
press(
	const char *key,
	const char *code,
	const char *text,
	uint32_t mods)
{
	int error;

	/* The key goes down with its text, and up without. */
	error = browser_view_key(view, key, code, text, 1, 0, mods);
	if (error == 0)
		error = browser_view_key(view, key, code, NULL, 0, 0, mods);
	if (error != 0) {
		failures++;
		printf("FAIL key %s (%d)\n", key, error);
		return;
	}
	settle();
}

/* Types lower-case letters one key at a time. */
static void
type(
	const char *text)
{
	char key[2];
	char code[8];
	size_t index;

	/* Each character is the key, its code and its text. */
	for (index = 0; text[index] != '\0'; index++) {
		key[0] = text[index];
		key[1] = '\0';
		snprintf(code, sizeof(code), "Key%c", text[index] - 'a' + 'A');
		press(key, code, key, 0U);
	}
}

/* Presses a key that has a name and writes no text. */
static void
named(
	const char *name)
{
	/* The name is also the key's code. */
	press(name, name, NULL, 0U);
}

/* Presses Ctrl+Z. */
static void
undo(void)
{
	press("z", "KeyZ", NULL, BROWSER_MOD_CTRL);
}

/* Presses Ctrl+Y. */
static void
redo(void)
{
	press("y", "KeyY", NULL, BROWSER_MOD_CTRL);
}

/* Shows an input method's composition with its cursor at the end, or cancels it when it is empty. */
static void
ime(
	const char *text)
{
	int length;

	/* The composition's caret is after its last byte. */
	length = (int)strlen(text);
	ime_at(text, length, length);
}

/* Shows an input method's composition with a chosen part, from a byte offset to the cursor. */
static void
ime_at(
	const char *text,
	int begin,
	int cursor)
{
	(void)browser_view_compose(view, text, begin, cursor);
	settle();
}

/* Commits an input method's text. */
static void
commit(
	const char *text)
{
	(void)browser_view_commit_text(view, text, 0U, 0U);
	settle();
}

/* Presses and releases the pointer's button at a place. */
static void
click(
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 0, 0U);
	settle();
}

/* Forgets what the page wrote. */
static void
clear(void)
{
	output_used = 0;
	output[0] = '\0';
}

/* Compares what the page wrote since the last check with what is expected. */
static void
events(
	const char *label,
	const char *expected)
{
	int differs;

	/* Reports the case. */
	checks++;
	differs = strcmp(output, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		clear();
		return;
	}
	failures++;
	printf("FAIL %s:\n  got      [%s]\n  expected [%s]\n", label, output, expected);
	clear();
}

/* Asks the control's value and selection (F3, which ends no composition). */
static void
state(
	const char *label,
	const char *expected)
{
	clear();
	named("F3");
	events(label, expected);
}

/* Asks the control's validity (F4). */
static void
validity(
	const char *label,
	const char *expected)
{
	clear();
	named("F4");
	events(label, expected);
}

/* Counts a condition as a check. */
static void
truth(
	const char *label,
	int holds)
{
	checks++;
	if (holds) {
		printf("PASS %s\n", label);
		return;
	}
	failures++;
	printf("FAIL %s\n", label);
}

/* Compares what an input method reads around the caret with what is expected. */
static void
text_context(
	const char *label,
	const char *expected,
	size_t expected_cursor)
{
	char context[CONTEXT_MAX];
	size_t cursor;
	unsigned hints;
	int purpose;
	int has;
	int differs;

	/* The text of the control and the caret's place in it, in bytes. */
	cursor = 0;
	purpose = 0;
	hints = 0;
	context[0] = '\0';
	has = browser_view_text_context(view, context, sizeof(context), &cursor, &purpose, &hints);
	differs = strcmp(context, expected);
	checks++;
	if (has == 1 && differs == 0 && cursor == expected_cursor) {
		printf("PASS %s\n", label);
		return;
	}
	failures++;
	printf("FAIL %s: got %d [%s] %zu expected [%s] %zu\n", label, has, context, cursor, expected, expected_cursor);
}

/* Reads the rectangles of the display list. */
static size_t
paint_rects(
	struct rect *rects)
{
	char *text;
	char *line;
	char *next;
	size_t length;
	size_t count;
	int fields;
	int error;

	/* The dump of what is painted now. */
	text = NULL;
	length = 0;
	error = browser_view_dump(view, BROWSER_DUMP_PAINT, &text, &length);
	if (error != 0 || text == NULL)
		return 0;

	/* One line a rectangle. */
	count = 0;
	for (line = text; line != NULL && count < RECTS_MAX; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		fields = sscanf(line, "rect %f %f %f %f %15s", &rects[count].x, &rects[count].y, &rects[count].width,
		    &rects[count].height, rects[count].color);
		if (fields == 5)
			count++;
	}
	browser_free(text);

	/* Succeeded: the rectangles read. */
	return count;
}

/* Counts the rectangles of a color with a height and a width (either unless it is negative), to half a pixel. */
static size_t
count_rects(
	const struct rect *rects,
	size_t count,
	const char *color,
	float height,
	float width)
{
	size_t index;
	size_t found;
	int differs;

	/* Each one that has the color, height and width. */
	found = 0;
	for (index = 0; index < count; index++) {
		differs = strcmp(rects[index].color, color);
		if (differs != 0)
			continue;
		if (height >= 0.0f && (rects[index].height < height - 0.5f || rects[index].height > height + 0.5f))
			continue;
		if (width >= 0.0f && (rects[index].width < width - 0.5f || rects[index].width > width + 0.5f))
			continue;
		found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Tests the order of the events and the value and selection at each, over three updates, the commit and a key. */
static void
test_sequences(void)
{
	/* An empty field. */
	load("<input class=h>", "");
	ime("k");
	events("empty-1", "kd|cs[]()0,0|cu[k]()0,0|bi:C[k]()0,0|in:C[k](k)1,1|ku");
	ime("kn");
	events("empty-2", "kd|cu[kn](k)0,1|bi:C[kn](k)0,1|in:C[kn](kn)2,2|ku");
	ime("knj");
	events("empty-3", "kd|cu[knj](kn)0,2|bi:C[knj](kn)0,2|in:C[knj](knj)3,3|ku");
	commit("H");
	events("empty-commit", "kd|cu[H](knj)0,3|bi:C[H](knj)0,3|ti[H](knj)0,3|in:C[H](H)1,1|ce[H](H)1,1|ku");
	type("x");
	events("empty-type", "bix:T[x](H)1,1|ti[x](H)1,1|in:T[x](Hx)2,2");

	/* The middle of a value. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime("k");
	events("middle-1", "kd|cs[](abcd)2,2|cu[k](abcd)2,2|bi:C[k](abcd)2,2|in:C[k](abkcd)3,3|ku");
	ime("kn");
	events("middle-2", "kd|cu[kn](abkcd)2,3|bi:C[kn](abkcd)2,3|in:C[kn](abkncd)4,4|ku");
	commit("H");
	events("middle-commit", "kd|cu[H](abkncd)2,4|bi:C[H](abkncd)2,4|ti[H](abkncd)2,4|in:C[H](abHcd)3,3|ce[H](abHcd)3,3|ku");
	type("x");
	events("middle-type", "bix:T[x](abHcd)3,3|ti[x](abHcd)3,3|in:T[x](abHxcd)4,4");

	/* A textarea, after its line break. */
	load("<textarea class=h>ab\ncd</textarea>", "h.setSelectionRange(3,3);");
	ime("k");
	events("area-1", "kd|cs[](ab/cd)3,3|cu[k](ab/cd)3,3|bi:C[k](ab/cd)3,3|in:C[k](ab/kcd)4,4|ku");
	ime("kn");
	events("area-2", "kd|cu[kn](ab/kcd)3,4|bi:C[kn](ab/kcd)3,4|in:C[kn](ab/kncd)5,5|ku");
	commit("H");
	events("area-commit", "kd|cu[H](ab/kncd)3,5|bi:C[H](ab/kncd)3,5|ti[H](ab/kncd)3,5|in:C[H](ab/Hcd)4,4|ce[H](ab/Hcd)4,4|ku");
	type("x");
	state("area-type", "(ab/Hxcd)5,5");
}

/* Tests a selection taken over, cancelling, the same text committed and an input method's clause. */
static void
test_selections(void)
{
	/* A selection is replaced in one step. */
	load("<input class=h value=abcdef>", "h.setSelectionRange(2,4);");
	ime("k");
	events("range-1", "kd|cs[cd](abcdef)2,4|cu[k](abcdef)2,4|bi:C[k](abcdef)2,4|in:C[k](abkef)3,3|ku");
	ime("kn");
	events("range-2", "kd|cu[kn](abkef)2,3|bi:C[kn](abkef)2,3|in:C[kn](abknef)4,4|ku");
	commit("H");
	events("range-commit", "kd|cu[H](abknef)2,4|bi:C[H](abknef)2,4|ti[H](abknef)2,4|in:C[H](abHef)3,3|ce[H](abHef)3,3|ku");

	/* A backward selection keeps its direction until the composition takes it; cancelling does not bring it back. */
	load("<input class=h value=abcdef>", "h.setSelectionRange(2,4,'backward');");
	ime("k");
	events("rangeback-1", "kd|cs[cd](abcdef)2,4b|cu[k](abcdef)2,4b|bi:C[k](abcdef)2,4b|in:C[k](abkef)3,3|ku");
	ime("");
	events("rangeback-cancel", "kd|cu[](abkef)2,3|bi:C[](abkef)2,3|ti[](abef)2,2|in:C[~](abef)2,2|ce[](abef)2,2|ku");
	type("x");
	state("rangeback-type", "(abxef)3,3");

	/* Cancelling a composition of two updates. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime("k");
	ime("kn");
	clear();
	ime("");
	events("cancel", "kd|cu[](abkncd)2,4|bi:C[](abkncd)2,4|ti[](abcd)2,2|in:C[~](abcd)2,2|ce[](abcd)2,2|ku");

	/* The text that was composed is committed with every event all the same. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime("kn");
	clear();
	commit("kn");
	events("samecommit", "kd|cu[kn](abkncd)2,4|bi:C[kn](abkncd)2,4|ti[kn](abkncd)2,4|in:C[kn](abkncd)4,4|ce[kn](abkncd)4,4|ku");

	/* The same text with its cursor where it is tells the page nothing (Chromium tells it again), and no text without a composition nothing either. */
	load("<input class=h>", "");
	ime("kn");
	clear();
	ime("kn");
	events("unchanged", "");
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime("");
	events("nothing", "");
	state("nothing-value", "(abcd)2,2");

	/* A clause: the cursor or the chosen part moves, and the whole composed text is selected while it is told. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime_at("knj", 1, 1);
	events("clause-1", "kd|cs[](abcd)2,2|cu[knj](abcd)2,2|bi:C[knj](abcd)2,2|in:C[knj](abknjcd)3,3|ku");
	ime_at("knj", 2, 2);
	events("clause-2", "kd|cu[knj](abknjcd)2,5|bi:C[knj](abknjcd)2,5|in:C[knj](abknjcd)4,4|ku");
	ime_at("knj", 0, 2);
	events("clause-3", "kd|cu[knj](abknjcd)2,5|bi:C[knj](abknjcd)2,5|in:C[knj](abknjcd)2,4|ku");
	ime_at("knj", 0, 0);
	events("clause-4", "kd|cu[knj](abknjcd)2,5|bi:C[knj](abknjcd)2,5|in:C[knj](abknjcd)2,2|ku");
	commit("H");
	events("clause-commit", "kd|cu[H](abknjcd)2,5|bi:C[H](abknjcd)2,5|ti[H](abknjcd)2,5|in:C[H](abHcd)3,3|ce[H](abHcd)3,3|ku");

	/* A commit without a composition goes in as typing does. */
	load("<input class=h value=abcdef>", "h.setSelectionRange(2,4);");
	commit("H");
	events("justcommit", "kd|bix:T[H](abcdef)2,4|ti[H](abcdef)2,4|in:T[H](abHef)3,3|ku");
}

/* Tests what ends a composition from outside: the focus moving, a press, a key. */
static void
test_endings(void)
{
	/* Leaving the field: the end of the composition, the change and the blur, and no edit. */
	load("<input class=h value=abcd>" BUTTON, "h.setSelectionRange(2,2);");
	ime("k");
	ime("kn");
	clear();
	click(340.0f, 220.0f);
	events("blur", "ce[kn](abkncd)4,4|ch(abkncd)4,4|bl(abkncd)4,4");

	/* A cancelled composition leaves nothing to change. */
	load("<input class=h value=ab>" BUTTON, "h.setSelectionRange(2,2);");
	ime("k");
	ime("");
	clear();
	click(340.0f, 220.0f);
	events("cancel-blur", "bl(ab)2,2");

	/* A value composed back to what it was is not a change either. */
	load("<input class=h value=ab>" BUTTON, "h.setSelectionRange(0,2);");
	ime("k");
	commit("ab");
	clear();
	click(340.0f, 220.0f);
	events("changeback", "bl(ab)2,2");

	/* A press in the field ends the composition (Chromium keeps it under CDP), and typing goes where it was pressed. */
	load("<input class=h value=abcd style='position:absolute;left:0;top:0;width:300px;height:40px'>", "h.setSelectionRange(4,4);");
	ime("k");
	ime("kn");
	clear();
	click(2.0f, 20.0f);
	events("press", "ce[kn](abcdkn)6,6");
	type("x");
	state("press-type", "(xabcdkn)1,1");

	/* A key ends it too (Chromium keeps it), and types after the composed text. */
	load("<input class=h value=ab>", "h.setSelectionRange(1,1);");
	ime("k");
	clear();
	type("x");
	events("key", "ce[k](akb)2,2|bix:T[x](akb)2,2|ti[x](akb)2,2|in:T[x](akxb)3,3");

	/* Leaving in a clause puts the caret at the end of the composed text (Chromium keeps the clause selected). */
	load("<input class=h value=abcd>" BUTTON, "h.setSelectionRange(2,2);");
	ime_at("knj", 0, 2);
	clear();
	click(340.0f, 220.0f);
	events("clause-blur", "ce[knj](abknjcd)5,5|ch(abknjcd)5,5|bl(abknjcd)5,5");

	/* A textInput listener that leaves the field and moves the caret keeps the composed text, and the committed one does not go in as well. */
	load("<input class=h value=ab>",
	     "h.setSelectionRange(2,2);"
	     "h.addEventListener('textInput',function(e){if(e.data==='K'){h.blur();h.setSelectionRange(0,0);}});");
	ime("kn");
	commit("K");
	state("offer-blur", "(abkn)0,0");
}

/*
 * Tests the program's window losing the focus while a text is composed: the
 * text stays in the field once.  Chromium keeps the same value, and tells
 * the end of the composition after the blur instead of before it.
 */
static void
test_window(void)
{
	uint64_t session;

	/* A field, a field of several lines and an editing host. */
	leave_window("window-input",
	    "<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);",
	    "ce[kn](abkncd)4,4|ch(abkncd)4,4|bl(abkncd)4,4",
	    "(abkncd)4,4",
	    "(abknxcd)5,5");
	leave_window("window-textarea",
	    "<textarea class=h>abcd</textarea>",
	    "h.setSelectionRange(2,2);",
	    "ce[kn](abkncd)4,4|ch(abkncd)4,4|bl(abkncd)4,4",
	    "(abkncd)4,4",
	    "(abknxcd)5,5");
	leave_window("window-host",
	    "<div class=h contenteditable>abcd</div>",
	    "Object.defineProperty(h,'value',{get:function(){return h.textContent}});getSelection().collapse(h.firstChild,2);",
	    "ce[kn](abkncd)|bl(abkncd)",
	    "(abkncd)",
	    "(abknxcd)");

	/* The text committed before the focus goes ends the composition, and nothing more goes in. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime("kn");
	session = browser_view_text_session(view);
	clear();
	(void)browser_view_commit_text_in(view, session, "kn", 0U, 0U);
	(void)browser_view_focus(view, 0);
	settle();
	events("window-commit-first",
	    "kd|cu[kn](abkncd)2,4|bi:C[kn](abkncd)2,4|ti[kn](abkncd)2,4|in:C[kn](abkncd)4,4|ce[kn](abkncd)4,4|ku|ch(abkncd)4,4|bl(abkncd)4,4");
	(void)browser_view_focus(view, 1);
	settle();
	state("window-commit-first-value", "(abkncd)4,4");
}

/*
 * Composes a text in the control of class h and takes the window's focus
 * away: checks what the page heard, that the same text committed late by the
 * input method and an empty composed text change nothing, and where typing
 * goes on when the focus is back.
 */
static void
leave_window(
	const char *label,
	const char *html,
	const char *setup,
	const char *heard,
	const char *left,
	const char *typed)
{
	uint64_t session;
	uint64_t now;

	/* The text, composed. */
	load(html, setup);
	ime("k");
	ime("kn");
	session = browser_view_text_session(view);
	clear();

	/* The focus goes, and the composition ends with its text in the value. */
	(void)browser_view_focus(view, 0);
	settle();
	events(label, heard);
	now = browser_view_text_session(view);
	truth("window-session", now != session);

	/* What the input method was told to commit in the session before goes in no second time. */
	(void)browser_view_commit_text_in(view, session, "kn", 0U, 0U);
	(void)browser_view_compose(view, "", -1, -1);
	settle();
	events("window-late", "");

	/* The focus is back: the text is there once, and typing goes on after it. */
	(void)browser_view_focus(view, 1);
	settle();
	clear();
	state("window-back", left);
	type("x");
	state("window-typed", typed);
}

/* Tests maxlength: a composition may go past it, and the commit cuts it. */
static void
test_maxlength(void)
{
	/* One character, then a composition of two. */
	load("<input class=h maxlength=1>", "");
	ime("k");
	ime("kn");
	validity("max1-over", "chk:-:LI");
	clear();
	commit("H");
	events("max1-commit", "kd|cu[H](kn)0,2|bi:C[H](kn)0,2|ti[H](kn)0,2|in:C[H](H)1,1|ce[H](H)1,1|ku");
	type("x");
	state("max1-full", "(H)1,1");

	/* The text of textInput and input is cut, that of the composition's events is not. */
	load("<input class=h maxlength=1>", "");
	ime("kn");
	validity("max1two-over", "chk:-:LI");
	clear();
	commit("kn");
	events("max1two-commit", "kd|cu[kn](kn)0,2|bi:C[kn](kn)0,2|ti[k](kn)0,2|in:C[k](k)1,1|ce[kn](k)1,1|ku");
	validity("max1two-after", "chk:-:");

	/* A value that already is past maxlength takes nothing. */
	load("<input class=h maxlength=2 value=abcd>", "h.setSelectionRange(4,4);");
	ime("k");
	validity("maxold-over", "chk:-:LI");
	clear();
	commit("H");
	events("maxold-commit", "kd|cu[H](abcdk)4,5|bi:C[H](abcdk)4,5|ti[](abcdk)4,5|in:C[](abcd)4,4|ce[H](abcd)4,4|ku");

	/* Leaving a field past maxlength commits the composition, cut, before it blurs. */
	load("<textarea class=h maxlength=3>ab</textarea>" BUTTON, "h.setSelectionRange(2,2);");
	ime("knj");
	clear();
	click(340.0f, 220.0f);
	events("areamax-blur", "cu[knj](abknj)2,5|bi:C[knj](abknj)2,5|ti[k](abknj)2,5|in:C[k](abk)3,3|ce[knj](abk)3,3|ch(abk)3,3|bl(abk)3,3");

	load("<input class=h maxlength=3 value=ab>" BUTTON, "h.setSelectionRange(1,1);");
	ime("knj");
	clear();
	click(340.0f, 220.0f);
	events("max3-blur", "cu[knj](aknjb)1,4|bi:C[knj](aknjb)1,4|ti[k](aknjb)1,4|in:C[k](akb)2,2|ce[knj](akb)2,2|ch(akb)2,2|bl(akb)2,2");
}

/*
 * Where a commit cut by maxlength leaves the caret: after the text that went
 * in, as typing cut by maxlength does.  Chromium leaves it further on (at 3,
 * 2 and 4 in the cases below, the uncut length clamped to the value's).
 */
static void
test_maxlength_caret(void)
{
	load("<input class=h maxlength=3 value=ab>", "h.setSelectionRange(1,1);");
	ime("knj");
	validity("max3-over", "chk:-:LI");
	clear();
	commit("knj");
	events("max3-commit", "kd|cu[knj](aknjb)1,4|bi:C[knj](aknjb)1,4|ti[k](aknjb)1,4|in:C[k](akb)2,2|ce[knj](akb)2,2|ku");
	validity("max3-after", "chk:-:");

	load("<input class=h maxlength=2 value=ab>", "h.setSelectionRange(1,1);");
	ime("knj");
	clear();
	commit("knj");
	events("maxfull-commit", "kd|cu[knj](aknjb)1,4|bi:C[knj](aknjb)1,4|ti[](aknjb)1,4|in:C[](ab)1,1|ce[knj](ab)1,1|ku");

	load("<input class=h maxlength=4 value=abcd>", "h.setSelectionRange(1,3);");
	ime("knj");
	clear();
	commit("knj");
	events("maxrange-commit", "kd|cu[knj](aknjd)1,4|bi:C[knj](aknjd)1,4|ti[kn](aknjd)1,4|in:C[kn](aknd)3,3|ce[knj](aknd)3,3|ku");
}

/* Tests a number field: it takes any composed text, and the commit filters it. */
static void
test_number(void)
{
	/* Digits composed and committed. */
	load("<form><input class=h name=q type=number value=12></form>", "");
	ime("3");
	events("number-1", "kd|cs[](12)|cu[3](12)|bi:C[3](12)|in:C[3](312)|ku");
	validity("number-1-valid", "chk:312:");
	ime("34");
	clear();
	commit("34");
	events("number-commit", "kd|cu[34](3412)|bi:C[34](3412)|ti[34](3412)|in:C[34](3412)|ce[34](3412)|ku");

	/* What a number cannot hold is a bad input while composed and is dropped by the commit. */
	load("<form><input class=h name=q type=number value=12></form>", "");
	ime("k");
	events("numberbad-1", "kd|cs[](12)|cu[k](12)|bi:C[k](12)|in:C[k]()|ku");
	validity("numberbad-1-valid", "chk::BI");
	commit("k");
	events("numberbad-commit", "kd|cu[k]()|bi:C[k]()|ti[]()|in:C[](12)|ce[k](12)|ku");
	validity("numberbad-after", "chk:12:");

	/* Full-width digits are turned into digits by the commit. */
	load("<input class=h type=number>", "");
	ime("\xef\xbc\x91\xef\xbc\x92");
	validity("numwide-composed", "chk:-:BI");
	clear();
	commit("\xef\xbc\x91\xef\xbc\x92");
	state("numwide-commit", "(12)");
}

/* Tests that validity, the form data, styles and layout follow the composed text. */
static void
test_forms(void)
{
	/* A required field with a placeholder. */
	load("<form><input class=h name=q required placeholder=pp></form>", "");
	validity("required-empty", "chk::MIH");
	ime("k");
	validity("required-composed", "chk:k:");
	ime("");
	validity("required-cancelled", "chk::MIH");

	/* A pattern. */
	load("<form><input class=h name=q pattern='[a-z]*' value=ab></form>", "");
	validity("pattern-before", "chk:ab:");
	ime("K");
	validity("pattern-composed", "chk:Kab:PI");
	commit("q");
	validity("pattern-commit", "chk:qab:");

	/* A minimum length, which what the user put in can be too short for. */
	load("<form><input class=h name=q minlength=3></form>", "");
	ime("k");
	validity("minlength-composed", "chk:k:SI");
	commit("H");
	validity("minlength-commit", "chk:H:SI");

	/* A type that checks its value. */
	load("<form><input class=h name=q type=email></form>", "");
	ime("k");
	validity("email-composed", "chk:k:TI");
	commit("H");
	validity("email-commit", "chk:H:TI");

	/* A textarea, with its textLength. */
	load("<form><textarea class=h name=q required placeholder=pp></textarea></form>", "");
	validity("area-empty", "chk::MIH:0");
	ime("k");
	validity("area-composed", "chk:k::1");
	commit("H");
	validity("area-commit", "chk:H::1");

	/* :placeholder-shown in a style sheet. */
	load("<style>.h{width:150px}.h:not(:placeholder-shown){width:77px}</style><input class=h placeholder=pp>",
	    "steps=[function(){console.log(getComputedStyle(h).width)},function(){console.log(getComputedStyle(h).width)},"
	    "function(){console.log(getComputedStyle(h).width)}];");
	named("F2");
	events("style-empty", "150px");
	ime("k");
	clear();
	named("F2");
	events("style-composed", "77px");
	ime("");
	clear();
	named("F2");
	events("style-cancelled", "150px");

	/* A textarea too narrow for the text: it scrolls to the caret (six characters a line, four lines of 20px in a box of one). */
	load("<textarea class=h rows=1 style='width:60px;height:20px;padding:0;border:0;font:16px/20px monospace'></textarea>",
	    "steps=[function(){console.log(h.scrollHeight+' '+h.scrollTop)},function(){console.log(h.scrollHeight+' '+h.scrollTop)}];");
	ime("abcdefghijklmnopqrst");
	clear();
	named("F2");
	events("scroll-composed", "80 60");
	ime("");
	clear();
	named("F2");
	events("scroll-cancelled", "20 0");

	/* dir=auto follows the composed text. */
	load("<input class=h dir=auto>", "steps=[function(){console.log(getComputedStyle(h).direction)}];");
	ime("\xd7\x90");
	clear();
	named("F2");
	events("dirauto", "rtl");

	/* A clone holds the composed text, and a script's selection does not move the composition. */
	load("<input class=h value=ab>", "h.setSelectionRange(1,1);steps=[function(){console.log(h.cloneNode().value);h.select();console.log(st())}];");
	ime("kn");
	clear();
	named("F2");
	events("clone", "aknb|(aknb)0,4");
	ime("knj");
	events("clone-update", "kd|cu[knj](aknb)1,3|bi:C[knj](aknb)1,3|in:C[knj](aknjb)4,4|ku");
	commit("H");
	events("clone-commit", "kd|cu[H](aknjb)1,4|bi:C[H](aknjb)1,4|ti[H](aknjb)1,4|in:C[H](aHb)2,2|ce[H](aHb)2,2|ku");
}

/* Tests what a script does during a composition. */
static void
test_script(void)
{
	/* The same value assigned: the composition goes on. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.value=h.value;console.log('set'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("setsame", "set(abkncd)4,4");
	ime("knj");
	events("setsame-update", "kd|cu[knj](abkncd)2,4|bi:C[knj](abkncd)2,4|in:C[knj](abknjcd)5,5|ku");
	commit("H");
	events("setsame-commit", "kd|cu[H](abknjcd)2,5|bi:C[H](abknjcd)2,5|ti[H](abknjcd)2,5|in:C[H](abHcd)3,3|ce[H](abHcd)3,3|ku");

	/* A different value: the composed text is gone, the end is told at once (Chromium tells none), and the next update starts a new composition. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.value='zz';console.log('set'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("setvalue", "set(zz)2,2|ce[](zz)2,2");
	ime("knj");
	events("setvalue-update", "kd|cs[](zz)2,2|cu[knj](zz)2,2|bi:C[knj](zz)2,2|in:C[knj](zzknj)5,5|ku");
	commit("H");
	events("setvalue-commit", "kd|cu[H](zzknj)2,5|bi:C[H](zzknj)2,5|ti[H](zzknj)2,5|in:C[H](zzH)3,3|ce[H](zzH)3,3|ku");

	/* The same value assigned by a listener of input. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);h.addEventListener('input',function(){h.value=h.value});");
	ime("k");
	ime("kn");
	clear();
	commit("H");
	events("setinput-same", "kd|cu[H](abkncd)2,4|bi:C[H](abkncd)2,4|ti[H](abkncd)2,4|in:C[H](abHcd)3,3|ce[H](abHcd)3,3|ku");

	/* A value assigned by a listener of beforeinput or compositionupdate: the text goes in where the selection then is. */
	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);var n=0;h.addEventListener('beforeinput',function(){if(++n===2)h.value='zz'});");
	ime("k");
	clear();
	ime("kn");
	events("setbefore", "kd|cu[kn](abkcd)2,3|bi:C[kn](abkcd)2,3|in:C[kn](zzkn)4,4|ku");
	commit("H");
	events("setbefore-commit", "kd|cu[H](zzkn)2,4|bi:C[H](zzkn)2,4|ti[H](zzkn)2,4|in:C[H](zzH)3,3|ce[H](zzH)3,3|ku");

	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);var n=0;h.addEventListener('compositionupdate',function(){if(++n===2)h.value='zz'});");
	ime("k");
	clear();
	ime("kn");
	events("setupdate", "kd|cu[kn](abkcd)2,3|bi:C[kn](zz)2,2|in:C[kn](zzkn)4,4|ku");

	/* A selection a script moves does not move the composition. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.setSelectionRange(0,1);console.log('sel'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("select", "sel(abkncd)0,1");
	ime("knj");
	events("select-update", "kd|cu[knj](abkncd)2,4|bi:C[knj](abkncd)2,4|in:C[knj](abknjcd)5,5|ku");

	/* setRangeText and a reset change the value: the composition ends there. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.setRangeText('Q',0,1);console.log('rt'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("rangetext", "rt(Qbkncd)4,4|ce[](Qbkncd)4,4");
	ime("knj");
	events("rangetext-update", "kd|cs[](Qbkncd)4,4|cu[knj](Qbkncd)4,4|bi:C[knj](Qbkncd)4,4|in:C[knj](Qbknknjcd)7,7|ku");

	load("<form><input class=h value=abcd></form>", "h.setSelectionRange(2,2);steps=[function(){h.form.reset();console.log('re'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("reset", "re(abcd)4,4|ce[](abcd)4,4");
	ime("knj");
	events("reset-update", "kd|cs[](abcd)4,4|cu[knj](abcd)4,4|bi:C[knj](abcd)4,4|in:C[knj](abcdknj)7,7|ku");

	/* A field made read-only keeps the text and takes no more of the input method (the end is told at once, which Chromium does not). */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.readOnly=true;console.log('ro'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("readonly", "ro(abkncd)4,4|ce[kn](abkncd)4,4");
	ime("knj");
	commit("H");
	events("readonly-after", "");

	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.disabled=true}];");
	ime("kn");
	named("F2");
	ime("knj");
	commit("H");
	state("disabled", "(abkncd)4,4");

	/* Another type that takes text keeps the composition; a password field takes none but takes the commit. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.type='search'}];");
	ime("kn");
	named("F2");
	clear();
	ime("knj");
	events("search", "kd|cu[knj](abkncd)2,4|bi:C[knj](abkncd)2,4|in:C[knj](abknjcd)5,5|ku");

	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.type='password'}];");
	ime("kn");
	clear();
	named("F2");
	events("password-type", "ce[kn](abkncd)4,4");
	ime("knj");
	events("password-ime", "");
	commit("H");
	events("password-commit", "kd|bix:T[H](abkncd)4,4|ti[H](abkncd)4,4|in:T[H](abknHcd)5,5|ku");

	/* A password field whose type was changed to show the password composes nothing either, and takes the commit. */
	load("<input class=h type=password value=ab>", "h.type='text';");
	ime("kn");
	events("password-shown", "");
	state("password-shown-value", "(ab)0,0");
	commit("H");
	state("password-shown-commit", "(Hab)1,1");
	text_context("password-shown-context", "", 0);

	/* A field taken out of the document hears change and blur first, but no end of the composition, keeps the text and hears no more. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.remove();console.log('rm'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("remove", "ch(abkncd)4,4|bl(abkncd)4,4|rm(abkncd)4,4");
	ime("knj");
	commit("H");
	events("remove-after", "");

	/* blur() ends the composition before the change and the blur, also from a listener of input. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.blur();console.log('after'+st())}];");
	ime("kn");
	clear();
	named("F2");
	events("blur-call", "ce[kn](abkncd)4,4|ch(abkncd)4,4|bl(abkncd)4,4|after(abkncd)4,4");

	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);h.addEventListener('input',function(){h.blur()});");
	ime("kn");
	events("blur-input", "kd|cs[](abcd)2,2|cu[kn](abcd)2,2|bi:C[kn](abcd)2,2|in:C[kn](abkncd)4,4|ce[kn](abkncd)4,4|ch(abkncd)4,4|bl(abkncd)4,4");

	/* execCommand works after the composed text, which it ends (Chromium keeps composing). */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){document.execCommand('delete')}];");
	ime("kn");
	clear();
	named("F2");
	events("exec-delete", "ce[kn](abkncd)4,4|in:B[~](abkcd)3,3");

	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){document.execCommand('insertText',false,'Q')}];");
	ime("kn");
	named("F2");
	state("exec-insert", "(abknQcd)5,5");

	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);steps=[function(){h.setSelectionRange(2,4);document.execCommand('cut')}];");
	ime("kn");
	named("F2");
	state("exec-cut", "(abcd)2,2");
}

/* Tests the keys an input method's text is told between, and what their listeners do. */
static void
test_keys(void)
{
	const char *found;
	int downs;
	int ups;

	/* preventDefault of the keydown is not looked at. */
	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);h.addEventListener('keydown',function(e){if(e.keyCode===229)e.preventDefault()});");
	ime("k");
	events("prevented", "kd|cs[](abcd)2,2|cu[k](abcd)2,2|bi:C[k](abcd)2,2|in:C[k](abkcd)3,3|ku");

	/* A value set by a listener of the keydown ends the composition told so far; a new one takes the update. */
	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);var n=0;h.addEventListener('keydown',function(e){if(e.keyCode===229&&++n===2)h.value='zz'});");
	ime("k");
	clear();
	ime("kn");
	events("keydown-set", "kd|ce[](zz)2,2|cs[](zz)2,2|cu[kn](zz)2,2|bi:C[kn](zz)2,2|in:C[kn](zzkn)4,4|ku");

	/* A listener of the keydown that takes the focus away stops the composition. */
	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);h.addEventListener('keydown',function(e){if(e.keyCode===229)h.blur()});");
	ime("k");
	events("keydown-blur", "kd|bl(abcd)2,2");

	/* A password field is typed into key by key only. */
	load("<input class=h type=password value=ab>", "");
	ime("k");
	events("password-none", "");
	state("password-value", "(ab)0,0");

	/* A commit that deletes around the caret tells one key, a deletion alone none. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	ime("k");
	clear();
	(void)browser_view_commit_text(view, "H", 1U, 0U);
	settle();
	downs = 0;
	for (found = strstr(output, "kd"); found != NULL; found = strstr(found + 1, "kd"))
		downs++;
	ups = 0;
	for (found = strstr(output, "ku"); found != NULL; found = strstr(found + 1, "ku"))
		ups++;
	truth("delete-commit-keys", downs == 1 && ups == 1);
	state("delete-commit", "(aHcd)2,2");

	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	(void)browser_view_commit_text(view, "", 1U, 0U);
	settle();
	found = strstr(output, "kd");
	truth("delete-alone-keys", found == NULL);
	state("delete-alone", "(acd)1,1");
}

/* Tests that one composition is one step of undo, a cancelled one none. */
static void
test_undo(void)
{
	/* Typing and a composition after it are one step, typing after it another. */
	load("<input class=h>", "");
	type("a");
	ime("k");
	ime("kn");
	commit("H");
	type("x");
	undo();
	state("undo-after", "(aH)2,2");
	undo();
	state("undo-composed", "()0,0");
	redo();
	state("redo-composed", "(aH)2,2");

	/* A cancelled composition is no step. */
	load("<input class=h>", "");
	type("a");
	ime("k");
	ime("");
	type("x");
	undo();
	state("cancel-undo", "(a)1,1");
	undo();
	state("cancel-undo-2", "()0,0");

	/* A selection taken over comes back with the selection it had. */
	load("<input class=h value=abcdef>", "h.setSelectionRange(2,4);");
	ime("k");
	ime("kn");
	commit("H");
	undo();
	state("range-undo", "(abcdef)2,4");
	redo();
	state("range-redo", "(abHef)3,3");

	/* Cancelling a composition over a selection is its deletion (Chromium selects one character less when it is undone). */
	load("<input class=h value=abcdef>", "h.setSelectionRange(2,4);");
	ime("k");
	ime("");
	undo();
	state("rangecancel-undo", "(abcdef)2,4");

	/* One step even when a script moved the selection meanwhile (Chromium makes two). */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);steps=[function(){h.setSelectionRange(0,1)}];");
	ime("kn");
	named("F2");
	commit("H");
	undo();
	state("script-select-undo", "(abcd)2,2");

	/* Ctrl+Z while composing takes back the composition with the typing before it. */
	load("<input class=h>", "");
	type("a");
	ime("kn");
	undo();
	state("composing-undo", "()0,0");

	/* After the field was left and taken up again. */
	load("<input class=h>" BUTTON, "steps=[function(){h.focus()}];");
	type("a");
	ime("kn");
	click(340.0f, 220.0f);
	named("F2");
	undo();
	state("blur-undo", "()0,0");

	/* A field taken out and put back keeps its value: its edits before are not undone, composed or typed, whatever of the page left. */
	load("<input class=h>", "steps=[function(){var p=h.parentNode;h.remove();p.appendChild(h);h.focus()}];");
	type("ab");
	ime("k");
	named("F2");
	undo();
	state("remove-undo", "(abk)3,3");
	load("<input class=h>", "steps=[function(){var p=h.parentNode;h.remove();p.appendChild(h);h.focus()}];");
	type("ab");
	named("F2");
	undo();
	state("remove-typed-undo", "(ab)2,2");
	type("c");
	undo();
	state("remove-typed-again-undo", "(ab)2,2");
	load("<p><input class=h></p>", "steps=[function(){var p=h.parentNode;p.remove();document.body.appendChild(p);h.focus()}];");
	type("ab");
	named("F2");
	undo();
	state("remove-around-undo", "(ab)2,2");
}

/* Tests what the input method reads and the session of the text input. */
static void
test_input_method(void)
{
	uint64_t first;
	uint64_t session;
	uint64_t now;

	/* The composed text is not part of what it reads, and the caret stays. */
	load("<input class=h value=abcd>", "h.setSelectionRange(2,2);");
	text_context("context-before", "abcd", 2);
	ime("kn");
	text_context("context-composed", "abcd", 2);
	ime_at("knj", 0, 2);
	text_context("context-clause", "abcd", 2);
	commit("H");
	text_context("context-committed", "abHcd", 3);

	/* The session lasts over the composition's own updates, the commit and the same value assigned. */
	load("<input class=h value=abcd>",
	    "h.setSelectionRange(2,2);steps=[function(){h.value=h.value},function(){h.value='zz'}];");
	session = browser_view_text_session(view);
	ime("k");
	ime("kn");
	named("F2");
	now = browser_view_text_session(view);
	truth("session-updates", now == session);
	commit("H");
	now = browser_view_text_session(view);
	truth("session-commit", now == session);
	ime("k");
	named("F2");
	now = browser_view_text_session(view);
	truth("session-script-value", now != session);

	/* A press in the field starts a new one. */
	load("<input class=h value=abcd style='position:absolute;left:0;top:0;width:300px;height:40px'>", "h.setSelectionRange(2,2);");
	ime("kn");
	session = browser_view_text_session(view);
	click(2.0f, 20.0f);
	now = browser_view_text_session(view);
	truth("session-press", now != session);

	/*
	 * An iframe's field whose value a script sets while it is composed, then
	 * a press in the page's own field: a new session each time, and the text
	 * of the old one goes to neither field.
	 */
	load("<input class=h value=A style='position:absolute;left:10px;top:10px;width:120px;height:20px'>"
	    "<iframe style='position:absolute;left:10px;top:60px;width:300px;height:60px;border:0' srcdoc=\""
	    "<body style='margin:0'><input id=p value=xy style='position:absolute;left:10px;top:10px;width:120px;height:20px'>"
	    "<script>var n=0;p.addEventListener('input',function(){if(n++<1)p.value='xy'})</script>\"></iframe>",
	    "");
	click(40.0f, 80.0f);
	first = browser_view_text_session(view);
	ime("kn");
	settle();
	session = browser_view_text_session(view);
	truth("session-frame-script-value", session != first);
	click(40.0f, 20.0f);
	now = browser_view_text_session(view);
	truth("session-frame-to-page", now != session && now != first);
	(void)browser_view_commit_text_in(view, session, "H", 0U, 0U);
	settle();
	state("session-frame-old-commit", "(A)1,1");
}

/* Tests the drawing: the underline, the thicker one of the chosen part, the caret and no highlight. */
static void
test_painting(void)
{
	struct rect rects[RECTS_MAX];
	size_t count;
	size_t found;
	size_t index;
	float first;
	float top;
	float second;

	/* One ground as wide as the composed text (9.6px a character), no underline, and the caret after it in the ground's ink. */
	load("<input class=h style='color:#123456;border:0;padding:0;outline:0;width:300px;height:20px;font:16px/20px monospace'>",
	    "");
	ime("knj");
	count = paint_rects(rects);
	found = count_rects(rects, count, "#ffb6d2f5", -1.0f, 28.8f);
	truth("paint-ground", found == 1);
	found = count_rects(rects, count, "#ff123456", 1.0f, 28.8f);
	truth("paint-no-underline", found == 0);
	found = count_rects(rects, count, "#ff2563eb", -1.0f, -1.0f);
	truth("paint-no-clause", found == 0);
	found = 0;
	for (index = 0; index < count; index++) {
		if (strcmp(rects[index].color, "#ff1f2328") == 0 && rects[index].width < 1.5f && rects[index].height > 10.0f &&
		    rects[index].x > 28.0f && rects[index].x < 29.6f)
			found++;
	}
	truth("paint-caret", found == 1);

	/* A chosen part stands on the focus ground over the whole, and the selection of it is not highlighted. */
	ime_at("knj", 0, 2);
	count = paint_rects(rects);
	found = count_rects(rects, count, "#ffb6d2f5", -1.0f, 28.8f);
	truth("paint-clause-whole", found == 1);
	found = count_rects(rects, count, "#ff2563eb", -1.0f, 19.2f);
	truth("paint-clause-ground", found == 1);
	found = 0;
	for (index = 0; index < count; index++) {
		if (strcmp(rects[index].color, "#59338fff") == 0)
			found++;
	}
	truth("paint-clause-no-highlight", found == 0);

	/* Committed, there is no ground, and a selection is highlighted again. */
	load("<input class=h style='color:#123456;border:0;padding:0;outline:0;width:300px;height:20px;font:16px/20px monospace'>",
	    "steps=[function(){h.select()}];");
	ime("knj");
	commit("knj");
	named("F2");
	count = paint_rects(rects);
	found = count_rects(rects, count, "#ffb6d2f5", -1.0f, -1.0f);
	truth("paint-committed", found == 0);
	found = 0;
	for (index = 0; index < count; index++) {
		if (strcmp(rects[index].color, "#59338fff") == 0)
			found++;
	}
	truth("paint-highlight", found == 1);

	/* A textarea puts the composed text on its ground on each line it wraps to. */
	load("<textarea class=h style='color:#123456;border:0;padding:0;outline:0;width:50px;height:100px;font:16px/20px monospace'></textarea>",
	    "");
	ime("abcdefgh");
	count = paint_rects(rects);
	first = -1.0f;
	second = -1.0f;
	top = -1.0f;
	found = 0;
	for (index = 0; index < count; index++) {
		if (strcmp(rects[index].color, "#ffb6d2f5") != 0)
			continue;
		found++;
		if (found == 1) {
			first = rects[index].y + rects[index].height;
		} else if (found == 2) {
			top = rects[index].y;
			second = rects[index].y + rects[index].height;
		}
	}

	/* The rows are 20px apart, the second's ground starting no higher than the first's ends. */
	truth("paint-two-lines", found == 2 && second - first > 19.0f && second - first < 21.0f && top > first - 0.1f);

	/* A password field shows no composition. */
	load("<input class=h type=password style='color:#123456;border:0;padding:0;outline:0;width:300px;height:20px'>", "");
	ime("knj");
	count = paint_rects(rects);
	found = count_rects(rects, count, "#ffb6d2f5", -1.0f, -1.0f);
	truth("paint-password", found == 0);
}

/*
 * Tests where an input method's candidates open: at the start of the part
 * being converted, which stays while the candidates' lengths differ and moves
 * with the part, in a field, a textarea and an editing host.
 */
static void
test_candidates(void)
{
	static const char *const places[] = {
		"<input class=h value=ab style='width:300px'>",
		"<textarea class=h style='width:300px;height:100px'>ab</textarea>",
		"<div class=h contenteditable style='width:300px;height:100px'>ab</div>",
		"<input class=h value=ab style='width:80px'>"
	};
	char label[64];
	float before;
	float first;
	float longer;
	float second;
	float reading;
	size_t index;

	/* Each kind of place, and a field narrower than what is converted in it. */
	for (index = 0; index < sizeof(places) / sizeof(places[0]); index++) {
		load(places[index], "if(h.setSelectionRange)h.setSelectionRange(2,2);else getSelection().collapse(h.firstChild,2);");
		before = candidates_left();

		/* The reading has the caret at its end. */
		ime("xxxx");
		reading = candidates_left();

		/* Two candidates of one part, of other lengths. */
		ime_at("yyyy", 0, 2);
		first = candidates_left();
		ime_at("yyyyyy", 0, 4);
		longer = candidates_left();

		/* The part after it. */
		ime_at("yyyyyy", 4, 6);
		second = candidates_left();
		printf("  candidates %u: before %.1f reading %.1f first %.1f longer %.1f second %.1f\n",
		       (unsigned)index, (double)before, (double)reading, (double)first, (double)longer, (double)second);

		/* The start stays, and the next part is further on. */
		snprintf(label, sizeof(label), "candidates-start-%u", (unsigned)index);
		truth(label, first == before);
		snprintf(label, sizeof(label), "candidates-stay-%u", (unsigned)index);
		truth(label, longer == first);
		snprintf(label, sizeof(label), "candidates-next-%u", (unsigned)index);
		truth(label, second > first && reading > first);
		ime("");
	}

	/* A part far wider than its field: its start shows, at the field's left. */
	load("<input class=h style='border:0;padding:0;width:40px'>", "");
	ime_at("yyyyyyyyyyyyyyyyyyyy", 2, 20);
	first = candidates_left();
	truth("candidates-wide", first >= 0.0f && first < 1.0f);
}

/* Gives the left of the caret the program is told, in the view's pixels (-1 for none). */
static float
candidates_left(void)
{
	float caret[4];
	int target;

	/* What the focus takes, and where. */
	target = browser_view_text_target(view, caret);
	if (target == 0)
		return -1.0f;

	/* Reports its left. */
	return caret[0];
}
