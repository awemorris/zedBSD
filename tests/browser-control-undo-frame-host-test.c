/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for an undo in an iframe's text field whose listeners take the
 * iframe away, or move the field into another document, and drop their last
 * references to the frame's nodes, while the collector runs at every
 * allocation: the history's document and window must outlive the listeners,
 * and the undo must stop once the page no longer shows the document.  Run it with AddressSanitizer as well
 * (tests/browser-control-undo-frame-host-test.sh).
 *
 *   browser-control-undo-frame-host-test BUILD_DIR
 */

#include "page/page.h"
#include "vm/vm.h"
#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	1000.0
#define OUTPUT_MAX	4096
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

static struct page *page_of(const struct browser_view *source);
static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static void load(const char *setup);
static void press(const char *key, const char *code, const char *text, uint32_t mods);
static void type(const char *text);
static void compose(const char *preedit);
static void undo_under_stress(void);
static void settle(void);
static void check(const char *label, const char *expected);

/*
 * The page every case loads.  F1 runs the case's setup, F5 writes what the
 * listeners logged and whether the first iframe is still there; the handler is
 * on the frames' documents too, as the keys go to the focused one.
 */
static const char page_head[] =
	"<!doctype html><html><head><meta charset=utf-8></head><body>"
	"<input id=p><iframe id=f srcdoc=\"<input id=i><input id=j>\"></iframe>"
	"<iframe id=g srcdoc=\"<p></p>\"></iframe>"
	"<script>"
	"var log=[],steps={},fr=document.getElementById('f'),i,j,d;"
	"function churn(){var a=[];for(var n=0;n<200;n++)a.push({n:n,s:'x'+n});}"
	"function keys(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log((log.join(' ')||'-')+' f='+(document.getElementById('f')?1:0)+' p='+p.value);log=[];}"
	"  else if(steps[e.key]){e.preventDefault();steps[e.key]();}"
	"}"
	"addEventListener('keydown',keys,true);"
	"function enter(){"
	"  d=fr.contentDocument;i=d.getElementById('i');j=d.getElementById('j');"
	"  d.addEventListener('keydown',keys,true);"
	"  d.addEventListener('input',function(e){if(e.inputType&&e.inputType.indexOf('history')===0)log.push('in');},true);"
	"  fr.contentWindow.focus();i.focus();"
	"}"
	"steps.F3=function(){window.focus();p.focus();};"
	"steps.F1=function(){enter();";

/* What closes the page after the case's setup. */
static const char page_tail[] = "};</script></body></html>";

int
main(
	int argc,
	char **argv)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	int error;

	/* Requires a scratch directory for temporary HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-control-undo-frame-host-test BUILD_DIR\n");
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

	/* A focused view with its fetches done at once; the collector's stack base is this frame. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = PORTABLE_FRAME_ADDRESS();
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: browser_view_create (%d)\n", error);
		return 2;
	}
	browser_view_focus(view, 1);

	/* A composition that ends with the undo, whose listener removes the iframe. */
	load("i.addEventListener('compositionend',function(){log.push('end');fr.remove();i=j=d=fr=null;churn();});"
	     "i.addEventListener('beforeinput',function(e){if(e.inputType==='historyUndo')log.push('bi');});");
	type("ab");
	compose("k");
	undo_under_stress();
	check("composition-removes-frame", "end f=0 p=");

	/* A beforeinput listener removes the iframe: nothing more happens. */
	load("i.addEventListener('beforeinput',function(e){if(e.inputType==='historyUndo'){log.push('bi');fr.remove();i=j=d=fr=null;churn();}});");
	type("ab");
	undo_under_stress();
	check("beforeinput-removes-frame", "bi f=0 p=");

	/* The page's own history still works afterwards. */
	press("F3", "F3", NULL, 0U);
	type("c");
	check("own-after-removal", "- f=0 p=c");
	press("z", "KeyZ", NULL, BROWSER_MOD_CTRL);
	check("own-undo-after-removal", "- f=0 p=");

	/* The focus moving back to the field removes the iframe. */
	load("i.addEventListener('beforeinput',function(e){if(e.inputType==='historyUndo')log.push('bi');});"
	     "steps.F2=function(){j.focus();i.addEventListener('focus',function(){log.push('focus');fr.remove();i=j=d=fr=null;churn();});};");
	type("ab");
	press("F2", "F2", NULL, 0U);
	undo_under_stress();
	check("focus-removes-frame", "bi focus f=0 p=");

	/* A beforeinput listener moves the field and then takes its old iframe away: the undo stops. */
	load("i.addEventListener('beforeinput',function(e){if(e.inputType==='historyUndo'){log.push('bi');"
	     "document.getElementById('g').contentDocument.body.appendChild(i);fr.remove();i=j=d=fr=null;churn();}});"
	     "steps.F4=function(){log.push('v='+document.getElementById('g').contentDocument.body.lastChild.value);};");
	type("ab");
	undo_under_stress();
	press("F4", "F4", NULL, 0U);
	check("beforeinput-moves-field-and-removes-frame", "bi v=ab f=0 p=");

	/* A beforeinput listener moves the field into the other frame's document: what matters is that nothing breaks. */
	load("i.addEventListener('beforeinput',function(e){if(e.inputType==='historyUndo'){log.push('bi');"
	     "document.getElementById('g').contentDocument.body.appendChild(i);churn();}});");
	type("ab");
	undo_under_stress();
	press("F3", "F3", NULL, 0U);
	output_used = 0;
	output[0] = '\0';
	press("F5", "F5", NULL, 0U);
	checks++;
	if (strncmp(output, "bi", 2) == 0 && strstr(output, " f=1 ") != NULL) {
		printf("PASS beforeinput-moves-field\n");
	} else {
		failures++;
		printf("FAIL beforeinput-moves-field: got [%s]\n", output);
	}
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-control-undo-frame-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* The engine's page of a view: the view's record begins with it (view/view.c). */
static struct page *
page_of(
	const struct browser_view *source)
{
	return *(struct page *const *)source;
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

/* Writes the case's page, loads it and runs its setup, which leaves the focus in the first iframe's first field. */
static void
load(
	const char *setup)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	FILE *file;
	int error;

	/* Each case has a file of its own. */
	pages++;
	snprintf(path, sizeof(path), "%s/undo-frame-%u.html", page_dir, pages);
	file = fopen(path, "wb");
	if (file == NULL) {
		failures++;
		printf("FAIL write %s\n", path);
		return;
	}
	(void)fputs(page_head, file);
	(void)fputs(setup, file);
	(void)fputs(page_tail, file);
	(void)fclose(file);

	/* Loads it by its file:// URL; the frames' documents arrive while it settles. */
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0) {
		failures++;
		printf("FAIL load %s (%d)\n", url, error);
		return;
	}
	settle();
	press("F1", "F1", NULL, 0U);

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

/* Presses Ctrl+Z while the collector runs at every allocation, then collects twice more. */
static void
undo_under_stress(void)
{
	struct page *page;
	struct vm_cover cover;

	/* The listeners run, and what they let go of is collected at once. */
	page = page_of(view);
	vm_heap_set_stress(page->heap, 1);
	press("z", "KeyZ", NULL, BROWSER_MOD_CTRL);
	vm_heap_set_stress(page->heap, 0);

	/* What the first collection finalizes lets go of more. */
	cover = vm_cover_task_begin(page->heap);
	vm_heap_collect_covered(page->heap, cover);
	vm_heap_collect_covered(page->heap, cover);
	vm_cover_task_end(page->heap, cover);
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Asks the page for what it logged and compares it with what is expected. */
static void
check(
	const char *label,
	const char *expected)
{
	int differs;

	/* The page answers F5 with one line. */
	output_used = 0;
	output[0] = '\0';
	press("F5", "F5", NULL, 0U);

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
