/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of selecting the text of an inline svg with the mouse: a
 * press puts the selection in the character it is on, a drag selects from
 * there to the character it reaches (in the same text, in another one, and
 * in the page's text around the svg), a second press takes the word and a
 * third the <text>; and a copy gives what is selected.
 *
 * Run from the repository's root by tests/browser-svg-text-select-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page.  The
 * places are told by the page itself, a part of the way into a character, so
 * no font's measures are written here.  Prints one line per check and a
 * summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The steps of a drag between its press and its release. */
#define DRAG_STEPS	4

/* How far the pointer goes from a press before the program asks for the image to drag, in pixels. */
#define DRAG_DISTANCE	8

/* The time between two presses that are no double click, in milliseconds. */
#define CLICKS_APART	600

/*
 * The page.  P(id, index, part) is the place a part of the way into a
 * character: of an SVG text by its own characters, of a paragraph by its
 * units.  S() is the selected text, and where the selection starts and ends.
 * A keyup of "eval:..." tells what the script evaluates to.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"*{margin:0;padding:0}body{font:16px/20px monospace}svg{display:block}"
	"</style></head><body>"
	"<p id=before>before words</p>"
	"<svg width=700 height=260>"
	"<text id=plain x=10 y=30>alpha beta gamma</text>"
	"<text id=second x=10 y=60>second line</text>"
	"<text id=folded x=10 y=90>\n   folded   <tspan id=red fill=red>red</tspan> and\n   <tspan id=row x=10 dy=20>next row</tspan>\n</text>"
	"<text id=turned transform=\"translate(350,100) rotate(90)\">turned text</text>"
	"<text id=middle x=500 y=30 text-anchor=middle>centred</text>"
	"<text id=pair x=400 y=60>a\360\237\230\200b</text>"
	"<text id=never x=400 y=90 style=\"user-select:none\">never mine</text>"
	"<text id=linked x=400 y=120>see <a href=\"#z\"><tspan id=link>the link</tspan></a></text>"
	"<text id=through x=400 y=150 pointer-events=none>through</text>"
	"<text id=gone x=10 y=170 visibility=hidden>hidden</text>"
	"<rect x=10 y=200 width=100 height=50 fill=teal /><text id=label x=20 y=230>on rect</text>"
	"</svg>"
	"<svg viewBox=\"0 0 100 50\" width=400 height=200><g transform=\"translate(5,5)\"><text id=scaled x=10 y=20 font-size=8>scaled text</text></g></svg>"
	"<p id=after>after words</p>"
	"<script>"
	"function P(id,index,part){var e=document.getElementById(id),a,b,m,r,up,x,y;"
	"if(!e.getStartPositionOfChar){r=document.createRange();r.setStart(e.firstChild,index);r.setEnd(e.firstChild,index+1);"
	"r=r.getBoundingClientRect();return [r.left+r.width*part,r.top+r.height/2];}"
	"a=e.getStartPositionOfChar(index);b=e.getEndPositionOfChar(index);m=e.getScreenCTM();"
	"up=0.3*parseFloat(getComputedStyle(e).fontSize);x=a.x+(b.x-a.x)*part;y=a.y-up;"
	"return [m.a*x+m.c*y+m.e,m.b*x+m.d*y+m.f];}"
	"function at(n,o){var i=0;if(!n)return 'none';if(n.nodeType!==3)return '<'+n.nodeName+'>@'+o;"
	"return n.parentNode.id+'@'+o;}"
	"function S(){var s=getSelection();return s.toString().replace(/\\n/g,'|')+' '+at(s.anchorNode,s.anchorOffset)+' '+at(s.focusNode,s.focusOffset);}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* One way of selecting: where the press is, where the drag goes (NULL: as many presses as given), and what is selected. */
struct select_case {
	const char *name;
	const char *from;
	const char *to;
	int presses;
	const char *wanted;
};

/* The selections, as Chromium makes them on the same page (but for the line break it puts after the text a third press takes). */
static const struct select_case select_cases[] = {
	{ "a part of a text", "P('plain',2,.25)", "P('plain',7,.25)", 1, "pha b plain@2 plain@7" },
	{ "from the later halves", "P('plain',2,.75)", "P('plain',7,.75)", 1, "ha be plain@3 plain@8" },
	{ "backwards", "P('plain',9,.25)", "P('plain',3,.25)", 1, "ha bet plain@9 plain@3" },
	{ "a press alone", "P('plain',8,.25)", NULL, 1, " plain@8 plain@8" },
	{ "before the start", "P('plain',6,.25)", "[2,P('plain',6,.25)[1]]", 1, "alpha  plain@6 plain@0" },
	{ "two texts", "P('plain',6,.25)", "P('second',3,.25)", 1, "beta gamma|sec plain@6 second@3" },
	{ "folded spaces", "P('folded',2,.25)", "P('folded',5,.25)", 1, "lde folded@6 folded@9" },
	{ "into a tspan", "P('folded',3,.25)", "P('red',2,.25)", 1, "ded re folded@7 red@2" },
	{ "into a tspan below", "P('folded',3,.25)", "P('row',4,.25)", 1, "ded red and next folded@7 row@4" },
	{ "a turned text", "P('turned',2,.25)", "P('turned',6,.25)", 1, "rned turned@2 turned@6" },
	{ "an anchored text", "P('middle',2,.25)", "P('middle',5,.25)", 1, "ntr middle@2 middle@5" },
	{ "a surrogate pair", "P('pair',1,.25)", "P('pair',3,.75)", 1, "\360\237\230\200b pair@1 pair@4" },
	{ "after a surrogate pair", "P('pair',1,.75)", "P('pair',3,.75)", 1, "b pair@3 pair@4" },
	{ "text kept from being selected", "P('never',1,.25)", "P('never',4,.25)", 1, " none none" },
	{ "a link's text", "P('link',1,.25)", "P('link',4,.25)", 1, " none none" },
	{ "text that opts out of the pointer", "P('through',1,.25)", "P('through',4,.25)", 1, "hro through@1 through@4" },
	{ "a text over a shape", "P('label',1,.25)", "P('label',4,.25)", 1, "n r label@1 label@4" },
	{ "a shape beside its text", "[15,P('label',1,.25)[1]]", "P('label',4,.25)", 1, "on r label@0 label@4" },
	{ "a scaled text", "P('scaled',2,.25)", "P('scaled',8,.25)", 1, "aled t scaled@2 scaled@8" },
	{ "from the page into the svg", "P('before',2,.25)", "P('plain',6,.25)", 1, "fore words||alpha  before@2 plain@6" },
	{ "from the svg into the page", "P('scaled',7,.25)", "P('after',3,.25)", 1, "text|aft scaled@7 after@3" },
	{ "the word of a second press", "P('plain',7,.25)", NULL, 2, "beta plain@6 plain@10" },
	{ "the text of a third press", "P('plain',7,.25)", NULL, 3, "alpha beta gamma plain@0 plain@16" }
};

/* The last value ("R ...") the page told, and the last copy. */
static char result_line[512];
static char clipboard_plain[512];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

/* Whether the program was given an image to drag for the press under way: the system's drag has the pointer then. */
static int image_taken;

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_call(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void image_given(void *context, struct browser_view *view, int error, struct browser_image *image);
static void keep(char *to, size_t size, const void *data, size_t length);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void down(struct browser_view *view, float x, float y, uint32_t modifiers);
static void move(struct browser_view *view, float x, float y, uint32_t modifiers);
static void up(struct browser_view *view, float x, float y, uint32_t modifiers);
static void copy(struct browser_view *view);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void place_of(struct browser_view *view, const char *script, float *x, float *y);
static void select_one(struct browser_view *view, const struct select_case *one);
static int make(const char *path, void *stack_base, struct browser_view **out);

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

/* Takes the plain text written to the clipboard and answers that it is done. */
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
	for (index = 0; index < request->item_count; index++) {
		if (strcmp(request->items[index].type, "text/plain") == 0)
			keep(clipboard_plain, sizeof(clipboard_plain), request->items[index].data, request->items[index].length);
	}
	(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
	return 0;
}

/* Takes the image under a press that moved, as a program that drags images out of its window does. */
static void
image_given(
	void *context,
	struct browser_view *view,
	int error,
	struct browser_image *image)
{
	(void)context;
	(void)view;
	if (error == 0 && image != NULL)
		image_taken = 1;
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

/* Copies the selection with Ctrl+C. */
static void
copy(
	struct browser_view *view)
{
	clipboard_plain[0] = '\0';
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

/* Asks the page for a place. */
static void
place_of(
	struct browser_view *view,
	const char *script,
	float *x,
	float *y)
{
	char text[256];
	const char *got;
	int count;

	snprintf(text, sizeof(text), "String(%s)", script);
	got = value_of(view, text);
	count = sscanf(got, "%f,%f", x, y);
	check(count == 2, script, got, "a place");
}

/* Presses, or drags, as a case tells and checks what is selected. */
static void
select_one(
	struct browser_view *view,
	const struct select_case *one)
{
	const char *got;
	float from[2];
	float to[2];
	float part;
	float x;
	float y;
	int asked;
	int index;

	/* Nothing is selected, and no click before counts. */
	(void)value_of(view, "getSelection().removeAllRanges()");
	wait_ms(view, CLICKS_APART);
	place_of(view, one->from, &from[0], &from[1]);

	/* The presses in a row, or the drag's one. */
	for (index = 0; index < one->presses; index++) {
		down(view, from[0], from[1], 0);
		if (one->to == NULL)
			up(view, from[0], from[1], 0);
	}

	/*
	 * The drag's moves and its release.  The program asks for the image
	 * under the press once the pointer is far enough from it; one that is
	 * given is dragged out, and the view hears no more of the pointer.
	 */
	if (one->to != NULL) {
		place_of(view, one->to, &to[0], &to[1]);
		image_taken = 0;
		asked = 0;
		for (index = 1; index <= DRAG_STEPS && !image_taken; index++) {
			part = (float)index / DRAG_STEPS;
			x = from[0] + (to[0] - from[0]) * part;
			y = from[1] + (to[1] - from[1]) * part;
			if (!asked && (fabsf(x - from[0]) > DRAG_DISTANCE || fabsf(y - from[1]) > DRAG_DISTANCE)) {
				asked = 1;
				(void)browser_view_request_image(view, from[0], from[1]);
			}
			move(view, x, y, 0);
		}
		if (!image_taken)
			up(view, to[0], to[1], 0);
	}

	/* What it selected. */
	got = value_of(view, "S()");
	check(strcmp(got, one->wanted) == 0, one->name, got, one->wanted);
}

/* Makes a view of the page. */
static int
make(
	const char *path,
	void *stack_base,
	struct browser_view **out)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The callbacks, which the view keeps a copy of. */
	callbacks.console = console_line;
	callbacks.clipboard = clipboard_call;
	callbacks.image = image_given;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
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

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	char path[1024];
	FILE *page;
	size_t index;
	int error;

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
	error = make(path, __builtin_frame_address(0), &view);
	if (error != 0) {
		printf("FAIL (view %d)\n", error);
		return 1;
	}

	/* Each selection. */
	for (index = 0; index < sizeof(select_cases) / sizeof(select_cases[0]); index++)
		select_one(view, &select_cases[index]);

	/* A copy gives the part selected. */
	select_one(view, &select_cases[0]);
	copy(view);
	check(strcmp(clipboard_plain, "pha b") == 0, "a copy gives the part", clipboard_plain, "pha b");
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
