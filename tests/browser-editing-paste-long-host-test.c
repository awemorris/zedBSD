/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for a long plain text pasted into a contenteditable editing host
 * (Ctrl+V): what each kind of host is left with, its undo and its redo, and
 * that the time grows with the text and not with its square (the caller
 * limits the time of the whole run).
 *
 *   browser-editing-paste-long-host-test BUILD_DIR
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

/* The most bytes of a pasted text. */
#define PASTED_MAX	1200000U

/* One case: the key that sets the page up, the text pasted (one string so many times, then another), and what the page then reports. */
struct long_case {
	const char *label;
	const char *setup;
	const char *repeated;
	unsigned times;
	const char *last;
	const char *expected;
};

/* The text the mock clipboard answers a read with, for the case running. */
static char mock_text[PASTED_MAX];

/* Console output captured for the active test case. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static int create_view(void *stack_base, struct browser_view **out);
static int write_file(const char *path, const char *content);
static int load_page(struct browser_view *view, const char *dir, const char *name, const char *html);
static int send_key(struct browser_view *view, const char *key, const char *code, const char *text, uint32_t mods);
static void reset_capture(void);
static void expect_str(const char *label, const char *got, const char *expected);
static void run_case(struct browser_view *view, const struct long_case *wanted);

/*
 * The page: a case key makes an editing host with the caret where the text
 * has a '|'.  F5 reports the host's children, the length of its text, and
 * the start and the end of its content (a tab, a line feed and a no-break
 * space shown as \t, \n and _); F6 and F7 undo and redo.
 */
static const char long_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>body{margin:0;font:16px/20px monospace}</style></head><body><div id=box></div>"
	"<script>"
	"var box=document.getElementById('box'),ed=null;"
	"function show(t){return t.split('\\t').join('\\\\t').split('\\n').join('\\\\n').split('&nbsp;').join('_');}"
	"function make(kind,html){"
	"  box.innerHTML='<div contenteditable='+kind+'></div>';ed=box.firstChild;ed.innerHTML=html;"
	"  var walk=document.createTreeWalker(ed,4),n,at;"
	"  while((n=walk.nextNode())){"
	"    at=n.data.indexOf('|');"
	"    if(at>=0){n.data=n.data.replace('|','');break;}"
	"  }"
	"  ed.focus();getSelection().collapse(n,at);"
	"}"
	"var cases={"
	"  rich:function(){make('true','<p>a|b</p>');},"
	"  end:function(){make('true','<p>a|</p>');},"
	"  deep:function(){make('true','<ul><li class=k>x<i id=i><b>a|b</b></i></li></ul>');},"
	"  link:function(){make('true','<p><a href=x>a|b</a></p>');},"
	"  pre:function(){make('true','<pre>a|b</pre>');},"
	"  plain:function(){make('plaintext-only','a|b');},"
	"  held:function(){make('plaintext-only','a|<br>');}"
	"};"
	"addEventListener('keydown',function(v){"
	"  var s;"
	"  if(v.key==='F5'){"
	"    v.preventDefault();s=ed.innerHTML;"
	"    if(s.length>200)s=s.slice(0,50)+'...'+s.slice(-50);"
	"    console.log(ed.childNodes.length+' '+ed.textContent.length+' '+show(s));"
	"  }else if(v.key==='F6'||v.key==='F7'){"
	"    v.preventDefault();document.execCommand(v.key==='F6'?'undo':'redo');"
	"  }else if(cases[v.key]){v.preventDefault();cases[v.key]();}"
	"},true);"
	"</script></body></html>";

/* The cases, in the order they run: the kinds of hosts and lines first, then the long texts. */
static const struct long_case long_cases[] = {
	{ "kinds-of-lines", "rich", "one\n  two \n\nx  y\n\tt\nu\t\n \n", 2U, "end",
	  "15 41 <p>aone</p><p>_ two_</p><p><br></p><p>x&.../p><p>\\tt</p><p>u_</p><p>_</p><p>endb</p>" },
	{ "last-break", "end", "one\n", 4U, "",
	  "5 13 <p>aone</p><p>one</p><p>one</p><p>one</p><p><br></p>" },
	{ "carriage-returns", "rich", "one\r\ntwo\rthree\n", 2U, "end",
	  "7 27 <p>aone</p><p>two</p><p>three</p><p>one</p><p>two</p><p>three</p><p>endb</p>" },
	{ "elements-of-the-line", "deep", "one\n\n", 3U, "end",
	  "1 15 <ul><li class=\"k\">x<i id=\"i\"><b>aone</b></i></li><.../i></li><li class=\"k\"><i><b>endb</b></i></li></ul>" },
	{ "link", "link", "one\n", 3U, "end",
	  "4 14 <p><a href=\"x\">aone</a></p><p>one</p><p>one</p><p>end<a href=\"x\">b</a></p>" },
	{ "preformatted", "pre", "one\n", 3U, "end",
	  "1 14 <pre>aone<br>one<br>one<br>endb</pre>" },
	{ "plain-lines", "plain", "one \n\n\ttwo\n", 2U, "end",
	  "1 27 aone \\n\\n\\ttwo\\none \\n\\n\\ttwo\\nendb" },
	{ "plain-held-open", "held", "one\n", 3U, "",
	  "1 14 aone\\none\\none\\n\\n" },
	{ "long-rich", "rich", "The quick  brown fox jumps over the lazy dog 0123456789 abcdefgh\n", 16000U, "end",
	  "16001 1024005 <p>aThe quick_ brown fox jumps over the lazy ...er the lazy dog 0123456789 abcdefgh</p><p>endb</p>" },
	{ "long-plain", "plain", "The quick  brown fox jumps over the lazy dog 0123456789 abcdefgh\n", 16000U, "end",
	  "1 1040005 aThe quick  brown fox jumps over the lazy dog 0123...x jumps over the lazy dog 0123456789 abcdefgh\\nendb" },
	{ "long-line", "rich", "The quick  brown fox jumps over the lazy dog ", 23000U, "end",
	  "1 1035005 <p>aThe quick_ brown fox jumps over the lazy ...k_ brown fox jumps over the lazy dog endb</p>" }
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
		fprintf(stderr, "usage: browser-editing-paste-long-host-test BUILD_DIR\n");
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

	/* Loads the page. */
	error = load_page(view, argv[1], "long.html", long_page_html);
	if (error != 0) {
		printf("FAIL: load long.html (%d)\n", error);
		return 2;
	}

	/* Runs every case on the one page. */
	for (index = 0; index < sizeof(long_cases) / sizeof(long_cases[0]); index++)
		run_case(view, &long_cases[index]);

	/* The view goes before the summary. */
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	result = "FAIL";
	if (failures == 0)
		result = "PASS";

	/* The summary line. */
	printf("browser-editing-paste-long-host-test: %s (%u of %u failed)\n",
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

/* Mock clipboard callback: a read is answered from inside with the text of the case. */
static int
clipboard_cb(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_item item;

	/* No context is needed. */
	(void)context;

	/* Only reads are part of this test. */
	if (request->operation != BROWSER_CLIPBOARD_READ)
		return ENOTSUP;

	/* The text, as a plain text item. */
	item.type = "text/plain";
	item.data = mock_text;
	item.length = strlen(mock_text);
	(void)browser_view_clipboard_answer(view, request->id, 0, &item, 1U);
	return 0;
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

/* Clears console output before a case. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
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

/* Sets the page up for a case, pastes its text with Ctrl+V, and checks what the page reports after it, its undo and its redo. */
static void
run_case(
	struct browser_view *view,
	const struct long_case *wanted)
{
	char label[96];
	char pasted[OUTPUT_MAX];
	char before[OUTPUT_MAX];
	size_t length;
	size_t used;
	unsigned count;

	/* The text. */
	length = strlen(wanted->repeated);
	used = 0;
	for (count = 0; count < wanted->times; count++) {
		memcpy(mock_text + used, wanted->repeated, length);
		used += length;
	}
	strcpy(mock_text + used, wanted->last);

	/* The host as it is before the paste. */
	(void)send_key(view, wanted->setup, wanted->setup, NULL, 0U);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	strcpy(before, output);

	/* The paste. */
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	strcpy(pasted, output);
	expect_str(wanted->label, pasted, wanted->expected);

	/* One undo gives the host back. */
	(void)send_key(view, "F6", "F6", NULL, 0U);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	snprintf(label, sizeof(label), "%s-undo", wanted->label);
	expect_str(label, output, before);

	/* One redo gives the text back. */
	(void)send_key(view, "F7", "F7", NULL, 0U);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	snprintf(label, sizeof(label), "%s-redo", wanted->label);
	expect_str(label, output, pasted);
}
