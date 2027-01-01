/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for long text in a text control: a paste (Ctrl+V), a key and a
 * script's command put in all of it, with no limit but maxlength, and a key
 * still types into a value of that length.
 *
 *   browser-control-long-text-host-test BUILD_DIR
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

/* The characters of the long text, more than a browser once took in one field. */
#define LONG_LENGTH	600000U

/* One case: the key that sets the page up, the key that edits, and the lengths and ends the page then reports. */
struct long_case {
	const char *label;
	const char *setup;
	const char *key;
	const char *code;
	const char *text;
	uint32_t mods;
	const char *expected;
};

/* The text the mock clipboard answers a read with. */
static char mock_text[LONG_LENGTH + 1U];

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
 * The page: a case key names the control and what it holds before the edit.
 * F5 reports the value's length and its first and last characters (a line
 * feed shown as a slash), and the types of the input events.
 */
static const char long_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8></head><body>"
	"<textarea id=area></textarea><input id=line>"
	"<script>"
	"var e=null,types=[];"
	"document.addEventListener('input',function(v){types.push(v.inputType);});"
	"function use(id,length,most){"
	"  e=document.getElementById(id);"
	"  if(most===null)e.removeAttribute('maxlength');else e.setAttribute('maxlength',most);"
	"  e.value='x'.repeat(length);e.focus();e.setSelectionRange(length,length);types=[];"
	"}"
	"var cases={"
	"  area:function(){use('area',0,null);},"
	"  line:function(){use('line',0,null);},"
	"  held:function(){use('area',600000,null);},"
	"  few:function(){use('area',2,'5');},"
	"  most:function(){use('line',0,'600001');},"
	"  huge:function(){use('area',0,'99999999999999999999');},"
	"  script:function(){use('line',0,null);document.execCommand('insertText',false,'y'.repeat(600000));}"
	"};"
	"addEventListener('keydown',function(v){"
	"  var s;"
	"  if(v.key==='F5'){"
	"    v.preventDefault();s=e.value;"
	"    console.log(s.length+' '+(s.slice(0,3)+'..'+s.slice(-3)).split('\\n').join('/')+' '+types.join(' '));"
	"  }else if(cases[v.key]){v.preventDefault();cases[v.key]();}"
	"},true);"
	"</script></body></html>";

/* The cases, in the order they run: those with no setup go on from the one before. */
static const struct long_case long_cases[] = {
	{ "textarea-paste", "area", "v", "KeyV", NULL, BROWSER_MOD_CTRL, "600000 abc..hi/ insertFromPaste" },
	{ "textarea-key-after", NULL, "q", "KeyQ", "q", 0U, "600001 abc..i/q insertFromPaste insertText" },
	{ "field-paste", "line", "v", "KeyV", NULL, BROWSER_MOD_CTRL, "600000 abc..hi  insertFromPaste" },
	{ "field-key-after", NULL, "q", "KeyQ", "q", 0U, "600001 abc..i q insertFromPaste insertText" },
	{ "key-into-long-value", "held", "q", "KeyQ", "q", 0U, "600001 xxx..xxq insertText" },
	{ "paste-into-long-value", "held", "v", "KeyV", NULL, BROWSER_MOD_CTRL, "1200000 xxx..hi/ insertFromPaste" },
	{ "maxlength-cuts", "few", "v", "KeyV", NULL, BROWSER_MOD_CTRL, "5 xxa..abc insertFromPaste" },
	{ "long-maxlength", "most", "v", "KeyV", NULL, BROWSER_MOD_CTRL, "600000 abc..hi  insertFromPaste" },
	{ "long-maxlength-room-for-one", NULL, "v", "KeyV", NULL, BROWSER_MOD_CTRL, "600001 abc..i a insertFromPaste insertFromPaste" },
	{ "maxlength-past-any-number", "huge", "v", "KeyV", NULL, BROWSER_MOD_CTRL, "600000 abc..hi/ insertFromPaste" },
	{ "script-command", "script", "q", "KeyQ", "q", 0U, "600001 yyy..yyq insertText insertText" }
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

	/* Lines of nine characters and a line feed. */
	for (index = 0; index < LONG_LENGTH; index++) {
		mock_text[index] = (char)('a' + index % 10U);
		if (index % 10U == 9U)
			mock_text[index] = '\n';
	}

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires a scratch directory for temporary HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-control-long-text-host-test BUILD_DIR\n");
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
	printf("browser-control-long-text-host-test: %s (%u of %u failed)\n",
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

/* Mock clipboard callback: a read is answered from inside with the long text. */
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
	item.length = LONG_LENGTH;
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

/* Sets the page up for a case, edits with its key, and checks what the page reports. */
static void
run_case(
	struct browser_view *view,
	const struct long_case *wanted)
{
	/* The control and its value for the case. */
	if (wanted->setup != NULL)
		(void)send_key(view, wanted->setup, wanted->setup, NULL, 0U);

	/* The edit, and the report of what it left. */
	(void)send_key(view, wanted->key, wanted->code, wanted->text, wanted->mods);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str(wanted->label, output, wanted->expected);
}
