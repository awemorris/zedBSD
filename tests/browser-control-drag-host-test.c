/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the selecting of a text control's characters with the
 * mouse: the drag, Shift with a press, the double and the triple click, the
 * drag that goes on by words, the scroll of a field or a textarea under a
 * drag held outside it, a password, a read-only and a disabled control, the
 * page's listeners that take the control or the focus away, scroll the page
 * or select during the press, a composition, a frame of another origin, a
 * page kept for the history, and what select and selectionchange tell; and
 * the selecting of the page's text in and out of a shadow tree: a press in one
 * tree while the other has the selection, and the drag that follows.
 *
 *   browser-control-drag-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-control-drag-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page (with
 * the font web.ttf in it).  The page's face is the tree's JetBrains Mono, 9.6px
 * a character at 16px, on lines 20px high, so that each place a press or a
 * drag lands on is written out by hand; the selections expected are what
 * Chromium does with the same moves.  Prints one line per check and a summary;
 * the last line is PASS or FAIL.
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

/* A character's advance, and where each column of controls starts. */
#define COLUMN_RIGHT	400.0f

/*
 * The page.  The controls of the left column start at x 0, those of the right
 * one at x 400; each one's top is written out.  A keyup of "q" tells the
 * focused control's selection and the events heard since the last telling, and
 * a keyup of "eval:..." tells what the script evaluates to.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"input,textarea,select{position:absolute;border:0;outline:0;font:16px/20px W;margin:0;padding:0;resize:none}"
	"input,textarea{left:0;width:200px;height:20px}"
	"#h{position:absolute;left:400px;top:0}#g{left:400px;top:40px}#o{left:400px;top:70px;width:200px}"
	"#v{left:400px;top:280px;height:60px}#s{left:400px;top:360px;height:40px}#f{position:absolute;left:400px;top:200px;width:300px;height:60px;border:0}"
	"</style></head><body>"
	"<input id=i style=\"top:0\" value=\"hello big, world\">"
	"<input id=p type=password style=\"top:30px\" value=\"abc def ghi\">"
	"<textarea id=t style=\"top:60px;height:80px;width:85px\">one two\nalpha beta gamma delta\nend</textarea>"
	"<input id=r readonly style=\"top:150px\" value=\"read only text\">"
	"<input id=d disabled style=\"top:180px\" value=\"disabled text\">"
	"<input id=w style=\"top:210px\" value=\"foo-bar baz_qux\">"
	"<input id=j style=\"top:240px\" value=\"&#x65e5;&#x672c;&#x8a9e;&#x30c6;&#x30b9;&#x30c8;\">"
	"<input id=e style=\"top:270px\" value=\"\">"
	"<input id=l style=\"top:300px;width:60px\" value=\"0123456789abcdefghij\">"
	"<input id=m1 style=\"top:420px\" value=\"canceled\">"
	"<input id=m2 style=\"top:450px\" value=\"removed\">"
	"<input id=m3 style=\"top:480px\" value=\"moved away\">"
	"<input id=m4 style=\"top:510px\" value=\"disabled\">"
	"<input id=k style=\"top:540px\" value=\"all on click\" onclick=\"this.select()\">"
	"<input id=a style=\"top:570px\" value=\"don't pay 3.14 foo\">"
	"<div style=\"position:absolute;top:1200px;width:10px;height:10px\"></div>"
	"<p id=h>static words here</p>"
	"<div id=y style=\"position:absolute;left:400px;top:430px;width:300px\"></div>"
	"<input id=g type=range min=0 max=100 value=50 style=\"width:200px\">"
	"<select id=o multiple size=5><option>a</option><option>b</option><option>c</option><option>d</option><option>e</option></select>"
	"<textarea id=v>ab\n\ncd</textarea>"
	"<textarea id=s>a1\nb2\nc3\nd4\ne5\nf6</textarea>"
	"<iframe id=f sandbox=\"allow-scripts\" srcdoc=\"<style>*{margin:0;padding:0}input{position:absolute;left:0;top:0;border:0;outline:0;font:16px/20px monospace;width:200px;height:20px}</style>"
	"<input id=n value='hello big, world'>"
	"<script>var a='';function h(v){if(v.target.id)a+=v.type==='select'?'S':'C'}"
	"addEventListener('select',h,true);addEventListener('selectionchange',h,true);"
	"addEventListener('keyup',function(v){if(v.key!=='q')return;var e=document.activeElement,s=e.selectionStart,n=e.selectionEnd;"
	"console.log('Q '+e.id+' '+s+'-'+n+(s===n?'':e.selectionDirection==='backward'?' b':' f')+' '+a);a=''},true)</script>\"></iframe>"
	"<script>var events='',ended=0,Y=y.attachShadow({mode:'closed'});"
	"Y.innerHTML='<p style=\"margin:0\">deep words here</p>';"
	"function heard(v){if(v.target.id)events+=v.type==='select'?'S':'C'}"
	"addEventListener('select',heard,true);addEventListener('selectionchange',heard,true);"
	"addEventListener('compositionend',function(){ended++},true);"
	"m1.addEventListener('mousedown',function(v){v.preventDefault()});"
	"m2.addEventListener('focus',function(){m2.remove()});"
	"m3.addEventListener('focus',function(){i.focus()});"
	"m4.addEventListener('focus',function(){m4.disabled=true});"
	"addEventListener('keyup',function(kev){var ae=document.activeElement,ss,sn;"
	"if(kev.key.indexOf('eval:')===0){console.log('R '+eval(kev.key.substring(5)));return}"
	"if(kev.key!=='q')return;ss=ae.selectionStart;sn=ae.selectionEnd;"
	"console.log('Q '+(ae.id||ae.localName)+' '+(ss===undefined?'-':ss+'-'+sn+(ss===sn?'':ae.selectionDirection==='backward'?' b':' f'))+' '+events);events=''},true);"
	"</script></body></html>";

/* The last state ("Q ...") and value ("R ...") the page told, and the last text written to the clipboard. */
static char state_line[512];
static char result_line[512];
static char clipboard[512];
static int clipboard_writes;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_call(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void move(struct browser_view *view, float x, float y, uint32_t modifiers);
static void down(struct browser_view *view, float x, float y, uint32_t modifiers);
static void up(struct browser_view *view, float x, float y, uint32_t modifiers);
static void click(struct browser_view *view, float x, float y, int count);
static void drag(struct browser_view *view, float x, float y, float to_x, float to_y);
static void key(struct browser_view *view, const char *name, uint32_t modifiers);
static const char *state(struct browser_view *view);
static const char *value_of(struct browser_view *view, const char *script);
static void expect(struct browser_view *view, const char *what, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void fresh(struct browser_view *view, const char *id);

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

	if (length >= sizeof(state_line))
		length = sizeof(state_line) - 1;
	if (length >= 2 && text[0] == 'Q' && text[1] == ' ') {
		memcpy(state_line, text + 2, length - 2);
		state_line[length - 2] = '\0';
	}
	if (length >= 2 && text[0] == 'R' && text[1] == ' ') {
		memcpy(result_line, text + 2, length - 2);
		result_line[length - 2] = '\0';
	}
}

/* Takes what is written to the clipboard and answers that it is done. */
static int
clipboard_call(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	size_t length;

	(void)context;

	if (request->operation != BROWSER_CLIPBOARD_WRITE)
		return ENOTSUP;
	length = request->items[0].length;
	if (length >= sizeof(clipboard))
		length = sizeof(clipboard) - 1;
	memcpy(clipboard, request->items[0].data, length);
	clipboard[length] = '\0';
	clipboard_writes++;
	(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
	return 0;
}

/* Lets the page's tasks run, as the program's loop does over a short time, and draws it. */
static void
turn(
	struct browser_view *view)
{
	(void)browser_view_settle(view, 30, BROWSER_SETTLE_LAYOUT);
	usleep(10000);
	browser_view_process(view);
	(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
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

/* Clicks a place a number of times in a row. */
static void
click(
	struct browser_view *view,
	float x,
	float y,
	int count)
{
	int index;

	for (index = 0; index < count; index++) {
		down(view, x, y, 0);
		up(view, x, y, 0);
	}
}

/* Drags from a place to another. */
static void
drag(
	struct browser_view *view,
	float x,
	float y,
	float to_x,
	float to_y)
{
	down(view, x, y, 0);
	move(view, to_x, to_y, 0);
	up(view, to_x, to_y, 0);
}

/* Presses and lets go of a key. */
static void
key(
	struct browser_view *view,
	const char *name,
	uint32_t modifiers)
{
	(void)browser_view_key(view, name, name, "", 1, 0, modifiers);
	(void)browser_view_key(view, name, name, "", 0, 0, modifiers);
	turn(view);
}

/* Asks the page for the state of the focused control. */
static const char *
state(
	struct browser_view *view)
{
	state_line[0] = '\0';
	(void)browser_view_key(view, "q", "KeyQ", "", 0, 0, 0);
	turn(view);
	return state_line;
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

/* Checks the focused control's state. */
static void
expect(
	struct browser_view *view,
	const char *what,
	const char *wanted)
{
	const char *got;

	got = state(view);
	check(strcmp(got, wanted) == 0, what, got, wanted);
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

/* Puts a control's caret at its start, unfocused, and forgets the events and the clicks in a row. */
static void
fresh(
	struct browser_view *view,
	const char *id)
{
	char script[256];

	if (id != NULL) {
		snprintf(script, sizeof(script), "%s.focus();%s.setSelectionRange(0,0);%s.blur()", id, id, id);
		(void)value_of(view, script);
	}
	wait_ms(view, 700);
	(void)value_of(view, "events=''");
}

int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
	char path[1024];
	char left[512];
	const char *got;
	FILE *page;
	int error;
	int index;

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

	/* The view. */
	browser_threads_set(browser_threads_posix());
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_line;
	callbacks.clipboard = clipboard_call;
	memset(&fonts, 0, sizeof(fonts));
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL (view %d)\n", error);
		return 1;
	}
	(void)browser_view_focus(view, 1);
	error = browser_view_load(view, path);
	if (error != 0) {
		printf("FAIL (load %d)\n", error);
		return 1;
	}
	(void)browser_view_settle(view, 2000, BROWSER_SETTLE_LAYOUT);
	wait_ms(view, 200);

	/* A drag right, left (backward), past the end and outside; the release tells select, a later move changes nothing. */
	fresh(view, "i");
	down(view, 48, 10, 0);
	expect(view, "a press places the caret", "i 5-5 C");
	move(view, 29, 10, 0);
	expect(view, "a drag to the left selects backward", "i 3-5 b C");
	move(view, 115, 10, 0);
	expect(view, "a drag to the right of the press turns it forward", "i 5-12 f C");
	move(view, 195, 10, 0);
	expect(view, "a drag past the end selects to the end", "i 5-16 f C");
	move(view, 300, 100, 0);
	expect(view, "a drag outside the control keeps the end", "i 5-16 f ");
	up(view, 300, 100, 0);
	expect(view, "the release tells select once", "i 5-16 f S");
	move(view, 29, 10, 0);
	expect(view, "a move without the button changes nothing", "i 5-16 f ");

	/* The boundary drawn is where the halves of a character part. */
	fresh(view, "i");
	click(view, 43, 10, 1);
	expect(view, "the left half of a character gives the place before it", "i 4-4 C");
	fresh(view, "i");
	click(view, 44, 10, 1);
	expect(view, "the right half gives the place after it", "i 5-5 C");
	expect(view, "a caret alone has no select", "i 5-5 ");

	/* A drag back to where it began leaves a caret and tells no select. */
	fresh(view, "i");
	down(view, 48, 10, 0);
	move(view, 96, 10, 0);
	move(view, 48, 10, 0);
	up(view, 48, 10, 0);
	expect(view, "a drag that ends where it began has no select", "i 5-5 CCC");

	/* Shift with a press extends from the anchor, and the drag after it leaves only the anchor's side. */
	fresh(view, "i");
	click(view, 19, 10, 1);
	expect(view, "the caret at 2", "i 2-2 C");
	wait_ms(view, 600);
	down(view, 96, 10, BROWSER_MOD_SHIFT);
	expect(view, "Shift with a press selects from the caret", "i 2-10 f C");
	move(view, 2, 10, BROWSER_MOD_SHIFT);
	expect(view, "the drag after it turns at the anchor", "i 0-2 b C");
	up(view, 2, 10, BROWSER_MOD_SHIFT);
	expect(view, "its release tells select", "i 0-2 b S");

	/* Double clicks take the word under the pointer. */
	fresh(view, "w");
	click(view, 12, 220, 2);
	expect(view, "a double click on a word", "w 0-3 f CCS");
	fresh(view, "w");
	click(view, 33, 220, 2);
	expect(view, "a double click on a hyphen takes it alone", "w 3-4 f CCS");
	fresh(view, "w");
	click(view, 100, 220, 2);
	expect(view, "a double click on an underscore word takes all of it", "w 8-15 f CCS");
	fresh(view, "w");
	click(view, 72, 220, 2);
	expect(view, "a double click on a space takes the space", "w 7-8 f CCS");
	fresh(view, "i");
	click(view, 84, 10, 2);
	expect(view, "a double click on the right half of g takes big", "i 6-9 f CCS");
	fresh(view, "j");
	click(view, 3, 250, 2);
	expect(view, "a double click in Japanese takes a run of one script", "j 0-3 f CS");
	fresh(view, "e");
	click(view, 30, 280, 2);
	got = state(view);
	check(strncmp(got, "e 0-0", 5) == 0, "a double click in an empty field selects nothing", got, "e 0-0");
	fresh(view, "v");
	click(view, COLUMN_RIGHT + 30, 310, 2);
	got = state(view);
	check(strncmp(got, "v 3-3", 5) == 0, "a double click on an empty line selects nothing", got, "v 3-3");

	/* The drag after a double click goes by words, either way. */
	fresh(view, "i");
	click(view, 75, 10, 1);
	down(view, 75, 10, 0);
	expect(view, "the second press takes the word", "i 6-9 f CC");
	move(view, 130, 10, 0);
	expect(view, "the drag takes the words to the right", "i 6-16 f C");
	move(view, 10, 10, 0);
	expect(view, "the drag takes the words to the left", "i 0-9 b C");
	up(view, 10, 10, 0);
	expect(view, "the release of a word drag tells select", "i 0-9 b S");

	/* A triple click takes a field's all, a textarea's paragraph. */
	fresh(view, "i");
	click(view, 75, 10, 3);
	got = state(view);
	check(strncmp(got, "i 0-16 f ", 9) == 0, "a triple click takes a field's all", got, "i 0-16 f ...");
	fresh(view, "t");
	click(view, 45, 90, 3);
	got = state(view);
	check(strncmp(got, "t 8-31 f ", 9) == 0, "a triple click takes a textarea's paragraph", got, "t 8-31 f ...");

	/* A password is taken whole, and nothing of it is copied. */
	fresh(view, "p");
	click(view, 40, 40, 2);
	got = state(view);
	check(strncmp(got, "p 0-11 f", 8) == 0, "a double click takes a password whole", got, "p 0-11 f");
	clipboard_writes = 0;
	key(view, "c", BROWSER_MOD_CTRL);
	check(clipboard_writes == 0, "a password is not copied", clipboard_writes ? "written" : "", "");

	/* A read-only control is dragged over and copied, and typing changes nothing; a disabled one is not selected. */
	fresh(view, "r");
	drag(view, 0, 160, 96, 160);
	got = state(view);
	check(strncmp(got, "r 0-10 f", 8) == 0, "a drag selects in a read-only field", got, "r 0-10 f");
	clipboard_writes = 0;
	clipboard[0] = '\0';
	key(view, "c", BROWSER_MOD_CTRL);
	check(strcmp(clipboard, "read only ") == 0, "a read-only field's selection is copied", clipboard, "read only ");
	(void)browser_view_key(view, "z", "KeyZ", "z", 1, 0, 0);
	(void)browser_view_key(view, "z", "KeyZ", "", 0, 0, 0);
	turn(view);
	expect_value(view, "typing changes nothing in it", "r.value", "read only text");
	fresh(view, NULL);
	drag(view, 0, 190, 96, 190);
	expect_value(view, "a disabled field is not selected", "d.selectionStart===d.selectionEnd", "true");
	got = state(view);
	check(got[0] != 'd', "a disabled field takes no focus", got, "not d");

	/* The listeners cancel the press, or take the control or the focus away: no selection, no crash. */
	fresh(view, NULL);
	drag(view, 0, 430, 96, 430);
	expect_value(view, "a canceled mousedown selects nothing", "document.activeElement!==m1&&m1.selectionStart===m1.selectionEnd", "true");
	fresh(view, NULL);
	drag(view, 0, 460, 96, 460);
	expect_value(view, "a field its focus listener removes", "document.getElementById('m2')===null", "true");
	fresh(view, "i");
	drag(view, 0, 490, 96, 490);
	expect_value(view, "a focus listener moves the focus away", "[m3.selectionStart===m3.selectionEnd,i.selectionStart===i.selectionEnd].join()", "true,true");
	fresh(view, NULL);
	drag(view, 0, 520, 96, 520);
	expect_value(view, "a field its focus listener disables", "[m4.disabled,m4.selectionStart===m4.selectionEnd].join()", "true,true");

	/* What the click's listener selects stays, and its select is the only one. */
	fresh(view, "k");
	click(view, 48, 550, 1);
	expect_value(view, "a click whose listener selects all tells select once", "events.split('S').length-1", "1");
	got = state(view);
	check(strncmp(got, "k 0-12 f", 8) == 0, "and keeps it", got, "k 0-12 f ...");

	/* A value shortened and a field removed while a drag goes on. */
	fresh(view, "w");
	down(view, 0, 220, 0);
	move(view, 96, 220, 0);
	expect(view, "a drag before the value is shortened", "w 0-10 f C");
	(void)value_of(view, "w.value='ab'");
	move(view, 120, 220, 0);
	got = state(view);
	check(strncmp(got, "w 2-2 ", 6) == 0, "a drag after a script set a shorter value ends, the caret after it", got, "w 2-2 ");
	up(view, 120, 220, 0);
	(void)value_of(view, "w.value='foo-bar baz_qux'");
	fresh(view, "w");
	down(view, 0, 220, 0);
	move(view, 48, 220, 0);
	(void)value_of(view, "w.remove()");
	(void)value_of(view, "(function(){var k;for(k=0;k<200000;k++){var o={n:k,s:'x'+k};}return 1})()");
	move(view, 96, 220, 0);
	up(view, 96, 220, 0);
	expect_value(view, "a drag whose field was removed ends quietly", "document.getElementById('w')===null", "true");

	/* A drag held outside a field scrolls it to the end of its value and stops there. */
	fresh(view, "l");
	down(view, 3, 310, 0);
	move(view, 100, 310, 0);
	wait_ms(view, 2500);
	expect_value(view, "a drag held past a field's right goes to the end", "l.selectionStart+'-'+l.selectionEnd", "0-20");
	index = browser_view_timeout(view);
	check(index < 0 || index > 200, "the scroll's timer stops at the end", "a short timeout", "none");
	move(view, -50, 310, 0);
	wait_ms(view, 2500);
	expect_value(view, "a drag held past its left goes back to the start", "l.selectionStart+'-'+l.selectionEnd", "0-0");
	up(view, -50, 310, 0);

	/* The same below a textarea. */
	fresh(view, "s");
	down(view, COLUMN_RIGHT + 3, 370, 0);
	move(view, COLUMN_RIGHT + 100, 430, 0);
	wait_ms(view, 1500);
	expect_value(view, "a drag held below a textarea goes to the end", "s.selectionStart+'-'+s.selectionEnd", "0-17");
	index = browser_view_timeout(view);
	check(index < 0 || index > 200, "the textarea's scroll timer stops at the end", "a short timeout", "none");
	move(view, COLUMN_RIGHT + 3, 300, 0);
	wait_ms(view, 1500);
	expect_value(view, "a drag held above it goes to the start", "s.selectionStart+'-'+s.selectionEnd", "0-0");
	up(view, COLUMN_RIGHT + 3, 300, 0);

	/* A composition goes into the value before a press or before Shift and the arrow left. */
	fresh(view, "e");
	click(view, 3, 280, 1);
	(void)value_of(view, "ended=0");
	(void)browser_view_compose(view, "\xe3\x81\x8b", -1, 3);
	turn(view);
	click(view, 100, 280, 1);
	expect_value(view, "a press commits the composition once", "[e.value,ended].join()", "\xe3\x81\x8b,1");
	(void)value_of(view, "e.value='';ended=0");
	(void)browser_view_compose(view, "\xe3\x81\x8b", -1, 3);
	turn(view);
	key(view, "ArrowLeft", BROWSER_MOD_SHIFT);
	expect_value(view, "Shift and the arrow commit the composition and select it", "[e.value,ended,e.selectionStart,e.selectionEnd,e.selectionDirection].join()", "\xe3\x81\x8b,1,0,1,backward");

	/* A frame of another origin selects the same. */
	fresh(view, NULL);
	click(view, COLUMN_RIGHT + 3, 210, 2);
	expect(view, "a double click in another origin's field", "n 0-5 f CS");
	wait_ms(view, 700);
	drag(view, COLUMN_RIGHT + 3, 210, COLUMN_RIGHT + 195, 210);
	got = state(view);
	check(strncmp(got, "n 0-16 f", 8) == 0, "a drag in another origin's field", got, "n 0-16 f");

	/* A page that scrolls during the press does not turn a click into a drag (a click on blank space first takes the focus out of the frame). */
	click(view, COLUMN_RIGHT + 300, 10, 1);
	fresh(view, NULL);
	(void)value_of(view, "i.onclick=function(){i.select();scrollTo(0,5)};1");
	click(view, 48, 10, 1);
	expect_value(view, "a click listener that selects all and scrolls keeps the selection", "[i.selectionStart,i.selectionEnd,scrollY].join()", "0,16,5");
	(void)value_of(view, "i.onclick=null;scrollTo(0,0);1");
	fresh(view, NULL);
	(void)value_of(view, "s.scrollTop=0;s.onfocus=function(){scrollTo(0,30)};1");
	click(view, COLUMN_RIGHT + 3, 390, 1);
	expect_value(view, "a textarea whose focus listener scrolls the page takes a caret", "[s.selectionStart,s.selectionEnd,scrollY].join()", "3,3,30");
	(void)value_of(view, "s.onfocus=null;scrollTo(0,0);1");

	/* What a script selects after the press is not undone by a one pixel move. */
	click(view, COLUMN_RIGHT + 300, 10, 1);
	fresh(view, "i");
	(void)value_of(view, "i.onfocus=function(){i.onfocus=null;setTimeout(function(){i.select()},0)};1");
	down(view, 48, 10, 0);
	move(view, 49, 10, 0);
	up(view, 49, 10, 0);
	expect_value(view, "a script selects all after a press that moved the caret", "[i.selectionStart,i.selectionEnd].join()", "0,16");
	fresh(view, "i");
	(void)value_of(view, "i.setSelectionRange(5,5);i.onfocus=function(){i.onfocus=null;setTimeout(function(){i.select()},0)};1");
	down(view, 48, 10, 0);
	move(view, 49, 10, 0);
	up(view, 49, 10, 0);
	expect_value(view, "a script selects all after a press that left the caret", "[i.selectionStart,i.selectionEnd].join()", "0,16");

	/* An input method that starts composing ends the drag: its text replaces only what the drag had. */
	fresh(view, "i");
	down(view, 3, 10, 0);
	move(view, 48, 10, 0);
	(void)browser_view_compose(view, "\xe6\xbc\xa2", -1, 3);
	turn(view);
	move(view, 96, 10, 0);
	up(view, 96, 10, 0);
	key(view, "ArrowRight", 0);
	expect_value(view, "a composition during a drag ends it", "i.value", "\xe6\xbc\xa2 big, world");
	(void)value_of(view, "i.value='hello big, world';1");

	/* A double click on an apostrophe or a point inside a word takes the whole word. */
	fresh(view, "a");
	click(view, 33, 580, 2);
	got = state(view);
	check(strncmp(got, "a 0-5 f", 7) == 0, "a double click on an apostrophe takes the word", got, "a 0-5 f");
	fresh(view, "a");
	click(view, 110, 580, 2);
	got = state(view);
	check(strncmp(got, "a 10-14 f", 9) == 0, "a double click on a number's point takes the number", got, "a 10-14 f");

	/* The page's own text, a slider and a list box are dragged as before. */
	fresh(view, NULL);
	drag(view, COLUMN_RIGHT + 1, 10, COLUMN_RIGHT + 58, 10);
	expect_value(view, "a drag over the page's text selects it", "getSelection().toString()", "static");
	drag(view, COLUMN_RIGHT + 10, 50, COLUMN_RIGHT + 190, 50);
	expect_value(view, "a drag of a slider", "g.value>=90", "true");
	drag(view, COLUMN_RIGHT + 20, 78, COLUMN_RIGHT + 20, 118);
	expect_value(view, "a drag in a list box", "o.selectedOptions.length>=2", "true");

	/* A press outside the shadow tree that has the selection puts a caret there, which a drag then extends from. */
	click(view, 460, 440, 2);
	expect_value(view, "a double click in a shadow tree takes a word there", "Y.getSelection().toString()", "words");
	click(view, COLUMN_RIGHT + 97, 10, 1);
	expect_value(view, "a press outside then puts a caret there",
	    "[getSelection().type,getSelection().anchorNode===h.firstChild,getSelection().anchorOffset].join()", "Caret,true,10");
	drag(view, COLUMN_RIGHT + 1, 10, COLUMN_RIGHT + 58, 10);
	expect_value(view, "and a drag there selects", "getSelection().toString()", "static");

	/* And the other way: the light tree has the selection and the press is in the shadow tree. */
	click(view, COLUMN_RIGHT + 97, 10, 2);
	expect_value(view, "a double click outside takes a word", "getSelection().toString()", "words");
	click(view, COLUMN_RIGHT + 20, 440, 1);
	expect_value(view, "a press in the shadow tree then puts a caret there",
	    "[Y.getSelection().type,Y.getSelection().anchorNode===Y.firstChild.firstChild,Y.getSelection().anchorOffset].join()", "Caret,true,2");
	drag(view, COLUMN_RIGHT + 49, 440, COLUMN_RIGHT + 96, 440);
	expect_value(view, "and a drag in it selects", "Y.getSelection().toString()", "words");

	/* A page put in the history's kept pages while a drag goes on is not dragged when it comes back. */
	fresh(view, "s");
	(void)value_of(view, "s.value='line\\n'.repeat(200);s.scrollTop=0;1");
	down(view, COLUMN_RIGHT + 3, 370, 0);
	move(view, COLUMN_RIGHT + 100, 430, 0);
	wait_ms(view, 300);
	snprintf(path, sizeof(path), "%s/two.html", argv[1]);
	page = fopen(path, "w");
	if (page == NULL || fputs("<!DOCTYPE html><p>two</p>", page) < 0 || fclose(page) != 0) {
		printf("FAIL (the second page)\n");
		return 1;
	}
	error = browser_view_load(view, path);
	check(error == 0, "the second page loads", "an error", "0");
	wait_ms(view, 500);
	up(view, COLUMN_RIGHT + 100, 430, 0);
	error = browser_view_go(view, -1);
	check(error == 0, "the first page comes back", "an error", "0");
	wait_ms(view, 500);
	snprintf(left, sizeof(left), "%s", value_of(view, "s.selectionEnd"));
	wait_ms(view, 1500);
	got = value_of(view, "s.selectionEnd");
	check(left[0] != '\0' && strcmp(got, left) == 0, "the drag does not go on in the page that came back", got, left);

	/* The end. */
	browser_view_destroy(view);
	printf("browser-control-drag-host-test: %d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
