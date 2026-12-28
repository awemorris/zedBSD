/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the color of the text caret (caret-color: its values, its
 * inheritance, what a script reads, what a field, a textarea and an editing
 * host draw, and what it gives way to while text is composed), and for the
 * grounds of composed text that runs over lines: a line's ground does not
 * cover the glyphs of the line above, and an editing host whose web font is
 * still waited for shows the grounds alone.  The font whose lines can be
 * shorter than its glyphs is a Japanese face with its measures set to 116%
 * above the baseline and 28.8% below.
 *
 *   browser-control-caret-color-host-test BUILD_DIR PORT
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
#define ITEMS_MAX	512

/* The view's size. */
#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600

/* The light set's grounds and inks (the pages' text is dark). */
#define LIGHT_GROUND		"#ffb6d2f5"
#define LIGHT_INK		"#ff1f2328"
#define LIGHT_FOCUS_GROUND	"#ff2563eb"

/* The color the pages give their text. */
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

/* The view under test, the directory its pages are written to and the port they are served from. */
static struct browser_view *view;
static const char *page_dir;
static const char *port;

/* The items of the display list read last. */
static struct item items[ITEMS_MAX];
static size_t item_count;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;
static unsigned pages;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int run_suites(void *stack_base, int threading);
static int create_view(void *stack_base, int threading, int fetch);
static void load(const char *html, const char *setup);
static void settle(void);
static void named(const char *name);
static void ime(const char *text);
static void ime_at(const char *text, int begin, int cursor);
static void truth(const char *label, int holds);
static void said(const char *label, const char *line);
static void read_list(void);
static void read_line(char *line);
static size_t count_rects(const char *color, float x, float width);
static size_t count_carets(const char *color);
static size_t count_shown_carets(void);
static size_t count_texts(const char *color);
static float first_ground_height(void);
static int stacked(float pitch);
static void test_computed(void);
static void test_drawn(void);
static void test_composed(void);
static void test_wrapped(const char *line_height, float pitch);
static void test_waiting(void *stack_base);
static void pump(double duration);

/*
 * The page every case loads: its controls, then a script that focuses the
 * one of class h.  F2 runs the case's next step.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>@font-face{font-family:T;src:url(tall.ttf);ascent-override:116%;descent-override:28.8%;line-gap-override:0%}</style>"
	"</head><body style='margin:0;font:16px/20px monospace'>";

static const char page_script[] =
	"<script>"
	"var h=document.querySelector('.h'),steps=[];"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F2'){e.preventDefault();steps.shift()();}"
	"},true);"
	"h.focus();";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The style of a field, a textarea and an editing host with nothing around their text. */
#define BARE	"border:0;padding:0;outline:0;margin:0;font:16px/20px monospace;color:#123456"

/* The setup that puts the caret at the end of the first text of the editing host. */
#define CARET_END	"steps=[function(){getSelection().collapse(h.firstChild,h.firstChild.length)}];"

/* A reading long enough to run over lines 200px wide at 20px, the part from byte 21 to 42 converted in the second check. */
#define COMPOSED	"\xe6\x99\xb4\xe3\x82\x8c\xe3\x81\xae\xe4\xba\x88\xe5\xa0\xb1\xe3\x81\x8c\xe5\x87\xba\xe3\x81\x9f\xe5\x82\x98\xe3\x81\xaf\xe3\x81\x84\xe3\x82\x89\xe3\x81\xaa\xe3\x81\x84\xe3\x81\xa7\xe3\x81\x97\xe3\x82\x87\xe3\x81\x86"

int
main(
	int argc,
	char **argv)
{
	void *stack_base;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires the scratch directory of the pages and the port that serves it. */
	if (argc < 3) {
		fprintf(stderr, "usage: browser-control-caret-color-host-test BUILD_DIR PORT\n");
		return 2;
	}
	page_dir = argv[1];
	port = argv[2];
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
	test_waiting(stack_base);

	/* Reports summary and exit status. */
	printf("browser-control-caret-color-host-test: %s (%u of %u failed)\n",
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
	error = create_view(stack_base, threading, BROWSER_FETCH_AT_ONCE);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return error;
	}

	/* The suites, each case in a page of its own. */
	test_computed();
	test_drawn();
	test_composed();
	test_wrapped("1", 20.0f);
	test_wrapped("1.2", 24.0f);
	test_wrapped("1.5", 30.0f);
	browser_view_destroy(view);

	/* Succeeded: the suites ran. */
	return 0;
}

/* Tests what a script reads of caret-color and what it takes. */
static void
test_computed(void)
{
	/* Each value set on an element, and what is read back. */
	load("<div class=h tabindex=0 style='color:#0000ff'>x</div>",
	     "function v(s){h.style.caretColor='';h.style.caretColor=s;console.log(s+' = '+getComputedStyle(h).caretColor+' ['+h.style.caretColor+']')}"
	     "v('auto');v('currentcolor');v('red');v('transparent');v('50%');v('none');"
	     "console.log('supports '+CSS.supports('caret-color','auto')+' '+CSS.supports('caret-color','rgb(1,2,3)'));"
	     "h.style.caretColor='';console.log('initial '+getComputedStyle(h).caretColor);");
	said("computed-auto", "auto = rgb(0, 0, 255) [auto]");
	said("computed-currentcolor", "currentcolor = rgb(0, 0, 255) [currentcolor]");
	said("computed-red", "red = rgb(255, 0, 0) [red]");
	said("computed-transparent", "transparent = rgba(0, 0, 0, 0) [transparent]");
	said("computed-percent-invalid", "50% = rgb(0, 0, 255) []");
	said("computed-none-invalid", "none = rgb(0, 0, 255) []");
	said("computed-supports", "supports true true");
	said("computed-initial", "initial rgb(0, 0, 255)");

	/* It is inherited, currentcolor as the keyword that takes each element's color. */
	load("<div style='caret-color:#00ff00'><div class=h tabindex=0>x</div></div>",
	     "console.log('inherit '+getComputedStyle(h).caretColor);");
	said("computed-inherited", "inherit rgb(0, 255, 0)");
	load("<div style='color:#ff0000;caret-color:currentcolor'><div class=h tabindex=0 style='color:#0000ff'>x</div></div>",
	     "console.log('keyword '+getComputedStyle(h).caretColor);");
	said("computed-currentcolor-inherited", "keyword rgb(0, 0, 255)");

	/* It animates as a color: halfway from black to white, and not from auto. */
	load("<style>@keyframes k{from{caret-color:#000000}to{caret-color:#ffffff}}"
	     "@keyframes a{from{caret-color:auto}to{caret-color:#ffffff}}</style>"
	     "<div class=h tabindex=0 style='animation:k 10s linear -5s paused'>x</div>"
	     "<div id=b style='color:#ff0000;animation:a 10s linear -2s paused'>x</div>",
	     "console.log('mid '+getComputedStyle(h).caretColor);"
	     "console.log('from-auto '+getComputedStyle(document.getElementById('b')).caretColor);");
	said("computed-animated", "mid rgb(128, 128, 128)");
	said("computed-animated-auto", "from-auto rgb(255, 0, 0)");
}

/* Tests the caret a field, a textarea and an editing host draw. */
static void
test_drawn(void)
{
	static const struct {
		const char *label;
		const char *html;
		const char *setup;
		const char *color;
	} cases[] = {
		{ "input-auto", "<input class=h style='" BARE ";width:300px;height:20px'>", "", PAGE_INK },
		{ "input-red", "<input class=h style='" BARE ";caret-color:#ff0000;width:300px;height:20px'>", "", "#ffff0000" },
		{ "input-inherited", "<div style='caret-color:#00ff00'><input class=h style='" BARE ";width:300px;height:20px'></div>", "", "#ff00ff00" },
		{ "area-red", "<textarea class=h style='" BARE ";caret-color:#ff0000;width:300px;height:40px'>ab</textarea>", "", "#ffff0000" },
		{ "editing-auto", "<div class=h contenteditable style='" BARE ";width:300px'>ab</div>", CARET_END, PAGE_INK },
		{ "editing-red", "<div class=h contenteditable style='" BARE ";caret-color:#ff0000;width:300px'>ab</div>", CARET_END, "#ffff0000" },
		{ "patched", "<input class=h style='" BARE ";width:300px;height:20px'>", "steps=[function(){h.style.caretColor='#0000ff'}];", "#ff0000ff" }
	};
	static const struct {
		const char *label;
		const char *html;
		const char *setup;
	} none[] = {
		{ "input-transparent", "<input class=h style='" BARE ";caret-color:transparent;width:300px;height:20px' value=ab>", "" },
		{ "input-auto-transparent-text", "<input class=h style='" BARE ";color:transparent;width:300px;height:20px' value=ab>", "" },
		{ "area-transparent", "<textarea class=h style='" BARE ";caret-color:transparent;width:300px;height:40px'>ab</textarea>", "" },
		{ "editing-transparent", "<div class=h contenteditable style='" BARE ";caret-color:transparent;width:300px'>ab</div>", CARET_END }
	};
	char label[64];
	size_t index;

	/* Each draws one caret, of its color. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		load(cases[index].html, cases[index].setup);
		if (cases[index].setup[0] != '\0')
			named("F2");
		read_list();
		snprintf(label, sizeof(label), "drawn-%s", cases[index].label);
		truth(label, count_carets(cases[index].color) == 1 && count_shown_carets() == 1);
	}

	/* Each of these draws no caret that shows. */
	for (index = 0; index < sizeof(none) / sizeof(none[0]); index++) {
		load(none[index].html, none[index].setup);
		if (none[index].setup[0] != '\0')
			named("F2");
		read_list();
		snprintf(label, sizeof(label), "drawn-%s", none[index].label);
		truth(label, count_shown_carets() == 0);
	}
}

/* Tests the caret while text is composed: the ground's ink over caret-color, none when transparent, caret-color on an underline. */
static void
test_composed(void)
{
	/* On a ground the caret takes the ground's ink, unless it is transparent. */
	load("<input class=h style='" BARE ";caret-color:#ff0000;width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("composed-input-ink", count_carets(LIGHT_INK) == 1 && count_shown_carets() == 1);
	load("<input class=h style='" BARE ";caret-color:transparent;width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("composed-input-transparent", count_shown_carets() == 0 && count_rects(LIGHT_GROUND, 0.0f, -1.0f) == 1);
	load("<div class=h contenteditable style='" BARE ";caret-color:transparent;width:300px'>ab</div>", CARET_END);
	named("F2");
	ime("knj");
	read_list();
	truth("composed-editing-transparent", count_shown_carets() == 0 && count_rects(LIGHT_GROUND, -1.0f, -1.0f) == 1);

	/* A text that shows nothing is underlined, and its caret is caret-color's. */
	load("<input class=h style='" BARE ";color:transparent;caret-color:#ff0000;width:300px;height:20px'>", "");
	ime("knj");
	read_list();
	truth("composed-underlined-caret", count_carets("#ffff0000") == 1 && count_rects(LIGHT_GROUND, -1.0f, -1.0f) == 0);
}

/* Tests that the grounds of a later line start no higher than the line above reaches, in a textarea and in an editing host. */
static void
test_wrapped(
	const char *line_height,
	float pitch)
{
	char html[512];
	char label[64];

	/* A textarea, the reading over lines, then with a part converted over the break. */
	snprintf(html, sizeof(html), "<textarea class=h style='" BARE ";font:20px/%s T;width:200px;height:200px'></textarea>", line_height);
	load(html, "");
	ime(COMPOSED);
	read_list();
	snprintf(label, sizeof(label), "area-reading-%s", line_height);
	truth(label, stacked(pitch));
	ime_at(COMPOSED, 21, 42);
	read_list();
	snprintf(label, sizeof(label), "area-focus-%s", line_height);
	truth(label, stacked(pitch));

	/* A textarea whose first line is full of committed text, composing from the second. */
	snprintf(html, sizeof(html), "<textarea class=h style='" BARE ";font:20px/%s T;width:200px;height:200px'>\xe6\x97\xa5\xe6\x9b\x9c\xe6\x97\xa5\xe3\x81\xaf\xe6\x9b\x87\xe3\x82\x8a\xe7\xa9\xba\xe3\x81\xae\xe6\x97\xa5\xe6\x9b\x9c</textarea>", line_height);
	load(html, "steps=[function(){h.setSelectionRange(10,10)}];");
	named("F2");
	ime("\xe6\x99\xb4\xe3\x82\x8c");
	read_list();
	snprintf(label, sizeof(label), "area-second-line-%s", line_height);
	truth(label, count_rects(LIGHT_GROUND, 0.0f, 40.0f) == 1 && first_ground_height() < pitch + 0.5f);

	/* An editing host, its composed text running over lines. */
	snprintf(html, sizeof(html), "<div class=h contenteditable style='" BARE ";font:20px/%s T;width:200px'>\xe6\x97\xa5</div>", line_height);
	load(html, CARET_END);
	named("F2");
	ime_at(COMPOSED, 21, 42);
	read_list();
	snprintf(label, sizeof(label), "editing-%s", line_height);
	truth(label, stacked(pitch));
}

/*
 * Tests that an editing host whose web font is still waited for shows the
 * grounds without the glyphs, in a view of its own that fetches in the
 * background, so that the font stays on its way.
 */
static void
test_waiting(
	void *stack_base)
{
	char url[PATH_MAX_LEN];
	char path[PATH_MAX_LEN];
	FILE *file;
	int error;

	/* The page is served, its font held back past the block period. */
	pages++;
	snprintf(path, sizeof(path), "%s/waiting.html", page_dir);
	file = fopen(path, "wb");
	if (file == NULL) {
		failures++;
		printf("FAIL write %s\n", path);
		return;
	}
	(void)fputs("<!doctype html><meta charset=utf-8><style>@font-face{font-family:S;src:url(/slow.ttf);font-display:block}</style>"
		    "<body style='margin:8px;font:20px/1.5 sans-serif'><div class=h contenteditable style='font-family:S;color:#123456'><br></div>", file);
	(void)fputs(page_script, file);
	(void)fputs(page_tail, file);
	(void)fclose(file);
	error = create_view(stack_base, BROWSER_THREADING_OWN, BROWSER_FETCH_BACKGROUND);
	if (error != 0) {
		failures++;
		printf("FAIL: create_view (%d)\n", error);
		return;
	}
	snprintf(url, sizeof(url), "http://127.0.0.1:%s/waiting.html", port);
	error = browser_view_load(view, url);
	if (error != 0) {
		failures++;
		printf("FAIL load %s (%d)\n", url, error);
		browser_view_destroy(view);
		return;
	}

	/* The page runs for a while of real time, well within the 3 seconds of the block period. */
	pump(700.0);
	(void)browser_view_compose(view, "cd", 2, 2);
	pump(300.0);
	read_list();
	truth("waiting-ground", count_rects(LIGHT_GROUND, -1.0f, -1.0f) == 1);
	truth("waiting-no-glyphs", count_texts(PAGE_INK) == 0 && count_texts(LIGHT_INK) == 0);
	browser_view_destroy(view);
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
	int threading,
	int fetch)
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

	/* A small window, its fetches done as asked. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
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
	snprintf(path, sizeof(path), "%s/caret-%u.html", page_dir, pages);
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

/* Checks that a console line since the last check is there. */
static void
said(
	const char *label,
	const char *line)
{
	int found;

	/* The lines are joined with '|'. */
	found = strstr(output, line) != NULL;
	if (!found)
		printf("  console: %s\n", output);
	truth(label, found);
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

/* Counts the carets that show: rectangles a pixel wide and as tall as a line's glyphs, of a color with alpha. */
static size_t
count_shown_carets(void)
{
	size_t index;
	size_t found;

	/* A caret is thin and tall; its color is #aarrggbb. */
	found = 0;
	for (index = 0; index < item_count; index++) {
		if (items[index].kind != ITEM_RECT || items[index].width < 0.5f || items[index].width > 1.5f || items[index].height < 10.0f)
			continue;
		if (strncmp(items[index].color, "#00", 3) == 0)
			continue;
		found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Gives the height of the first ground of the reading, or a large number when there is none. */
static float
first_ground_height(void)
{
	size_t index;

	/* The first rectangle of the ground's color. */
	for (index = 0; index < item_count; index++) {
		if (items[index].kind == ITEM_RECT && strcmp(items[index].color, LIGHT_GROUND) == 0)
			return items[index].height;
	}

	/* None. */
	return 1000.0f;
}

/*
 * Tells whether the composed text's grounds are on two lines or more, and no
 * line's ground starts above the end of the ground of the line above or is
 * taller than the lines' pitch.
 */
static int
stacked(
	float pitch)
{
	const struct item *upper;
	const struct item *lower;
	size_t first;
	size_t second;
	int lines;

	/* Each pair of grounds of the composed text's colors. */
	lines = 0;
	for (first = 0; first < item_count; first++) {
		upper = &items[first];
		if (upper->kind != ITEM_RECT || (strcmp(upper->color, LIGHT_GROUND) != 0 && strcmp(upper->color, LIGHT_FOCUS_GROUND) != 0))
			continue;
		for (second = 0; second < item_count; second++) {
			lower = &items[second];
			if (lower->kind != ITEM_RECT || (strcmp(lower->color, LIGHT_GROUND) != 0 && strcmp(lower->color, LIGHT_FOCUS_GROUND) != 0))
				continue;

			/* A lower line: its bottom a line or more below. */
			if (lower->y + lower->height < upper->y + upper->height + pitch - 0.5f)
				continue;
			lines = 1;
			if (lower->y < upper->y + upper->height - 0.1f) {
				printf("  overlap: %.2f+%.2f then %.2f+%.2f\n", upper->y, upper->height, lower->y, lower->height);
				return 0;
			}
			if (lower->height > pitch + 0.5f) {
				printf("  tall: %.2f+%.2f (pitch %.0f)\n", lower->y, lower->height, pitch);
				return 0;
			}
		}
	}

	/* Succeeded: whether there were lines to compare. */
	if (!lines)
		printf("  one line only\n");
	return lines;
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
