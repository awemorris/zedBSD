/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of scrolling while a selection is dragged: a pointer held in
 * the belt at an edge of the page, a scroller or a frame's page, or beyond it,
 * scrolls what holds the press and the selection follows; the innermost
 * scroller that can move is taken, then the ones around it; a release, a
 * pointer back in the middle, a selection the page changed, a new page, a
 * press that did not move and overflow hidden stop or prevent it; in the page,
 * in a frame of its own agent and, in a view of its own threads, in a frame of
 * another agent.
 *
 * Run from the repository's root by
 * tests/browser-selection-autoscroll-host-test.sh, which builds libbrowser
 * first and passes it the directory for the pages (with the font web.ttf in
 * it).  Prints one line per check and a summary; the last line is PASS or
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

/* The height of a line of text. */
#define LINE		20

/*
 * The page: 150 lines t0..t149 down the left (3000px), and on the right, from
 * x 400 and 300px wide, a scroller #s of 30 lines and one wide line, a
 * scroller #n with a smaller scroller #i at its top, a frame #f of the page's
 * agent and a frame #g of another, each with a page 400px tall.  The page
 * tells its own scroll ("Y ..."), #f's ("F ..."), #g's ("G ...") and its
 * scrollend ("E"); a keyup of "eval:..." tells what the script evaluates to.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W;height:3000px;position:relative}"
	"#s,#n,#f,#g{position:absolute;left:400px;width:300px;height:100px;border:0;white-space:nowrap}"
	"#s,#n{overflow:auto}#s{top:100px}#n{top:220px}#f{top:340px}#g{top:460px}"
	"#i{height:60px;overflow:auto}"
	"</style></head><body>"
	"<div id=t></div><div id=s></div><div id=n><div id=i></div></div>"
	"<iframe id=f onload=\"contentWindow.onscroll=function(){console.log('F '+f.contentWindow.scrollY)}\" "
	"srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace;height:400px}</style><p>inside the frame</p>\"></iframe>"
	"<iframe id=g sandbox=\"allow-scripts\" "
	"srcdoc=\"<style>*{margin:0;padding:0}body{font:16px/20px monospace;height:400px}</style><p>another agent here</p>"
	"<script>onscroll=function(){parent.postMessage(scrollY,'*')};"
	"onmessage=function(){getSelection().removeAllRanges();scrollTo(0,0)}</script>\"></iframe>"
	"<script>"
	"function lines(box,name,count){for(var k=0;k<count;k++){var d=document.createElement('div');d.textContent=name+k;box.appendChild(d)}}"
	"lines(t,'t',150);lines(s,'s',30);lines(i,'i',8);lines(n,'n',20);"
	"var w=document.createElement('div');w.style.width='900px';w.textContent='s30';s.appendChild(w);"
	"addEventListener('scroll',function(){console.log('Y '+scrollY)});"
	"addEventListener('scrollend',function(){console.log('E')});"
	"addEventListener('message',function(m){console.log('G '+m.data)});"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The page a new load shows while a drag is held: one line. */
static const char other_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body><p>another page</p>"
	"<script>addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true)</script></body></html>";

/* The last values the page told (-1: none since the case began) and the scrollends counted. */
static char result_line[512];
static double page_told;
static double frame_told;
static double remote_told;
static int ends_told;

/* The paths of the two pages. */
static char page_path[1024];
static char other_path[1024];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void keep(char *to, size_t size, const void *data, size_t length);
static void wake(void *context);
static void show(struct browser_view *view);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void down(struct browser_view *view, float x, float y);
static void move(struct browser_view *view, float x, float y);
static void up(struct browser_view *view, float x, float y);
static const char *value_of(struct browser_view *view, const char *script);
static double number_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void check_number(int ok, const char *what, double got, const char *wanted);
static void check_focus(struct browser_view *view, const char *what, const char *name, const char *point);
static void places(struct browser_view *view, char *to, size_t size);
static void start(struct browser_view *view, double page_at);
static void drag_to(struct browser_view *view, float x, float y, float to_x, float to_y);
static void finish(struct browser_view *view, const char *name, float x, float y);
static void load(struct browser_view *view, const char *path);
static int make(int threaded, void *stack_base, struct browser_view **out);
static void page_cases(struct browser_view *view);
static void stop_cases(struct browser_view *view);
static void scroller_cases(struct browser_view *view);
static void frame_cases(struct browser_view *view, int threaded);

/* Keeps what the page writes to its console. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	char line[512];

	(void)context;
	(void)view;
	(void)level;

	keep(line, sizeof(line), text, length);
	if (strncmp(line, "R ", 2) == 0)
		keep(result_line, sizeof(result_line), line + 2, strlen(line) - 2);
	if (strncmp(line, "Y ", 2) == 0)
		page_told = atof(line + 2);
	if (strncmp(line, "F ", 2) == 0)
		frame_told = atof(line + 2);
	if (strncmp(line, "G ", 2) == 0)
		remote_told = atof(line + 2);
	if (strcmp(line, "E") == 0)
		ends_told++;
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

/*
 * Draws the latest frame and tells it was presented, as the program's drawing
 * thread does: a view of its own threads updates the rendering (and fires the
 * scroll events) only as frames are presented.
 */
static void
show(
	struct browser_view *view)
{
	browser_view_process(view);
	(void)browser_view_render_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
	browser_view_presented(view, 0);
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
		show(view);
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
		show(view);
		usleep(20000);
	}
	turn(view);
}

/* Presses the main button at a place. */
static void
down(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0);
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

/* Lets the main button go at a place. */
static void
up(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0);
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

/* Asks the page for a number (-1 when it told none). */
static double
number_of(
	struct browser_view *view,
	const char *script)
{
	const char *got;

	got = value_of(view, script);
	if (got[0] == '\0')
		return -1.0;
	return atof(got);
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

/* Counts one check of a number. */
static void
check_number(
	int ok,
	const char *what,
	double got,
	const char *wanted)
{
	char text[64];

	snprintf(text, sizeof(text), "%g", got);
	check(ok, what, text, wanted);
}

/*
 * Checks that the selection's end is in the line under a point of the content
 * (name and the line's number).  The glyphs are taller than the 20px line, so
 * a line's last pixel may answer the start of the next one instead.
 */
static void
check_focus(
	struct browser_view *view,
	const char *what,
	const char *name,
	const char *point)
{
	char script[512];
	const char *got;

	snprintf(script, sizeof(script),
	    "var p=Math.floor(%s),k=Math.floor(p/%d),c=getSelection().focusNode.data,o=getSelection().focusOffset;"
	    "c==='%s'+k||(p%%%d===%d&&c==='%s'+(k+1)&&o===0)?'ok':c+':'+o+' at '+p", point, LINE, name, LINE, LINE - 1, name);
	got = value_of(view, script);
	check(strcmp(got, "ok") == 0, what, got, "ok");
}

/* Gives every scroll of the page, and of the frame of another agent as it last told it. */
static void
places(
	struct browser_view *view,
	char *to,
	size_t size)
{
	const char *got;

	got = value_of(view, "[scrollY,s.scrollTop,s.scrollLeft,n.scrollTop,i.scrollTop,f.contentWindow.scrollY].join()");
	snprintf(to, size, "%s,%g", got, remote_told);
}

/* Empties the selection, puts every scroll back (the page's where it is given) and forgets what was told. */
static void
start(
	struct browser_view *view,
	double page_at)
{
	char script[512];

	snprintf(script, sizeof(script),
	    "getSelection().removeAllRanges();f.contentWindow.getSelection().removeAllRanges();"
	    "scrollTo(0,%g);s.scrollTop=0;s.scrollLeft=0;n.scrollTop=0;i.scrollTop=0;f.contentWindow.scrollTo(0,0);"
	    "g.contentWindow.postMessage('reset','*');1", page_at);
	(void)value_of(view, script);
	wait_ms(view, 600);
	page_told = -1.0;
	frame_told = -1.0;
	remote_told = -1.0;
	ends_told = 0;
}

/* Presses at a place, moves to another and holds the pointer there a while. */
static void
drag_to(
	struct browser_view *view,
	float x,
	float y,
	float to_x,
	float to_y)
{
	down(view, x, y);
	move(view, to_x, to_y);
	wait_ms(view, 300);
}

/* Lets the button go and checks that nothing moves after. */
static void
finish(
	struct browser_view *view,
	const char *name,
	float x,
	float y)
{
	char first[256];
	char later[256];
	char what[128];

	up(view, x, y);
	places(view, first, sizeof(first));
	wait_ms(view, 300);
	places(view, later, sizeof(later));
	snprintf(what, sizeof(what), "%s: nothing moves after the release", name);
	check(strcmp(first, later) == 0, what, later, first);
}

/* Shows a page. */
static void
load(
	struct browser_view *view,
	const char *path)
{
	int error;

	error = browser_view_load(view, path);
	if (error != 0)
		printf("FAIL: load %s: %d\n", path, error);
	wait_ms(view, 800);
}

/* Makes a view of the page. */
static int
make(
	int threaded,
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
	error = browser_view_load(*out, page_path);
	if (error != 0)
		return error;
	wait_ms(*out, 800);

	/* Succeeded: the page is shown. */
	return 0;
}

/* The page's own scroll: its bottom, its top, its belt, its middle, a press that did not move and a drag back. */
static void
page_cases(
	struct browser_view *view)
{
	double first;
	double far;
	double near;
	double later;
	int ends;

	/* P1: beyond the bottom the page scrolls, the selection with it, and one scrollend follows the release. */
	start(view, 0);
	drag_to(view, 10, 310, 10, 610);
	far = number_of(view, "scrollY");
	check_number(far >= 60.0, "P1: the page scrolls down beyond the bottom edge", far, ">= 60");
	ends_told = 0;
	finish(view, "P1", 10, 610);
	check_focus(view, "P1: the selection reaches the last line shown", "t", "scrollY+599");
	ends = ends_told;
	check_number(ends >= 1, "P1: a scrollend follows", (double)ends, ">= 1");
	wait_ms(view, 600);

	/* P2: beyond the top it scrolls up. */
	start(view, 500);
	drag_to(view, 10, 310, 10, -10);
	first = number_of(view, "scrollY");
	check_number(first <= 440.0 && first >= 0.0, "P2: the page scrolls up beyond the top edge", first, "<= 440");
	finish(view, "P2", 10, -10);
	wait_ms(view, 600);

	/* P3: inside the belt it scrolls, more slowly. */
	start(view, 0);
	drag_to(view, 10, 310, 10, 590);
	near = number_of(view, "scrollY");
	check_number(near >= 20.0 && near < far, "P3: the belt scrolls more slowly than beyond it", near, ">= 20, < P1");
	finish(view, "P3", 10, 590);
	wait_ms(view, 600);

	/* P4: in the middle nothing moves. */
	start(view, 0);
	drag_to(view, 10, 310, 10, 500);
	first = number_of(view, "scrollY");
	check_number(first == 0.0, "P4: the middle scrolls nothing", first, "0");
	finish(view, "P4", 10, 500);
	wait_ms(view, 600);

	/* P5: a press in the belt that hardly moved scrolls nothing. */
	start(view, 0);
	drag_to(view, 10, 595, 12, 596);
	first = number_of(view, "scrollY");
	check_number(first == 0.0, "P5: a press that did not move scrolls nothing", first, "0");
	finish(view, "P5", 12, 596);
	wait_ms(view, 600);

	/* P6: back in the middle it stops. */
	start(view, 0);
	drag_to(view, 10, 310, 10, 610);
	move(view, 10, 400);
	wait_ms(view, 100);
	first = number_of(view, "scrollY");
	wait_ms(view, 300);
	later = number_of(view, "scrollY");
	check_number(first == later && first > 0.0, "P6: the pointer back in the middle stops the scroll", later, "as before");
	finish(view, "P6", 10, 400);
	wait_ms(view, 600);
}

/* What keeps the page still or stops its scroll: overflow hidden, a selection the page emptied, a new page and a pending press. */
static void
stop_cases(
	struct browser_view *view)
{
	double first;
	double later;

	/* P7: overflow hidden is not the person's to scroll. */
	start(view, 0);
	(void)value_of(view, "document.documentElement.style.overflow='hidden';1");
	drag_to(view, 10, 310, 10, 610);
	first = number_of(view, "scrollY");
	check_number(first == 0.0, "P7: overflow hidden scrolls nothing", first, "0");
	finish(view, "P7", 10, 610);
	(void)value_of(view, "document.documentElement.style.overflow='';1");
	wait_ms(view, 600);

	/* P8: a selection the page emptied ends the scroll. */
	start(view, 0);
	drag_to(view, 10, 310, 10, 610);
	(void)value_of(view, "getSelection().removeAllRanges();1");
	wait_ms(view, 100);
	first = number_of(view, "scrollY");
	wait_ms(view, 300);
	later = number_of(view, "scrollY");
	check_number(first == later && first > 0.0, "P8: a selection the page emptied stops the scroll", later, "as before");
	finish(view, "P8", 10, 610);
	wait_ms(view, 600);

	/* P9: another page loaded during the drag opens at its top. */
	start(view, 0);
	drag_to(view, 10, 310, 10, 610);
	load(view, other_path);
	wait_ms(view, 500);
	first = number_of(view, "scrollY");
	check_number(first == 0.0, "P9: a new page is shown at its top", first, "0");
	up(view, 10, 610);
	load(view, page_path);
	wait_ms(view, 600);

	/* P10: a press inside the selection waits without a scroll. */
	start(view, 0);
	(void)value_of(view, "getSelection().setBaseAndExtent(t.children[28].firstChild,0,t.children[29].firstChild,3);1");
	down(view, 10, 590);
	wait_ms(view, 300);
	first = number_of(view, "scrollY");
	check_number(first == 0.0, "P10: a press inside the selection scrolls nothing", first, "0");
	finish(view, "P10", 10, 590);
	wait_ms(view, 600);
}

/* The scrollers: their belts and both axes, overflow hidden, and the ones around them. */
static void
scroller_cases(
	struct browser_view *view)
{
	double first;
	double second;
	double page;

	/* S1: the belt of a scroller scrolls it, the selection with it, the page staying. */
	start(view, 0);
	drag_to(view, 410, 130, 410, 195);
	first = number_of(view, "s.scrollTop");
	check_number(first >= 40.0, "S1: the scroller's belt scrolls it", first, ">= 40");
	page = number_of(view, "scrollY");
	check_number(page == 0.0, "S1: the page stays", page, "0");
	finish(view, "S1", 410, 195);
	check_focus(view, "S1: the selection reaches the last line shown", "s", "s.scrollTop+95");
	wait_ms(view, 600);

	/* S2: beyond its right edge it scrolls across. */
	start(view, 0);
	drag_to(view, 410, 130, 705, 130);
	first = number_of(view, "s.scrollLeft");
	check_number(first > 0.0, "S2: the scroller scrolls across beyond its right edge", first, "> 0");
	second = number_of(view, "s.scrollTop");
	check_number(second == 0.0, "S2: and not down", second, "0");
	finish(view, "S2", 705, 130);
	wait_ms(view, 600);

	/* S3: overflow hidden is not the person's to scroll. */
	start(view, 0);
	(void)value_of(view, "s.style.overflow='hidden';1");
	drag_to(view, 410, 130, 410, 195);
	first = number_of(view, "s.scrollTop");
	check_number(first == 0.0, "S3: overflow hidden scrolls nothing", first, "0");
	finish(view, "S3", 410, 195);
	(void)value_of(view, "s.style.overflow='';1");
	wait_ms(view, 600);

	/* N1: the inner scroller reaches its end; the outer one waits for its own belt. */
	start(view, 0);
	drag_to(view, 410, 240, 410, 290);
	first = number_of(view, "i.scrollTop");
	check_number(first == 100.0, "N1: the inner scroller scrolls to its end", first, "100");
	second = number_of(view, "n.scrollTop");
	check_number(second == 0.0, "N1: the outer one stays in its middle", second, "0");
	finish(view, "N1", 410, 290);
	wait_ms(view, 600);

	/* N2: beyond both, the inner one first, then the one around it. */
	start(view, 0);
	drag_to(view, 410, 240, 410, 330);
	wait_ms(view, 600);
	first = number_of(view, "i.scrollTop");
	check_number(first == 100.0, "N2: the inner scroller scrolls to its end", first, "100");
	second = number_of(view, "n.scrollTop");
	check_number(second > 0.0, "N2: then the one around it", second, "> 0");
	page = number_of(view, "scrollY");
	check_number(page == 0.0, "N2: the page stays", page, "0");
	finish(view, "N2", 410, 330);
	wait_ms(view, 600);
}

/* The frames: one of the page's agent, and one of another, which only a view of its own threads has. */
static void
frame_cases(
	struct browser_view *view,
	int threaded)
{
	/* F1: a frame's page scrolls, the page around it stays. */
	start(view, 0);
	drag_to(view, 410, 350, 410, 450);
	check_number(frame_told > 0.0, "F1: the frame's page scrolls", frame_told, "> 0");
	check_number(page_told == -1.0, "F1: the page around it stays", page_told, "-1");
	finish(view, "F1", 410, 450);
	wait_ms(view, 600);

	/* G1: a frame of another agent scrolls its own page only. */
	if (threaded) {
		start(view, 0);
		drag_to(view, 410, 470, 410, 570);
		check_number(remote_told > 0.0, "G1: the other agent's frame scrolls", remote_told, "> 0");
		check_number(page_told == -1.0, "G1: the page around it stays", page_told, "-1");
		finish(view, "G1", 410, 570);
		wait_ms(view, 600);
	}
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	FILE *page;
	int error;
	int threaded;

	/* The pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s BUILD_DIR\n", argv[0]);
		return 2;
	}
	snprintf(page_path, sizeof(page_path), "%s/page.html", argv[1]);
	page = fopen(page_path, "w");
	if (page == NULL || fwrite(page_text, 1, sizeof(page_text) - 1, page) != sizeof(page_text) - 1 || fclose(page) != 0) {
		printf("FAIL (the page)\n");
		return 1;
	}
	snprintf(other_path, sizeof(other_path), "%s/other.html", argv[1]);
	page = fopen(other_path, "w");
	if (page == NULL || fwrite(other_text, 1, sizeof(other_text) - 1, page) != sizeof(other_text) - 1 || fclose(page) != 0) {
		printf("FAIL (the other page)\n");
		return 1;
	}
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		page_cases(view);
		stop_cases(view);
		scroller_cases(view);
		frame_cases(view, threaded);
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
