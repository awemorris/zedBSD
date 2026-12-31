/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for undo and redo in editing hosts (contenteditable): the grouping
 * of edits into one step, the history events, the restoring of the content and
 * the selection, the order with the edits of text controls, what a script's
 * change leaves to undo, compositions and execCommand.  The expected states are
 * those of Chromium for the same input.
 *
 *   browser-editing-undo-host-test BUILD_DIR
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

/* The characters typed for the step that a long run of typing makes. */
#define LONG_RUN	5000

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

/* The state a check saved, which a later redo is to give again. */
static char saved[OUTPUT_MAX];

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *source, const struct browser_clipboard_request *request);
static int create_view(void *stack_base);
static void load(const char *script);
static void press(const char *key, const char *code, const char *text, uint32_t mods);
static void type(const char *text);
static void named(const char *name, uint32_t mods);
static void undo(void);
static void redo(void);
static void compose(const char *preedit);
static void commit(const char *text);
static void settle(void);
static void check(const char *label, const char *expected);
static void save(void);
static void check_saved(const char *label, const char *events);
static void test_grouping(void);
static void test_blocks(void);
static void test_clipboard(void);
static void test_fields(void);
static void test_script_changes(void);
static void test_put_back(void);
static void test_composition(void);
static void test_commands(void);
static void test_long_run(void);

/*
 * The page every case loads, followed by the case's own script.  F5 writes the
 * host's content, its selection and the history events seen since the last F5;
 * F2 and F3 run the case's steps.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head>"
	"<body style='margin:0;font:16px/20px monospace'>"
	"<input id=a><div id=h contenteditable></div>"
	"<script>"
	"var log=[],mode='',steps={},withfield=false;"
	"var h=document.getElementById('h'),a=document.getElementById('a');"
	"function name(n){"
	"  if(!n)return'-';"
	"  if(n.nodeType===3)return'\"'+n.data+'\"';"
	"  return n.nodeName+(n.id?'#'+n.id:'');"
	"}"
	"function sel(){"
	"  var s=getSelection();"
	"  if(!s.anchorNode)return'-';"
	"  var t=name(s.anchorNode)+'@'+s.anchorOffset;"
	"  if(!s.isCollapsed)t+='..'+name(s.focusNode)+'@'+s.focusOffset;"
	"  return t;"
	"}"
	"function note(e){"
	"  if(!e.inputType||e.inputType.indexOf('history')!==0)return;"
	"  var s=(e.type==='beforeinput'?'bi:':'in:')+e.inputType.slice(7)+'@'+e.target.id+(e.data===null?'':'!data');"
	"  if(e.type==='beforeinput'&&!e.cancelable)s+='!uncancelable';"
	"  if(e.type==='beforeinput'&&mode==='cancel')e.preventDefault();"
	"  log.push(s);"
	"}"
	"document.addEventListener('beforeinput',note,true);"
	"document.addEventListener('input',note,true);"
	"function caret(n,o){getSelection().collapse(n,o);}"
	"function start(html,offset){"
	"  h.innerHTML=html;h.focus();"
	"  var n=h;while(n.lastChild)n=n.lastChild;"
	"  caret(n,offset===undefined?n.length:offset);"
	"}"
	"function rep(){"
	"  var s=h.innerHTML+' '+sel();"
	"  if(withfield)s='a='+a.value+' '+s+' @'+(document.activeElement.id||'body');"
	"  return s;"
	"}"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log(rep()+(log.length?' '+log.join(' '):''));log=[];}"
	"  else if(steps[e.key]){e.preventDefault();steps[e.key]();}"
	"},true);"
	"</script><script>";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The events one undo and one redo of the host write. */
#define UNDONE		" bi:Undo@h in:Undo@h"
#define REDONE		" bi:Redo@h in:Redo@h"

/* Takes an element out of the document and puts it back where it was. */
#define PUT_BACK	"function back(e){var p=e.parentNode,n=e.nextSibling;e.remove();p.insertBefore(e,n);}"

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
		fprintf(stderr, "usage: browser-editing-undo-host-test BUILD_DIR\n");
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
	test_grouping();
	test_blocks();
	test_clipboard();
	test_fields();
	test_script_changes();
	test_put_back();
	test_composition();
	test_commands();
	test_long_run();
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-editing-undo-host-test: %s (%u of %u failed)\n",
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

/* Answers a write as done and a read with the text "XY". */
static int
clipboard_cb(
	void *context,
	struct browser_view *source,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_item item;

	(void)context;

	/* A write is taken as done. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		(void)browser_view_clipboard_answer(source, request->id, 0, NULL, 0);
		return 0;
	}

	/* Only a read is answered beside a write. */
	if (request->operation != BROWSER_CLIPBOARD_READ)
		return ENOTSUP;
	item.type = "text/plain";
	item.data = "XY";
	item.length = 2;
	(void)browser_view_clipboard_answer(source, request->id, 0, &item, 1);

	/* Succeeded: the read was answered. */
	return 0;
}

/* Creates a focused headless view with a clipboard. */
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

	/* The console carries what the checks read, and the clipboard the paste and cut. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;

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
	snprintf(path, sizeof(path), "%s/undo-host-%u.html", page_dir, pages);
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

/* Types lower-case letters and spaces one key at a time. */
static void
type(
	const char *text)
{
	char key[2];
	char code[8];
	size_t index;

	/* Each character is the key, its code and its text. */
	for (index = 0; text[index] != '\0'; index++) {
		key[0] = text[index];
		key[1] = '\0';
		if (text[index] == ' ')
			snprintf(code, sizeof(code), "Space");
		else if (text[index] >= '0' && text[index] <= '9')
			snprintf(code, sizeof(code), "Digit%c", text[index]);
		else
			snprintf(code, sizeof(code), "Key%c", text[index] - 'a' + 'A');
		press(key, code, key, 0U);
	}
}

/* Presses a key that has a name and writes no text. */
static void
named(
	const char *name,
	uint32_t mods)
{
	/* The name is also the key's code. */
	press(name, name, NULL, mods);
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

/* Shows an input method's composition, or cancels it when it is empty. */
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

/* Commits an input method's text. */
static void
commit(
	const char *text)
{
	(void)browser_view_commit_text(view, text, 0U, 0U);
	settle();
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Asks the page for its state and compares it with what is expected. */
static void
check(
	const char *label,
	const char *expected)
{
	int differs;

	/* The page answers F5 with one line. */
	output_used = 0;
	output[0] = '\0';
	named("F5", 0U);

	/* Reports the case. */
	checks++;
	differs = strcmp(output, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		return;
	}
	failures++;
	printf("FAIL %s: got [%s] expected [%s]\n", label, output, expected);
}

/* Asks the page for its state and keeps it, without the events. */
static void
save(void)
{
	char *events;

	/* The page answers F5 with one line. */
	output_used = 0;
	output[0] = '\0';
	named("F5", 0U);
	memcpy(saved, output, sizeof(saved));

	/* The events are not a state. */
	events = strstr(saved, " bi:");
	if (events == NULL)
		events = strstr(saved, " in:");
	if (events != NULL)
		*events = '\0';
}

/* Compares the page's state with the saved one followed by the events given. */
static void
check_saved(
	const char *label,
	const char *events)
{
	static char expected[OUTPUT_MAX * 2];

	/* The saved state, then the events of the step that led back to it. */
	snprintf(expected, sizeof(expected), "%s%s", saved, events);
	check(label, expected);
}

/* Tests which typed and deleted characters one undo takes back together. */
static void
test_grouping(void)
{
	/* Characters typed one after another are one step, spaces among them. */
	load("start('<p>x</p>');");
	type("a bc");
	check("typing", "<p>xa bc</p> \"xa bc\"@5");
	undo();
	check("typing-undo", "<p>x</p> \"x\"@1" UNDONE);
	redo();
	check("typing-redo", "<p>xa bc</p> \"xa bc\"@5" REDONE);
	undo();
	undo();
	check("typing-undo-empty", "<p>x</p> \"x\"@1" UNDONE);

	/* A Backspace after typing starts a step that the next Backspace and characters join. */
	load("start('<p>x</p>');");
	type("abc");
	named("Backspace", 0U);
	named("Backspace", 0U);
	type("y");
	check("backspace", "<p>xay</p> \"xay\"@3");
	undo();
	check("backspace-undo", "<p>xabc</p> \"xabc\"@4" UNDONE);
	undo();
	check("backspace-undo-typing", "<p>x</p> \"x\"@1" UNDONE);

	/* A deleted word is a step of its own. */
	load("start('<p>x</p>');");
	type("ab cd");
	named("Backspace", BROWSER_MOD_CTRL);
	undo();
	check("word-undo", "<p>xab cd</p> \"xab cd\"@6" UNDONE);
	undo();
	check("word-undo-typing", "<p>x</p> \"x\"@1" UNDONE);

	/* A selection replaced is a step of its own, and undo selects it again with its direction. */
	load("start('<p>abcd</p>');steps.F2=function(){getSelection().setBaseAndExtent(h.firstChild.firstChild,3,h.firstChild.firstChild,1);};");
	type("q");
	named("F2", 0U);
	type("z");
	check("replace", "<p>azdq</p> \"azdq\"@2");
	undo();
	check("replace-undo", "<p>abcdq</p> \"abcdq\"@3..\"abcdq\"@1" UNDONE);
	undo();
	check("replace-undo-typing", "<p>abcd</p> \"abcd\"@4" UNDONE);

	/* An arrow that moves closes the step; typing after it is another one. */
	load("start('<p>x</p>');");
	type("ab");
	named("ArrowLeft", 0U);
	type("c");
	undo();
	check("arrow-undo", "<p>xab</p> \"xab\"@2" UNDONE);

	/* A script that puts the caret where it already is closes the step too. */
	load("start('<p>x</p>');steps.F2=function(){var s=getSelection();s.collapse(s.anchorNode,s.anchorOffset);};");
	type("ab");
	named("F2", 0U);
	type("c");
	undo();
	check("same-caret-undo", "<p>xab</p> \"xab\"@3" UNDONE);
}

/* Tests the splits and joins of blocks, taken back and made again. */
static void
test_blocks(void)
{
	/* A line break keeps the step open. */
	load("start('<p>x</p>');");
	type("a");
	named("Enter", BROWSER_MOD_SHIFT);
	type("b");
	undo();
	check("line-break-undo", "<p>x</p> \"x\"@1" UNDONE);

	/* A paragraph break joins the typing before it and closes the step. */
	load("start('<p>x</p>');");
	type("a");
	named("Enter", 0U);
	save();
	type("b");
	undo();
	check_saved("enter-undo-after", UNDONE);
	undo();
	check("enter-undo", "<p>x</p> \"x\"@1" UNDONE);

	/* Enter in the middle of a paragraph. */
	load("start('<p>abcd</p>',2);");
	named("Enter", 0U);
	save();
	undo();
	check("split-undo", "<p>abcd</p> \"abcd\"@2" UNDONE);
	redo();
	check_saved("split-redo", REDONE);
	undo();
	check("split-undo-again", "<p>abcd</p> \"abcd\"@2" UNDONE);

	/* Enter in a paragraph of a list item. */
	load("start('<ul><li><p>ab</p></li></ul>',1);");
	named("Enter", 0U);
	save();
	undo();
	check("list-undo", "<ul><li><p>ab</p></li></ul> \"ab\"@1" UNDONE);
	redo();
	check_saved("list-redo", REDONE);

	/* Backspace at the start of a paragraph. */
	load("start('<p>ab</p><p>cd</p>',0);");
	named("Backspace", 0U);
	save();
	undo();
	check("join-back-undo", "<p>ab</p><p>cd</p> \"cd\"@0" UNDONE);
	redo();
	check_saved("join-back-redo", REDONE);

	/* Delete at the end of a paragraph. */
	load("start('<p>ab</p><p>cd</p>');caret(h.firstChild.firstChild,2);");
	named("Delete", 0U);
	save();
	undo();
	check("join-forward-undo", "<p>ab</p><p>cd</p> \"ab\"@2" UNDONE);
	redo();
	check_saved("join-forward-redo", REDONE);
}

/* Tests the paste, the cut and the insertion of HTML, each a step of its own. */
static void
test_clipboard(void)
{
	/* A paste is a step apart from the typing before and after it. */
	load("start('<p>x</p>');");
	type("a");
	press("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	type("b");
	check("paste", "<p>xaXYb</p> \"xaXYb\"@5");
	undo();
	check("paste-undo", "<p>xaXY</p> \"xaXY\"@4" UNDONE);
	undo();
	check("paste-undo-2", "<p>xa</p> \"xa\"@2" UNDONE);
	undo();
	check("paste-undo-3", "<p>x</p> \"x\"@1" UNDONE);

	/* A cut is a step of its own, and undo selects what was cut. */
	load("start('<p>abcd</p>');getSelection().setBaseAndExtent(h.firstChild.firstChild,1,h.firstChild.firstChild,3);");
	press("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	type("d");
	undo();
	check("cut-undo", "<p>ad</p> \"ad\"@1" UNDONE);
	undo();
	check("cut-undo-2", "<p>abcd</p> \"abcd\"@1..\"abcd\"@3" UNDONE);

	/* insertHTML is a step of its own. */
	load("start('<p>x</p>');steps.F2=function(){document.execCommand('insertHTML',false,'<b>B</b>');};");
	type("a");
	named("F2", 0U);
	save();
	undo();
	check("html-undo", "<p>xa</p> \"xa\"@2" UNDONE);
	redo();
	check_saved("html-redo", REDONE);
	undo();
	undo();
	check("html-undo-2", "<p>x</p> \"x\"@1" UNDONE UNDONE);
}

/* Tests the order of the edits of a text control and a host, the focus following. */
static void
test_fields(void)
{
	load("withfield=true;var e;steps.F2=function(){a.focus();};"
	    "steps.F3=function(){h.focus();caret(h.firstChild.firstChild,h.firstChild.firstChild.length);};h.innerHTML='<p>x</p>';a.focus();");
	type("ab");
	named("F3", 0U);
	type("c");
	named("F2", 0U);
	type("d");
	check("mixed", "a=abd <p>xc</p> \"xc\"@2 @a");
	undo();
	check("mixed-undo-field", "a=ab <p>xc</p> \"xc\"@2 @a bi:Undo@a in:Undo@a");
	undo();
	check("mixed-undo-host", "a=ab <p>x</p> \"x\"@1 @h" UNDONE);
	undo();
	check("mixed-undo-first", "a= <p>x</p> \"x\"@1 @a bi:Undo@a in:Undo@a");
	redo();
	redo();
	check("mixed-redo", "a=ab <p>xc</p> \"xc\"@2 @h bi:Redo@a in:Redo@a" REDONE);
}

/* Tests what an undo does after the page changed the host. */
static void
test_script_changes(void)
{
	/* A text changed by a script is restored by place alone. */
	load("start('<p>x</p>');steps.F2=function(){var t=h.firstChild.firstChild;t.data='Q'+t.data;};");
	type("abc");
	named("F2", 0U);
	undo();
	check("changed-undo", "<p>Qc</p> \"Qc\"@1" UNDONE);

	/* A host taken out of the document has no history (the selection goes to its place in the body). */
	load("start('<p>x</p>');steps.F2=function(){h.remove();};steps.F3=function(){log.push('can:'+document.queryCommandEnabled('undo'));};");
	type("abc");
	named("F2", 0U);
	undo();
	named("F3", 0U);
	check("removed", "<p>xabc</p> BODY@1 can:false");

	/* A host no longer edited keeps its content, and the page hears of it. */
	load("start('<p>x</p>');steps.F2=function(){h.contentEditable='false';};");
	type("abc");
	named("F2", 0U);
	undo();
	check("not-edited", "<p>xabc</p> \"xabc\"@4" UNDONE);

	/* A refused undo changes nothing and keeps the step. */
	load("start('<p>x</p>');steps.F2=function(){mode='cancel';};steps.F3=function(){mode='';};");
	type("abc");
	named("F2", 0U);
	undo();
	check("canceled", "<p>xabc</p> \"xabc\"@4 bi:Undo@h");
	named("F3", 0U);
	undo();
	check("canceled-then", "<p>x</p> \"x\"@1" UNDONE);

	/* A custom element that edits when it is taken out adds no step. */
	load("customElements.define('x-e',class extends HTMLElement{disconnectedCallback(){"
	    "h.appendChild(document.createElement('i'));document.execCommand('insertText',false,'z');h.lastChild.remove();}});"
	    "start('<p>x</p>');steps.F2=function(){document.execCommand('insertHTML',false,'<x-e></x-e>');};"
	    "steps.F3=function(){log.push('tags:'+h.getElementsByTagName('x-e').length+' can:'+document.queryCommandEnabled('undo'));};");
	named("F2", 0U);
	undo();
	output_used = 0;
	output[0] = '\0';
	named("F3", 0U);
	named("F5", 0U);
	checks++;
	if (strstr(output, "tags:0 can:false") == NULL) {
		failures++;
		printf("FAIL custom-element: got [%s]\n", output);
	} else {
		printf("PASS custom-element\n");
	}
}

/* Tests that an element taken out of the document and put back has nothing to undo, while what is edited in it afterwards has. */
static void
test_put_back(void)
{
	/* A host put back, itself and with what is around it: no undo, no redo and no event. */
	load(PUT_BACK "start('<p>x</p>');steps.F2=function(){back(h);h.focus();caret(h.firstChild.firstChild,1);};");
	type("abc");
	named("F2", 0U);
	undo();
	check("put-back", "<p>xabc</p> \"xabc\"@1");
	load(PUT_BACK "start('<p>x</p>');steps.F2=function(){back(document.body);h.focus();caret(h.firstChild.firstChild,1);};");
	type("abc");
	undo();
	named("F2", 0U);
	redo();
	check("put-back-redo", "<p>x</p> \"x\"@1" UNDONE);

	/* The edit after it was put back is a step of its own, and the last. */
	load(PUT_BACK "start('<p>x</p>');steps.F2=function(){back(h);h.focus();caret(h.firstChild.firstChild,3);};");
	type("ab");
	named("F2", 0U);
	type("c");
	undo();
	check("put-back-type", "<p>xab</p> \"xab\"@3" UNDONE);
	undo();
	check("put-back-type-2", "<p>xab</p> \"xab\"@3");

	/* A text field: the edits of the host around its own stay. */
	load(PUT_BACK "withfield=true;start('<p>x</p>');steps.F2=function(){a.focus();};steps.F3=function(){back(a);a.focus();};");
	type("ab");
	named("F2", 0U);
	type("cd");
	named("F3", 0U);
	undo();
	check("put-back-field", "a=cd <p>x</p> \"x\"@1 @h" UNDONE);
	undo();
	redo();
	redo();
	check("put-back-field-redo", "a=cd <p>xab</p> \"xab\"@3 @h" REDONE);

	/* A listener of beforeinput that takes the host out and puts it back leaves nothing to take back. */
	load(PUT_BACK "start('<p>x</p>');h.addEventListener('beforeinput',function(e){if(e.inputType==='historyUndo')back(h);});");
	type("ab");
	undo();
	output_used = 0;
	named("F5", 0U);
	checks++;
	if (strstr(output, "<p>xab</p>") == NULL) {
		failures++;
		printf("FAIL put-back-listener: got [%s]\n", output);
	} else {
		printf("PASS put-back-listener\n");
	}

	/* A host composed in: its composition ends with no event, and what was composed stays. */
	load(PUT_BACK "document.addEventListener('compositionend',function(){log.push('end');});start('<p>x</p>');"
	    "steps.F2=function(){back(h);h.focus();caret(h.firstChild.firstChild,3);};");
	compose("ka");
	named("F2", 0U);
	undo();
	check("put-back-composing", "<p>xka</p> \"xka\"@3");
	type("b");
	check("put-back-composing-type", "<p>xkab</p> \"xkab\"@4");
	undo();
	check("put-back-composing-undo", "<p>xka</p> \"xka\"@3" UNDONE);
}

/* Tests compositions of an input method. */
static void
test_composition(void)
{
	/* A committed composition joins the typing before it and closes the step. */
	load("start('<p>x</p>');");
	type("a");
	compose("k");
	compose("ka");
	compose("kan");
	commit("X");
	type("b");
	check("commit", "<p>xaXb</p> \"xaXb\"@4");
	undo();
	check("commit-undo", "<p>xaX</p> \"xaX\"@3" UNDONE);
	undo();
	check("commit-undo-2", "<p>x</p> \"x\"@1" UNDONE);
	redo();
	check("commit-redo", "<p>xaX</p> \"xaX\"@3" REDONE);

	/* A composition canceled after typing leaves the typing to undo. */
	load("start('<p>x</p>');");
	type("a");
	compose("k");
	compose("");
	check("cancel", "<p>xa</p> \"xa\"@2");
	undo();
	check("cancel-undo", "<p>x</p> \"x\"@1" UNDONE);

	/* A composition canceled alone leaves no step. */
	load("start('<p>x</p>');steps.F2=function(){log.push('can:'+document.queryCommandEnabled('undo'));};");
	compose("k");
	compose("");
	named("F2", 0U);
	check("cancel-alone", "<p>x</p> \"x\"@1 can:false");
}

/* Tests execCommand's undo and redo, which tell no beforeinput. */
static void
test_commands(void)
{
	load("start('<p>x</p>');steps.F2=function(){log.push('r:'+document.execCommand('undo')+' '+document.queryCommandEnabled('redo'));};"
	    "steps.F3=function(){log.push('r:'+document.execCommand('redo'));};");
	type("ab");
	named("F2", 0U);
	check("command-undo", "<p>x</p> \"x\"@1 in:Undo@h r:true true");
	named("F3", 0U);
	check("command-redo", "<p>xab</p> \"xab\"@3 in:Redo@h r:true");
}

/* Tests that a long run of typing is one step. */
static void
test_long_run(void)
{
	static char text[LONG_RUN + 1];

	memset(text, 'a', LONG_RUN);
	text[LONG_RUN] = '\0';
	load("start('<p>x</p>');steps.F2=function(){log.push('n:'+h.textContent.length);};");
	type(text);
	named("F2", 0U);
	output_used = 0;
	undo();
	check("long-undo", "<p>x</p> \"x\"@1 n:5001" UNDONE);
}
