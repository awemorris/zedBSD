/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for how text an input method composes is drawn: a ground and an
 * ink that suit the color of the field's text, one pair for the reading and
 * one for the part being converted, in an input, a textarea and an editing
 * host (along a vertical line too), the underline where no ground can be
 * drawn, and no ground and no underline for text composed bare (an end of
 * -2).  The colors expected are those of the composed-text table, and the
 * widths those of a 16px monospaced font (9.6px a character).
 *
 *   browser-control-compose-ground-host-test BUILD_DIR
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
#define OUTPUT_MAX	4096
#define PATH_MAX_LEN	512
#define ITEMS_MAX	512

/* The view's size, which the pixel checks draw at. */
#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600

/* The light set's grounds and inks, and the dark set's. */
#define LIGHT_GROUND		"#ffb6d2f5"
#define LIGHT_INK		"#ff1f2328"
#define LIGHT_FOCUS_GROUND	"#ff2563eb"
#define LIGHT_FOCUS_INK		"#ffffffff"
#define DARK_GROUND		"#ff3a5a98"
#define DARK_INK		"#ffdcdfe6"
#define DARK_FOCUS_GROUND	"#ff93c5fd"
#define DARK_FOCUS_INK		"#ff101828"

/* The highlight of a selection, and the color the pages give their text. */
#define HIGHLIGHT	"#59338fff"
#define PAGE_INK	"#ff123456"

/* The kinds of display list item the checks read. */
#define ITEM_RECT	1
#define ITEM_TEXT	2
#define ITEM_CLIP	3

/* One item of the display list. */
struct item {
	int kind;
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

/* The items of the display list read last. */
static struct item items[ITEMS_MAX];
static size_t item_count;

/* The pixels the view was drawn into last. */
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;
static unsigned pages;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int run_suites(void *stack_base, int threading);
static int create_view(void *stack_base, int threading);
static void load(const char *html, const char *setup);
static void settle(void);
static void named(const char *name);
static void ime(const char *text);
static void ime_at(const char *text, int begin, int cursor);
static void commit(const char *text);
static void truth(const char *label, int holds);
static void read_list(void);
static void read_line(char *line);
static size_t count_rects(const char *color, float x, float width);
static int lies_along(const char *color, float y, float height);
static const struct item *find_rect(const char *color, size_t nth);
static size_t count_compose(void);
static size_t count_carets(const char *color);
static size_t count_texts(const char *color);
static int inked_in(const char *ground, const char *ink);
static size_t count_pixels(uint32_t color);
static void test_field(void);
static void test_colors(void);
static void test_textarea(void);
static void test_offsets(void);
static void test_editing(void);
static void test_right_to_left(void);
static void test_two_texts(void);
static void test_fallback(void);
static void test_vertical(void);
static void test_frames(void);
static void test_bare(void);

/*
 * The page every case loads: its controls, then a script that focuses the
 * one of class h.  F2 runs the case's next step, and every key with the
 * input method's code is written out.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head>"
	"<body style='margin:0;font:16px/20px monospace'>";

static const char page_script[] =
	"<script>"
	"var h=document.querySelector('.h'),steps=[];"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F2'){e.preventDefault();steps.shift()();}"
	"},true);"
	"h.focus();"
	"['compositionstart','compositionupdate','compositionend','input'].forEach(function(t){"
	"  h.addEventListener(t,function(e){console.log(t)})});";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The style of a field, a textarea and an editing host with nothing around their text. */
#define BARE	"border:0;padding:0;outline:0;margin:0;font:16px/20px monospace;color:#123456"

/* The setup that puts the caret at the end of the first text of the editing host. */
#define CARET_END	"steps=[function(){getSelection().collapse(h.firstChild,h.firstChild.length)}];"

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
		fprintf(stderr, "usage: browser-control-compose-ground-host-test BUILD_DIR\n");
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

	/* Runs the suites in a view of this thread, and in one of its own threads as a window's program has. */
	error = run_suites(stack_base, BROWSER_THREADING_CALLER);
	if (error != 0)
		return 2;
	error = run_suites(stack_base, BROWSER_THREADING_OWN);
	if (error != 0)
		return 2;

	/* Reports summary and exit status. */
	printf("browser-control-compose-ground-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Runs every suite in a view whose pages run where threading says. */
static int
run_suites(
	void *stack_base,
	int threading)
{
	int error;

	/* Creates the view every case loads its page in. */
	printf("threading %d\n", threading);
	error = create_view(stack_base, threading);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return error;
	}

	/* The suites, each case in a page of its own. */
	test_field();
	test_colors();
	test_textarea();
	test_offsets();
	test_editing();
	test_right_to_left();
	test_two_texts();
	test_fallback();
	test_vertical();
	test_frames();
	test_bare();
	browser_view_destroy(view);

	/* Succeeded: the suites ran. */
	return 0;
}

/* Tests an input: the reading, the part being converted, a hidden cursor, the commit, maxlength and a password. */
static void
test_field(void)
{
	const struct item *ground;

	/* The reading stands on the light ground with its ink, the caret in that ink and no underline. */
	load("<input class=h style='" BARE ";width:300px;height:20px' value=ab>", "steps=[function(){h.setSelectionRange(2,2)}];");
	named("F2");
	ime("knj");
	read_list();
	truth("field-reading-ground", count_rects(LIGHT_GROUND, 19.2f, 28.8f) == 1);
	truth("field-reading-ink", inked_in(LIGHT_GROUND, LIGHT_INK));
	truth("field-reading-caret", count_carets(LIGHT_INK) == 1);
	truth("field-reading-no-underline", count_rects(PAGE_INK, -1.0f, 28.8f) == 0);
	ground = find_rect(LIGHT_GROUND, 0);
	truth("field-reading-height", ground != NULL && ground->height > 10.0f);

	/* The page's own ink is not seen on the ground, which is. */
	truth("field-reading-pixels", count_pixels(0xffb6d2f5U) > 200);

	/* The part being converted stands on the focus ground over the whole, without a caret or a highlight. */
	ime_at("knj", 0, 2);
	read_list();
	truth("field-focus-whole", count_rects(LIGHT_GROUND, 19.2f, 28.8f) == 1);
	truth("field-focus-ground", count_rects(LIGHT_FOCUS_GROUND, 19.2f, 19.2f) == 1);
	truth("field-focus-ink", inked_in(LIGHT_FOCUS_GROUND, LIGHT_FOCUS_INK));
	truth("field-focus-no-caret", count_carets(NULL) == 0);
	truth("field-focus-no-highlight", count_rects(HIGHLIGHT, -1.0f, -1.0f) == 0);
	truth("field-focus-pixels", count_pixels(0xff2563ebU) > 100);

	/* A hidden cursor shows no caret, and the page hears nothing of that alone. */
	ime_at("knj", 3, 3);
	output_used = 0;
	output[0] = '\0';
	ime_at("knj", -1, -1);
	read_list();
	truth("field-hidden-ground", count_rects(LIGHT_GROUND, 19.2f, 28.8f) == 1);
	truth("field-hidden-no-caret", count_carets(NULL) == 0);
	ime_at("knj", 3, 3);
	read_list();
	truth("field-caret-again", count_carets(LIGHT_INK) == 1);

	/* Committed, nothing is composed and the caret is the text's color again. */
	commit("knj");
	read_list();
	truth("field-committed", count_compose() == 0);
	truth("field-committed-caret", count_carets(PAGE_INK) == 1);

	/* Text past maxlength while composed stands on the ground all the same. */
	load("<input class=h maxlength=2 style='" BARE ";width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("field-maxlength", count_rects(LIGHT_GROUND, 0.0f, 28.8f) == 1);

	/* A password field shows no composition. */
	load("<input class=h type=password style='" BARE ";width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("field-password", count_compose() == 0);

	/* A view without its program's focus draws no caret, the composed text staying on its ground. */
	load("<input class=h style='" BARE ";width:300px;height:20px'>", "");
	ime("knj");
	browser_view_focus(view, 0);
	settle();
	read_list();
	truth("field-unfocused-no-caret", count_carets(NULL) == 0);
	browser_view_focus(view, 1);
	settle();
}

/* Tests that the set is chosen by the color the text shows, and that a text that shows none has no ground. */
static void
test_colors(void)
{
	/* A light text takes the dark set, for the reading and the part converted. */
	load("<input class=h style='" BARE ";color:#eeeeee;background:#000000;width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("dark-reading-ground", count_rects(DARK_GROUND, 0.0f, 28.8f) == 1);
	truth("dark-reading-ink", inked_in(DARK_GROUND, DARK_INK));
	truth("dark-reading-caret", count_carets(DARK_INK) == 1);
	ime_at("knj", 0, 2);
	read_list();
	truth("dark-focus-ground", count_rects(DARK_FOCUS_GROUND, 0.0f, 19.2f) == 1);
	truth("dark-focus-ink", inked_in(DARK_FOCUS_GROUND, DARK_FOCUS_INK));

	/* The fill color decides where one is set. */
	load("<input class=h style='" BARE ";color:transparent;-webkit-text-fill-color:#111111;width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("fill-light-ground", count_rects(LIGHT_GROUND, 0.0f, 28.8f) == 1);

	/* A text whose color shows nothing has no ground. */
	load("<input class=h style='" BARE ";-webkit-text-fill-color:transparent;width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("transparent-field", count_compose() == 0);
	load("<textarea class=h style='" BARE ";color:transparent;width:300px;height:40px'></textarea>", "");
	ime("knj");
	read_list();
	truth("transparent-area", count_compose() == 0);
}

/* Tests a textarea whose composed text wraps. */
static void
test_textarea(void)
{
	const struct item *first;
	const struct item *second;
	float below;

	/* Five characters a line: the reading's ground on each line it wraps to. */
	load("<textarea class=h style='" BARE ";width:50px;height:100px'></textarea>", "");
	ime("abcdefgh");
	read_list();
	truth("area-first", count_rects(LIGHT_GROUND, 0.0f, 48.0f) == 1);
	truth("area-second", count_rects(LIGHT_GROUND, 0.0f, 28.8f) == 1);
	first = find_rect(LIGHT_GROUND, 0);
	second = find_rect(LIGHT_GROUND, 1);
	below = 0.0f;
	if (first != NULL && second != NULL)
		below = second->y + second->height - first->y - first->height;
	truth("area-lines", below > 19.0f && below < 21.0f && second->y > first->y + first->height - 0.1f);
	truth("area-caret", count_carets(LIGHT_INK) == 1);

	/* A part being converted across the lines: the focus ground on both. */
	ime_at("abcdefgh", 3, 7);
	read_list();
	truth("area-focus-first", count_rects(LIGHT_FOCUS_GROUND, 28.8f, 19.2f) == 1);
	truth("area-focus-second", count_rects(LIGHT_FOCUS_GROUND, 0.0f, 19.2f) == 1);
	truth("area-focus-no-caret", count_carets(NULL) == 0);
}

/* Tests offsets that cut a character or are reversed. */
static void
test_offsets(void)
{
	const struct item *whole;
	const struct item *focus;

	/* A range that begins in a character starts at it and ends at the character it reaches into. */
	load("<input class=h style='" BARE ";width:300px;height:20px'>", "");
	ime_at("\xe3\x81\x82\xe3\x81\x84", 1, 4);
	read_list();
	whole = find_rect(LIGHT_GROUND, 0);
	focus = find_rect(LIGHT_FOCUS_GROUND, 0);
	truth("cut-range", whole != NULL && focus != NULL && focus->x == whole->x && focus->width < whole->width - 4.0f);

	/* A range within one character is neither a part nor a cursor. */
	ime_at("\xe3\x81\x82\xe3\x81\x84", 4, 5);
	read_list();
	truth("cut-empty-focus", count_rects(LIGHT_FOCUS_GROUND, -1.0f, -1.0f) == 0);
	truth("cut-empty-caret", count_carets(NULL) == 0);

	/* Reversed offsets are a cursor at the first of them. */
	ime_at("knj", 3, 1);
	read_list();
	truth("reversed-no-focus", count_rects(LIGHT_FOCUS_GROUND, -1.0f, -1.0f) == 0);
	truth("reversed-caret", count_carets(LIGHT_INK) == 1);

	/* In a field that runs from the right, the first character converted is at the right of the whole. */
	load("<input class=h dir=rtl style='" BARE ";width:300px;height:20px'>", "");
	ime_at("\xd7\x90\xd7\x91", 0, 2);
	read_list();
	whole = find_rect(LIGHT_GROUND, 0);
	focus = find_rect(LIGHT_FOCUS_GROUND, 0);
	truth("rtl-field", whole != NULL && focus != NULL && focus->width < whole->width &&
	    focus->x + focus->width > whole->x + whole->width - 0.5f && focus->x + focus->width < whole->x + whole->width + 0.5f);

	/* A value longer than the field scrolls to the composed text's end, its ground with it. */
	load("<input class=h value=abcdefghij style='" BARE ";width:50px;height:20px'>", "steps=[function(){h.setSelectionRange(10,10)}];");
	named("F2");
	ime("knj");
	read_list();
	whole = find_rect(LIGHT_GROUND, 0);
	truth("long-value", whole != NULL && whole->x + whole->width > 40.0f && whole->x + whole->width < 50.5f);
}

/* Tests an editing host: the marks on its text, its caret, a wrap and a scroll. */
static void
test_editing(void)
{
	const struct item *ground;

	/* The reading after the text before it, on the light ground with its ink and an ink caret. */
	load("<div class=h contenteditable style='" BARE "'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("edit-reading-ground", count_rects(LIGHT_GROUND, 19.2f, 28.8f) == 1);
	truth("edit-reading-ink", inked_in(LIGHT_GROUND, LIGHT_INK));
	truth("edit-reading-caret", count_carets(LIGHT_INK) == 1);
	truth("edit-reading-no-underline", count_rects(PAGE_INK, 19.2f, 28.8f) == 0);
	truth("edit-reading-pixels", count_pixels(0xffb6d2f5U) > 200);

	/* The part being converted, without a highlight or a caret. */
	ime_at("knj", 0, 2);
	read_list();
	truth("edit-focus-ground", count_rects(LIGHT_FOCUS_GROUND, 19.2f, 19.2f) == 1);
	truth("edit-focus-ink", inked_in(LIGHT_FOCUS_GROUND, LIGHT_FOCUS_INK));
	truth("edit-focus-no-highlight", count_rects(HIGHLIGHT, -1.0f, -1.0f) == 0);
	truth("edit-focus-no-caret", count_carets(NULL) == 0);

	/* A hidden cursor shows no caret; the page hears nothing of that alone. */
	ime_at("knj", 3, 3);
	output_used = 0;
	output[0] = '\0';
	ime_at("knj", -1, -1);
	read_list();
	truth("edit-hidden-ground", count_rects(LIGHT_GROUND, 19.2f, 28.8f) == 1);
	truth("edit-hidden-no-caret", count_carets(NULL) == 0);

	/* Committed, nothing is composed. */
	commit("knj");
	read_list();
	truth("edit-committed", count_compose() == 0);

	/* A view without its program's focus marks nothing. */
	load("<div class=h contenteditable style='" BARE "'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	browser_view_focus(view, 0);
	settle();
	read_list();
	truth("edit-unfocused", count_compose() == 0);
	browser_view_focus(view, 1);
	settle();

	/* A light text takes the dark set. */
	load("<div class=h contenteditable style='" BARE ";color:#eeeeee;background:#000000'>ab</div>", CARET_END);
	named("F2");
	ime_at("knj", 0, 2);
	read_list();
	truth("edit-dark-focus", count_rects(DARK_FOCUS_GROUND, 19.2f, 19.2f) == 1);

	/* A composed text that wraps has a mark on each line. */
	load("<div class=h contenteditable style='" BARE ";width:50px;word-break:break-all'><br></div>", "");
	ime("abcdefgh");
	read_list();
	truth("edit-wrap-marks", count_rects(LIGHT_GROUND, 0.0f, 48.0f) == 1 && count_rects(LIGHT_GROUND, 0.0f, 28.8f) == 1);

	/* A host scrolled and one fixed to the view keep the marks on their lines. */
	load("<div class=h contenteditable style='" BARE ";height:40px;overflow:auto'>l1<br>l2<br>l3<br>l4<br>ab</div>",
	    "steps=[function(){var t=h.lastChild;getSelection().collapse(t,t.length);h.scrollTop=100}];");
	named("F2");
	ime("knj");
	read_list();
	ground = find_rect(LIGHT_GROUND, 0);
	truth("edit-scrolled", count_rects(LIGHT_GROUND, 19.2f, 28.8f) == 1 && ground != NULL);
	truth("edit-scrolled-pixels", count_pixels(0xffb6d2f5U) > 200);
	load("<div class=h contenteditable style='" BARE ";position:fixed;left:100px;top:300px'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("edit-fixed", count_rects(LIGHT_GROUND, 119.2f, 28.8f) == 1);
	truth("edit-fixed-pixels", count_pixels(0xffb6d2f5U) > 200);

	/* A transformed host draws the marks with its box. */
	load("<div class=h contenteditable style='" BARE ";transform:scale(1.5);transform-origin:0 0'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("edit-scaled", count_rects(LIGHT_GROUND, -1.0f, -1.0f) == 1);
	truth("edit-scaled-pixels", count_pixels(0xffb6d2f5U) > 500);
}

/* Tests a textarea and an editing host that run from the right. */
static void
test_right_to_left(void)
{
	static const char *const pages_html[] = {
		"<textarea class=h dir=rtl style='" BARE ";width:300px;height:40px'></textarea>",
		"<div class=h dir=rtl contenteditable style='" BARE ";width:300px'><br></div>"
	};
	const struct item *whole;
	const struct item *focus;
	size_t index;

	/* The part converted, the last two of three characters, is at the left of the whole, which ends at the right of the line. */
	for (index = 0; index < 2; index++) {
		load(pages_html[index], "");
		ime_at("\xd7\x90\xd7\x91\xd7\x92", 2, 6);
		read_list();
		whole = find_rect(LIGHT_GROUND, 0);
		focus = find_rect(LIGHT_FOCUS_GROUND, 0);
		truth("rtl-whole", whole != NULL && whole->x + whole->width > 299.0f && whole->x + whole->width < 300.5f);
		truth("rtl-focus", whole != NULL && focus != NULL && focus->width < whole->width - 4.0f &&
		    focus->x > whole->x - 0.5f && focus->x < whole->x + 0.5f);
		truth("rtl-no-caret", count_carets(NULL) == 0);
	}
}

/*
 * Tests text composed bare (its end is -2): no ground, no underline, the
 * field's own ink and a caret of its color, and no event for that alone.
 */
static void
test_bare(void)
{
	static const char *const html[] = {
		"<input class=h style='" BARE ";width:300px;height:20px' value=ab>",
		"<textarea class=h style='" BARE ";width:300px;height:40px'>ab</textarea>",
		"<div class=h contenteditable style='" BARE "'>ab</div>"
	};
	static const char *const setup[] = {
		"steps=[function(){h.setSelectionRange(2,2)}];",
		"steps=[function(){h.setSelectionRange(2,2)}];",
		CARET_END
	};
	static const char *const labels[] = { "bare-field", "bare-area", "bare-edit" };
	char name[96];
	size_t index;

	/* Each of the three that take text. */
	for (index = 0; index < 3; index++) {
		load(html[index], setup[index]);
		named("F2");
		ime_at("k", 1, -2);
		read_list();
		snprintf(name, sizeof(name), "%s-no-ground", labels[index]);
		truth(name, count_compose() == 0 && count_pixels(0xffb6d2f5U) == 0);
		snprintf(name, sizeof(name), "%s-no-underline", labels[index]);
		truth(name, count_rects(PAGE_INK, 19.2f, 9.6f) == 0);
		snprintf(name, sizeof(name), "%s-ink", labels[index]);
		truth(name, count_texts(PAGE_INK) >= 1 && count_carets(PAGE_INK) == 1);

		/* The same text composed on its grounds and then bare again: drawn anew, and the page hears nothing of that alone. */
		ime_at("k", 1, 1);
		read_list();
		snprintf(name, sizeof(name), "%s-then-ground", labels[index]);
		truth(name, count_rects(LIGHT_GROUND, 19.2f, 9.6f) == 1);
		output_used = 0;
		output[0] = '\0';
		ime_at("k", 1, -2);
		read_list();
		snprintf(name, sizeof(name), "%s-again", labels[index]);
		truth(name, count_compose() == 0 && strstr(output, "composition") == NULL);

		/* Committed, the text is the value's and drawn as ever. */
		commit("k");
		read_list();
		snprintf(name, sizeof(name), "%s-committed", labels[index]);
		truth(name, count_compose() == 0 && count_carets(PAGE_INK) == 1);
	}
}

/* Tests composed text a page splits into two text nodes: the underline over both and the highlight of the part converted. */
static void
test_two_texts(void)
{
	/* The page splits what is composed after its first character at each input. */
	load("<div class=h contenteditable style='" BARE "'>ab</div>",
	    CARET_END "h.addEventListener('input',function(){var t=h.lastChild;if(t.length>2)t.splitText(t.length-2)});");
	named("F2");
	ime("knj");
	read_list();
	truth("two-reading-no-ground", count_compose() == 0);
	truth("two-reading-underline", count_rects(PAGE_INK, 19.2f, 9.6f) == 1 && count_rects(PAGE_INK, 28.8f, 19.2f) == 1);
	truth("two-reading-caret", count_carets(PAGE_INK) == 1);

	/* The part being converted, in both of them. */
	ime_at("knj", 0, 2);
	read_list();
	truth("two-focus-no-ground", count_compose() == 0);
	truth("two-focus-highlight", count_rects(HIGHLIGHT, 19.2f, 9.6f) == 1 && count_rects(HIGHLIGHT, 28.8f, 9.6f) == 1);

	/* Committed, no line stays. */
	commit("knj");
	read_list();
	truth("two-committed", count_rects(PAGE_INK, -1.0f, 9.6f) == 0 && count_rects(PAGE_INK, -1.0f, 19.2f) == 0 &&
	    count_rects(HIGHLIGHT, -1.0f, -1.0f) == 0);
}

/* Tests where an editing host takes no marks: the underline and the highlight stay as they were. */
static void
test_fallback(void)
{
	/* A color that shows nothing. */
	load("<div class=h contenteditable style='" BARE ";color:transparent'>ab</div>", CARET_END);
	named("F2");
	ime_at("knj", 0, 2);
	read_list();
	truth("fallback-transparent", count_compose() == 0);
	truth("fallback-transparent-highlight", count_rects(HIGHLIGHT, -1.0f, -1.0f) >= 1);

	/* A fill color that shows nothing. */
	load("<div class=h contenteditable style='" BARE ";-webkit-text-fill-color:transparent'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("fallback-fill", count_compose() == 0);

	/* A box of no opacity. */
	load("<div class=h contenteditable style='" BARE "'><span style='opacity:0'>ab</span></div>",
	    "steps=[function(){getSelection().collapse(h.firstChild.firstChild,2)}];");
	named("F2");
	ime("knj");
	read_list();
	truth("fallback-opacity", count_compose() == 0);

	/* More lines than the marks hold: an underline for each, and the highlight of the part converted. */
	load("<div class=h contenteditable style='" BARE ";width:10px;word-break:break-all'><br></div>", "");
	ime("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	read_list();
	truth("fallback-lines", count_compose() == 0);
	truth("fallback-lines-underline", count_rects(PAGE_INK, -1.0f, 9.6f) >= 40);
	ime_at("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 0, 3);
	read_list();
	truth("fallback-lines-highlight", count_compose() == 0 && count_rects(HIGHLIGHT, -1.0f, -1.0f) >= 3);

	/* Thirty lines are marked. */
	load("<div class=h contenteditable style='" BARE ";width:10px;word-break:break-all'><br></div>", "");
	ime("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	read_list();
	truth("fallback-thirty", count_rects(LIGHT_GROUND, 0.0f, 9.6f) == 30);
}

/* Tests a vertical editing host: the grounds lie along its line, down it or up it. */
static void
test_vertical(void)
{
	/* The reading, after the two characters before it. */
	load("<div class=h contenteditable style='" BARE ";writing-mode:vertical-rl;height:200px'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("vertical-reading", lies_along(LIGHT_GROUND, 19.2f, 28.8f));
	truth("vertical-reading-ink", inked_in(LIGHT_GROUND, LIGHT_INK));
	truth("vertical-reading-no-underline", count_rects(PAGE_INK, -1.0f, -1.0f) == 0);
	truth("vertical-reading-pixels", count_pixels(0xffb6d2f5U) > 200);

	/* The part being converted stands on the focus ground over the whole. */
	ime_at("knj", 0, 2);
	read_list();
	truth("vertical-focus-whole", lies_along(LIGHT_GROUND, 19.2f, 28.8f));
	truth("vertical-focus-ground", lies_along(LIGHT_FOCUS_GROUND, 19.2f, 19.2f));
	truth("vertical-focus-ink", inked_in(LIGHT_FOCUS_GROUND, LIGHT_FOCUS_INK));

	/* Committed, nothing is on a ground. */
	commit("knj");
	read_list();
	truth("vertical-committed", count_compose() == 0);

	/* A line that runs up starts at the bottom. */
	load("<div class=h contenteditable style='" BARE ";writing-mode:sideways-lr;height:200px'>ab</div>", CARET_END);
	named("F2");
	ime_at("knj", 0, 2);
	read_list();
	truth("vertical-up-whole", lies_along(LIGHT_GROUND, 152.0f, 28.8f));
	truth("vertical-up-ground", lies_along(LIGHT_FOCUS_GROUND, 161.6f, 19.2f));

	/* Composed over two lines, each has its ground. */
	load("<div class=h contenteditable style='" BARE ";writing-mode:vertical-rl;height:40px;word-break:break-all'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("vertical-lines-first", lies_along(LIGHT_GROUND, 19.2f, 19.2f));
	truth("vertical-lines-second", lies_along(LIGHT_GROUND, 0.0f, 9.6f));
}

/* Tests a field and an editing host inside an iframe of the page. */
static void
test_frames(void)
{
	static const char frame_setup[] =
		"steps=[function(){var w=document.querySelector('iframe').contentWindow;w.focus();var e=w.document.querySelector('.f');e.focus();"
		"if(e.firstChild)w.getSelection().collapse(e.firstChild,e.firstChild.length)}];";

	/* A field in a frame. */
	load("<input class=h style='" BARE ";width:100px;height:20px'>"
	    "<iframe srcdoc=\"<body style='margin:0'><input class=f style='border:0;padding:0;outline:0;font:16px/20px monospace;color:#123456'></body>\""
	    " style='border:0;width:300px;height:100px'></iframe>", frame_setup);
	named("F2");
	ime_at("knj", 0, 2);
	truth("frame-field-pixels", count_pixels(0xffb6d2f5U) + count_pixels(0xff2563ebU) > 200);
	truth("frame-field-focus-pixels", count_pixels(0xff2563ebU) > 100);

	/* An editing host in a frame. */
	load("<input class=h style='" BARE ";width:100px;height:20px'>"
	    "<iframe srcdoc=\"<body style='margin:0'><div class=f contenteditable style='outline:0;font:16px/20px monospace;color:#123456'>ab</div></body>\""
	    " style='border:0;width:300px;height:100px'></iframe>", frame_setup);
	named("F2");
	ime_at("knj", 0, 2);
	truth("frame-edit-pixels", count_pixels(0xffb6d2f5U) > 50);
	truth("frame-edit-focus-pixels", count_pixels(0xff2563ebU) > 100);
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

/* Creates a focused headless view whose pages run where threading says. */
static int
create_view(
	void *stack_base,
	int threading)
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

	/* The console carries what the pages hear. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;

	/* A small window with its fetches done at once. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = threading;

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
	snprintf(path, sizeof(path), "%s/ground-%u.html", page_dir, pages);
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
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Presses a key that has a name and writes no text. */
static void
named(
	const char *name)
{
	/* The name is also the key's code. */
	(void)browser_view_key(view, name, name, NULL, 1, 0, 0U);
	(void)browser_view_key(view, name, name, NULL, 0, 0, 0U);
	settle();
}

/* Shows an input method's composition with its cursor at the end. */
static void
ime(
	const char *text)
{
	int length;

	/* The composition's caret is after its last byte. */
	length = (int)strlen(text);
	ime_at(text, length, length);
}

/* Shows an input method's composition with a part converted, from a byte offset to the cursor. */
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

/* Reads the rectangles, texts and clips of the display list painted now. */
static void
read_list(void)
{
	char *text;
	char *line;
	char *next;
	size_t length;
	int error;

	/* The dump of what is painted now. */
	item_count = 0;
	text = NULL;
	length = 0;
	error = browser_view_dump(view, BROWSER_DUMP_PAINT, &text, &length);
	if (error != 0 || text == NULL)
		return;

	/* One line an item. */
	for (line = text; line != NULL && item_count < ITEMS_MAX; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		read_line(line);
	}
	browser_free(text);
}

/* Reads one line of the dump into the items, when it is a rectangle, a text or a clip. */
static void
read_line(
	char *line)
{
	struct item *item;
	const char *color;
	int fields;

	item = &items[item_count];
	memset(item, 0, sizeof(*item));

	/* A rectangle and a clip give their place; a rectangle and a text their color. */
	fields = sscanf(line, "rect %f %f %f %f %15s", &item->x, &item->y, &item->width, &item->height, item->color);
	if (fields == 5) {
		item->kind = ITEM_RECT;
		item_count++;
		return;
	}
	fields = sscanf(line, "clip %f %f %f %f", &item->x, &item->y, &item->width, &item->height);
	if (fields == 4) {
		item->kind = ITEM_CLIP;
		item_count++;
		return;
	}
	if (strncmp(line, "text ", 5) != 0)
		return;
	color = strchr(line, '#');
	if (color == NULL)
		return;
	(void)snprintf(item->color, sizeof(item->color), "%.9s", color);
	item->kind = ITEM_TEXT;
	item_count++;
}

/* Counts the rectangles of a color (at a place and of a width unless they are negative), to half a pixel. */
static size_t
count_rects(
	const char *color,
	float x,
	float width)
{
	size_t index;
	size_t found;

	/* Each rectangle of the color. */
	found = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || strcmp(items[index].color, color) != 0)
			continue;
		if (x >= 0.0f && (items[index].x < x - 0.5f || items[index].x > x + 0.5f))
			continue;
		if (width >= 0.0f && (items[index].width < width - 0.5f || items[index].width > width + 0.5f))
			continue;
		found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Whether the first rectangle of a color as tall as height starts at y, both to half a pixel, and is as wide as glyphs are high. */
static int
lies_along(
	const char *color,
	float y,
	float height)
{
	size_t index;

	/* The rectangles of the color. */
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || strcmp(items[index].color, color) != 0)
			continue;
		if (items[index].height < height - 0.5f || items[index].height > height + 0.5f)
			continue;

		/* Where it is, and how wide. */
		if (items[index].y < y - 0.5f || items[index].y > y + 0.5f)
			return 0;
		return items[index].width > 10.0f;
	}

	/* None of that height. */
	return 0;
}

/* Finds the nth rectangle of a color, or NULL. */
static const struct item *
find_rect(
	const char *color,
	size_t nth)
{
	size_t index;

	/* Counting down to it. */
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || strcmp(items[index].color, color) != 0)
			continue;
		if (nth == 0)
			return &items[index];
		nth--;
	}

	/* No such one. */
	return NULL;
}

/* Counts the rectangles and texts of any color of composed text. */
static size_t
count_compose(void)
{
	static const char *const colors[] = {
		LIGHT_GROUND, LIGHT_INK, LIGHT_FOCUS_GROUND,
		DARK_GROUND, DARK_INK, DARK_FOCUS_GROUND, DARK_FOCUS_INK
	};
	size_t index;
	size_t color;
	size_t found;

	/* Each item against each color. */
	found = 0;
	for (index = 0; index < item_count; index++) {
		for (color = 0; color < sizeof(colors) / sizeof(colors[0]); color++) {
			if (items[index].kind != ITEM_CLIP && strcmp(items[index].color, colors[color]) == 0)
				found++;
		}
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Counts the carets: rectangles a pixel wide and as tall as a line's glyphs, of a color (NULL: of any). */
static size_t
count_carets(
	const char *color)
{
	size_t index;
	size_t found;

	/* A caret is thin and tall. */
	found = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || items[index].width < 0.5f || items[index].width > 1.5f || items[index].height < 10.0f)
			continue;
		if (color != NULL && strcmp(items[index].color, color) != 0)
			continue;
		found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Counts the texts of a color. */
static size_t
count_texts(
	const char *color)
{
	size_t index;
	size_t found;

	/* Each text of the color. */
	found = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind == ITEM_TEXT && strcmp(items[index].color, color) == 0)
			found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Tells whether after each ground of a color comes a clip to it and a text of an ink, and there is such a ground. */
static int
inked_in(
	const char *ground,
	const char *ink)
{
	size_t index;
	size_t found;
	const struct item *rect;
	const struct item *clip;
	const struct item *text;

	/* Each ground: the clip over it, then the glyphs in the ink. */
	found = 0;
	for (index = 0; index + 2 < item_count; index++) {
		rect = &items[index];
		if (rect->kind != ITEM_RECT || strcmp(rect->color, ground) != 0)
			continue;
		clip = &items[index + 1];
		text = &items[index + 2];
		if (clip->kind != ITEM_CLIP || clip->x != rect->x || clip->width != rect->width)
			return 0;
		if (text->kind != ITEM_TEXT || strcmp(text->color, ink) != 0)
			return 0;
		found++;
	}

	/* Succeeded: whether any was found. */
	return found != 0 && count_texts(ink) != 0;
}

/* Draws the view and counts its pixels of a color. */
static size_t
count_pixels(
	uint32_t color)
{
	size_t index;
	size_t found;
	int error;

	/* The view as it is drawn now. */
	error = browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * sizeof(uint32_t));
	if (error != 0)
		return 0;

	/* Each pixel of the color. */
	found = 0;
	for (index = 0; index < VIEW_WIDTH * VIEW_HEIGHT; index++) {
		if (pixels[index] == color)
			found++;
	}

	/* Succeeded: how many there are. */
	return found;
}
