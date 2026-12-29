/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for selectionchange after the user's edits of text controls
 * (input and textarea): an edit that leaves the selection somewhere else
 * tells it after input, whether or not anybody hears input, and an edit that
 * leaves it where it was, or that changes nothing, tells none.  The expected
 * events are those of Chromium for the same input, except where a comment
 * says the two differ.
 *
 *   browser-control-selectionchange-host-test BUILD_DIR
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
#define OUTPUT_MAX	2048
#define PATH_MAX_LEN	512

/* Console lines captured since the last check, joined with '|'. */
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
static void load(const char *html, const char *setup);
static void settle(void);
static void press(const char *key, const char *code, const char *text, uint32_t mods);
static void type(const char *text);
static void named(const char *name);
static void shortcut(const char *key, const char *code);
static void compose(const char *text);
static void commit(const char *text);
static void clear(void);
static void events(const char *label, const char *expected);
static void test_keys(void);
static void test_clipboard(void);
static void test_composition(void);
static void test_listeners(void);

/*
 * The page every case loads, around the case's controls and script.  The
 * control under test is the one of class h: its selectionchange is heard at
 * the document and written with its selection and value.  F2 runs the case's
 * next step.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head>"
	"<body style='margin:0;font:16px/20px monospace'>";

static const char page_script[] =
	"<script>"
	"var h=document.querySelector('.h'),steps=[];"
	"function sc(){return 'sc'+h.selectionStart+','+h.selectionEnd+':'+h.value.split('\\n').join('/');}"
	"document.addEventListener('selectionchange',function(e){if(e.target===h)console.log(sc())});"
	"addEventListener('keydown',function(e){if(e.key==='F2'){e.preventDefault();steps.shift()();}},true);"
	"h.focus();";

/* What closes the page after the case's script. */
static const char page_tail[] = "</script></body></html>";

/* The listener of input that most cases add. */
#define HEARS_INPUT	"h.addEventListener('input',function(){console.log('in')});"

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
		fprintf(stderr, "usage: browser-control-selectionchange-host-test BUILD_DIR\n");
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

	/* Runs the suites, each case in a page of its own. */
	test_keys();
	test_clipboard();
	test_composition();
	test_listeners();
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-control-selectionchange-host-test: %s (%u of %u failed)\n",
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
	snprintf(path, sizeof(path), "%s/selection-%u.html", page_dir, pages);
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

	/* Lines the page wrote while it loaded are not a check's. */
	clear();
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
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

/* Types lower-case letters one key at a time. */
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
		snprintf(code, sizeof(code), "Key%c", text[index] - 'a' + 'A');
		press(key, code, key, 0U);
	}
}

/* Presses a key that has a name and writes no text. */
static void
named(
	const char *name)
{
	/* The name is also the key's code. */
	press(name, name, NULL, 0U);
}

/* Presses a letter with Ctrl. */
static void
shortcut(
	const char *key,
	const char *code)
{
	press(key, code, NULL, BROWSER_MOD_CTRL);
}

/* Shows an input method's composition with its cursor at the end, or cancels it when it is empty. */
static void
compose(
	const char *text)
{
	int length;

	/* The composition's caret is after its last byte. */
	length = (int)strlen(text);
	(void)browser_view_compose(view, text, length, length);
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

/* Forgets what the page wrote. */
static void
clear(void)
{
	output_used = 0;
	output[0] = '\0';
}

/* Compares what the page wrote since the last check with what is expected. */
static void
events(
	const char *label,
	const char *expected)
{
	int differs;

	/* Reports the case. */
	checks++;
	differs = strcmp(output, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		clear();
		return;
	}
	failures++;
	printf("FAIL %s:\n  got      [%s]\n  expected [%s]\n", label, output, expected);
	clear();
}

/* Tests typing, erasing and undo by keys. */
static void
test_keys(void)
{
	/* Typing and Backspace move the caret; Backspace at the start changes nothing. */
	load("<input class=h>", HEARS_INPUT);
	type("a");
	events("type", "in|sc1,1:a");
	named("Backspace");
	events("backspace", "in|sc0,0:");
	named("Backspace");
	events("backspace-at-start", "");

	/* Delete takes what follows the caret, which stays where it is; at the end it takes nothing. */
	type("ab");
	named("ArrowLeft");
	clear();
	named("Delete");
	events("delete-forward", "in");
	named("Delete");
	events("delete-at-end", "");

	/* A selection replaced by the same letter leaves a caret where it was. */
	load("<input class=h value=a>", HEARS_INPUT "steps.push(function(){h.setSelectionRange(0,1)});");
	named("F2");
	clear();
	type("a");
	events("same-letter-over-selection", "in|sc1,1:a");

	/* A letter the control has no room for changes nothing. */
	load("<input class=h maxlength=1 value=a>", HEARS_INPUT "h.setSelectionRange(1,1);");
	type("b");
	events("maxlength", "");

	/* Undo puts the selection back once. */
	load("<input class=h>", HEARS_INPUT);
	type("a");
	clear();
	shortcut("z", "KeyZ");
	events("undo", "in|sc0,0:");

	/* A line break in a textarea. */
	load("<textarea class=h></textarea>", HEARS_INPUT);
	named("Enter");
	events("textarea-enter", "in|sc1,1:/");
}

/* Tests paste and cut. */
static void
test_clipboard(void)
{
	/* A paste puts the caret after what it put in. */
	load("<input class=h>", HEARS_INPUT);
	shortcut("v", "KeyV");
	events("paste", "in|sc2,2:XY");

	/* A cut leaves a caret where the selection started. */
	load("<input class=h value=abc>", HEARS_INPUT "h.setSelectionRange(0,3);");
	shortcut("x", "KeyX");
	events("cut", "in|sc0,0:");
}

/* Tests an input method's composition and its commit. */
static void
test_composition(void)
{
	/* Each update that moves the caret, then a commit. */
	load("<input class=h>", HEARS_INPUT);
	compose("k");
	events("compose-1", "in|sc1,1:k");
	compose("kn");
	events("compose-2", "in|sc2,2:kn");

	/* The same text committed leaves the caret where it was (Chromium tells it even so). */
	commit("kn");
	events("commit-same", "in");

	/* Another text committed moves it. */
	compose("m");
	events("compose-3", "in|sc3,3:knm");
	commit("HH");
	events("commit-other", "in|sc4,4:knHH");

	/* A composition cancelled goes back. */
	load("<input class=h>", HEARS_INPUT);
	compose("z");
	clear();
	compose("");
	events("compose-cancel", "in|sc0,0:");
}

/* Tests a control whose input nobody hears, and one that its input listener removes. */
static void
test_listeners(void)
{
	/* No input listener. */
	load("<input class=h>", "");
	type("a");
	events("no-input-listener", "sc1,1:a");

	/* A control removed by the input listener still hears its selectionchange. */
	load("<input class=h>",
	    "h.addEventListener('input',function(){h.remove();console.log('in')});"
	    "h.addEventListener('selectionchange',function(){console.log('gone '+h.isConnected)});");
	type("a");
	events("removed", "in|gone false");
}
