/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for what a copy and a cut put on the clipboard as text/html
 * beside the text, and for what a paste of text/html puts into an editing
 * host, with a mock clipboard that keeps the last write and answers a read
 * with what the case gives (or with that write).
 *
 * The copy cases check what the written HTML holds and does not hold; the
 * others check the page's report of the host and the events, printed by F5.
 *
 *   browser-editing-paste-html-host-test BUILD_DIR
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	2000.0
#define OUTPUT_MAX	262144
#define PATH_MAX_LEN	512
#define KEPT_MAX	8
#define TYPE_MAX	64
#define WANT_MAX	8

/* One copy or cut: the key that sets the page up, what the written HTML has and lacks, the written text and the page's report. */
struct copy_case {
	const char *label;
	const char *key;
	const char *command;
	const char *has[WANT_MAX];
	const char *lacks[WANT_MAX];
	const char *plain;
	const char *report;
};

/* What is written on the clipboard by the last write. */
static struct {
	char type[TYPE_MAX];
	char *data;
	size_t length;
} kept[KEPT_MAX];
static size_t kept_count;
static unsigned writes;

/* Console output captured for the active test case. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static const char *kept_data(const char *type);
static void kept_clear(void);
static int create_view(void *stack_base, struct browser_view **out);
static int write_file(const char *path, const char *content);
static int load_page(struct browser_view *view, const char *dir, const char *name, const char *html);
static int send_key(struct browser_view *view, const char *key, const char *code, const char *text, uint32_t mods);
static void reset_capture(void);
static void expect_true(const char *label, int truth, const char *got);
static void expect_str(const char *label, const char *got, const char *expected);
static void run_copy_case(struct browser_view *view, const struct copy_case *wanted);

/*
 * The page: a case key writes #src and selects in it; F5 reports what #src
 * holds.  The body draws in 16px monospace, black, so that the computed
 * values written by a copy are known.
 */
static const char copy_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>body{margin:0;font:16px/20px monospace}</style></head><body>"
	"<div id=src contenteditable></div>"
	"<script>"
	"var src=document.getElementById('src');"
	"function select(a,b,c,d){var s=getSelection(),r=document.createRange();r.setStart(a,b);r.setEnd(c,d);s.removeAllRanges();s.addRange(r);}"
	"function all(){select(src,0,src,src.childNodes.length);}"
	"function make(html){src.innerHTML=html;src.focus();}"
	"function text(id){return document.getElementById(id).firstChild;}"
	"var cases={"
	"  format:function(){make('foo<b>bar</b>baz');all();},"
	"  inside:function(){make('<b id=q>barbaz</b>');select(text('q'),1,text('q'),3);},"
	"  heading:function(){make('<h2 id=h>foo bar</h2>');select(text('h'),4,text('h'),7);},"
	"  oneItem:function(){make('<ul><li id=p>foo bar</li><li>q</li></ul>');select(text('p'),4,text('p'),7);},"
	"  wholeItem:function(){make('<ul><li id=p>foo</li><li>q</li></ul>');select(text('p'),0,text('p'),3);},"
	"  cells:function(){make('<table><tbody><tr><td id=p>ab</td><td id=r>cd</td></tr></tbody></table>');select(text('p'),1,text('r'),1);},"
	"  oneCell:function(){make('<table><tbody><tr><td id=p>abcd</td></tr></tbody></table>');select(text('p'),1,text('p'),3);},"
	"  unshown:function(){make('a<script>SCR1</' + 'script><style>i{}/*STY1*/</style><!--COM1--><span style=\"display:none\">NONE1</span>'+"
	"    '<span style=\"visibility:hidden\">HID1</span><noscript>NOS1</noscript><template>TPL1</template>z');all();},"
	"  handlers:function(){make('<a href=\"http://x/y\" onclick=\"1\" nonce=\"n1\" data-q=\"1&lt;2\">l</a>');all();},"
	"  picture:function(){make('<img alt=q src=\"data:image/gif;base64,R0lGODlhAQABAAAAACw=\">');all();},"
	"  caret:function(){make('abc');select(src.firstChild,1,src.firstChild,1);},"
	"  cut:function(){make('ab<b>cd</b>ef');select(src.firstChild,1,src.lastChild,1);}"
	"};"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log(src.innerHTML);}"
	"  else if(cases[e.key]){e.preventDefault();cases[e.key]();}"
	"},true);"
	"</script></body></html>";

/* The computed values a copy writes for plain text of the page. */
#define PLAIN_STYLE	"color: rgb(0, 0, 0); font-family: monospace; font-size: 16px; font-weight: 400; font-style: normal;"

/* The copies and the cut. */
static const struct copy_case copy_cases[] = {
	{ "format", "format", "c",
	  { "<span style=\"" PLAIN_STYLE "\">foo</span><b style=\"", ">bar</b>", "font-weight: 700", "\">baz</span>" },
	  { "background-color", "text-decoration" },
	  "foobarbaz", NULL },
	{ "partial-format", "inside", "c",
	  { "<b id=\"q\" style=\"", ">ar</b>" }, { "barbaz" }, "ar", NULL },
	{ "partial-heading", "heading", "c",
	  { "<h2 id=\"h\" style=\"", ">bar</h2>" }, { "foo" }, "bar", NULL },
	{ "part-of-one-item", "oneItem", "c",
	  { ">bar</span>" }, { "<ul", "<li" }, "bar", NULL },
	{ "whole-item", "wholeItem", "c",
	  { "<ul style=\"", "<li id=\"p\">foo</li></ul>" }, { "q</li>" }, "foo", NULL },
	{ "two-cells", "cells", "c",
	  { "<table style=\"", "<tr><td id=\"p\">b</td><td id=\"r\">c</td></tr>" }, { NULL }, "b\tc", NULL },
	{ "one-cell", "oneCell", "c",
	  { ">bc</span>" }, { "<table", "<td" }, "bc", NULL },
	{ "unshown", "unshown", "c",
	  { ">a</span>", ">z</span>" }, { "SCR1", "STY1", "COM1", "NONE1", "HID1", "NOS1", "TPL1", "<script" }, NULL, NULL },
	{ "handlers", "handlers", "c",
	  { "<a href=\"http://x/y\" data-q=\"1&lt;2\" style=\"font-family: monospace; font-size: 16px; font-weight: 400; font-style: normal;\">l</a>" },
	  { "onclick", "nonce", "color:" }, "l", NULL },
	{ "picture", "picture", "c",
	  { "<img alt=\"q\" src=\"data:image/gif;base64,R0lGODlhAQABAAAAACw=\"" }, { NULL }, "", NULL },
	{ "caret", "caret", "c",
	  { NULL }, { NULL }, NULL, NULL },
	{ "cut", "cut", "x",
	  { ">b</span><b style=\"", ">cd</b><span style=\"", "\">e</span>" }, { NULL }, "bcde", "af" }
};

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	const char *result;
	void *stack_base;
	size_t index;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires a scratch directory for temporary HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-editing-paste-html-host-test BUILD_DIR\n");
		return 2;
	}

	/* Keeps what the library stores in the scratch directory. */
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* Initializes the POSIX thread hooks for libbrowser. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Creates the view with the mock clipboard. */
	error = create_view(stack_base, &view);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* The copies. */
	error = load_page(view, argv[1], "copy.html", copy_page_html);
	if (error != 0) {
		printf("FAIL: load copy.html (%d)\n", error);
		return 2;
	}
	for (index = 0; index < sizeof(copy_cases) / sizeof(copy_cases[0]); index++)
		run_copy_case(view, &copy_cases[index]);

	/* The view goes before the summary. */
	browser_view_destroy(view);
	kept_clear();

	/* Reports summary and exit status. */
	result = "FAIL";
	if (failures == 0)
		result = "PASS";

	/* The summary line. */
	printf("browser-editing-paste-html-host-test: %s (%u of %u failed)\n",
	       result,
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Captures a console line emitted by the test page. */
static void
console_cb(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	/* Only the text of the line is kept. */
	(void)context;
	(void)view;
	(void)level;

	/* Appends the line separated by newline when output is non-empty. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '\n';

	/* Cuts the line to the room left. */
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;

	/* The line itself. */
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Mock clipboard callback: a write is kept, and a read is answered with what is kept of the types asked. */
static int
clipboard_cb(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_item items[KEPT_MAX];
	const char *data;
	size_t index;
	size_t count;
	int differs;

	/* No context is needed. */
	(void)context;

	/* A write is kept whole, each form with a NUL after it. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		kept_clear();
		writes++;
		for (index = 0; index < request->item_count && index < KEPT_MAX; index++) {
			snprintf(kept[index].type, sizeof(kept[index].type), "%s", request->items[index].type);
			kept[index].data = calloc(1, request->items[index].length + 1U);
			if (kept[index].data == NULL)
				return ENOMEM;
			memcpy(kept[index].data, request->items[index].data, request->items[index].length);
			kept[index].length = request->items[index].length;
			kept_count++;
		}
		(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
		return 0;
	}

	/* Only reads and writes are part of this test. */
	if (request->operation != BROWSER_CLIPBOARD_READ)
		return ENOTSUP;

	/* What is kept of the types the read asks for, in its order. */
	memset(items, 0, sizeof(items));
	count = 0;
	for (index = 0; index < request->item_count && count < KEPT_MAX; index++) {
		data = kept_data(request->items[index].type);
		if (data == NULL)
			continue;
		differs = strcmp(request->items[index].type, "");
		if (differs == 0)
			continue;
		items[count].type = request->items[index].type;
		items[count].data = data;
		items[count].length = strlen(data);
		count++;
	}
	(void)browser_view_clipboard_answer(view, request->id, count == 0 ? ENOENT : 0, items, count);
	return 0;
}

/* Finds the form of a type among what is kept, or NULL. */
static const char *
kept_data(
	const char *type)
{
	size_t index;
	int differs;

	/* Each form kept. */
	for (index = 0; index < kept_count; index++) {
		differs = strcmp(kept[index].type, type);
		if (differs == 0)
			return kept[index].data;
	}

	/* None of it. */
	return NULL;
}

/* Lets go of what is kept. */
static void
kept_clear(void)
{
	size_t index;

	/* The bytes of each form. */
	for (index = 0; index < kept_count; index++)
		free(kept[index].data);
	kept_count = 0;
}

/* Creates a focused headless browser view with the mock clipboard. */
static int
create_view(
	void *stack_base,
	struct browser_view **out)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	/* Configures fonts and callbacks. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The console and the clipboard. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;

	/* A view of 800 by 600, its fetches at once. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;

	/* Instantiates and focuses the view. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;

	/* The caller gets the view. */
	browser_view_focus(view, 1);
	*out = view;

	/* Succeeded: view is ready. */
	return 0;
}

/* Writes a UTF-8 HTML document to path. */
static int
write_file(
	const char *path,
	const char *content)
{
	FILE *file;
	size_t length;
	size_t wrote;

	/* Opens and writes the file. */
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;

	/* All of the text. */
	length = strlen(content);
	wrote = fwrite(content, 1, length, file);
	fclose(file);
	if (wrote != length)
		return EIO;

	/* Succeeded: file written. */
	return 0;
}

/* Writes an HTML page into dir, navigates to it, and settles layout. */
static int
load_page(
	struct browser_view *view,
	const char *dir,
	const char *name,
	const char *html)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	int error;

	/* Writes the page and opens it by file:// URL. */
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	error = write_file(path, html);
	if (error != 0)
		return error;

	/* The URL of the file written. */
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0)
		return error;

	/* Waits for the layout. */
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: page loaded and settled. */
	return 0;
}

/* Sends a key press and release and settles the view. */
static int
send_key(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text,
	uint32_t mods)
{
	int error;

	/* Dispatches keydown, keyup, and settles. */
	error = browser_view_key(view, key, code, text, 1, 0, mods);
	if (error != 0)
		return error;

	/* The release of the key. */
	error = browser_view_key(view, key, code, NULL, 0, 0, mods);
	if (error != 0)
		return error;

	/* Lets the page run. */
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: key delivered. */
	return 0;
}

/* Clears the console output before a case. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
}

/* Checks that a condition holds, telling what was there when it does not. */
static void
expect_true(
	const char *label,
	int truth,
	const char *got)
{
	/* One more check. */
	checks++;
	if (truth) {
		printf("PASS %s\n", label);
		return;
	}

	/* What there was is reported. */
	failures++;
	printf("FAIL %s: got [%s]\n", label, got);
}

/* Checks string equality and logs PASS/FAIL. */
static void
expect_str(
	const char *label,
	const char *got,
	const char *expected)
{
	int differs;

	/* One more check. */
	checks++;
	differs = strcmp(got, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		return;
	}

	/* The difference is reported. */
	failures++;
	printf("FAIL %s: got [%s] expected [%s]\n", label, got, expected);
}

/* Sets the page up for a case, copies or cuts, and checks what was written and what the page reports. */
static void
run_copy_case(
	struct browser_view *view,
	const struct copy_case *wanted)
{
	char label[160];
	const char *html;
	const char *plain;
	const char *found;
	size_t index;
	unsigned before;

	/* The page's content and selection for the case. */
	reset_capture();
	kept_clear();
	before = writes;
	(void)send_key(view, wanted->key, wanted->key, NULL, 0U);
	(void)send_key(view, wanted->command, wanted->command[0] == 'x' ? "KeyX" : "KeyC", NULL, BROWSER_MOD_CTRL);
	html = kept_data("text/html");
	plain = kept_data("text/plain");

	/* A case that wants nothing wants no write at all. */
	if (wanted->plain == NULL && wanted->has[0] == NULL) {
		snprintf(label, sizeof(label), "%s-no-write", wanted->label);
		expect_true(label, writes == before, "a write");
		return;
	}

	/* The HTML is there, the richest form first. */
	snprintf(label, sizeof(label), "%s-html-written", wanted->label);
	expect_true(label, html != NULL && kept_count != 0 && strcmp(kept[0].type, "text/html") == 0, kept_count == 0 ? "no write" : kept[0].type);
	if (html == NULL)
		return;

	/* What it holds and what it does not. */
	for (index = 0; index < WANT_MAX && wanted->has[index] != NULL; index++) {
		found = strstr(html, wanted->has[index]);
		snprintf(label, sizeof(label), "%s-has-%zu", wanted->label, index);
		expect_true(label, found != NULL, html);
	}
	for (index = 0; index < WANT_MAX && wanted->lacks[index] != NULL; index++) {
		found = strstr(html, wanted->lacks[index]);
		snprintf(label, sizeof(label), "%s-lacks-%zu", wanted->label, index);
		expect_true(label, found == NULL, html);
	}

	/* The text beside it, where the case says it. */
	if (wanted->plain != NULL) {
		snprintf(label, sizeof(label), "%s-plain", wanted->label);
		expect_str(label, plain == NULL ? "" : plain, wanted->plain);
	}

	/* What the page holds after it. */
	if (wanted->report != NULL) {
		(void)send_key(view, "F5", "F5", NULL, 0U);
		snprintf(label, sizeof(label), "%s-page", wanted->label);
		expect_str(label, output, wanted->report);
	}
}
