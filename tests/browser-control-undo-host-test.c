/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for undo and redo in text controls (input and textarea): the keys,
 * the grouping of edits into one step, the history events, what a script's
 * change of the value leaves to undo, and the limit of the history.  The
 * expected states are those of Chromium for the same input.
 *
 *   browser-control-undo-host-test BUILD_DIR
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
#define PAGE_MAX	8192
#define PATH_MAX_LEN	512

/* The number of separate steps that is one more than the history holds. */
#define COMMITS		1001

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
static void test_grouping(void);
static void test_selection_and_textarea(void);
static void test_clipboard_and_composition(void);
static void test_closing(void);
static void test_script_changes(void);
static void test_field_states(void);
static void test_focus_and_keys(void);
static void test_nothing_removed(void);
static void test_limits(void);

/*
 * The page every case loads, followed by the case's own script.  F5 writes the
 * state of the field named by cur and the history events seen since the last
 * F5; the other function keys run the case's steps.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head>"
	"<body style='margin:0;font:16px/20px monospace'>"
	"<input id=a><input id=b><textarea id=t></textarea><input id=n type=number>"
	"<input id=p type=password><input id=m maxlength=3>"
	"<form id=f><input id=fi value=def></form><button id=btn>b</button>"
	"<script>"
	"var log=[],cur=a,mode='',nosel=false,noact=false,steps={};"
	"function act(){var x=document.activeElement;return x&&x.id?x.id:'body';}"
	"function note(e){"
	"  if(!e.inputType||e.inputType.indexOf('history')!==0)return;"
	"  var s=(e.type==='beforeinput'?'bi:':'in:')+e.inputType.slice(7)+'@'+e.target.id+(e.data===null?'':'!data');"
	"  if(e.type==='beforeinput'){s+=(e.cancelable?'':'!uncancelable')+(noact?'':'/'+act());if(mode==='cancel')e.preventDefault();}"
	"  log.push(s);"
	"}"
	"document.addEventListener('beforeinput',note,true);"
	"document.addEventListener('input',note,true);"
	"function rep(){"
	"  var v=cur.value,s=cur.id+'='+v.split('\\n').join('\\\\n');"
	"  if(v.length>100)s=cur.id+'#'+v.length;"
	"  if(!nosel&&typeof cur.selectionStart==='number'){"
	"    s+='|'+cur.selectionStart+','+cur.selectionEnd;"
	"    if(cur.selectionDirection==='backward')s+=',b';"
	"  }"
	"  return s;"
	"}"
	"addEventListener('keydown',function(e){"
	"  if(mode==='block'&&e.ctrlKey){e.preventDefault();return;}"
	"  if(e.key==='F5'){e.preventDefault();console.log(rep()+(log.length?' '+log.join(' '):''));log=[];}"
	"  else if(steps[e.key]){e.preventDefault();steps[e.key]();}"
	"},true);"
	"</script><script>";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The events one undo and one redo of the focused field write. */
#define UNDONE		" bi:Undo@a/a in:Undo@a"
#define REDONE		" bi:Redo@a/a in:Redo@a"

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
		fprintf(stderr, "usage: browser-control-undo-host-test BUILD_DIR\n");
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
	test_selection_and_textarea();
	test_clipboard_and_composition();
	test_closing();
	test_script_changes();
	test_field_states();
	test_focus_and_keys();
	test_nothing_removed();
	test_limits();
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-control-undo-host-test: %s (%u of %u failed)\n",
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
	snprintf(path, sizeof(path), "%s/undo-%u.html", page_dir, pages);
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

/* Tests which typed and deleted characters one undo takes back together. */
static void
test_grouping(void)
{
	/* Characters typed one after another are one step. */
	load("a.focus();");
	type("abc");
	check("typing", "a=abc|3,3");
	undo();
	check("typing-undo", "a=|0,0" UNDONE);
	redo();
	check("typing-redo", "a=abc|3,3" REDONE);
	undo();
	undo();
	check("typing-undo-empty", "a=|0,0" UNDONE);

	/* A Backspace after typing starts a step that the next Backspace and characters join. */
	load("a.focus();");
	type("abc");
	named("Backspace", 0U);
	named("Backspace", 0U);
	type("x");
	check("backspace", "a=ax|2,2");
	undo();
	check("backspace-undo", "a=abc|3,3" UNDONE);
	undo();
	check("backspace-undo-typing", "a=|0,0" UNDONE);

	/* A Delete after typing joins the typing. */
	load("a.value='abcd';a.focus();a.setSelectionRange(2,2);");
	type("xy");
	named("Delete", 0U);
	type("z");
	check("delete-joins", "a=abxyzd|5,5");
	undo();
	check("delete-joins-undo", "a=abcd|2,2" UNDONE);
	redo();
	check("delete-joins-redo", "a=abxyzd|5,5" REDONE);

	/* A Backspace after a Delete is a step of its own. */
	load("a.value='abcd';a.focus();a.setSelectionRange(2,2);");
	named("Delete", 0U);
	named("Backspace", 0U);
	check("delete-backspace", "a=ad|1,1");
	undo();
	check("delete-backspace-undo", "a=abd|2,2" UNDONE);
	undo();
	check("delete-backspace-undo-2", "a=abcd|2,2" UNDONE);

	/* Each deleted word is a step; what follows it joins it. */
	load("a.value='one two three';a.focus();a.setSelectionRange(13,13);");
	named("Backspace", BROWSER_MOD_CTRL);
	named("Backspace", BROWSER_MOD_CTRL);
	check("word", "a=one |4,4");
	undo();
	check("word-undo", "a=one two |8,8" UNDONE);
	undo();
	check("word-undo-2", "a=one two three|13,13" UNDONE);
	named("Backspace", BROWSER_MOD_CTRL);
	type("z");
	named("Backspace", 0U);
	type("q");
	check("word-then-typing", "a=one two q|9,9");
	undo();
	check("word-then-typing-undo", "a=one two z|9,9" UNDONE);
	undo();
	check("word-then-typing-undo-2", "a=one two three|13,13" UNDONE);
}

/* Tests the selection a step restores and a textarea's line break. */
static void
test_selection_and_textarea(void)
{
	/* Typing over a selection gives back the selection and its direction. */
	load("a.value='abcdef';a.focus();a.setSelectionRange(1,4,'backward');");
	type("xy");
	check("replace", "a=axyef|3,3");
	undo();
	check("replace-undo", "a=abcdef|1,4,b" UNDONE);
	redo();
	check("replace-redo", "a=axyef|3,3" REDONE);

	/* A textarea's line break does not close the step. */
	load("cur=t;t.focus();");
	type("ab");
	named("Enter", 0U);
	type("cd");
	check("textarea-enter", "t=ab\\ncd|5,5");
	undo();
	check("textarea-enter-undo", "t=|0,0 bi:Undo@t/t in:Undo@t");
	redo();
	check("textarea-enter-redo", "t=ab\\ncd|5,5 bi:Redo@t/t in:Redo@t");
}

/* Tests paste, cut and an input method's composition. */
static void
test_clipboard_and_composition(void)
{
	/* A paste is a step apart from the typing before and after it. */
	load("a.focus();");
	type("ab");
	press("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	type("c");
	check("paste", "a=abXYc|5,5");
	undo();
	check("paste-undo", "a=abXY|4,4" UNDONE);
	undo();
	check("paste-undo-2", "a=ab|2,2" UNDONE);
	undo();
	check("paste-undo-3", "a=|0,0" UNDONE);

	/* A cut is a step of its own. */
	load("a.value='abc';a.focus();a.setSelectionRange(0,3);");
	press("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	type("d");
	check("cut", "a=d|1,1");
	undo();
	check("cut-undo", "a=|0,0" UNDONE);
	undo();
	check("cut-undo-2", "a=abc|0,3" UNDONE);

	/* A committed composition joins the typing before it and closes the step. */
	load("a.focus();");
	type("ab");
	compose("k");
	commit("X");
	type("c");
	check("commit", "a=abXc|4,4");
	undo();
	check("commit-undo", "a=abX|3,3" UNDONE);
	undo();
	check("commit-undo-2", "a=|0,0" UNDONE);

	/* Two compositions committed one after another are two steps. */
	load("a.focus();");
	compose("k");
	commit("X");
	compose("j");
	commit("Y");
	check("commits", "a=XY|2,2");
	undo();
	check("commits-undo", "a=X|1,1" UNDONE);

	/* A cancelled composition closes the step. */
	load("a.focus();");
	type("ab");
	compose("zz");
	compose("");
	type("c");
	check("cancelled", "a=abc|3,3");
	undo();
	check("cancelled-undo", "a=ab|2,2" UNDONE);

	/* Ctrl+Z while composing takes back the composition with the typing before it. */
	load("a.focus();");
	type("ab");
	compose("x");
	undo();
	check("composing-undo", "a=|0,0" UNDONE);
	redo();
	check("composing-redo", "a=abx|3,3" REDONE);
}

/* Tests what closes a step: a moved selection, and nothing when it did not move. */
static void
test_closing(void)
{
	/* The caret moved away and back closes the step. */
	load("a.focus();");
	type("ab");
	named("ArrowLeft", 0U);
	named("ArrowRight", 0U);
	type("c");
	undo();
	check("arrows-close", "a=ab|2,2" UNDONE);

	/* An arrow that cannot move the caret does not. */
	load("a.focus();");
	type("ab");
	named("ArrowRight", 0U);
	type("c");
	undo();
	check("arrow-at-end", "a=|0,0" UNDONE);

	/* A script putting the caret where it is closes it too. */
	load("a.focus();steps.F1=function(){a.setSelectionRange(2,2);};");
	type("ab");
	named("F1", 0U);
	type("c");
	undo();
	check("same-selection-closes", "a=ab|2,2" UNDONE);

	/* A caret a script moved makes the next characters a step of their own. */
	load("a.focus();steps.F1=function(){a.setSelectionRange(0,0);};");
	type("ab");
	named("F1", 0U);
	type("c");
	check("moved", "a=cab|1,1");
	undo();
	check("moved-undo", "a=ab|0,0" UNDONE);
	undo();
	check("moved-undo-2", "a=|0,0" UNDONE);

	/* A new edit after an undo leaves nothing to redo. */
	load("a.focus();");
	type("a");
	undo();
	type("b");
	check("redo-cleared-before", "a=b|1,1" UNDONE);
	redo();
	check("redo-cleared", "a=b|1,1");

	/* Moving focus to a button and back closes the step. */
	load("a.focus();steps.F1=function(){btn.focus();};steps.F2=function(){a.focus();};");
	type("a");
	named("F1", 0U);
	named("F2", 0U);
	type("b");
	undo();
	check("focus-button-undo", "a=a|1,1" UNDONE);
	undo();
	check("focus-button-undo-2", "a=|0,0" UNDONE);

	/* Blurring the field and focusing it again closes the step. */
	load("a.focus();steps.F1=function(){a.blur();};steps.F2=function(){a.focus();};");
	type("a");
	named("F1", 0U);
	named("F2", 0U);
	type("b");
	undo();
	check("focus-blur-undo", "a=a|1,1" UNDONE);
	undo();
	check("focus-blur-undo-2", "a=|0,0" UNDONE);

	/* Moving focus to another input and back closes the step. */
	load("a.focus();steps.F1=function(){b.focus();};steps.F2=function(){a.focus();};");
	type("a");
	named("F1", 0U);
	named("F2", 0U);
	type("b");
	undo();
	check("focus-other-input-undo", "a=a|1,1" UNDONE);
	undo();
	check("focus-other-input-undo-2", "a=|0,0" UNDONE);
}

/* Tests the value a script changed: the older steps pass without changing it. */
static void
test_script_changes(void)
{
	/* The same value assigned again keeps the step open. */
	load("a.focus();steps.F1=function(){a.value=a.value;};");
	type("ab");
	named("F1", 0U);
	type("c");
	undo();
	check("same-value", "a=|0,0" UNDONE);

	/* Another value stays when the older step is undone. */
	load("a.focus();steps.F1=function(){a.value='zz';};");
	type("ab");
	named("F1", 0U);
	undo();
	check("other-value", "a=zz|2,2" UNDONE);
	type("c");
	undo();
	check("other-value-new-step", "a=zz|2,2" UNDONE);

	/* A value changed and changed back is still another value. */
	load("a.focus();steps.F1=function(){a.value='q';a.value='ab';};");
	type("ab");
	named("F1", 0U);
	undo();
	check("value-back", "a=ab|2,2" UNDONE);

	/* A listener that rewrites what was typed. */
	load("a.focus();a.addEventListener('input',function(e){if(e.inputType==='insertText')a.value=a.value.toUpperCase();});");
	type("a");
	undo();
	check("listener-rewrites", "a=A|1,1" UNDONE);

	/* A reset that changes the value, and one that does not. */
	load("cur=fi;nosel=true;fi.focus();fi.setSelectionRange(3,3);steps.F1=function(){f.reset();};");
	type("x");
	named("F1", 0U);
	undo();
	check("reset-changes", "fi=def bi:Undo@fi/fi in:Undo@fi");
	load("cur=fi;nosel=true;fi.focus();fi.setSelectionRange(3,3);steps.F1=function(){f.reset();};");
	type("x");
	named("Backspace", 0U);
	named("F1", 0U);
	undo();
	check("reset-same", "fi=defx bi:Undo@fi/fi in:Undo@fi");

	/* A number field's arrow changes the value as a script does. */
	load("cur=n;n.focus();");
	type("5");
	named("ArrowUp", 0U);
	undo();
	check("number-step", "n=6 bi:Undo@n/n in:Undo@n");
}

/* Tests fields that no longer take the edit, and the kinds of field. */
static void
test_field_states(void)
{
	/* Another type drops the field's steps. */
	load("a.focus();nosel=true;steps.F1=function(){a.type='password';};");
	type("ab");
	named("F1", 0U);
	undo();
	check("type-changed", "a=ab");

	/* A removed field's steps are dropped, and the older field's are next. */
	load("b.focus();steps.F1=function(){a.focus();};steps.F2=function(){a.remove();cur=b;};");
	type("q");
	named("F1", 0U);
	type("ab");
	named("F2", 0U);
	undo();
	check("removed-field", "b=|0,0 bi:Undo@b/body in:Undo@b");
	undo();
	check("removed-field-empty", "b=|0,0");

	/* A read-only field passes the step without changing. */
	load("a.focus();steps.F1=function(){a.readOnly=true;};steps.F2=function(){a.readOnly=false;};");
	type("ab");
	named("F1", 0U);
	undo();
	check("read-only", "a=ab|2,2" UNDONE);
	named("F2", 0U);
	undo();
	check("read-only-spent", "a=ab|2,2");

	/* A read-only field is not given the focus another field has. */
	load("a.focus();steps.F1=function(){a.readOnly=true;b.focus();};steps.F2=function(){log.push('at='+act());};");
	type("ab");
	named("F1", 0U);
	undo();
	named("F2", 0U);
	check("read-only-other-focus", "a=ab|2,2 bi:Undo@a/b in:Undo@a at=b");

	/* So does a field that is not drawn. */
	load("a.focus();nosel=true;noact=true;steps.F1=function(){a.style.display='none';};");
	type("ab");
	named("F1", 0U);
	undo();
	check("not-drawn", "a=ab bi:Undo@a in:Undo@a");

	/* maxlength limits typing, not what an undo or a redo puts back. */
	load("cur=m;m.focus();steps.F1=function(){m.maxLength=1;};");
	type("abcd");
	check("maxlength", "m=abc|3,3");
	named("F1", 0U);
	undo();
	check("maxlength-undo", "m=|0,0 bi:Undo@m/m in:Undo@m");
	redo();
	check("maxlength-redo", "m=abc|3,3 bi:Redo@m/m in:Redo@m");

	/* A number field and a password field. */
	load("cur=n;n.focus();");
	type("12");
	undo();
	check("number-undo", "n= bi:Undo@n/n in:Undo@n");
	redo();
	check("number-redo", "n=12 bi:Redo@n/n in:Redo@n");
	load("cur=p;p.focus();");
	type("pw");
	undo();
	check("password-undo", "p=|0,0 bi:Undo@p/p in:Undo@p");
	redo();
	check("password-redo", "p=pw|2,2 bi:Redo@p/p in:Redo@p");

	/* change is fired for what differs from the value at the last one. */
	load("a.focus();steps.F1=function(){a.blur();};steps.F2=function(){a.focus();};"
	     "a.addEventListener('change',function(){log.push('change@a');});");
	type("ab");
	undo();
	named("F1", 0U);
	check("change-none", "a=|0,0" UNDONE);
	named("F2", 0U);
	type("c");
	named("F1", 0U);
	check("change-typed", "a=c|1,1 change@a");
	named("F2", 0U);
	undo();
	named("F1", 0U);
	check("change-undone", "a=|0,0" UNDONE " change@a");
}

/* Tests where the focus goes, the events' cancelling and which keys undo. */
static void
test_focus_and_keys(void)
{
	/* A cancelled beforeinput leaves the value and the step. */
	load("a.focus();steps.F1=function(){mode='cancel';};steps.F2=function(){mode='';};");
	type("ab");
	named("F1", 0U);
	undo();
	check("cancel-beforeinput", "a=ab|2,2 bi:Undo@a/a");
	named("F2", 0U);
	undo();
	check("cancel-then-undo", "a=|0,0" UNDONE);

	/* The focus moves from another field to the one the step changes, after beforeinput. */
	load("a.focus();steps.F1=function(){b.focus();};steps.F2=function(){log.push('at='+act());};");
	type("ab");
	named("F1", 0U);
	undo();
	named("F2", 0U);
	check("other-field", "a=|0,0 bi:Undo@a/b in:Undo@a at=a");

	/* It stays on a button. */
	load("a.focus();steps.F1=function(){btn.focus();};steps.F2=function(){log.push('at='+act());};");
	type("ab");
	named("F1", 0U);
	undo();
	named("F2", 0U);
	check("button", "a=|0,0 bi:Undo@a/btn in:Undo@a at=btn");

	/* A keydown the page cancels does nothing. */
	load("a.focus();steps.F1=function(){mode='block';};");
	type("ab");
	named("F1", 0U);
	undo();
	check("keydown-cancelled", "a=ab|2,2");

	/* Ctrl+Shift+Z redoes; Ctrl+Shift+Y and Alt do not. */
	load("a.focus();");
	type("a");
	undo();
	check("keys-undo", "a=|0,0" UNDONE);
	press("Y", "KeyY", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	check("ctrl-shift-y", "a=|0,0");
	press("Z", "KeyZ", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	check("ctrl-shift-z", "a=a|1,1" REDONE);
	press("z", "KeyZ", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_ALT);
	press("z", "KeyZ", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_META);
	check("with-alt-or-meta", "a=a|1,1");

	/* A layout without Latin letters goes by the key's place. */
	load("a.focus();");
	type("a");
	press("я", "KeyZ", NULL, BROWSER_MOD_CTRL);
	check("other-layout-undo", "a=|0,0" UNDONE);
	press("н", "KeyY", NULL, BROWSER_MOD_CTRL);
	check("other-layout-redo", "a=a|1,1" REDONE);
}

/* Tests that a key that removes nothing does not close the step. */
static void
test_nothing_removed(void)
{
	/* Delete and Ctrl+Delete at the end. */
	load("a.value='abcd';a.focus();a.setSelectionRange(4,4);");
	type("x");
	named("Delete", 0U);
	type("y");
	named("Delete", BROWSER_MOD_CTRL);
	type("z");
	check("delete-at-end", "a=abcdxyz|7,7");
	undo();
	check("delete-at-end-undo", "a=abcd|4,4" UNDONE);

	/* Backspace and Ctrl+Backspace at the start. */
	load("a.value='abcd';a.focus();a.setSelectionRange(0,0);");
	type("x");
	named("Backspace", 0U);
	named("Backspace", 0U);
	named("Backspace", BROWSER_MOD_CTRL);
	type("y");
	check("backspace-at-start", "a=yabcd|1,1");
	undo();
	check("backspace-at-start-undo", "a=xabcd|1,1" UNDONE);
	undo();
	check("backspace-at-start-undo-2", "a=abcd|0,0" UNDONE);
}

/* Tests the history's limit of steps and a step that holds a large selection. */
static void
test_limits(void)
{
	unsigned index;

	/*
	 * One step more than the history holds, each a committed composition: the oldest is gone, so as many undos as
	 * the history holds leave its character.
	 */
	load("a.focus();steps.F1=function(){log.length=0;};");
	for (index = 0; index < COMMITS; index++) {
		compose("k");
		commit("a");
	}
	for (index = 0; index < COMMITS - 1; index++)
		undo();
	named("F1", 0U);
	check("limit", "a=a|1,1");
	undo();
	check("limit-oldest-dropped", "a=a|1,1");

	/* A large selection, a million characters in lines, is deleted and put back. */
	load("cur=t;nosel=true;t.value=('x'.repeat(99)+'\\n').repeat(10000);t.focus();t.setSelectionRange(0,1000000);");
	named("Delete", 0U);
	check("large-delete", "t=");
	undo();
	check("large-undo", "t#1000000 bi:Undo@t/t in:Undo@t");
	redo();
	check("large-redo", "t= bi:Redo@t/t in:Redo@t");
}
