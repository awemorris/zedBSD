/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the formatting keys of rich editing hosts (contenteditable):
 * Ctrl+B, Ctrl+I and Ctrl+U put bold, italic and underline on what is
 * selected and take it off again, tell beforeinput and input, and one undo
 * takes one of them back.  The expected states are derived from the DOM shape
 * Chromium makes for the same input.
 *
 *   browser-editing-format-host-test BUILD_DIR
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

/* Console output captured since the last check. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* The view under test and the directory its pages are written to. */
static struct browser_view *view;
static const char *page_dir;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;
static unsigned pages;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int create_view(void *stack_base);
static void load(const char *script);
static void press(const char *key, const char *code, const char *text, uint32_t mods);
static void bold(void);
static void italic(void);
static void underline(void);
static void undo(void);
static void redo(void);
static void compose(const char *preedit);
static void settle(void);
static void ask(const char *key);
static void check(const char *label, const char *expected);
static void check_starts(const char *label, const char *start);
static void check_ends(const char *label, const char *start, const char *part, const char *end);
static void result(const char *label, int passed, const char *expected);
static void test_shapes(void);
static void test_events(void);
static void test_other_keys(void);
static void test_history(void);

/*
 * The page every case loads, followed by the case's own script.  start() turns
 * the marks [ ] and | of the HTML into the selection.  F5 writes the host's
 * content, its selection and the events seen since the last F5; a case's steps
 * run on their keys.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head>"
	"<body style='margin:0;font:16px/20px monospace'>"
	"<div id=h contenteditable></div>"
	"<script>"
	"var log=[],mode='',ranges=false,steps={};"
	"var h=document.getElementById('h');"
	"function name(n){return n?(n.nodeType===3?'\"'+n.data+'\"':n.nodeName):'-';}"
	"function sel(){var s=getSelection();if(!s.anchorNode)return'-';"
	"  var t=name(s.anchorNode)+'@'+s.anchorOffset;"
	"  if(!s.isCollapsed)t+='..'+name(s.focusNode)+'@'+s.focusOffset;return t;}"
	"function note(e){var s=(e.type==='beforeinput'?'bi:':'in:')+e.inputType+(e.data===null?'':'='+e.data);"
	"  if(e.type==='beforeinput'){if(!e.cancelable)s+='!uncancelable';"
	"    if(ranges)s+='['+Array.from(e.getTargetRanges()).map(function(r){return name(r.startContainer)+'@'+r.startOffset+'-'+name(r.endContainer)+'@'+r.endOffset;})+']';"
	"    if(mode==='cancel')e.preventDefault();}"
	"  log.push(s);}"
	"document.addEventListener('beforeinput',note,true);document.addEventListener('input',note,true);"
	"function start(html){h.innerHTML=html;h.focus();"
	"  var w=document.createTreeWalker(h,4),n,a=null,b=null,list=[],i;while(n=w.nextNode())list.push(n);"
	"  list.forEach(function(n){"
	"    if((i=n.data.indexOf('|'))>=0){n.deleteData(i,1);a=b=[n,i];}"
	"    if((i=n.data.indexOf('['))>=0){n.deleteData(i,1);a=[n,i];}"
	"    if((i=n.data.indexOf(']'))>=0){n.deleteData(i,1);b=[n,i];}});"
	"  getSelection().setBaseAndExtent(a[0],a[1],b[0],b[1]);}"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log(h.innerHTML+' '+sel()+(log.length?' '+log.join(' '):''));log=[];}"
	"  else if(steps[e.key]){e.preventDefault();steps[e.key]();}},true);"
	"</script><script>";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The events of one formatting key and of one undo and redo. */
#define BOLD		" bi:formatBold in:formatBold"
#define ITALIC		" bi:formatItalic in:formatItalic"
#define UNDERLINE	" bi:formatUnderline in:formatUnderline"
#define UNDONE		" bi:historyUndo in:historyUndo"
#define REDONE		" bi:historyRedo in:historyRedo"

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
		fprintf(stderr, "usage: browser-editing-format-host-test BUILD_DIR\n");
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

	/* Creates the view every case loads its page in. */
	error = create_view(stack_base);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* Runs the suites, each case in a page of its own so that its history is new. */
	test_shapes();
	test_events();
	test_other_keys();
	test_history();
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-editing-format-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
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

	/* Appends the line, separated by a newline from what is already there. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '\n';
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Creates a focused headless view. */
static int
create_view(
	void *stack_base)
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

	/* The console carries what the checks read. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;

	/* A small window with its fetches done at once. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;

	/* Creates the view and gives it the focus the keys need. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;
	browser_view_focus(view, 1);

	/* Succeeded: the view is ready. */
	return 0;
}

/* Writes the case's page and loads it, so that the case starts with an empty history. */
static void
load(
	const char *script)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	FILE *file;
	int error;

	/* Each case has a file of its own. */
	pages++;
	snprintf(path, sizeof(path), "%s/format-host-%u.html", page_dir, pages);
	file = fopen(path, "wb");
	if (file == NULL) {
		failures++;
		printf("FAIL write %s\n", path);
		return;
	}
	(void)fputs(page_head, file);
	(void)fputs(script, file);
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

	/* Lines the page wrote while it loaded are not a check's. */
	output_used = 0;
	output[0] = '\0';
}

/* Sends a key down and up and settles the view. */
static void
press(
	const char *key,
	const char *code,
	const char *text,
	uint32_t mods)
{
	int error;

	/* The key goes down with its text, and up without. */
	error = browser_view_key(view, key, code, text, 1, 0, mods);
	if (error == 0)
		error = browser_view_key(view, key, code, NULL, 0, 0, mods);
	if (error != 0) {
		failures++;
		printf("FAIL key %s (%d)\n", key, error);
		return;
	}
	settle();
}

/* Presses Ctrl+B. */
static void
bold(void)
{
	press("b", "KeyB", NULL, BROWSER_MOD_CTRL);
}

/* Presses Ctrl+I. */
static void
italic(void)
{
	press("i", "KeyI", NULL, BROWSER_MOD_CTRL);
}

/* Presses Ctrl+U. */
static void
underline(void)
{
	press("u", "KeyU", NULL, BROWSER_MOD_CTRL);
}

/* Presses Ctrl+Z. */
static void
undo(void)
{
	press("z", "KeyZ", NULL, BROWSER_MOD_CTRL);
}

/* Presses Ctrl+Y. */
static void
redo(void)
{
	press("y", "KeyY", NULL, BROWSER_MOD_CTRL);
}

/* Shows an input method's composition. */
static void
compose(
	const char *preedit)
{
	int length;

	/* The composition's caret is after its last byte. */
	length = (int)strlen(preedit);
	(void)browser_view_compose(view, preedit, length, length);
	settle();
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Presses a key that has a name and writes no text, and keeps what the page writes in answer. */
static void
ask(
	const char *key)
{
	output_used = 0;
	output[0] = '\0';
	press(key, key, NULL, 0U);
}

/* Asks the page for its state and compares it with what is expected. */
static void
check(
	const char *label,
	const char *expected)
{
	int differs;

	/* The page answers F5 with one line. */
	ask("F5");
	differs = strcmp(output, expected);
	result(label, differs == 0, expected);
}

/* Asks the page for its state and compares how it starts. */
static void
check_starts(
	const char *label,
	const char *start)
{
	int differs;

	/* The page answers F5 with one line. */
	ask("F5");
	differs = strncmp(output, start, strlen(start));
	result(label, differs == 0, start);
}

/* Asks the page for its state and compares how it starts and ends, and a part it must hold. */
static void
check_ends(
	const char *label,
	const char *start,
	const char *part,
	const char *end)
{
	const char *held;
	size_t length;
	size_t tail;
	int starts;
	int ends;

	/* The page answers F5 with one line. */
	ask("F5");
	starts = strncmp(output, start, strlen(start));
	held = strstr(output, part);
	length = strlen(output);
	tail = strlen(end);
	ends = 1;
	if (length >= tail)
		ends = strcmp(output + length - tail, end);
	result(label, starts == 0 && held != NULL && ends == 0, end);
}

/* Reports one check. */
static void
result(
	const char *label,
	int passed,
	const char *expected)
{
	checks++;
	if (passed) {
		printf("PASS %s\n", label);
		return;
	}
	failures++;
	printf("FAIL %s: got [%s] expected [%s]\n", label, output, expected);
}

/* Tests the DOM and the selection each key leaves. */
static void
test_shapes(void)
{
	/* Bold, italic and underline go on one inside another. */
	load("start('<p>a[bc]d</p>');");
	bold();
	check("bold", "<p>a<b>bc</b>d</p> \"bc\"@0..\"bc\"@2" BOLD);
	italic();
	check("bold-italic", "<p>a<b><i>bc</i></b>d</p> \"bc\"@0..\"bc\"@2" ITALIC);
	underline();
	check("bold-italic-underline", "<p>a<b><i><u>bc</u></i></b>d</p> \"bc\"@0..\"bc\"@2" UNDERLINE);
	underline();
	check("underline-off", "<p>a<b><i>bc</i></b>d</p> \"bc\"@0..\"bc\"@2" UNDERLINE);
	italic();
	check("italic-off", "<p>a<b>bc</b>d</p> \"bc\"@0..\"bc\"@2" ITALIC);

	/* The same key twice takes it off again; the split text stays. */
	load("start('<p>a[bc]d</p>');");
	bold();
	bold();
	check("toggle", "<p>abcd</p> \"bc\"@0..\"bc\"@2" BOLD BOLD);

	/* A selection partly bold is made bold as a whole, in one element. */
	load("start('<p>a[b<b>c</b>d]e</p>');");
	bold();
	check("partly-bold", "<p>a<b>bcd</b>e</p> \"b\"@0..\"d\"@1" BOLD);
	bold();
	check("partly-bold-off", "<p>abcde</p> \"b\"@0..\"d\"@1" BOLD);

	/* A bold element is extended over what follows it. */
	load("start('<p><b>a[b</b>cd]e</p>');");
	bold();
	check("extend", "<p><b>abcd</b>e</p> \"b\"@0..\"cd\"@2" BOLD);

	/* The neighbors without attributes are joined. */
	load("start('<p>a<b>b</b>[c]<b>d</b>e</p>');");
	bold();
	check("merge", "<p>a<b>bcd</b>e</p> \"c\"@0..\"c\"@1" BOLD);

	/* Part of a bold element with a class goes off, the rest staying. */
	load("start('<p><b class=\"k\">ab[cd]ef</b></p>');");
	bold();
	check("class", "<p><b class=\"k\">ab</b><span class=\"k\">cd</span><b class=\"k\">ef</b></p> \"cd\"@0..\"cd\"@2" BOLD);

	/* A selection that leaves a link is wrapped in each part. */
	load("start('<p><a href=\"#\">b[c</a>d]e</p>');");
	bold();
	check("link", "<p><a href=\"#\">b<b>c</b></a><b>d</b>e</p> \"c\"@0..\"d\"@1" BOLD);

	/* A heading is bold by its style: a span takes that off. */
	load("start('<h1>a[bc]d</h1>');");
	bold();
	check("heading", "<h1>a<span style=\"font-weight: normal;\">bc</span>d</h1> \"bc\"@0..\"bc\"@2" BOLD);
	bold();
	check("heading-again", "<h1>abcd</h1> \"bc\"@0..\"bc\"@2" BOLD);

	/* Each list item is wrapped inside. */
	load("start('<ul><li>a[b</li><li>cd</li><li>e]f</li></ul>');");
	bold();
	check("list", "<ul><li>a<b>b</b></li><li><b>cd</b></li><li><b>e</b>f</li></ul> \"b\"@0..\"e\"@1" BOLD);
	bold();
	check("list-off", "<ul><li>ab</li><li>cd</li><li>ef</li></ul> \"b\"@0..\"e\"@1" BOLD);

	/* A part that is not editable is not wrapped. */
	load("start('<p>a[b<span contenteditable=\"false\">X</span>c]d</p>');");
	bold();
	check("island", "<p>a<b>b</b><span contenteditable=\"false\">X</span><b>c</b>d</p> \"b\"@0..\"c\"@1" BOLD);

	/* A line break between selected texts goes inside. */
	load("start('<p>a[b<br>c]d</p>');");
	bold();
	check("line-break", "<p>a<b>b<br>c</b>d</p> \"b\"@0..\"c\"@1" BOLD);

	/* A style that makes bold goes off, the color staying. */
	load("start('<p><span style=\"font-weight:bold;color:red\">b[c]d</span>e</p>');");
	bold();
	check("style", "<p><span style=\"font-weight:bold;color:red\">b</span><span style=\"color: red;\">c</span><span style=\"font-weight:bold;color:red\">d</span>e</p> \"c\"@0..\"c\"@1" BOLD);

	/* An underline goes off a style that also strikes. */
	load("start('<p><span style=\"text-decoration:underline line-through\">b[c]d</span>e</p>');");
	underline();
	check("decoration", "<p><span style=\"text-decoration:underline line-through\">b</span><span style=\"text-decoration: line-through;\">c</span><span style=\"text-decoration:underline line-through\">d</span>e</p> \"c\"@0..\"c\"@1" UNDERLINE);

	/* A selection around an italic element is wrapped inside it. */
	load("start('<p>a[<i>bc</i>]d</p>');");
	bold();
	check("inside-italic", "<p>a<i><b>bc</b></i>d</p> \"bc\"@0..\"bc\"@2" BOLD);

	/* Bold goes off the middle of a nesting. */
	load("start('<p><b><i>a[b]c</i></b></p>');");
	bold();
	check("nested", "<p><b><i>a</i></b><i>b</i><b><i>c</i></b></p> \"b\"@0..\"b\"@1" BOLD);

	/* A backward selection stays backward. */
	load("start('<p>ab|cd</p>');getSelection().setBaseAndExtent(h.firstChild.firstChild,3,h.firstChild.firstChild,1);");
	bold();
	check("backward", "<p>a<b>bc</b>d</p> \"bc\"@2..\"bc\"@0" BOLD);
}

/* Tests what the page hears when nothing can change, and the target ranges. */
static void
test_events(void)
{
	/* A caret alone: the page hears of the key, and nothing changes. */
	load("start('<p>a|b</p>');");
	bold();
	check("caret", "<p>ab</p> \"ab\"@1 bi:formatBold");

	/* The target ranges are the selection. */
	load("ranges=true;start('<p>a[bc]d</p>');");
	bold();
	check("target", "<p>a<b>bc</b>d</p> \"bc\"@0..\"bc\"@2 bi:formatBold[\"abcd\"@1-\"abcd\"@3] in:formatBold");

	/* The target range of a caret is the caret, not the character before. */
	load("ranges=true;start('<p>a|b</p>');");
	bold();
	check("target-caret", "<p>ab</p> \"ab\"@1 bi:formatBold[\"ab\"@1-\"ab\"@1]");

	/* A refused beforeinput changes nothing and leaves nothing to undo. */
	load("mode='cancel';start('<p>a[bc]d</p>');");
	bold();
	undo();
	check("canceled", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3 bi:formatBold");

	/* The underline of a link cannot be taken off. */
	load("start('<p><a href=\"#\">[bc]</a></p>');");
	underline();
	check("link-underline", "<p><a href=\"#\">bc</a></p> \"bc\"@0..\"bc\"@2 bi:formatUnderline");

	/* An image alone has no text to format. */
	load("start('<p>|a<img src=\"data:,\">b</p>');getSelection().setBaseAndExtent(h.firstChild,1,h.firstChild,2);");
	bold();
	check("image", "<p>a<img src=\"data:,\">b</p> P@1..P@2 bi:formatBold");
}

/* Tests the keys and the fields the formatting keys leave alone. */
static void
test_other_keys(void)
{
	/* Ctrl+Shift+B is not this edit. */
	load("start('<p>a[bc]d</p>');");
	press("B", "KeyB", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	check("shift", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3");

	/* Ctrl+Alt+B is not this edit. */
	load("start('<p>a[bc]d</p>');");
	press("b", "KeyB", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_ALT);
	check("alt", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3");

	/* Meta+B is not this edit. */
	load("start('<p>a[bc]d</p>');");
	press("b", "KeyB", NULL, BROWSER_MOD_META);
	check("meta", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3");

	/* A host of plain text is not formatted and hears nothing. */
	load("h.contentEditable='plaintext-only';start('<p>a[bc]d</p>');");
	bold();
	check("plaintext", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3");

	/* A textarea is not formatted and hears nothing. */
	load("start('<p>a[bc]d</p>');var x=document.createElement('textarea');x.value='abc';document.body.appendChild(x);x.focus();steps.F2=function(){console.log(h.innerHTML+' '+x.value+(log.length?' '+log.join(' '):''));};");
	bold();
	ask("F2");
	result("textarea", strcmp(output, "<p>abcd</p> abc") == 0, "<p>abcd</p> abc");

	/* Another layout's letter at the place of B is Ctrl+B. */
	load("start('<p>a[bc]d</p>');");
	press("\xd0\xb8", "KeyB", NULL, BROWSER_MOD_CTRL);
	check("layout", "<p>a<b>bc</b>d</p> \"bc\"@0..\"bc\"@2" BOLD);

	/* A composition ends before the key is carried out. */
	load("document.addEventListener('compositionend',function(){log.push('end');},true);start('<p>a|b</p>');");
	compose("\xe3\x81\x8b");
	bold();
	check_ends("composing", "<p>a\xe3\x81\x8b" "b</p> ", " end ", " bi:formatBold");
}

/* Tests undo and redo of the formatting. */
static void
test_history(void)
{
	/* Each formatting is one step, and undo and redo take them in order. */
	load("start('<p>a[bc]d</p>');");
	bold();
	bold();
	check("history-toggle", "<p>abcd</p> \"bc\"@0..\"bc\"@2" BOLD BOLD);
	undo();
	check("history-undo", "<p>a<b>bc</b>d</p> \"bc\"@0..\"bc\"@2" UNDONE);
	undo();
	check("history-undo-2", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3" UNDONE);
	redo();
	redo();
	check("history-redo", "<p>abcd</p> \"bc\"@0..\"bc\"@2" REDONE REDONE);

	/* Undo takes the class split back. */
	load("start('<p><b class=\"k\">ab[cd]ef</b></p>');");
	bold();
	check("undo-class-bold", "<p><b class=\"k\">ab</b><span class=\"k\">cd</span><b class=\"k\">ef</b></p> \"cd\"@0..\"cd\"@2" BOLD);
	undo();
	check("undo-class", "<p><b class=\"k\">abcdef</b></p> \"abcdef\"@2..\"abcdef\"@4" UNDONE);

	/* Undo takes the wrapped list items back. */
	load("start('<ul><li>a[b</li><li>cd</li><li>e]f</li></ul>');");
	bold();
	check("undo-list-bold", "<ul><li>a<b>b</b></li><li><b>cd</b></li><li><b>e</b>f</li></ul> \"b\"@0..\"e\"@1" BOLD);
	undo();
	check("undo-list", "<ul><li>ab</li><li>cd</li><li>ef</li></ul> \"ab\"@1..\"ef\"@1" UNDONE);

	/* Undo takes the span of a heading back. */
	load("start('<h1>a[bc]d</h1>');");
	bold();
	check("undo-heading-bold", "<h1>a<span style=\"font-weight: normal;\">bc</span>d</h1> \"bc\"@0..\"bc\"@2" BOLD);
	undo();
	check("undo-heading", "<h1>abcd</h1> \"abcd\"@1..\"abcd\"@3" UNDONE);

	/* Typing after the formatting is a step of its own. */
	load("start('<p>a[bc]d</p>');");
	bold();
	press("End", "End", NULL, 0U);
	press("x", "KeyX", "x", 0U);
	undo();
	check_starts("typing-after-end", "<p>a<b>bc</b>d</p> ");

	/* A key typed over the selection does not join the formatting. */
	load("start('<p>a[bc]d</p>');");
	bold();
	press("x", "KeyX", "x", 0U);
	undo();
	check_starts("typing-after", "<p>a<b>bc</b>d</p> \"bc\"@0..\"bc\"@2 ");
}
