/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for a paste of plain text into a contenteditable editing host
 * (Ctrl+V), with a mock clipboard that answers each read with the text of
 * the case and counts the reads.  It checks the DOM left, the events told,
 * that a canceled event or a host taken out of the document stops the paste,
 * and that a page with nothing to take the text reads no clipboard.
 *
 *   browser-editing-paste-host-test BUILD_DIR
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

/* One case: the key that sets the page up, the text the clipboard holds, and what the page then reports. */
struct paste_case {
	const char *label;
	const char *key;
	const char *text;
	unsigned reads;
	const char *expected;
};

/* The text the mock clipboard answers a read with, for the case running. */
static const char *mock_text;

/* The reads asked since the capture was cleared. */
static unsigned mock_reads;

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
static void expect_uint(const char *label, unsigned got, unsigned expected);
static void run_case(struct browser_view *view, const struct paste_case *wanted);

/*
 * The page: each case key makes a new editing host and places the selection
 * at the markers ('|' a caret, '[' and ']' a selection).  F5 reports the
 * host's content (a line feed shown as \n) and the events it told.
 */
static const char paste_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>body{margin:0;font:16px/20px monospace}</style></head><body>"
	"<div id=box></div><p id=plain>plain text</p>"
	"<script>"
	"var box=document.getElementById('box'),plain=document.getElementById('plain');"
	"var ed=null,evs=[],mode='';"
	"function quote(s){return JSON.stringify(s);}"
	"function logEv(e){"
	"  if(e.type==='beforeinput'||e.type==='input')"
	"    evs.push(e.type+'('+e.inputType+','+quote(e.data)+','+(e.cancelable?1:0)+','+e.getTargetRanges().length+')');"
	"  else if(e.type==='textInput')evs.push('textInput('+quote(e.data)+')');"
	"  else evs.push(e.type);"
	"  if(mode==='cancel-paste'&&e.type==='paste')e.preventDefault();"
	"  if(mode==='cancel-bi'&&e.type==='beforeinput')e.preventDefault();"
	"  if(mode==='cancel-ti'&&e.type==='textInput')e.preventDefault();"
	"  if(mode==='detach-bi'&&e.type==='beforeinput')ed.remove();"
	"}"
	"function select(start,end){"
	"  var s=getSelection(),r=document.createRange();"
	"  r.setStart(start[0],start[1]);r.setEnd(end[0],end[1]);s.removeAllRanges();s.addRange(r);"
	"}"
	"function make(kind,html,heard,wanted){"
	"  evs=[];mode=wanted||'';"
	"  box.innerHTML='<div contenteditable='+kind+'></div>';ed=box.firstChild;ed.innerHTML=html;"
	"  var names=heard?['paste','beforeinput','textInput','input']:['beforeinput','textInput','input'];"
	"  names.forEach(function(t){ed.addEventListener(t,logEv);});"
	"  var walk=document.createTreeWalker(ed,4),n,start=null,end=null;"
	"  while((n=walk.nextNode())){"
	"    var out='',i,c;"
	"    for(i=0;i<n.data.length;i++){"
	"      c=n.data[i];"
	"      if(c==='|'){start=[n,out.length];end=[n,out.length];}"
	"      else if(c==='[')start=[n,out.length];"
	"      else if(c===']')end=[n,out.length];"
	"      else out+=c;"
	"    }"
	"    n.data=out;"
	"  }"
	"  ed.focus();select(start,end);"
	"}"
	"var cases={"
	"  one:function(){make('true','<p>a|b</p>',false);},"
	"  oneHeard:function(){make('true','<p>a|b</p>',true);},"
	"  across:function(){make('true','<p>a[b</p><p>c]d</p>',false);},"
	"  breaks:function(){make('true','<div>a|b</div>',false);},"
	"  last:function(){make('true','<p>a|b</p>',false);},"
	"  list:function(){make('true','<ul><li>ab|</li></ul>',false);},"
	"  heading:function(){make('true','<h1>ab|</h1>',false);},"
	"  plain:function(){make('plaintext-only','a[bc]d',true);},"
	"  markup:function(){make('true','x|y',false);},"
	"  empty:function(){make('true','x[y]z',true);},"
	"  cancelPaste:function(){make('true','<p>a|b</p>',true,'cancel-paste');},"
	"  cancelBefore:function(){make('true','<p>a|b</p>',true,'cancel-bi');},"
	"  cancelText:function(){make('true','<p>a|b</p>',true,'cancel-ti');},"
	"  detach:function(){make('true','<p>a|b</p>',true,'detach-bi');},"
	"  outside:function(){evs=[];mode='';box.innerHTML='';document.activeElement.blur();ed=plain;select([plain.firstChild,2],[plain.firstChild,2]);}"
	"};"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log(ed.innerHTML.split('\\n').join('\\\\n')+' | '+evs.join(' '));}"
	"  else if(cases[e.key]){e.preventDefault();cases[e.key]();}"
	"},true);"
	"</script></body></html>";

/* The events after paste of a paste nobody refuses, into a host of rich text. */
#define EVENTS_RICH	"beforeinput(insertFromPaste,null,1,1) textInput(\"\") input(insertFromPaste,null,0,0)"

/* The cases, in the order they run. */
static const struct paste_case paste_cases[] = {
	{ "one-no-paste-listener", "one", "one", 1U,
	  "<p>aoneb</p> | " EVENTS_RICH },
	{ "one-events", "oneHeard", "one", 1U,
	  "<p>aoneb</p> | paste " EVENTS_RICH },
	{ "across-paragraphs", "across", "one\ntwo", 1U,
	  "<p>aone</p><p>twod</p> | " EVENTS_RICH },
	{ "line-breaks", "breaks", "one\r\ntwo\n\nfour", 1U,
	  "<div>aone</div><div>two</div><div><br></div><div>fourb</div> | " EVENTS_RICH },
	{ "trailing-break", "last", "one\ntwo\n", 1U,
	  "<p>aone</p><p>two</p><p>b</p> | " EVENTS_RICH },
	{ "list", "list", "one\n\ntwo", 1U,
	  "<ul><li>abone</li><li><br></li><li>two</li></ul> | " EVENTS_RICH },
	{ "heading", "heading", "one\ntwo", 1U,
	  "<h1>abone</h1><h1>two</h1> | " EVENTS_RICH },
	{ "plaintext-only", "plain", "one\ntwo", 1U,
	  "aone\\ntwod | paste beforeinput(insertFromPaste,\"one\\ntwo\",1,0) textInput(\"one\\ntwo\") input(insertFromPaste,\"one\\ntwo\",0,0)" },
	{ "markup-as-text", "markup", "<b>q</b>", 1U,
	  "x&lt;b&gt;q&lt;/b&gt;y | " EVENTS_RICH },
	{ "empty-text", "empty", "", 1U,
	  "xyz | paste beforeinput(insertFromPaste,null,1,1) textInput(\"\")" },
	{ "cancel-paste", "cancelPaste", "one", 1U,
	  "<p>ab</p> | paste" },
	{ "cancel-beforeinput", "cancelBefore", "one", 1U,
	  "<p>ab</p> | paste beforeinput(insertFromPaste,null,1,1)" },
	{ "cancel-textinput", "cancelText", "one", 1U,
	  "<p>ab</p> | paste beforeinput(insertFromPaste,null,1,1) textInput(\"\")" },
	{ "host-removed", "detach", "one", 1U,
	  "<p>ab</p> | paste beforeinput(insertFromPaste,null,1,1)" },
	{ "not-editable", "outside", "one", 0U,
	  "plain text | " }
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
		fprintf(stderr, "usage: browser-editing-paste-host-test BUILD_DIR\n");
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
	error = load_page(view, argv[1], "paste.html", paste_page_html);
	if (error != 0) {
		printf("FAIL: load paste.html (%d)\n", error);
		return 2;
	}

	/* Runs every case on the one page. */
	for (index = 0; index < sizeof(paste_cases) / sizeof(paste_cases[0]); index++)
		run_case(view, &paste_cases[index]);

	/* The view goes before the summary. */
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	result = "FAIL";
	if (failures == 0)
		result = "PASS";

	/* The summary line. */
	printf("browser-editing-paste-host-test: %s (%u of %u failed)\n",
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

/* Mock clipboard callback: a read is counted and answered from inside with the case's text. */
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

	/* One more read. */
	mock_reads++;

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

/* Clears console output and the read counter before a case. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
	mock_reads = 0;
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

/* Checks unsigned equality and logs PASS/FAIL. */
static void
expect_uint(
	const char *label,
	unsigned got,
	unsigned expected)
{
	checks++;
	if (got == expected) {
		printf("PASS %s\n", label);
		return;
	}

	/* The difference is reported. */
	failures++;
	printf("FAIL %s: got %u expected %u\n", label, got, expected);
}

/* Sets the page up for a case, pastes with Ctrl+V, and checks what was read and what the page reports. */
static void
run_case(
	struct browser_view *view,
	const struct paste_case *wanted)
{
	char label[96];

	/* The page's content and selection for the case. */
	mock_text = wanted->text;
	reset_capture();
	(void)send_key(view, wanted->key, wanted->key, NULL, 0U);

	/* The paste, and the report of what it left. */
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	snprintf(label, sizeof(label), "%s-reads", wanted->label);
	expect_uint(label, mock_reads, wanted->reads);
	expect_str(wanted->label, output, wanted->expected);
}
