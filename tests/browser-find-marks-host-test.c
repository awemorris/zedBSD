/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the search in a page shows: the places found are
 * painted and one is marked, which one is marked as the words and the page
 * change and with browser_view_find_next, the place marked brought into view
 * (the document, a box that scrolls and a frame), the selection
 * browser_view_find_select makes, and the paint gone after the end.
 *
 * Run from the repository's root by tests/browser-find-marks-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * (with the font web.ttf in it).  Prints one line per check and a summary;
 * the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The colors of a place found and of the one marked. */
#define PLACE		0xffe066U
#define MARKED		0xff9632U

/* How many matches the large page has, for the time of its painting. */
#define LARGE_PARAGRAPHS	20000

/* The font every page declares, and lines of 60 pixels. */
#define STYLE		"<style>@font-face{font-family:W;src:url(web.ttf)}html,body{margin:0;padding:0}" \
			"body{font:40px/60px W;background:#fff;color:#000}p{margin:0}b{font-weight:normal}</style>"

/* The script that tells what a key "eval:..." evaluates to. */
#define EVAL		"<script>addEventListener('keyup',function(kev){if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);</script>"

/* The page of the order: twelve places 300 pixels apart, the fifth and ninth longer. */
static const char places_text[] =
	"<!DOCTYPE html><meta charset=\"utf-8\">" STYLE "<style>*{overflow-anchor:none}p{margin-bottom:240px}</style>" EVAL
	"<p>za</p><p>za</p><p>za</p><p>za</p><p>zab</p><p>za</p>"
	"<p>za</p><p>za</p><p>zab</p><p>za</p><p>za</p><p>za</p>"
	"<div style=height:600px></div>";

/* The page with one place far down. */
static const char far_text[] =
	"<!DOCTYPE html><meta charset=\"utf-8\">" STYLE EVAL "<div style=height:3000px></div><p>za</p><div style=height:3000px></div>";

/* The page of the paint. */
static const char paint_text[] =
	"<!DOCTYPE html><meta charset=\"utf-8\">" STYLE "<style>::highlight(g){background-color:#00ff00}</style>" EVAL
	"<p id=a>za<b>pp</b>a</p>"
	"<p>zhi<span style=\"visibility:hidden\">x</span>dden</p>"
	"<p style=\"text-transform:uppercase\">zstra\xc3\x9f" "e</p>"
	"<p id=h>zhl</p>"
	"<p id=s>zsel</p>";

/* The page of the places out of view: a box that scrolls, a frame, a long line and a word far down. */
static const char reveal_text[] =
	"<!DOCTYPE html><meta charset=\"utf-8\">" STYLE EVAL
	"<div style=\"height:200px;overflow:auto\"><div style=height:1000px></div><p>zbox</p><div style=height:1000px></div></div>"
	"<iframe style=\"display:block;width:600px;height:200px;border:0\" srcdoc=\"<style>@font-face{font-family:W;src:url(web.ttf)}"
	"body{margin:0;font:40px/60px W}p{margin:0}</style><div style=height:1000px></div><p>zinner</p>\"></iframe>"
	"<p style=\"white-space:pre\">"
	"                                                                                                    zright"
	"                                                                                                    end</p>"
	"<div style=height:2540px></div><p>zfar</p><div style=height:3000px></div>";

/* The rows of a color in the last drawing. */
struct color_box {
	int count;
	int x0;
	int y0;
	int x1;
	int y1;
};

/* The last value ("R ...") the page told. */
static char result_line[512];

/* What the find_told callback was told last, and how many times since a step began. */
static int told_count;
static struct browser_find told_last;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void find_told(void *context, struct browser_view *view, const struct browser_find *found);
static void wake(void *context);
static double now_ms(void);
static void wait_ms(struct browser_view *view, int ms);
static int wait_told(struct browser_view *view, int ms);
static void check(int ok, const char *what);
static void look(struct browser_view *view, const char *words);
static void step(struct browser_view *view, int backward);
static void expect(const char *what, unsigned current, unsigned count);
static void expect_scroll(struct browser_view *view, const char *what, double low, double high);
static struct color_box box_of(uint32_t color);
static int gapless(uint32_t color);
static void scroll_to(struct browser_view *view, double y);
static const char *value_of(struct browser_view *view, const char *script);
static void write_page(const char *directory, const char *name, const char *text);
static void load(struct browser_view *view, const char *directory, const char *name);
static void write_large(const char *directory, const char *name);
static int make(int threaded, const char *directory, void *stack_base, struct browser_view **out);
static void order(struct browser_view *view, const char *directory);
static void changes(struct browser_view *view, const char *directory);
static void paint(struct browser_view *view, const char *directory);
static void reveal(struct browser_view *view, const char *directory);
static void large(struct browser_view *view, const char *directory);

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

/* Keeps what the search has found. */
static void
find_told(
	void *context,
	struct browser_view *view,
	const struct browser_find *found)
{
	(void)context;
	(void)view;

	told_count++;
	told_last = *found;
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
}

/* The monotonic clock in milliseconds. */
static double
now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
}

/* Runs the view's work and draws it for a while. */
static void
wait_ms(
	struct browser_view *view,
	int ms)
{
	int passed;

	for (passed = 0; passed < ms; passed += 10) {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		usleep(10000);
	}
}

/* Runs the view until the search told something done, then lets it draw; reports whether it told within ms. */
static int
wait_told(
	struct browser_view *view,
	int ms)
{
	double end;

	end = now_ms() + ms;
	while (now_ms() < end) {
		browser_view_process(view);
		if (told_count > 0 && told_last.done) {
			wait_ms(view, 200);
			return 1;
		}
		usleep(2000);
	}
	wait_ms(view, 200);
	return 0;
}

/* Counts one check. */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok) {
		printf("ok: %s\n", what);
		return;
	}
	failures++;
	printf("FAIL: %s\n", what);
}

/* Looks for words and waits for the search to be done. */
static void
look(
	struct browser_view *view,
	const char *words)
{
	told_count = 0;
	memset(&told_last, 0, sizeof(told_last));
	if (browser_view_find(view, words, 0) != 0)
		check(0, "browser_view_find");
	(void)wait_told(view, 10000);
}

/* Marks the next place, or the one before, and waits for it to be told. */
static void
step(
	struct browser_view *view,
	int backward)
{
	told_count = 0;
	if (browser_view_find_next(view, backward) != 0)
		check(0, "browser_view_find_next");
	(void)wait_told(view, 5000);
}

/* Checks the place marked and the count the last report said. */
static void
expect(
	const char *what,
	unsigned current,
	unsigned count)
{
	char name[512];

	snprintf(name, sizeof(name), "%s (current %u count %u; told %d times: current %u count %u done %d)", what, current, count,
	    told_count, told_last.current, told_last.count, told_last.done);
	check(told_count > 0 && told_last.done && told_last.current == current && told_last.count == count, name);
}

/* Checks the view's scroll. */
static void
expect_scroll(
	struct browser_view *view,
	const char *what,
	double low,
	double high)
{
	char name[512];
	double y;

	y = browser_view_scroll_y(view);
	snprintf(name, sizeof(name), "%s (scroll %.0f, from %.0f to %.0f)", what, y, low, high);
	check(y >= low && y <= high, name);
}

/* The pixels of a color in the last drawing, and the rectangle they are in. */
static struct color_box
box_of(
	uint32_t color)
{
	struct color_box box;
	int x;
	int y;

	memset(&box, 0, sizeof(box));
	box.x0 = WIDTH;
	box.y0 = HEIGHT;
	for (y = 0; y < HEIGHT; y++) {
		for (x = 0; x < WIDTH; x++) {
			if ((pixels[y * WIDTH + x] & 0xffffffU) != color)
				continue;
			box.count++;
			if (x < box.x0)
				box.x0 = x;
			if (x > box.x1)
				box.x1 = x;
			if (y < box.y0)
				box.y0 = y;
			if (y > box.y1)
				box.y1 = y;
		}
	}
	return box;
}

/* Whether the top row of a color's rectangle is that color from end to end. */
static int
gapless(
	uint32_t color)
{
	struct color_box box;
	int x;

	box = box_of(color);
	if (box.count == 0)
		return 0;
	for (x = box.x0; x <= box.x1; x++) {
		if ((pixels[(box.y0 + 1) * WIDTH + x] & 0xffffffU) != color)
			return 0;
	}
	return 1;
}

/* Scrolls the page and lets it draw. */
static void
scroll_to(
	struct browser_view *view,
	double y)
{
	(void)browser_view_scroll_to(view, 0.0, y);
	wait_ms(view, 300);
}

/* Asks the page for the value of an expression. */
static const char *
value_of(
	struct browser_view *view,
	const char *script)
{
	char name[1024];
	int round;

	result_line[0] = '\0';
	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	for (round = 0; round < 200 && result_line[0] == '\0'; round++) {
		browser_view_process(view);
		usleep(2000);
	}
	return result_line;
}

/* Writes a page's file in the directory. */
static void
write_page(
	const char *directory,
	const char *name,
	const char *text)
{
	char path[1024];
	FILE *page;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	page = fopen(path, "w");
	if (page == NULL || fputs(text, page) < 0 || fclose(page) != 0) {
		printf("FAIL (the page %s)\n", path);
		exit(1);
	}
}

/* Loads a page of the directory and waits for it to be shown. */
static void
load(
	struct browser_view *view,
	const char *directory,
	const char *name)
{
	char path[1024];

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	(void)browser_view_load(view, path);
	wait_ms(view, 1200);
}

/* Writes the page of many places. */
static void
write_large(
	const char *directory,
	const char *name)
{
	char path[1024];
	FILE *page;
	int i;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	page = fopen(path, "w");
	if (page == NULL) {
		printf("FAIL (the large page)\n");
		exit(1);
	}
	fputs("<!DOCTYPE html><meta charset=\"utf-8\">" STYLE, page);
	for (i = 0; i < LARGE_PARAGRAPHS; i++)
		fputs("<p>zmany</p>", page);
	if (fclose(page) != 0) {
		printf("FAIL (the large page)\n");
		exit(1);
	}
}

/* Makes a view. */
static int
make(
	int threaded,
	const char *directory,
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
	callbacks.find_told = find_told;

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
	load(*out, directory, "places.html");

	/* Succeeded: a page is shown. */
	return 0;
}

/* Which place is marked as the words change and with find_next. */
static void
order(
	struct browser_view *view,
	const char *directory)
{
	int i;

	load(view, directory, "places.html");

	/* Nothing to do without a search. */
	told_count = 0;
	check(browser_view_find_next(view, 0) == 0, "next without a search reports 0");
	check(browser_view_find_select(view) == 0, "select without a search reports 0");
	wait_ms(view, 300);
	check(told_count == 0, "nothing told without a search");

	/* The first place below the top of what is shown is marked. */
	scroll_to(view, 600.0);
	look(view, "za");
	expect("the first place in view", 3, 12);
	expect_scroll(view, "a place in view is not scrolled to", 600, 600);
	step(view, 0);
	expect("next", 4, 12);
	expect_scroll(view, "a place in view after next", 600, 600);

	/* Typing keeps to the place marked, and deleting keeps the same one. */
	look(view, "zab");
	expect("typed: the first from the place marked", 1, 2);
	look(view, "za");
	expect("deleted: the same place", 5, 12);

	/* Round at the ends. */
	for (i = 0; i < 7; i++)
		step(view, 0);
	expect("next to the last", 12, 12);
	step(view, 0);
	expect("next after the last", 1, 12);
	step(view, 1);
	expect("previous before the first", 12, 12);

	/* Typing from the last goes round to the first. */
	look(view, "zab");
	expect("typed from the last: round to the first", 1, 2);
	scroll_to(view, 1500.0);
	look(view, "zabq");
	expect("no place", 0, 0);
	expect_scroll(view, "no place does not scroll", 1500, 1500);
	told_count = 0;
	(void)browser_view_find_next(view, 0);
	wait_ms(view, 300);
	check(told_count == 0, "next with no place tells nothing");

	/* No place below the top: the first one. */
	(void)browser_view_find_end(view);
	scroll_to(view, 2700.0);
	look(view, "zab");
	expect("none below the top: the first", 1, 2);
	expect_scroll(view, "and it is scrolled to", 800, 1200);

	/* Steps asked while the search goes on are done at its end. */
	(void)browser_view_find_end(view);
	scroll_to(view, 0.0);
	told_count = 0;
	(void)browser_view_find(view, "za", 0);
	(void)browser_view_find_next(view, 0);
	(void)browser_view_find_next(view, 0);
	(void)wait_told(view, 5000);
	expect("steps during the search", 3, 12);
}

/* A page that changes, another page, and the view without focus. */
static void
changes(
	struct browser_view *view,
	const char *directory)
{
	struct color_box box;

	(void)browser_view_find_end(view);
	load(view, directory, "places.html");
	scroll_to(view, 600.0);
	look(view, "za");
	expect("before the changes", 3, 12);

	/* A paragraph added before the place marked: it stays the marked one and the page does not move. */
	told_count = 0;
	(void)value_of(view, "var p=document.createElement('p');p.textContent='za';document.body.insertBefore(p,document.body.firstChild);1");
	wait_ms(view, 2000);
	expect("a place added before", 4, 13);
	expect_scroll(view, "the page does not move", 600, 600);
	box = box_of(MARKED);
	check(box.count > 0 && box.y0 >= 295 && box.y0 <= 340, "the marked place is still the same text, 300 pixels lower");

	/* The place marked taken out: the same number. */
	told_count = 0;
	(void)value_of(view, "document.body.removeChild(document.getElementsByTagName('p')[3]);1");
	wait_ms(view, 2000);
	expect("the marked text removed: the same number", 4, 12);
	expect_scroll(view, "still not moved", 600, 600);

	/* The last one taken out with it marked: the last. */
	look(view, "za");
	for (; told_last.current != 12 && told_last.current != 0; )
		step(view, 0);
	told_count = 0;
	(void)value_of(view, "var l=document.getElementsByTagName('p');document.body.removeChild(l[l.length-1]);1");
	wait_ms(view, 2000);
	expect("the last removed: the new last", 11, 11);

	/* Another page: its first place in view is marked and the page does not move. */
	told_count = 0;
	load(view, directory, "far.html");
	wait_ms(view, 500);
	expect("another page", 1, 1);
	expect_scroll(view, "another page does not scroll", 0, 0);
	(void)browser_view_find_end(view);
}

/* What is painted, and the selection and the end. */
static void
paint(
	struct browser_view *view,
	const char *directory)
{
	struct color_box box;
	struct color_box places;
	int short_width;
	int long_width;
	const char *value;

	load(view, directory, "paint.html");

	/* One word across elements. */
	look(view, "zappa");
	expect("across elements", 1, 1);
	box = box_of(MARKED);
	check(box.count > 0 && box.x1 - box.x0 + 1 >= 110 && box.y1 < 60 && gapless(MARKED), "across elements is painted without a gap");
	value = value_of(view, "CSS.highlights.size+':'+getSelection().toString()");
	check(strcmp(value, "0:") == 0, "the script sees no highlight and no selection");

	/* Several places: one marked, the others pale. */
	look(view, "z");
	box = box_of(MARKED);
	places = box_of(PLACE);
	check(box.count > 0 && box.y1 < 60 && places.count > 0 && places.y0 >= 60, "the marked place is darker than the others");

	/* Hidden text in a match is not painted. */
	look(view, "zhidden");
	box = box_of(MARKED);
	check(box.count > 0 && box.y0 >= 60 && !gapless(MARKED), "a hidden letter is not painted");

	/* A letter that gives two is painted whole. */
	look(view, "zstras");
	box = box_of(MARKED);
	short_width = box.x1 - box.x0 + 1;
	look(view, "zstrass");
	box = box_of(MARKED);
	long_width = box.x1 - box.x0 + 1;
	check(short_width > 0 && short_width == long_width, "a sharp s that gives two is painted whole");

	/* Over a ::highlight(). */
	(void)value_of(view, "var r=new Range();r.selectNodeContents(document.getElementById('h'));CSS.highlights.set('g',new Highlight(r));1");
	look(view, "zhl");
	box = box_of(MARKED);
	places = box_of(0x00ff00U);
	check(box.count > 0 && places.count == 0, "painted over ::highlight()");
	(void)value_of(view, "CSS.highlights.clear();1");

	/* Over the selection, and without focus. */
	(void)value_of(view, "getSelection().selectAllChildren(document.getElementById('s'));1");
	look(view, "zsel");
	box = box_of(MARKED);
	check(box.count > 0 && box.y0 >= 240, "painted over the selection");
	(void)browser_view_focus(view, 0);
	wait_ms(view, 500);
	box = box_of(MARKED);
	check(box.count > 0, "painted without focus");
	(void)browser_view_focus(view, 1);

	/* The end takes the paint away and leaves the selection. */
	(void)browser_view_find_end(view);
	wait_ms(view, 500);
	check(box_of(MARKED).count == 0 && box_of(PLACE).count == 0, "no paint after the end");
	value = value_of(view, "getSelection().toString()");
	check(strcmp(value, "zsel") == 0, "the end leaves the selection");

	/* The place marked becomes the selection, and the search ends. */
	look(view, "zappa");
	told_count = 0;
	check(browser_view_find_select(view) == 0, "select the place");
	wait_ms(view, 500);
	value = value_of(view, "getSelection().toString()");
	check(strcmp(value, "zappa") == 0, "the place marked is selected");
	check(box_of(MARKED).count == 0 && box_of(PLACE).count == 0, "no paint after select");
	(void)value_of(view, "document.body.appendChild(document.createTextNode('zappa'));1");
	wait_ms(view, 800);
	check(told_count == 0, "nothing told after select");

	/* A selected sharp s is the whole letter. */
	look(view, "zstras");
	(void)browser_view_find_select(view);
	wait_ms(view, 300);
	value = value_of(view, "getSelection().toString()");
	check(strcmp(value, "ZSTRASS") == 0, "a select ends after the whole sharp s");
}

/* The place marked brought into view. */
static void
reveal(
	struct browser_view *view,
	const char *directory)
{
	struct color_box box;
	const char *value;
	double middle;

	load(view, directory, "reveal.html");

	/* Far down: centered. */
	look(view, "zfar");
	box = box_of(MARKED);
	check(box.count > 0 && (box.y0 + box.y1) / 2 >= 255 && (box.y0 + box.y1) / 2 <= 345, "a place far down is centered");

	/* Partly out at the top: to the nearer edge; in view: not moved. */
	scroll_to(view, 3030.0);
	step(view, 0);
	expect_scroll(view, "partly out goes to the nearer edge", 2985, 3015);
	scroll_to(view, 2900.0);
	step(view, 0);
	expect_scroll(view, "in view is not moved", 2900, 2900);

	/* Inside a box that scrolls and inside a frame. */
	scroll_to(view, 0.0);
	look(view, "zbox");
	box = box_of(MARKED);
	check(box.count > 0 && box.y0 >= 0 && box.y1 < 200, "a place inside a scrolling box is shown");
	look(view, "zinner");
	box = box_of(MARKED);
	check(box.count > 0 && box.y0 >= 200 && box.y1 < 400, "a place inside a frame is shown");

	/* Far to the right: centered across (the drawing on the CPU does not follow the scroll across, so the page is asked). */
	look(view, "zright");
	value = value_of(view, "var p=document.querySelectorAll('p')[1],r=new Range();r.setStart(p.firstChild,100);r.setEnd(p.firstChild,106);"
	    "var b=r.getBoundingClientRect();b.left+b.width/2");
	middle = atof(value);
	check(middle >= 320.0 && middle <= 480.0, "a place far right is centered");
	(void)browser_view_find_end(view);
}

/* The time of painting a page of very many places. */
static void
large(
	struct browser_view *view,
	const char *directory)
{
	double start;
	double spent;
	int i;

	load(view, directory, "large.html");
	wait_ms(view, 3000);
	look(view, "zmany");
	expect("many places", 1, 20000);

	/* Each step repaints every place. */
	spent = 0.0;
	for (i = 0; i < 5; i++) {
		told_count = 0;
		(void)browser_view_find_next(view, 0);
		start = now_ms();
		while (told_count == 0 && now_ms() - start < 10000.0)
			browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		spent += now_ms() - start;
	}
	printf("many places: a step with its painting %.0f ms\n", spent / 5.0);
	check(box_of(MARKED).count > 0, "the marked place of many is painted");
	(void)browser_view_find_end(view);
}

/* The test: the order, the changes, the paint and the reveal in both threadings, and the large page. */
int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	int error;
	int threaded;

	if (argc < 2) {
		fprintf(stderr, "usage: %s BUILD_DIR\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	write_page(argv[1], "places.html", places_text);
	write_page(argv[1], "far.html", far_text);
	write_page(argv[1], "paint.html", paint_text);
	write_page(argv[1], "reveal.html", reveal_text);
	write_large(argv[1], "large.html");
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, argv[1], __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		order(view, argv[1]);
		changes(view, argv[1]);
		paint(view, argv[1]);
		reveal(view, argv[1]);
		if (!threaded)
			large(view, argv[1]);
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
