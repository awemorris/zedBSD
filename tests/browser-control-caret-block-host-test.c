/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the caret in kana input (browser_view_text_mode): a block
 * over the next character of a field, a textarea and an editing host, one
 * character wide at a line's end and in an empty field, and the usual line
 * where the block is not (a password's, read-only, a selection, composed
 * text, a caret's color that does not show, vertical text, the other modes).
 * What a block covers is taken from where the usual caret stands before and
 * after the character, so that it depends on no font's measures; it is half a
 * character wide at least, and half clear over text that does not show.  The frame of
 * another origin is checked by its pixels.
 *
 *   browser-control-caret-block-host-test BUILD_DIR BASE_URL
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	1000.0
#define OUTPUT_MAX	4096
#define PATH_MAX_LEN	512
#define ITEMS_MAX	1024
#define DUMP_MAX	65536

/* The view's size. */
#define VIEW_WIDTH	400
#define VIEW_HEIGHT	300

/* The color the pages give their text, the ink on it and on a yellow or red caret, and the caret's color where one is set. */
#define PAGE_INK	"#ff123456"
#define WHITE		"#ffffffff"
#define BLACK		"#ff000000"
#define YELLOW		"#ffffe000"
#define RED		"#ffff0000"

/* The red caret's block over text that does not show. */
#define CLEAR_RED	"#7fff0000"

/* A character's width at the pages' font size. */
#define EM		16.0f

/* The kinds of display list item the checks read. */
#define ITEM_RECT	1
#define ITEM_TEXT	2
#define ITEM_CLIP	3
#define ITEM_UNCLIP	4

/* One item of the display list. */
struct item {
	int kind;
	float x;
	float y;
	float width;
	float height;
	char color[16];
};

/* The view under test and the directory its pages are written to. */
static struct browser_view *view;
static const char *page_dir;

/* The items of the display list read last, and its text. */
static struct item items[ITEMS_MAX];
static size_t item_count;
static char dump_now[DUMP_MAX];

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;
static unsigned pages;

static int run_suites(void *stack_base, int threading);
static int create_view(void *stack_base, int threading, int fetch);
static void load(const char *html, const char *setup);
static void settle(void);
static void named(const char *name);
static void click_at(float x, float y);
static void mode(unsigned value);
static void truth(const char *label, int holds);
static void read_list(void);
static void read_line(char *line);
static int caret_line(const char *color, struct item *caret);
static int caret_block(const char *color, struct item *block, const char *ink);
static size_t count_blocks(const char *color);
static long layout_count(void);
static void check_over(const char *label, const char *html, const char *first, const char *second);
static void check_wide(const char *label, const char *html, const char *setup, float left_of_line);
static void check_plain(const char *label, const char *html, const char *setup);
static void test_fields(void);
static void test_hosts(void);
static void check_clear(const char *label, const char *html, const char *first, const char *second, const char *empty);
static void test_narrow(void);
static void test_clear(void);
static void test_frames(void);
static void test_plain(void);
static int block_or_wide(const char *color, struct item *block);
static size_t count_lines(void);
static void check_composing(const char *label, const char *html, const char *setup);
static void test_composing(void);
static void test_modes(void);
static void test_scrolled(void);
static void test_new_pages(void);
static int test_remote(void *stack_base, const char *base);
static void pump(double duration);
static int wait_target(int wanted, double limit_ms);
static size_t count_red(unsigned *lowest, unsigned *highest);
static size_t count_red_pixels(void);
static size_t count_ground_pixels(void);

/*
 * The page every case loads: its controls, then a script that focuses the
 * one of class h.  F2 runs the case's next step.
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
	"function at(n){h.setSelectionRange(n,n)}"
	"function co(n,i){getSelection().collapse(n,i)}"
	"if(h)h.focus();";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The style of a field, a textarea and an editing host with nothing around their text. */
#define BARE	"border:0;padding:0;outline:0;margin:0;font:16px/20px monospace;color:#123456"

/* The same in a proportional font, whose space, i and l are narrower than half a character. */
#define NARROW	"border:0;padding:0;outline:0;margin:0;font:16px/20px sans-serif;color:#123456"

#define FIELD	"<input class=h style='" BARE ";width:300px;height:20px' "
#define AREA	"<textarea class=h style='" BARE ";width:300px;height:80px' "
#define HOST	"<div class=h contenteditable style='" BARE ";width:300px' "

int
main(
	int argc,
	char **argv)
{
	void *stack_base;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires the scratch directory of the pages. */
	if (argc < 3) {
		fprintf(stderr, "usage: browser-control-caret-block-host-test BUILD_DIR BASE_URL\n");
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
	error = test_remote(stack_base, argv[2]);
	if (error != 0)
		return 2;

	/* Reports summary and exit status. */
	printf("browser-control-caret-block-host-test: %s (%u of %u failed)\n",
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
	int fetch;
	int error;

	/* A view of its own threads needs the loader for its iframes' threads. */
	fetch = BROWSER_FETCH_AT_ONCE;
	if (threading == BROWSER_THREADING_OWN)
		fetch = BROWSER_FETCH_BACKGROUND;

	/* Creates the view every case loads its page in. */
	printf("threading %d\n", threading);
	error = create_view(stack_base, threading, fetch);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return error;
	}

	/* The suites, each case in a page of its own. */
	test_fields();
	test_hosts();
	test_narrow();
	test_clear();
	test_frames();
	test_plain();
	test_composing();
	test_modes();
	test_scrolled();
	test_new_pages();
	browser_view_destroy(view);

	/* Succeeded: the suites ran. */
	return 0;
}

/* Tests the block over a field's and a textarea's next character, and at a line's end. */
static void
test_fields(void)
{
	struct item block;
	struct item block2;
	struct item caret;
	char direct[DUMP_MAX];
	int found;
	int found2;
	int have;

	/* A field's next character: ASCII, a kana, and a cluster of several code points. */
	check_over("input-letter", FIELD "value=abc>", "at(1)", "at(2)");
	check_over("input-kana", FIELD "value='\xe6\x9c\xac\xe6\x97\xa5\xe3\x81\xaf\xe3\x81\x82'>", "at(3)", "at(4)");
	check_over("input-cluster", FIELD "value='a\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9y'>", "at(1)", "at(6)");
	check_over("input-ligature", FIELD "value=office style='font-family:sans-serif'>", "at(1)", "at(2)");
	check_over("input-zero-width", FIELD "value='a\xe2\x80\x8b" "b'>", "at(1)", "at(3)");
	check_over("area-letter", AREA ">abc\ncd</textarea>", "at(1)", "at(2)");
	check_over("area-second-line", AREA ">abc\ncd</textarea>", "at(4)", "at(5)");

	/* At a line's end and in an empty field, one character wide. */
	check_wide("input-end", FIELD "value=abc>", "at(3)", 0.0f);
	check_wide("input-empty", FIELD ">", "at(0)", 0.0f);
	check_wide("input-placeholder", FIELD "placeholder=zzz>", "at(0)", 0.0f);
	check_wide("area-newline", AREA ">ab\ncd</textarea>", "at(2)", 0.0f);
	check_wide("area-empty-line", AREA ">ab\n\ncd</textarea>", "at(3)", 0.0f);
	check_wide("area-end", AREA ">abc</textarea>", "at(3)", 0.0f);
	check_wide("area-empty", AREA "></textarea>", "at(0)", 0.0f);
	check_wide("area-placeholder", AREA "placeholder=zzz></textarea>", "at(0)", 0.0f);

	/* A tab is covered as it is drawn: a control draws it as one glyph, an editing host that keeps spaces runs it to the next tab stop, which is cut at one character. */
	check_over("area-tab", AREA ">\tab</textarea>", "at(0)", "at(1)");
	load("<div class=h contenteditable style='" BARE ";width:300px;white-space:pre'>\tab</div>",
	     "steps=[function(){co(h.firstChild,0)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-tab", found && block.width > EM - 0.1f && block.width < EM + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A tab in a right-to-left editing host is also cut at one character, on the caret's side. */
	load("<div class=h contenteditable dir=rtl style='" BARE ";width:300px;white-space:pre'>\t\xd7\x90\xd7\x91</div>",
	     "steps=[function(){co(h.firstChild,0)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-rtl-tab", have && found && block.width > EM - 0.1f && block.width < EM + 0.1f &&
	      block.x + block.width > caret.x - 0.5f && block.x + block.width < caret.x + 0.5f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A right-to-left field: the next character lies to the left of the caret, and a line's end to its left too. */
	load(FIELD "dir=rtl value='\xd7\x90\xd7\x91\xd7\x92'>", "steps=[function(){at(1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("input-rtl-next", have && found && block.x + block.width > caret.x - 0.1f && block.x + block.width < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
	check_wide("input-rtl-end", FIELD "dir=rtl value='\xd7\x90\xd7\x91\xd7\x92'>", "at(3)", -EM);

	/* Mixed left-to-right and Hebrew text: at the boundary the block covers the first Hebrew letter (visually on the right), and inside it covers the next one to its left. */
	load(FIELD "value='abc\xd7\x90\xd7\x91\xd7\x92'>", "steps=[function(){at(3)},function(){at(4)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("input-bidi-boundary", have && found && block.x > caret.x + 1.0f && block.width > 1.5f);
	named("F2");
	read_list();
	found2 = caret_block(PAGE_INK, &block2, WHITE);
	truth("input-bidi-middle", found && found2 && block2.x + block2.width > block.x - 0.5f && block2.x + block2.width < block.x + 0.5f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* Transformed fields and fields with text shadows keep their block and return to the same list. */
	load("<input class=h style='" BARE ";width:200px;height:20px;transform:scale(1.5);transform-origin:0 0' value=abc>", "steps=[function(){at(1)}];");
	named("F2");
	read_list();
	strcpy(direct, dump_now);
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("input-scaled", have && found && block.x > caret.x - 0.1f && block.x < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
	read_list();
	truth("input-scaled-back", strcmp(direct, dump_now) == 0);

	load("<input class=h style='" BARE ";width:200px;height:20px;transform:rotate(15deg);transform-origin:0 0' value=abc>", "steps=[function(){at(1)}];");
	named("F2");
	read_list();
	strcpy(direct, dump_now);
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("input-rotated", have && found && block.x > caret.x - 0.1f && block.x < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
	read_list();
	truth("input-rotated-back", strcmp(direct, dump_now) == 0);

	check_over("input-shadow", "<input class=h style='" BARE ";width:300px;height:20px;text-shadow:2px 2px 0 #00ff00' value=abc>", "at(1)", "at(2)");

	/* A tiny font in a field still draws a caret at least a pixel wide (never vanishes). */
	load("<input class=h style='border:0;padding:0;outline:0;margin:0;font:0.5px/20px monospace;color:#123456;width:300px;height:20px'>",
	     "steps=[function(){at(0)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("input-tiny-font", found && block.width >= 1.0f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* The block takes caret-color, and the ink that contrasts with it. */
	load("<input class=h style='" BARE ";caret-color:#ffe000;width:300px;height:20px' value=abc>", "steps=[function(){at(1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(YELLOW, &block, BLACK);
	truth("input-caret-color", found);
	mode(BROWSER_TEXT_MODE_DIRECT);

	load("<textarea class=h style='" BARE ";caret-color:#ff0000;width:300px;height:80px'>abc</textarea>", "steps=[function(){at(1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(RED, &block, BLACK);
	truth("area-caret-color", found);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests the block in an editing host, across its text nodes and lines. */
static void
test_hosts(void)
{
	struct item block;
	struct item block2;
	struct item caret;
	char direct[DUMP_MAX];
	size_t index;
	int found;
	int found2;
	int have;
	int wide;

	/* The next character, in the node or in the next one, and past a character of no width. */
	check_over("host-letter", HOST ">abc</div>", "co(h.firstChild,1)", "co(h.firstChild,2)");
	check_over("host-cluster", HOST ">a\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9y</div>", "co(h.firstChild,1)", "co(h.firstChild,6)");
	check_over("host-next-node", HOST ">\xe3\x81\x82<b>i</b>\xe3\x81\x86</div>", "co(h.firstChild,1)", "co(h.childNodes[1].firstChild,1)");
	check_over("host-across-spans", HOST ">ab<span>cd</span></div>", "co(h.firstChild,2)", "co(h.childNodes[1].firstChild,1)");
	check_over("host-zero-width", HOST ">a\xe2\x80\x8b" "b</div>", "co(h.firstChild,1)", "co(h.firstChild,3)");

	/* Hidden and zero-opacity text spans are skipped, covering the next visible character on the line. */
	load(HOST ">a<span style='visibility:hidden'>b</span>c</div>",
	     "steps=[function(){co(h.childNodes[2],0)},function(){co(h.firstChild,1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-hidden-span", have && found && block.x > caret.x - 0.1f && block.x < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	load(HOST ">a<span style='opacity:0'>b</span>c</div>",
	     "steps=[function(){co(h.childNodes[2],0)},function(){co(h.firstChild,1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-opacity-zero-span", have && found && block.x > caret.x - 0.1f && block.x < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* At a line's end: the text's, a break's and a wrap's, and in an empty host. */
	check_wide("host-end", HOST ">abc</div>", "co(h.firstChild,3)", 0.0f);
	check_wide("host-break", HOST ">abc<br>def</div>", "co(h.firstChild,3)", 0.0f);
	check_wide("host-block", HOST "><div>abc</div><div>def</div></div>", "co(h.firstChild.firstChild,3)", 0.0f);
	check_wide("host-indented", HOST ">\n  abc\n  </div>", "co(h.firstChild,6)", 0.0f);
	check_wide("host-empty", HOST "><br></div>", "co(h,0)", 0.0f);
	check_wide("host-rtl-end", HOST "dir=rtl>\xd7\x90\xd7\x91</div>", "co(h.firstChild,2)", -EM);

	/* Right-to-left and mixed-direction text in an editing host. */
	load(HOST "dir=rtl>\xd7\x90\xd7\x91\xd7\x92</div>", "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-rtl-next", have && found && block.x + block.width > caret.x - 0.1f && block.x + block.width < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	load(HOST ">abc\xd7\x90\xd7\x91\xd7\x92</div>", "steps=[function(){co(h.firstChild,3)},function(){co(h.firstChild,4)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-bidi-boundary", have && found && block.width > 1.5f &&
	      block.x + block.width > caret.x - 0.5f && block.x + block.width < caret.x + 0.5f);
	named("F2");
	read_list();
	found2 = caret_block(PAGE_INK, &block2, WHITE);
	truth("host-bidi-middle", found && found2 && block2.x + block2.width > block.x - 0.5f && block2.x + block2.width < block.x + 0.5f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A host scaled, rotated, shadowed or given a caret-color keeps its block on the character. */
	load("<div class=h contenteditable style='" BARE ";width:200px;transform:scale(1.5);transform-origin:0 0'>abc</div>", "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-scaled", have && found && block.x > caret.x - 0.1f && block.x < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	load("<div class=h contenteditable style='" BARE ";width:200px;transform:rotate(15deg);transform-origin:0 0'>abc</div>", "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	read_list();
	strcpy(direct, dump_now);
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-rotated", have && found && block.x > caret.x - 0.1f && block.x < caret.x + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
	read_list();
	truth("host-rotated-back", strcmp(direct, dump_now) == 0);

	check_over("host-shadow", "<div class=h contenteditable style='" BARE ";width:300px;text-shadow:2px 2px 0 #00ff00'>abc</div>", "co(h.firstChild,1)", "co(h.firstChild,2)");

	load("<div class=h contenteditable style='" BARE ";caret-color:#ffe000;width:300px'>abc</div>", "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(YELLOW, &block, BLACK);
	truth("host-caret-color", found);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A tiny font at a line's end keeps a one-pixel vertical caret rather than shrinking below a pixel. */
	load("<div class=h contenteditable style='border:0;padding:0;outline:0;margin:0;font:0.5px/20px monospace;color:#123456;width:300px'><br></div>",
	     "steps=[function(){co(h,0)}];");
	named("F2");
	read_list();
	strcpy(direct, dump_now);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	truth("host-tiny-font", strcmp(direct, dump_now) == 0);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A selection moved in kana input takes its block with it. */
	load(HOST ">abc</div>", "steps=[function(){co(h.firstChild,1)},function(){co(h.firstChild,3)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-moving-first", found && block.width < EM);
	named("F2");
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-moving-end", !found && count_blocks(PAGE_INK) == 0 && caret_line(PAGE_INK, &caret) == 0);

	/* At the end the line is a block's width, with no text in it. */
	wide = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind == ITEM_RECT && strcmp(items[index].color, PAGE_INK) == 0 &&
		    items[index].width > EM - 0.1f && items[index].width < EM + 0.1f)
			wide = 1;
	}
	truth("host-moving-wide", wide);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests the block over a narrow character: half a character wide, over the next one or past the line's end. */
static void
test_narrow(void)
{
	struct item block;
	struct item caret;
	int found;
	int have;

	/* A space, an i and an l of a proportional font, inside a line and at its end. */
	check_over("area-narrow-space", "<textarea class=h style='" NARROW ";width:300px;height:80px'>a bc</textarea>", "at(1)", "at(2)");
	check_over("area-narrow-i", "<textarea class=h style='" NARROW ";width:300px;height:80px'>aibc</textarea>", "at(1)", "at(2)");
	check_over("area-narrow-l", "<textarea class=h style='" NARROW ";width:300px;height:80px'>albc</textarea>", "at(1)", "at(2)");
	check_over("area-narrow-end", "<textarea class=h style='" NARROW ";width:300px;height:80px'>al</textarea>", "at(1)", "at(2)");
	check_over("host-narrow-space", "<div class=h contenteditable style='" NARROW ";width:300px'>a bc</div>", "co(h.firstChild,1)", "co(h.firstChild,2)");
	check_over("host-narrow-i", "<div class=h contenteditable style='" NARROW ";width:300px'>aibc</div>", "co(h.firstChild,1)", "co(h.firstChild,2)");
	check_over("host-narrow-l", "<div class=h contenteditable style='" NARROW ";width:300px'>albc</div>", "co(h.firstChild,1)", "co(h.firstChild,2)");
	check_over("host-narrow-end", "<div class=h contenteditable style='" NARROW ";width:300px'>al</div>", "co(h.firstChild,1)", "co(h.firstChild,2)");
	check_over("host-narrow-node", "<div class=h contenteditable style='" NARROW ";width:300px'>a<b>l</b>mn</div>", "co(h.firstChild,1)", "co(h.childNodes[1].firstChild,1)");

	/* On a right-to-left line it is wider to the left: its right is the caret's place. */
	load("<textarea class=h dir=rtl style='" NARROW ";width:300px;height:80px'>\xd7\x90 \xd7\x91</textarea>", "steps=[function(){at(1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("area-rtl-narrow", have && found && block.width > EM / 2.0f - 0.1f && block.width < EM / 2.0f + 0.1f &&
	      block.x + block.width > caret.x - 1.1f && block.x + block.width < caret.x + 1.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* The same in an editing host. */
	load("<div class=h contenteditable dir=rtl style='" NARROW ";width:300px'>\xd7\x90 \xd7\x91</div>", "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("host-rtl-narrow", have && found && block.width > EM / 2.0f - 0.1f && block.width < EM / 2.0f + 0.1f &&
	      block.x + block.width > caret.x - 1.1f && block.x + block.width < caret.x + 1.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/*
 * Checks the half clear block of an element whose text is clear while it is
 * not empty: a block when empty (the script empty), past the first letter
 * typed, and over a character (the script first) and past the last one (the
 * script second).
 */
static void
check_clear(
	const char *label,
	const char *html,
	const char *first,
	const char *second,
	const char *empty)
{
	struct item caret;
	char setup[512];
	char name[96];
	int count;
	int index;
	int step;
	float width;
	static const char *const steps[] = { "empty", "typed", "moved", "end" };

	/* Each step draws one block of the clear color, and neither a line nor the color whole. */
	snprintf(setup, sizeof(setup), "steps=[function(){%s},function(){document.execCommand('insertText',false,'b')},function(){%s},function(){%s}];",
	    empty, first, second);
	load(html, setup);
	mode(BROWSER_TEXT_MODE_KANA);
	for (step = 0; step < 4; step++) {
		named("F2");
		read_list();
		count = 0;
		width = 0.0f;
		for (index = 0; index < (int)item_count; index++) {
			if (items[index].kind != ITEM_RECT || strcmp(items[index].color, CLEAR_RED) != 0)
				continue;
			width = items[index].width;
			count++;
		}
		snprintf(name, sizeof(name), "%s-%s", label, steps[step]);
		truth(name, count == 1 && !caret_line(RED, &caret) && count_blocks(RED) == 0 &&
		      (step == 2 ? width > EM / 2.0f - 0.1f && width < EM - 1.0f : width > EM - 0.1f && width < EM + 0.1f));
	}
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests the block where the page shows its text by other means, its own being clear. */
static void
test_clear(void)
{
	check_clear("area-clear", "<textarea class=h style='" BARE ";color:transparent;caret-color:#ff0000;width:300px;height:80px'></textarea>",
	    "at(0)", "at(1)", "0");
	check_clear("input-clear", "<input class=h style='" BARE ";color:transparent;caret-color:#ff0000;width:300px;height:20px'>",
	    "at(0)", "at(1)", "0");
	check_clear("host-clear", "<div class=h contenteditable style='" BARE ";color:transparent;caret-color:#ff0000;width:300px'><br></div>",
	    "co(h.firstChild,0)", "co(h.firstChild,1)", "co(h,0)");
	check_clear("area-clear-fill", "<textarea class=h style='" BARE ";-webkit-text-fill-color:transparent;caret-color:#ff0000;width:300px;height:80px'></textarea>",
	    "at(0)", "at(1)", "0");
	check_clear("host-clear-fill", "<div class=h contenteditable style='" BARE ";-webkit-text-fill-color:transparent;caret-color:#ff0000;width:300px'><br></div>",
	    "co(h.firstChild,0)", "co(h.firstChild,1)", "co(h,0)");
}

/* Tests the block in an iframe of the page's own origin, painted into the page's list. */
static void
test_frames(void)
{
	struct item block;
	int found;

	/* The frame's own field takes the focus. */
	load("<iframe style='border:0;width:300px;height:100px' srcdoc=\"<body style='margin:0;font:16px/20px monospace'>"
	     "<input style='border:0;padding:0;outline:0;font:16px/20px monospace;color:#123456;width:200px;height:20px' value=abc autofocus>\"></iframe>", "");
	named("Tab");

	/* Tab selects the field's value; Home puts the caret before its first letter. */
	named("Home");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("frame-same-origin", found && block.width > 1.5f && block.width < EM - 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
	read_list();
	truth("frame-same-origin-back", count_blocks(PAGE_INK) == 0);
}

/* Tests where the usual caret stays in kana input: the list is the same as in direct input. */
static void
test_plain(void)
{
	check_plain("password", "<input class=h type=password value=abc style='" BARE ";width:300px;height:20px'>", "at(1)");
	check_plain("readonly", FIELD "readonly value=abc>", "at(1)");
	check_plain("disabled-input", FIELD "disabled value=abc>", "0");
	check_plain("disabled-area", AREA "disabled>abc</textarea>", "0");
	check_plain("selection", FIELD "value=abc>", "h.setSelectionRange(0,2)");
	check_plain("host-selection", HOST ">abc</div>", "getSelection().setBaseAndExtent(h.firstChild,0,h.firstChild,2)");
	check_plain("input-transparent", "<input class=h style='" BARE ";caret-color:transparent;width:300px;height:20px' value=abc>", "at(1)");
	check_plain("area-transparent", "<textarea class=h style='" BARE ";caret-color:transparent;width:300px;height:80px'>abc</textarea>", "at(1)");
	check_plain("host-transparent", "<div class=h contenteditable style='" BARE ";caret-color:transparent;width:300px'>abc</div>", "co(h.firstChild,1)");
	check_plain("text-transparent", "<input class=h style='" BARE ";color:transparent;width:300px;height:20px' value=abc>", "at(1)");
	check_plain("host-vertical", "<div class=h contenteditable style='" BARE ";writing-mode:vertical-rl;height:200px'>abc</div>", "co(h.firstChild,1)");
	check_plain("input-vertical", "<input class=h style='" BARE ";writing-mode:vertical-rl;height:200px' value=abc>", "at(1)");
	check_plain("plain-host", "<div class=h tabindex=0>abc</div>", "0");
}

/* Finds a kana input's block of a color: the block over a character, or else a wide rectangle where there is none. */
static int
block_or_wide(
	const char *color,
	struct item *block)
{
	size_t index;
	int found;

	/* A block over a character, its text in white. */
	found = caret_block(color, block, WHITE);
	if (found)
		return 1;

	/* At a line's end of an editing host, a rectangle wider than a line. */
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || strcmp(items[index].color, color) != 0)
			continue;
		if (items[index].width <= 1.5f || items[index].height < 10.0f)
			continue;
		*block = items[index];
		found++;
	}

	/* Succeeded: whether there is just one. */
	return found == 1;
}

/* Counts the usual carets of any color: rectangles a pixel wide and as tall as text. */
static size_t
count_lines(void)
{
	size_t index;
	size_t found;

	found = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || items[index].height < 10.0f)
			continue;
		if (items[index].width >= 0.5f && items[index].width <= 1.5f)
			found++;
	}

	/* Succeeded: the carets are counted. */
	return found;
}

/*
 * Tests the block while text is composed: over the character after the input
 * method's cursor, in the composed text or past it, and no caret while a part
 * is chosen or the cursor is hidden.  The page has its focus on the element
 * h, its caret before the letter b of "abc" (setup).
 */
static void
check_composing(
	const char *label,
	const char *html,
	const char *setup)
{
	struct item letter;
	struct item block;
	char script[512];
	char name[96];
	int found;

	/* The block over b before anything is composed. */
	snprintf(script, sizeof(script), "steps=[function(){%s}];", setup);
	load(html, script);
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = block_or_wide(PAGE_INK, &letter);
	snprintf(name, sizeof(name), "%s-before", label);
	truth(name, found);

	/* A kana composed with the cursor after it: the block stays over b, moved past the kana. */
	(void)browser_view_compose(view, "\xe3\x81\x8b", 3, 3);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	snprintf(name, sizeof(name), "%s-composed-end", label);
	truth(name, found && block.x > letter.x + letter.width - 0.1f && block.width > letter.width - 0.1f &&
	      block.width < letter.width + 0.1f && block.y == letter.y && count_lines() == 0);

	/* The cursor inside the composed text, before a narrow letter and then before a kana. */
	(void)browser_view_compose(view, "\xe3\x81\x8bx", 3, 3);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	snprintf(name, sizeof(name), "%s-inside-narrow", label);
	truth(name, found && block.width > letter.width - 0.1f && block.width < letter.width + 0.1f && count_lines() == 0);
	(void)browser_view_compose(view, "x\xe3\x81\x8b", 1, 1);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	snprintf(name, sizeof(name), "%s-inside-wide", label);
	truth(name, found && block.width > letter.width + 1.0f && count_lines() == 0);

	/* A chosen part shows the place: no caret.  A hidden cursor shows none either. */
	(void)browser_view_compose(view, "\xe3\x81\x8b\xe3\x81\xaa", 0, 6);
	settle();
	read_list();
	snprintf(name, sizeof(name), "%s-chosen-part", label);
	truth(name, count_blocks(PAGE_INK) == 0 && count_lines() == 0);
	(void)browser_view_compose(view, "\xe3\x81\x8b", -1, -1);
	settle();
	read_list();
	snprintf(name, sizeof(name), "%s-hidden-cursor", label);
	truth(name, count_blocks(PAGE_INK) == 0 && count_lines() == 0);

	/* Committed, the block is over b again. */
	(void)browser_view_commit_text(view, "\xe3\x81\x8b", 0U, 0U);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	snprintf(name, sizeof(name), "%s-committed", label);
	truth(name, found && block.x > letter.x + 1.0f && block.width > letter.width - 0.1f && block.width < letter.width + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests the block while text is composed in a field, a textarea and an editing host, and at a line's end. */
static void
test_composing(void)
{
	struct item block;
	int found;

	check_composing("composing-field", FIELD "value=abc>", "at(1)");
	check_composing("composing-area", AREA ">abc</textarea>", "at(1)");
	check_composing("composing-host", HOST ">abc</div>", "co(h.firstChild,1)");

	/* At a line's end the block is one character wide, past the composed text. */
	load(FIELD "value=abc>", "steps=[function(){at(3)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_compose(view, "\xe3\x81\x8b", 3, 3);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	truth("composing-field-line-end", found && block.width > EM - 0.1f && block.width < EM + 0.1f && count_lines() == 0);
	mode(BROWSER_TEXT_MODE_DIRECT);

	load(HOST ">abc</div>", "steps=[function(){co(h.firstChild,3)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_compose(view, "\xe3\x81\x8b", 3, 3);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	truth("composing-host-line-end", found && block.width > EM - 0.1f && block.width < EM + 0.1f && count_lines() == 0);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* Text composed bare (its end is -2) keeps the block over the next character, on no ground. */
	load(FIELD "value=abc>", "steps=[function(){at(1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_compose(view, "k", 1, -2);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	truth("composing-field-bare", found && block.width > 9.0f && block.width < 10.2f && block.x > 18.0f && count_lines() == 0 &&
	      strstr(dump_now, "#ffb6d2f5") == NULL);
	mode(BROWSER_TEXT_MODE_DIRECT);

	load(HOST ">abc</div>", "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_compose(view, "k", 1, -2);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	truth("composing-host-bare", found && block.width > 9.0f && block.width < 10.2f && block.x > 18.0f && count_lines() == 0 &&
	      strstr(dump_now, "#ffb6d2f5") == NULL);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* Before a full-width character the block is its width. */
	load(FIELD "value='a\xe6\x9c\xac'>", "steps=[function(){at(1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_compose(view, "x", 1, 1);
	settle();
	read_list();
	found = block_or_wide(PAGE_INK, &block);
	truth("composing-field-before-wide", found && block.width > EM - 0.1f && count_lines() == 0);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests the other modes, and that telling a mode lays nothing out again. */
static void
test_modes(void)
{
	struct item caret;
	char first[DUMP_MAX];
	long before;
	long after;

	/* Another language's composing and a value not known keep the line. */
	load(FIELD "value=abc>", "steps=[function(){at(1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_COMPOSE);
	read_list();
	truth("compose-mode-line", count_blocks(PAGE_INK) == 0 && caret_line(PAGE_INK, &caret));
	mode(7U);
	read_list();
	truth("unknown-mode-line", count_blocks(PAGE_INK) == 0 && caret_line(PAGE_INK, &caret));

	/* Telling the mode paints the page again and lays nothing out; back to direct, the list is as before. */
	mode(BROWSER_TEXT_MODE_DIRECT);
	read_list();
	strcpy(first, dump_now);
	before = layout_count();
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	truth("mode-paints", count_blocks(PAGE_INK) == 1);
	mode(BROWSER_TEXT_MODE_DIRECT);
	after = layout_count();
	read_list();
	truth("mode-no-layout", before > 0 && before == after);
	truth("mode-back", strcmp(first, dump_now) == 0);

	/* A view without its program's focus draws no caret at all. */
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_focus(view, 0);
	settle();
	read_list();
	truth("unfocused-nothing", count_blocks(PAGE_INK) == 0 && !caret_line(PAGE_INK, &caret));
	(void)browser_view_focus(view, 1);
	settle();
	read_list();
	truth("focused-again", count_blocks(PAGE_INK) == 1);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests a value longer than its field and overlays: the whole block stays in the field and under a fixed header. */
static void
test_scrolled(void)
{
	static uint32_t before_pixels[VIEW_WIDTH * VIEW_HEIGHT];
	static uint32_t after_pixels[VIEW_WIDTH * VIEW_HEIGHT];
	struct item block;
	struct item caret;
	unsigned x;
	unsigned y;
	int outside_changed;
	int found;
	int have;
	int error;

	/* The caret at the end of a long value, in a field narrower than it. */
	load("<input class=h style='" BARE ";padding:4px;width:100px;height:20px' value=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa>", "steps=[function(){at(50)}];");
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);
	error = browser_view_draw_pixels(view, before_pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4U);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("scrolled-end", have && found && block.width > EM - 0.1f && block.x >= 4.0f && block.x + block.width <= 104.1f);
	if (error == 0)
		error = browser_view_draw_pixels(view, after_pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4U);

	/* No pixel outside the field's padding box (0..108, 0..28) changes in kana input. */
	outside_changed = 0;
	for (y = 0; error == 0 && y < VIEW_HEIGHT; y++) {
		for (x = 0; x < VIEW_WIDTH; x++) {
			if (x < 108U && y < 28U)
				continue;
			if (before_pixels[y * VIEW_WIDTH + x] != after_pixels[y * VIEW_WIDTH + x])
				outside_changed = 1;
		}
	}
	truth("scrolled-end-pixels", error == 0 && !outside_changed);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A right-aligned field shows the whole block at its end too. */
	load("<input class=h style='" BARE ";width:100px;height:20px;text-align:right' value=ab>", "steps=[function(){at(2)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("right-aligned-end", found && block.width > EM - 0.1f && block.x + block.width <= 100.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A fixed header over the field stays above its block caret. */
	load("<input class=h style='" BARE ";caret-color:#ff0000;width:200px;height:20px' value=abc>"
	     "<div style='position:fixed;top:0;left:0;width:200px;height:20px;background:#00ff00'>header</div>",
	     "steps=[function(){at(1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	truth("fixed-header-input", count_red_pixels() == 0U);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* The same over an editing host. */
	load("<div class=h contenteditable style='" BARE ";caret-color:#ff0000;width:200px'>abc</div>"
	     "<div style='position:fixed;top:0;left:0;width:200px;height:24px;background:#00ff00'>header</div>",
	     "steps=[function(){co(h.firstChild,1)}];");
	named("F2");
	mode(BROWSER_TEXT_MODE_KANA);
	truth("fixed-header-host", count_red_pixels() == 0U);
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Tests that a new page, a restored history entry and focus round-trips follow the view's mode. */
static void
test_new_pages(void)
{
	struct item block;
	struct item caret;
	int found;

	/* The mode is the view's, and a new page takes it, including a fresh empty field not yet drawn. */
	mode(BROWSER_TEXT_MODE_KANA);
	load(FIELD "value=abc>", "steps=[function(){at(1)}];");
	named("F2");
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("new-page-block", found);

	load(FIELD ">", "");
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("new-page-empty-unpainted", found && block.width > EM - 0.1f && block.width < EM + 0.1f);
	mode(BROWSER_TEXT_MODE_DIRECT);

	/* A page restored from history takes the view's mode as it is now. */
	load(FIELD "value=abc>", "at(1);");
	load("<p>other</p>", "");
	mode(BROWSER_TEXT_MODE_KANA);
	(void)browser_view_go(view, -1);
	settle();
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	truth("history-back-block", found);

	/* Leaving the field, switching to direct input and clicking the field again shows the vertical line. */
	click_at(10.0f, 100.0f);
	mode(BROWSER_TEXT_MODE_DIRECT);
	click_at(10.0f, 10.0f);
	read_list();
	truth("click-blank-direct-reclick", count_blocks(PAGE_INK) == 0 && caret_line(PAGE_INK, &caret));
}

/*
 * Tests the block in a field of an iframe of another origin, run by an agent
 * of its own, in a view of its own threads: the red of its caret-color shows
 * over a character's width in kana input and as a line in direct input, also
 * when the mode changed while the parent had the focus or after the frame
 * navigates to another document.
 */
static int
test_remote(
	void *stack_base,
	const char *base)
{
	char url[PATH_MAX_LEN];
	unsigned low;
	unsigned high;
	size_t direct;
	size_t kana;
	size_t composing;
	size_t grounded;
	size_t bare;
	size_t ungrounded;
	size_t back;
	size_t switched;
	size_t navigated;
	int target;
	int error;

	/* A view of its own threads with the background loader, as a window's program has. */
	printf("threading %d remote\n", BROWSER_THREADING_OWN);
	error = create_view(stack_base, BROWSER_THREADING_OWN, BROWSER_FETCH_BACKGROUND);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return error;
	}
	snprintf(url, sizeof(url), "%s/top.html", base);
	error = browser_view_load(view, url);
	if (error != 0) {
		failures++;
		printf("FAIL load %s (%d)\n", url, error);
		browser_view_destroy(view);
		return 0;
	}
	pump(1500.0);

	/* Clicks the frame's field so its caret stands before a character, with no selection. */
	click_at(5.0f, 10.0f);
	target = wait_target(1, 3000.0);
	pump(400.0);
	direct = count_red(&low, &high);

	/* Kana input: the block covers a character, and then goes again. */
	mode(BROWSER_TEXT_MODE_KANA);
	pump(800.0);
	kana = count_red(&low, &high);
	(void)browser_view_compose(view, "\xe3\x81\x8b", 3, 3);
	pump(800.0);
	composing = count_red(&low, &high);
	grounded = count_ground_pixels();
	(void)browser_view_compose(view, "k", 1, -2);
	pump(800.0);
	bare = count_red(&low, &high);
	ungrounded = count_ground_pixels();
	(void)browser_view_compose(view, "", -1, -1);
	pump(800.0);
	mode(BROWSER_TEXT_MODE_DIRECT);
	pump(800.0);
	back = count_red(&low, &high);
	printf("  remote red pixels target %d direct %zu kana %zu composing %zu back %zu\n", target, direct, kana, composing, back);
	truth("remote-direct-line", target == 1 && direct > 0U && direct < 60U);
	truth("remote-kana-block", kana > direct * 3U);
	truth("remote-composing-block", composing > direct * 3U);
	printf("  remote ground pixels composed %zu bare %zu (red %zu)\n", grounded, ungrounded, bare);
	truth("remote-composing-ground", grounded > 0U);
	truth("remote-bare", bare > direct * 3U && ungrounded == 0U);
	truth("remote-back", back == direct);

	/* Switching to kana while the parent has the focus, then clicking into the frame: the frame gets the block. */
	click_at(10.0f, 110.0f);
	pump(500.0);
	mode(BROWSER_TEXT_MODE_KANA);
	pump(400.0);
	click_at(5.0f, 10.0f);
	pump(800.0);
	switched = count_red(&low, &high);
	printf("  remote switched-before-focus red pixels %zu\n", switched);
	truth("remote-mode-before-focus", switched > direct * 3U);

	/* Navigating the frame while in kana input: the new document starts in kana input too. */
	click_at(10.0f, 110.0f);
	pump(300.0);
	named("F3");
	pump(1500.0);
	click_at(5.0f, 10.0f);
	pump(800.0);
	navigated = count_red(&low, &high);
	printf("  remote navigated-in-kana red pixels %zu\n", navigated);
	truth("remote-nav-kana-block", navigated > direct * 3U);

	mode(BROWSER_TEXT_MODE_DIRECT);
	browser_view_destroy(view);

	/* Succeeded: the frame was checked. */
	return 0;
}

/* Waits until browser_view_text_target reports wanted, or until limit_ms elapses. */
static int
wait_target(
	int wanted,
	double limit_ms)
{
	struct timespec start;
	struct timespec present;
	float caret[4];
	double elapsed;
	int got;

	/* Polls the view's published state until the target matches or time runs out. */
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	elapsed = 0.0;
	got = 0;
	while (elapsed < limit_ms) {
		(void)browser_view_process(view);
		got = browser_view_text_target(view, caret);
		if (got == wanted)
			return got;
		(void)usleep(5000);
		(void)clock_gettime(CLOCK_MONOTONIC, &present);
		elapsed = (double)(present.tv_sec - start.tv_sec) * 1000.0 + (double)(present.tv_nsec - start.tv_nsec) / 1000000.0;
	}

	/* Reports the last target observed before timeout. */
	return got;
}

/* Counts pure red pixels in the current rendered frame. */
static size_t
count_red_pixels(void)
{
	unsigned low;
	unsigned high;
	size_t found;

	/* Reads the rendered frame and counts red pixels. */
	found = count_red(&low, &high);

	/* Reports the count. */
	return found;
}

/* Counts the pixels of the light ground of composed text in the view as drawn now. */
static size_t
count_ground_pixels(void)
{
	static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];
	size_t found;
	size_t index;
	int error;

	/* The picture of the view. */
	error = browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4U);
	if (error != 0)
		return 0;

	/* Each pixel of the ground's color. */
	found = 0;
	for (index = 0; index < VIEW_WIDTH * VIEW_HEIGHT; index++) {
		if ((pixels[index] & 0x00ffffffU) == 0x00b6d2f5U)
			found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Lets a view of its own threads run for a while of real time. */
static void
pump(
	double duration)
{
	struct timespec start;
	struct timespec present;
	double elapsed;

	/* The view's work is taken as it comes. */
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	elapsed = 0.0;
	while (elapsed < duration) {
		(void)browser_view_process(view);
		(void)usleep(5000);
		(void)clock_gettime(CLOCK_MONOTONIC, &present);
		elapsed = (double)(present.tv_sec - start.tv_sec) * 1000.0 + (double)(present.tv_nsec - start.tv_nsec) / 1000000.0;
	}
}

/* Counts the pure red pixels of the view as drawn now, and their rows. */
static size_t
count_red(
	unsigned *lowest,
	unsigned *highest)
{
	static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];
	size_t found;
	unsigned x;
	unsigned y;
	int error;

	/* The frame's picture comes with a commit of its own. */
	*lowest = VIEW_HEIGHT;
	*highest = 0U;
	error = browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4U);
	if (error != 0)
		return 0;
	found = 0;
	for (y = 0; y < VIEW_HEIGHT; y++) {
		for (x = 0; x < VIEW_WIDTH; x++) {
			if ((pixels[y * VIEW_WIDTH + x] & 0x00ffffffU) != 0x00ff0000U)
				continue;
			found++;
			if (y < *lowest)
				*lowest = y;
			if (y > *highest)
				*highest = y;
		}
	}
	return found;
}

/* Creates a focused headless view whose pages run where threading says and fetch as fetch says. */
static int
create_view(
	void *stack_base,
	int threading,
	int fetch)
{
	struct browser_view_options options;
	struct browser_fonts fonts;
	int error;

	/* Names the fonts of the tree. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* A small window, its fetches done as asked. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = fetch;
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
	snprintf(path, sizeof(path), "%s/block-%u.html", page_dir, pages);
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

/* Clicks the primary pointer button at a point of the view. */
static void
click_at(
	float x,
	float y)
{
	/* Moves, presses and releases. */
	(void)browser_view_pointer_move(view, x, y, 0U);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0U);
	settle();
}

/* Tells the view what the keys type. */
static void
mode(
	unsigned value)
{
	(void)browser_view_text_mode(view, value);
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
	dump_now[0] = '\0';
	text = NULL;
	length = 0;
	error = browser_view_dump(view, BROWSER_DUMP_PAINT, &text, &length);
	if (error != 0 || text == NULL)
		return;
	(void)snprintf(dump_now, sizeof(dump_now), "%s", text);

	/* One line an item. */
	for (line = text; line != NULL && item_count < ITEMS_MAX; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		read_line(line);
	}
	browser_free(text);
}

/* Reads one line of the dump into the items, when it is a rectangle, a text, a clip or its end. */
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
	if (strcmp(line, "unclip") == 0) {
		item->kind = ITEM_UNCLIP;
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

/* Finds the one usual caret of a color: a rectangle a pixel wide and as tall as a line's glyphs. */
static int
caret_line(
	const char *color,
	struct item *caret)
{
	size_t index;
	int found;

	found = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || items[index].width < 0.5f || items[index].width > 1.5f || items[index].height < 10.0f)
			continue;
		if (strcmp(items[index].color, color) != 0)
			continue;
		*caret = items[index];
		found++;
	}

	/* Succeeded: whether there is just one. */
	return found == 1;
}

/*
 * Finds the one block of a color: a rectangle with a clip of the same place
 * after it, what text is drawn inside the clip in the ink given, and no line
 * of the color beside it.  A block wider than its character may have a part of
 * its own over the text beside, which is taken with it.
 */
static int
caret_block(
	const char *color,
	struct item *block,
	const char *ink)
{
	struct item line;
	size_t index;
	size_t inside;
	float right;
	int found;

	found = 0;
	for (index = 0; index + 1 < item_count; index++) {
		if (items[index].kind != ITEM_RECT || strcmp(items[index].color, color) != 0 || items[index + 1].kind != ITEM_CLIP)
			continue;
		if (items[index].x != items[index + 1].x || items[index].width != items[index + 1].width ||
		    items[index].y != items[index + 1].y || items[index].height != items[index + 1].height)
			continue;
		for (inside = index + 2; inside < item_count && items[inside].kind != ITEM_UNCLIP; inside++) {
			if (items[inside].kind == ITEM_TEXT && strcmp(items[inside].color, ink) != 0)
				return 0;
		}

		/* The part over the text of the fragment beside lies in the block, or touches it. */
		if (found == 1 && items[index].x < block->x + block->width + 0.1f && items[index].x + items[index].width > block->x - 0.1f &&
		    items[index].y == block->y && items[index].height == block->height) {
			right = block->x + block->width;
			if (items[index].x + items[index].width > right)
				right = items[index].x + items[index].width;
			if (items[index].x < block->x)
				block->x = items[index].x;
			block->width = right - block->x;
			continue;
		}
		*block = items[index];
		found++;
	}

	/* One block, and no usual caret of its color with it. */
	if (found != 1)
		return 0;
	return !caret_line(color, &line);
}

/* Counts the blocks of a color: rectangles with a clip of the same place after them. */
static size_t
count_blocks(
	const char *color)
{
	size_t index;
	size_t found;

	found = 0;
	for (index = 0; index + 1 < item_count; index++) {
		if (items[index].kind != ITEM_RECT || strcmp(items[index].color, color) != 0 || items[index + 1].kind != ITEM_CLIP)
			continue;
		if (items[index].x == items[index + 1].x && items[index].width == items[index + 1].width &&
		    items[index].y == items[index + 1].y && items[index].height == items[index + 1].height)
			found++;
	}
	return found;
}

/* Reports how many layouts the process made (-1: not told). */
static long
layout_count(void)
{
	static struct browser_stats stats;
	unsigned index;
	int error;

	stats.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats);
	if (error != 0)
		return -1;
	for (index = 0; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, "layout.count") == 0)
			return (long)stats.items[index].value;
	}
	return -1;
}

/*
 * Checks a block over one character: where the usual caret stands before it
 * (the script first) and after it (the script second) gives its left and
 * width (half a character at least), and the caret before it gives its top and
 * height; direct input again draws the same as before.
 */
static void
check_over(
	const char *label,
	const char *html,
	const char *first,
	const char *second)
{
	struct item before;
	struct item after;
	struct item block;
	char setup[512];
	char direct[DUMP_MAX];
	char name[96];
	int have_before;
	int have_after;
	int found;
	float width;

	/* The usual caret before and after the character. */
	snprintf(setup, sizeof(setup), "steps=[function(){%s},function(){%s},function(){%s}];", first, second, first);
	load(html, setup);
	named("F2");
	read_list();
	have_before = caret_line(PAGE_INK, &before);
	named("F2");
	read_list();
	have_after = caret_line(PAGE_INK, &after);
	named("F2");
	read_list();
	strcpy(direct, dump_now);

	/* The block in kana input. */
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	width = after.x - before.x;
	if (width < EM / 2.0f)
		width = EM / 2.0f;
	if (!have_before || !have_after || !found || block.x < before.x - 0.1f || block.x > before.x + 0.1f ||
	    block.width < width - 0.1f || block.width > width + 0.1f || block.y != before.y || block.height != before.height) {
		printf("  %s: before %d (%.2f %.2f) after %d (%.2f) block %d (%.2f %.2f %.2f %.2f)\n", label, have_before,
		    before.x, before.y, have_after, after.x, found, block.x, block.y, block.width, block.height);
		snprintf(name, sizeof(name), "%s", label);
		truth(name, 0);
	} else {
		truth(label, 1);
	}

	/* Direct input draws as before. */
	mode(BROWSER_TEXT_MODE_DIRECT);
	read_list();
	snprintf(name, sizeof(name), "%s-back", label);
	truth(name, strcmp(direct, dump_now) == 0);
}

/*
 * Checks a block one character wide at the place of the usual caret, or to
 * its left by the offset given (a right-to-left line's end).
 */
static void
check_wide(
	const char *label,
	const char *html,
	const char *setup,
	float left_of_line)
{
	struct item caret;
	struct item block;
	struct item found_item;
	char script[512];
	size_t index;
	int have;
	int found;

	/* The usual caret. */
	snprintf(script, sizeof(script), "steps=[function(){%s}];", setup);
	load(html, script);
	named("F2");
	read_list();
	have = caret_line(PAGE_INK, &caret);

	/* In kana input it is a character wide: a block with its text, or a wide line where there is none. */
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	found = caret_block(PAGE_INK, &block, WHITE);
	if (!found) {
		for (index = 0; index < item_count; index++) {
			found_item = items[index];
			if (found_item.kind == ITEM_RECT && strcmp(found_item.color, PAGE_INK) == 0 && found_item.width > 1.5f) {
				block = found_item;
				found = 1;
			}
		}
	}
	if (!have || !found || block.width < EM - 0.1f || block.width > EM + 0.1f ||
	    block.x < caret.x + left_of_line - 0.1f || block.x > caret.x + left_of_line + 0.1f || block.y != caret.y || block.height != caret.height) {
		printf("  %s: line %d (%.2f %.2f) block %d (%.2f %.2f %.2f %.2f)\n", label, have, caret.x, caret.y, found,
		    block.x, block.y, block.width, block.height);
		truth(label, 0);
	} else {
		truth(label, !caret_line(PAGE_INK, &found_item));
	}
	mode(BROWSER_TEXT_MODE_DIRECT);
}

/* Checks that kana input draws the same list as direct input, the case's script run first. */
static void
check_plain(
	const char *label,
	const char *html,
	const char *setup)
{
	char script[512];
	char direct[DUMP_MAX];

	snprintf(script, sizeof(script), "steps=[function(){%s}];", setup);
	load(html, script);
	named("F2");
	read_list();
	strcpy(direct, dump_now);
	mode(BROWSER_TEXT_MODE_KANA);
	read_list();
	truth(label, strcmp(direct, dump_now) == 0);
	mode(BROWSER_TEXT_MODE_DIRECT);
}
