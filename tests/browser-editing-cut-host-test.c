/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for contenteditable cut (Ctrl+X, execCommand("cut"), and
 * queryCommandEnabled("cut")) with mock clipboard callbacks covering sync
 * success, sync failure, headless clipboard-absent, delayed async success,
 * delayed async failure, and DOM/selection/host/navigation mutations while
 * a clipboard write is pending.
 *
 *   browser-editing-cut-host-test BUILD_DIR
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
#define CLIPBOARD_MAX	4096
#define PATH_MAX_LEN	512

/* Mock clipboard behavior modes. */
enum mock_mode {
	MOCK_SYNC_OK = 0,
	MOCK_SYNC_FAIL = 1,
	MOCK_ASYNC = 2
};

/* Shared mock clipboard state for the test view. */
struct mock_clipboard {
	enum mock_mode mode;
	char data[CLIPBOARD_MAX];
	size_t length;
	unsigned writes;
	uint64_t pending_id;
};

/* Console output captured for the active test case. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* Mock clipboard state used by the clipboard callback. */
static struct mock_clipboard mock;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static int create_view(int with_clipboard, void *stack_base, struct browser_view **out);
static int write_file(const char *path, const char *content);
static int load_page(struct browser_view *view, const char *dir, const char *name, const char *html);
static int send_key(struct browser_view *view, const char *key, const char *code, const char *text, uint32_t mods);
static int send_click(struct browser_view *view, double x, double y);
static void reset_capture(void);
static void expect_str(const char *label, const char *got, const char *expected);
static void expect_uint(const char *label, unsigned got, unsigned expected);
static void test_sync_and_cancel(struct browser_view *view, const char *dir);
static void test_async_cases(struct browser_view *view, const char *dir);
static void test_exec_and_query(struct browser_view *view, const char *dir);
static void test_headless_absent(const char *dir, void *stack_base);

/* Main page template for cut event/DOM/selection checks. */
static const char cut_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>body{margin:0;font:16px/20px monospace}</style></head><body>"
	"<div id=ed contenteditable=true>hello world</div>"
	"<div id=plain>plain text</div>"
	"<input id=inp type=text value='hello world'>"
	"<input id=ro type=text value='hello world' readonly>"
	"<input id=pw type=password value='secret'>"
	"<button id=btn style='position:fixed;left:10px;top:150px;width:120px;height:40px'>Act</button>"
	"<script>"
	"var edEl=document.getElementById('ed'),plainEl=document.getElementById('plain');"
	"var evs=[];var mode='';var execRet=null;"
	"function logEv(e){"
	"  if(e.type==='beforeinput'||e.type==='input'){"
	"    evs.push(e.type+'('+e.inputType+','+e.data+','+(e.cancelable?1:0)+','+e.getTargetRanges().length+')');"
	"    if(mode==='cancel-bi'&&e.type==='beforeinput')e.preventDefault();"
	"  }else{"
	"    evs.push(e.type);"
	"    if(mode==='cancel-cut'&&e.type==='cut'){e.preventDefault();e.clipboardData.setData('text/plain','custom');}"
	"    if(e.type==='cut'){"
	"      if(mode==='async-report'){setTimeout(function(){report();},10);}"
	"      else if(mode==='async-sel'){setTimeout(function(){setSpan(edEl.firstChild,4,edEl.firstChild,7);},10);}"
	"      else if(mode==='async-dom'){setTimeout(function(){edEl.appendChild(document.createTextNode('!'));},10);}"
	"      else if(mode==='async-ce'){setTimeout(function(){edEl.removeAttribute('contenteditable');},10);}"
	"      else if(mode==='async-detach'){setTimeout(function(){edEl.remove();},10);}"
	"    }"
	"  }"
	"}"
	"['beforecut','cut','beforeinput','input'].forEach(function(t){"
	"  edEl.addEventListener(t,logEv);"
	"  plainEl.addEventListener(t,logEv);"
	"});"
	"function setSpan(n1,o1,n2,o2){"
	"  var s=getSelection(),r=document.createRange();"
	"  r.setStart(n1,o1);r.setEnd(n2,o2);s.removeAllRanges();s.addRange(r);"
	"}"
	"function setupSingle(){evs=[];mode='';edEl.innerHTML='hello world';edEl.focus();setSpan(edEl.firstChild,6,edEl.firstChild,11);}"
	"function setupCross(){evs=[];mode='';edEl.innerHTML='ab<b>cd</b>ef';edEl.focus();setSpan(edEl.firstChild,1,edEl.lastChild,1);}"
	"function setupFoo(){evs=[];mode='';edEl.innerHTML='foo foo';edEl.focus();setSpan(edEl.firstChild,0,edEl.firstChild,3);}"
	"function report(){console.log(edEl.innerHTML+'|'+evs.join(' '));}"
	"function probeQuery(){"
	"  var out=[];"
	"  edEl.focus();setSpan(edEl.firstChild,0,edEl.firstChild,5);out.push('ce_r:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  setSpan(edEl.firstChild,2,edEl.firstChild,2);out.push('ce_c:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  edEl.blur();setSpan(plainEl.firstChild,0,plainEl.firstChild,5);out.push('pl_r:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  inp.focus();inp.setSelectionRange(0,5);out.push('in_r:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  inp.setSelectionRange(2,2);out.push('in_c:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  ro.focus();ro.setSelectionRange(0,5);out.push('ro_r:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  pw.focus();pw.setSelectionRange(0,5);out.push('pw_r:'+document.queryCommandEnabled('cut')+','+document.queryCommandEnabled('copy'));"
	"  return out.join(' ');"
	"}"
	"var noActOut=probeQuery();"
	"var clickAction='';"
	"btn.addEventListener('click',function(){"
	"  if(clickAction==='exec-single'){setupSingle();execRet=document.execCommand('cut');console.log(execRet+'|'+edEl.innerHTML+'|'+evs.join(' '));}"
	"  else if(clickAction==='exec-cross'){setupCross();execRet=document.execCommand('cut');console.log(execRet+'|'+edEl.innerHTML+'|'+evs.join(' '));}"
	"  else if(clickAction==='exec-plain'){evs=[];edEl.blur();setSpan(plainEl.firstChild,0,plainEl.firstChild,5);execRet=document.execCommand('cut');console.log(execRet+'|'+plainEl.innerHTML+'|'+evs.join(' '));}"
	"  else if(clickAction==='query'){edEl.innerHTML='hello world';console.log(probeQuery());}"
	"});"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F1'){e.preventDefault();setupSingle();}"
	"  else if(e.key==='F2'){e.preventDefault();setupCross();}"
	"  else if(e.key==='F3'){e.preventDefault();setupSingle();mode='cancel-bi';}"
	"  else if(e.key==='F4'){e.preventDefault();setupSingle();mode='cancel-cut';}"
	"  else if(e.key==='F5'){e.preventDefault();report();}"
	"  else if(e.key==='F6'){e.preventDefault();setupFoo();mode='async-sel';}"
	"  else if(e.key==='F7'){e.preventDefault();setupSingle();mode='async-report';}"
	"  else if(e.key==='F8'){e.preventDefault();setupSingle();mode='async-dom';}"
	"  else if(e.key==='F9'){e.preventDefault();setupSingle();mode='async-detach';}"
	"  else if(e.key==='F10'){e.preventDefault();setupSingle();mode='async-ce';}"
	"  else if(e.key==='F11'){e.preventDefault();console.log(noActOut);}"
	"  else if(e.key==='F12'){e.preventDefault();clickAction='exec-single';}"
	"  else if(e.key==='F13'){e.preventDefault();clickAction='exec-cross';}"
	"  else if(e.key==='F14'){e.preventDefault();clickAction='exec-plain';}"
	"  else if(e.key==='F15'){e.preventDefault();clickAction='query';}"
	"},true);"
	"</script></body></html>";

/* Second page used to test navigation while a clipboard write is pending. */
static const char nav_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8></head><body>"
	"<div id=nav>page2</div>"
	"<script>addEventListener('keydown',function(e){if(e.key==='F5'){e.preventDefault();console.log(nav.textContent);}},true);</script>"
	"</body></html>";

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	void *stack_base;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires a scratch directory for temporary HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-editing-cut-host-test BUILD_DIR\n");
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* Initializes the POSIX thread hooks for libbrowser. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Creates the main test view with mock clipboard callbacks. */
	error = create_view(1, stack_base, &view);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* Runs sync, async, execCommand/queryCommandEnabled, and headless-absent suites. */
	test_sync_and_cancel(view, argv[1]);
	test_async_cases(view, argv[1]);
	test_exec_and_query(view, argv[1]);
	browser_view_destroy(view);
	test_headless_absent(argv[1], stack_base);

	/* Reports summary and exit status. */
	printf("browser-editing-cut-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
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

	(void)context;
	(void)view;
	(void)level;

	/* Appends the line separated by newline when output is non-empty. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '\n';
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Mock clipboard callback supporting sync success, sync failure, and delayed async completion. */
static int
clipboard_cb(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	const struct browser_clipboard_item *plain;
	size_t copy_len;
	size_t index;
	int differs;

	(void)context;

	/* Only handles write requests in this test. */
	if (request->operation != BROWSER_CLIPBOARD_WRITE)
		return ENOTSUP;

	/* The plain text of what is written: a cut of an editing host puts its HTML before it. */
	plain = &request->items[0];
	for (index = 0; index < request->item_count; index++) {
		differs = strcmp(request->items[index].type, "text/plain");
		if (differs == 0)
			plain = &request->items[index];
	}

	/* Records the written payload for assertion checks. */
	copy_len = plain->length;
	if (copy_len >= sizeof(mock.data))
		copy_len = sizeof(mock.data) - 1;
	memcpy(mock.data, plain->data, copy_len);
	mock.data[copy_len] = '\0';
	mock.length = copy_len;
	mock.writes++;

	/* Dispatches according to the active mock mode. */
	if (mock.mode == MOCK_SYNC_FAIL)
		return EACCES;
	if (mock.mode == MOCK_ASYNC) {
		mock.pending_id = request->id;
		return 0;
	}

	/* Synchronous success answers immediately. */
	(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
	return 0;
}

/* Creates a focused headless browser view with or without clipboard callbacks. */
static int
create_view(
	int with_clipboard,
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

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	if (with_clipboard)
		callbacks.clipboard = clipboard_cb;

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
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0)
		return error;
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
	error = browser_view_key(view, key, code, NULL, 0, 0, mods);
	if (error != 0)
		return error;
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: key delivered. */
	return 0;
}

/* Sends a left mouse click at (x, y) and settles the view. */
static int
send_click(
	struct browser_view *view,
	double x,
	double y)
{
	int error;

	/* Moves pointer, presses, releases, and settles. */
	error = browser_view_pointer_move(view, (float)x, (float)y, 0U);
	if (error != 0)
		return error;
	error = browser_view_pointer_button(view, (float)x, (float)y, 0, 1, 0U);
	if (error != 0)
		return error;
	error = browser_view_pointer_button(view, (float)x, (float)y, 0, 0, 0U);
	if (error != 0)
		return error;
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: click delivered. */
	return 0;
}

/* Clears console output and mock clipboard counters before a check. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
	mock.data[0] = '\0';
	mock.length = 0;
	mock.writes = 0;
	mock.pending_id = 0;
}

/* Checks string equality and logs PASS/FAIL. */
static void
expect_str(
	const char *label,
	const char *got,
	const char *expected)
{
	int differs;

	checks++;
	differs = strcmp(got, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		return;
	}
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
	failures++;
	printf("FAIL %s: got %u expected %u\n", label, got, expected);
}

/* Tests sync clipboard success, sync failure, beforeinput cancel, and cut cancel. */
static void
test_sync_and_cancel(
	struct browser_view *view,
	const char *dir)
{
	/* Loads the main cut test page. */
	if (load_page(view, dir, "cut.html", cut_page_html) != 0) {
		failures++;
		printf("FAIL load cut.html\n");
		return;
	}

	/* 1. Sync success on single text node. */
	mock.mode = MOCK_SYNC_OK;
	reset_capture();
	(void)send_key(view, "F1", "F1", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("sync-single-clip", mock.data, "world");
	expect_str("sync-single-dom", output,
		   "hello&nbsp;|beforecut cut beforeinput(deleteByCut,null,1,1) input(deleteByCut,null,0,0)");

	/* 2. Sync success on cross-element selection. */
	reset_capture();
	(void)send_key(view, "F2", "F2", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("sync-cross-clip", mock.data, "bcde");
	expect_str("sync-cross-dom", output,
		   "af|beforecut cut beforeinput(deleteByCut,null,1,1) input(deleteByCut,null,0,0)");

	/* 3. Sync failure preserves text and does not fire beforeinput/input. */
	mock.mode = MOCK_SYNC_FAIL;
	reset_capture();
	(void)send_key(view, "F1", "F1", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_uint("sync-fail-writes", mock.writes, 1U);
	expect_str("sync-fail-dom", output, "hello world|beforecut cut");

	/* 4. beforeinput preventDefault keeps text and skips input. */
	mock.mode = MOCK_SYNC_OK;
	reset_capture();
	(void)send_key(view, "F3", "F3", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("cancel-bi-clip", mock.data, "world");
	expect_str("cancel-bi-dom", output,
		   "hello world|beforecut cut beforeinput(deleteByCut,null,1,1)");

	/* 5. cut preventDefault + setData writes custom text and preserves DOM. */
	reset_capture();
	(void)send_key(view, "F4", "F4", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("cancel-cut-clip", mock.data, "custom");
	expect_str("cancel-cut-dom", output, "hello world|beforecut cut");
}

/* Tests delayed async clipboard callbacks and mutations while pending. */
static void
test_async_cases(
	struct browser_view *view,
	const char *dir)
{
	uint64_t pending;

	/* 1. Async success deletes only after answer arrives. */
	mock.mode = MOCK_ASYNC;
	reset_capture();
	(void)send_key(view, "F7", "F7", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	expect_str("async-ok-before", output, "hello world|beforecut cut");
	output_used = 0;
	output[0] = '\0';
	(void)browser_view_clipboard_answer(view, mock.pending_id, 0, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-ok-after", output,
		   "hello&nbsp;|beforecut cut beforeinput(deleteByCut,null,1,1) input(deleteByCut,null,0,0)");

	/* 2. Async failure preserves text. */
	reset_capture();
	(void)send_key(view, "F1", "F1", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)browser_view_clipboard_answer(view, mock.pending_id, EACCES, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-fail-dom", output, "hello world|beforecut cut");

	/* 3. Selection moved to another identical substring while pending: must not delete. */
	reset_capture();
	(void)send_key(view, "F6", "F6", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)browser_view_clipboard_answer(view, mock.pending_id, 0, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-sel-moved", output, "foo foo|beforecut cut");

	/* 4. DOM mutated beside the selection while pending: the cut still takes the selected text. */
	reset_capture();
	(void)send_key(view, "F8", "F8", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)browser_view_clipboard_answer(view, mock.pending_id, 0, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-dom-mutated", output, "hello !|beforecut cut beforeinput(deleteByCut,null,1,1) input(deleteByCut,null,0,0)");

	/* 5. contenteditable removed while pending: must not delete. */
	reset_capture();
	(void)send_key(view, "F10", "F10", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)browser_view_clipboard_answer(view, mock.pending_id, 0, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-ce-removed", output, "hello world|beforecut cut");

	/* Reloads page cleanly before detach and navigation checks. */
	(void)load_page(view, dir, "cut.html", cut_page_html);

	/* 6. Host detached while pending: must not delete. */
	reset_capture();
	(void)send_key(view, "F9", "F9", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)browser_view_clipboard_answer(view, mock.pending_id, 0, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-host-detached", output, "hello world|beforecut cut");

	/* 7. Page navigated while pending: late answer must be ignored cleanly. */
	(void)load_page(view, dir, "cut.html", cut_page_html);
	reset_capture();
	(void)send_key(view, "F1", "F1", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	pending = mock.pending_id;
	(void)load_page(view, dir, "nav.html", nav_page_html);
	(void)browser_view_clipboard_answer(view, pending, 0, NULL, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("async-navigated", output, "page2");
}

/* Tests execCommand("cut") and queryCommandEnabled("cut"/"copy"). */
static void
test_exec_and_query(
	struct browser_view *view,
	const char *dir)
{
	/* Reloads main test page. */
	(void)load_page(view, dir, "cut.html", cut_page_html);
	mock.mode = MOCK_SYNC_OK;

	/* 1. queryCommandEnabled without user activation: all false. */
	reset_capture();
	(void)send_key(view, "F11", "F11", NULL, 0U);
	expect_str("query-noact", output,
		   "ce_r:false,false ce_c:false,false pl_r:false,false in_r:false,false in_c:false,false ro_r:false,false pw_r:false,false");

	/* 2. queryCommandEnabled with user activation (click). */
	reset_capture();
	(void)send_key(view, "F15", "F15", NULL, 0U);
	(void)send_click(view, 50.0, 170.0);
	expect_str("query-act", output,
		   "ce_r:true,true ce_c:false,false pl_r:false,true in_r:true,true in_c:false,false ro_r:false,true pw_r:false,false");

	/* 3. execCommand("cut") single text node: no beforeinput, fires input(deleteByCut). */
	reset_capture();
	(void)send_key(view, "F12", "F12", NULL, 0U);
	(void)send_click(view, 50.0, 170.0);
	expect_str("exec-single-clip", mock.data, "world");
	expect_str("exec-single-dom", output,
		   "true|hello&nbsp;|beforecut cut input(deleteByCut,null,0,0)");

	/* 4. execCommand("cut") cross-element. */
	reset_capture();
	(void)send_key(view, "F13", "F13", NULL, 0U);
	(void)send_click(view, 50.0, 170.0);
	expect_str("exec-cross-clip", mock.data, "bcde");
	expect_str("exec-cross-dom", output,
		   "true|af|beforecut cut input(deleteByCut,null,0,0)");

	/* 5. execCommand("cut") on non-editable plain text: no delete, no clipboard write. */
	reset_capture();
	(void)send_key(view, "F14", "F14", NULL, 0U);
	(void)send_click(view, 50.0, 170.0);
	expect_uint("exec-plain-writes", mock.writes, 0U);
	expect_str("exec-plain-dom", output, "true|plain text|beforecut cut");

	/* 6. execCommand("cut") when clipboard write fails: returns false, text preserved. */
	mock.mode = MOCK_SYNC_FAIL;
	reset_capture();
	(void)send_key(view, "F12", "F12", NULL, 0U);
	(void)send_click(view, 50.0, 170.0);
	expect_str("exec-fail-dom", output, "false|hello world|beforecut cut");
}

/* Tests headless environment with no clipboard callback (identical to <input> cut). */
static void
test_headless_absent(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	int error;

	/* Creates a view with callbacks.clipboard == NULL. */
	error = create_view(0, stack_base, &view);
	if (error != 0) {
		failures++;
		printf("FAIL create_view headless (%d)\n", error);
		return;
	}
	(void)load_page(view, dir, "cut.html", cut_page_html);

	/* Ctrl+X without clipboard preserves text. */
	reset_capture();
	(void)send_key(view, "F1", "F1", NULL, 0U);
	(void)send_key(view, "x", "KeyX", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("headless-key-dom", output, "hello world|beforecut cut");

	/* execCommand("cut") without clipboard returns false and preserves text. */
	reset_capture();
	(void)send_key(view, "F12", "F12", NULL, 0U);
	(void)send_click(view, 50.0, 170.0);
	expect_str("headless-exec-dom", output, "false|hello world|beforecut cut");

	browser_view_destroy(view);
}
