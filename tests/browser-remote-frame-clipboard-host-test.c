/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for clipboard shortcuts (select-all, copy, cut and paste) in an
 * iframe of another origin (see browser-remote-frame-clipboard-host-test.sh,
 * which serves the test documents from separate loopback origins).
 *
 * The mock clipboard callback exercises three response modes: answering
 * synchronously inside the callback, deferring the answer until after further
 * input is queued, and remaining silent until the timeout cancels the read.
 *
 *   browser-remote-frame-clipboard-host-test URL
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Timing bounds and buffer capacities in milliseconds and bytes. */
#define WAIT_MS		5000.0
#define CLIP_WAIT_MS	1500.0
#define REST_MS		250.0
#define VIEW_WIDTH	400
#define VIEW_HEIGHT	360
#define LOG_MAX		131072
#define FORMS_MAX	8
#define TYPE_MAX	64
#define DATA_MAX	4096

/* How the mock clipboard answers a BROWSER_CLIPBOARD_READ request. */
enum mock_read_mode {
	MOCK_READ_IMMEDIATE,
	MOCK_READ_DEFERRED,
	MOCK_READ_SILENT
};

/* One form stored on or offered by the mock clipboard. */
struct mock_form {
	char type[TYPE_MAX];
	char data[DATA_MAX];
	size_t length;
};

/* Recorded state of the mock clipboard callback. */
struct mock_clipboard {
	enum mock_read_mode mode;
	struct mock_form written[FORMS_MAX];
	size_t written_count;
	unsigned writes;
	struct mock_form offered[FORMS_MAX];
	size_t offered_count;
	unsigned reads;
	unsigned ask_reads;
	unsigned cancels;
	uint64_t pending_id;
	uint64_t last_cancel_id;
	char last_read_types[FORMS_MAX][TYPE_MAX];
	size_t last_read_type_count;
};

/* Console lines accumulated from all documents. */
static char console_log[LOG_MAX];
static size_t console_used;

/* Active view and mock clipboard state. */
static struct browser_view *view;
static struct mock_clipboard mock;

/* Counters of checks executed and failures recorded. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *source, const struct browser_clipboard_request *request);
static double now_ms(void);
static void pump(double ms);
static void check(const char *label, int holds);
static void clear_log(void);
static int wait_log(size_t from, const char *needle, double timeout_ms);
static int wait_writes(unsigned target, double timeout_ms);
static int wait_reads(unsigned target, double timeout_ms);
static int wait_cancels(unsigned target, double timeout_ms);
static const struct mock_form *mock_find_written(const char *type);
static void mock_reset_written(void);
static void mock_offer_clear(void);
static void mock_offer_add(const char *type, const char *text);
static void mock_answer_pending(int error);
static void click(float x, float y);
static void click_no_pump(float x, float y);
static void send_key(const char *key, const char *code, const char *text, uint32_t modifiers);
static void send_key_no_pump(const char *key, const char *code, const char *text, uint32_t modifiers);
static void probe_frame(size_t *mark);
static void reset_frame(void);
static void clear_frame(void);
static void test_select_all(void);
static void test_copy(void);
static void test_cut(void);
static void test_paste_immediate(void);
static void test_paste_deferred(void);
static void test_paste_timeout(void);
static void test_paste_lifecycle(void);
static void test_prevent_and_api(void);
static void test_main_page(void);
static int create_test_view(const char *url, void *stack_base, int with_clipboard);
static void test_close_after_copy(const char *url, void *stack_base);

int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	void *stack_base;
	int loaded;
	int error;

	/* Captures the stack base before invoking helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();
	if (argc < 2) {
		fprintf(stderr, "usage: browser-remote-frame-clipboard-host-test URL\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Installs the POSIX threading hooks required for multi-threaded views. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Creates a view with its own threads so cross-origin iframes run in remote agents. */
	memset(&callbacks, 0, sizeof(callbacks));
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: browser_view_create (%d)\n", error);
		return 2;
	}
	(void)browser_view_focus(view, 1);

	/* Loads the test page and waits for both the main page and the cross-origin frame. */
	clear_log();
	error = browser_view_load(view, argv[1]);
	check("initial-load-call", error == 0);
	loaded = wait_log(0U, "T READY", WAIT_MS);
	check("main-ready", loaded);
	loaded = wait_log(0U, "F READY", WAIT_MS);
	check("frame-ready", loaded);
	pump(REST_MS);

	/* Runs all clipboard suites in order. */
	test_select_all();
	test_copy();
	test_cut();
	test_paste_immediate();
	test_paste_deferred();
	test_paste_timeout();
	test_paste_lifecycle();
	test_prevent_and_api();
	test_main_page();

	/* Releases the main test view before running teardown-race and no-callback view checks. */
	browser_view_destroy(view);
	view = NULL;
	test_close_after_copy(argv[1], stack_base);

	/* Reports summary. */
	printf("browser-remote-frame-clipboard-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Records console messages emitted by the main page or any iframe. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)source;
	(void)level;

	/* Appends the line when buffer space remains. */
	if (console_used + length + 2U > sizeof(console_log))
		return;
	memcpy(console_log + console_used, text, length);
	console_used += length;
	console_log[console_used++] = '\n';
	console_log[console_used] = '\0';
}

/* Mock clipboard callback handling writes, immediate/deferred/silent reads, and cancels. */
static int
clipboard_cb(
	void *context,
	struct browser_view *source,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_item reply[FORMS_MAX];
	size_t reply_count;
	size_t index;
	size_t offered_index;
	size_t copy_len;

	(void)context;

	/* Handles a clipboard write by storing all submitted forms. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		mock.written_count = 0U;
		for (index = 0U; index < request->item_count && index < FORMS_MAX; index++) {
			snprintf(mock.written[mock.written_count].type,
				 sizeof(mock.written[0].type),
				 "%s",
				 request->items[index].type);
			copy_len = request->items[index].length;
			if (copy_len >= DATA_MAX)
				copy_len = DATA_MAX - 1U;
			if (copy_len != 0U)
				memcpy(mock.written[mock.written_count].data, request->items[index].data, copy_len);
			mock.written[mock.written_count].data[copy_len] = '\0';
			mock.written[mock.written_count].length = copy_len;
			mock.written_count++;
		}
		mock.writes++;
		(void)browser_view_clipboard_answer(source, request->id, 0, NULL, 0U);
		return 0;
	}

	/* Records cancellations of timed-out or abandoned reads. */
	if (request->operation == BROWSER_CLIPBOARD_CANCEL) {
		mock.cancels++;
		mock.last_cancel_id = request->id;
		if (mock.pending_id == request->id)
			mock.pending_id = 0U;
		return 0;
	}

	/* Counts script read permission prompts separately. */
	if (request->operation == BROWSER_CLIPBOARD_ASK_READ) {
		mock.ask_reads++;
		return EACCES;
	}

	/* Handles BROWSER_CLIPBOARD_READ according to the configured response mode. */
	if (request->operation == BROWSER_CLIPBOARD_READ) {
		mock.reads++;
		mock.last_read_type_count = 0U;
		for (index = 0U; index < request->item_count && index < FORMS_MAX; index++) {
			snprintf(mock.last_read_types[mock.last_read_type_count],
				 sizeof(mock.last_read_types[0]),
				 "%s",
				 request->items[index].type);
			mock.last_read_type_count++;
		}
		mock.pending_id = request->id;
		if (mock.mode != MOCK_READ_IMMEDIATE)
			return 0;

		/* Filters offered forms to only the types requested by the engine. */
		reply_count = 0U;
		for (index = 0U; index < request->item_count && reply_count < FORMS_MAX; index++) {
			for (offered_index = 0U; offered_index < mock.offered_count; offered_index++) {
				if (strcmp(request->items[index].type, mock.offered[offered_index].type) != 0)
					continue;
				reply[reply_count].type = mock.offered[offered_index].type;
				reply[reply_count].data = mock.offered[offered_index].data;
				reply[reply_count].length = mock.offered[offered_index].length;
				reply_count++;
				break;
			}
		}
		mock.pending_id = 0U;
		(void)browser_view_clipboard_answer(source, request->id, 0, reply, reply_count);
		return 0;
	}

	/* Any unknown operation is refused. */
	return ENOTSUP;
}

/* Returns monotonic clock time in milliseconds. */
static double
now_ms(void)
{
	struct timespec ts;

	/* Reads the monotonic clock. */
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

/* Drives browser_view_process for the requested duration in milliseconds. */
static void
pump(
	double ms)
{
	double end;

	/* Polls notifications until the deadline passes. */
	end = now_ms() + ms;
	while (now_ms() < end) {
		browser_view_process(view);
		usleep(5000);
	}
}

/* Records one boolean check result and prints diagnostics on failure. */
static void
check(
	const char *label,
	int holds)
{
	/* Counts and reports any failed assertion. */
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s\n", label);
}

/* Clears the accumulated console buffer. */
static void
clear_log(void)
{
	console_used = 0U;
	console_log[0] = '\0';
}

/* Waits until needle appears in console_log starting at offset from. */
static int
wait_log(
	size_t from,
	const char *needle,
	double timeout_ms)
{
	double end;

	/* Polls the view until the expected console substring appears or timeout elapses. */
	end = now_ms() + timeout_ms;
	for (;;) {
		browser_view_process(view);
		if (from <= console_used && strstr(console_log + from, needle) != NULL)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Waits until mock.writes reaches at least target. */
static int
wait_writes(
	unsigned target,
	double timeout_ms)
{
	double end;

	/* Pumps notifications until the expected write arrives. */
	end = now_ms() + timeout_ms;
	for (;;) {
		browser_view_process(view);
		if (mock.writes >= target)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Waits until mock.reads reaches at least target. */
static int
wait_reads(
	unsigned target,
	double timeout_ms)
{
	double end;

	/* Pumps notifications until the expected read arrives. */
	end = now_ms() + timeout_ms;
	for (;;) {
		browser_view_process(view);
		if (mock.reads >= target)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Waits until mock.cancels reaches at least target. */
static int
wait_cancels(
	unsigned target,
	double timeout_ms)
{
	double end;

	/* Pumps notifications until the expected cancel arrives. */
	end = now_ms() + timeout_ms;
	for (;;) {
		browser_view_process(view);
		if (mock.cancels >= target)
			return 1;
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Finds a form by MIME type in the most recent clipboard write. */
static const struct mock_form *
mock_find_written(
	const char *type)
{
	size_t index;

	/* Scans stored written items for the requested type. */
	for (index = 0U; index < mock.written_count; index++) {
		if (strcmp(mock.written[index].type, type) == 0)
			return &mock.written[index];
	}

	/* Type was not present in the last write. */
	return NULL;
}

/* Clears stored written items without altering counters or offered data. */
static void
mock_reset_written(void)
{
	mock.written_count = 0U;
}

/* Clears all offered clipboard forms. */
static void
mock_offer_clear(void)
{
	mock.offered_count = 0U;
}

/* Adds one offered MIME form for subsequent clipboard reads. */
static void
mock_offer_add(
	const char *type,
	const char *text)
{
	size_t length;

	/* Stores the type and bytes within table bounds. */
	if (mock.offered_count >= FORMS_MAX)
		return;
	snprintf(mock.offered[mock.offered_count].type, sizeof(mock.offered[0].type), "%s", type);
	length = strlen(text);
	if (length >= DATA_MAX)
		length = DATA_MAX - 1U;
	memcpy(mock.offered[mock.offered_count].data, text, length);
	mock.offered[mock.offered_count].data[length] = '\0';
	mock.offered[mock.offered_count].length = length;
	mock.offered_count++;
}

/* Answers the currently pending deferred clipboard read with the offered forms or an error. */
static void
mock_answer_pending(
	int error)
{
	struct browser_clipboard_item reply[FORMS_MAX];
	size_t reply_count;
	size_t index;
	size_t offered_index;
	uint64_t id;

	/* Nothing pending to answer. */
	if (mock.pending_id == 0U)
		return;
	id = mock.pending_id;
	mock.pending_id = 0U;
	if (error != 0) {
		(void)browser_view_clipboard_answer(view, id, error, NULL, 0U);
		return;
	}

	/* Supplies only the types requested in the read. */
	reply_count = 0U;
	for (index = 0U; index < mock.last_read_type_count && reply_count < FORMS_MAX; index++) {
		for (offered_index = 0U; offered_index < mock.offered_count; offered_index++) {
			if (strcmp(mock.last_read_types[index], mock.offered[offered_index].type) != 0)
				continue;
			reply[reply_count].type = mock.offered[offered_index].type;
			reply[reply_count].data = mock.offered[offered_index].data;
			reply[reply_count].length = mock.offered[offered_index].length;
			reply_count++;
			break;
		}
	}
	(void)browser_view_clipboard_answer(view, id, 0, reply, reply_count);
}

/* Clicks at a point in view coordinates and pumps until settled. */
static void
click(
	float x,
	float y)
{
	click_no_pump(x, y);
	pump(REST_MS);
}

/* Queues a primary button click without pumping between calls. */
static void
click_no_pump(
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 0, 0U);
}

/* Presses and releases a key and pumps for processing. */
static void
send_key(
	const char *key,
	const char *code,
	const char *text,
	uint32_t modifiers)
{
	send_key_no_pump(key, code, text, modifiers);
	pump(REST_MS);
}

/* Queues a keydown and keyup pair without pumping. */
static void
send_key_no_pump(
	const char *key,
	const char *code,
	const char *text,
	uint32_t modifiers)
{
	(void)browser_view_key(view, key, code, text, 1, 0, modifiers);
	(void)browser_view_key(view, key, code, NULL, 0, 0, modifiers);
}

/* Triggers the frame's F2 state dump and waits for the line to appear in console_log. */
static void
probe_frame(
	size_t *mark)
{
	int arrived;

	/* Marks the current log end, triggers F2 inside the focused frame, and waits. */
	*mark = console_used;
	send_key_no_pump("F2", "F2", NULL, 0U);
	arrived = wait_log(*mark, "F STATE ", WAIT_MS);
	check("probe-frame-state", arrived);
}

/* Resets the cross-origin frame's controls via F3. */
static void
reset_frame(void)
{
	size_t mark;
	int arrived;

	/* Focuses the frame input first so F3 reaches the frame. */
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F3", "F3", NULL, 0U);
	arrived = wait_log(mark, "F RESET", WAIT_MS);
	check("reset-frame", arrived);
	pump(REST_MS);
}

/* Empties the cross-origin frame's editable controls via F4. */
static void
clear_frame(void)
{
	size_t mark;
	int arrived;

	/* Focuses the frame input first so F4 reaches the frame. */
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F4", "F4", NULL, 0U);
	arrived = wait_log(mark, "F CLEARED", WAIT_MS);
	check("clear-frame", arrived);
	pump(REST_MS);
}

/* Suite 1: Ctrl+A in input, textarea, contenteditable, and non-control frame document. */
static void
test_select_all(void)
{
	const struct mock_form *plain;
	size_t mark;
	unsigned writes_before;
	int got_write;
	int got_top;

	/* Input: Ctrl+A then typing 'Z' replaces the whole value. */
	reset_frame();
	click(40.0f, 90.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("Z", "KeyZ", "Z", 0U);
	probe_frame(&mark);
	check("s1-input-select-all-replace", strstr(console_log + mark, "inp=\"Z\"") != NULL);

	/* Textarea: Ctrl+A then typing 'Q' replaces both lines. */
	click(40.0f, 145.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("Q", "KeyQ", "Q", 0U);
	probe_frame(&mark);
	check("s1-textarea-select-all-replace", strstr(console_log + mark, "ta=\"Q\"") != NULL);

	/* Contenteditable: Ctrl+A then typing 'E' replaces its contents. */
	click(40.0f, 185.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("E", "KeyE", "E", 0U);
	probe_frame(&mark);
	check("s1-contenteditable-select-all-replace", strstr(console_log + mark, "ce_text=\"E\"") != NULL);

	/* Non-control text in the frame: Ctrl+A selects the frame document, not the main document. */
	reset_frame();
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 265.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("c", "KeyC", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s1-doc-select-all-write", got_write);
	plain = mock_find_written("text/plain");
	check("s1-doc-select-all-contains-frame-text",
	      plain != NULL && strstr(plain->data, "frame document text") != NULL);
	check("s1-doc-select-all-excludes-main-text",
	      plain != NULL && strstr(plain->data, "main document text") == NULL);

	/* Verifies the main document's selection remained empty. */
	mark = console_used;
	click(340.0f, 45.0f);
	got_top = wait_log(mark, "T SEL=\"\"", WAIT_MS);
	check("s1-main-document-unselected", got_top);
}

/* Suite 2: Ctrl+C, Ctrl+Insert, Copy key (plain + html), and password refusal. */
static void
test_copy(void)
{
	const struct mock_form *plain;
	const struct mock_form *html;
	unsigned writes_before;
	int got_write;

	/* Contenteditable: Ctrl+A then Ctrl+C delivers both text/plain and text/html. */
	reset_frame();
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 185.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("c", "KeyC", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s2-ce-copy-write", got_write);
	plain = mock_find_written("text/plain");
	html = mock_find_written("text/html");
	check("s2-ce-copy-plain", plain != NULL && strcmp(plain->data, "bold text") == 0);
	check("s2-ce-copy-html",
	      html != NULL &&
	      strstr(html->data, "<b") != NULL &&
	      strstr(html->data, "</b>") != NULL &&
	      strstr(html->data, "bold") != NULL);

	/* Ctrl+Insert copies input text. */
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 90.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("Insert", "Insert", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s2-ctrl-insert-write", got_write);
	plain = mock_find_written("text/plain");
	check("s2-ctrl-insert-plain", plain != NULL && strcmp(plain->data, "hello world") == 0);

	/* Named Copy key copies input text. */
	mock_reset_written();
	writes_before = mock.writes;
	send_key("Copy", "Copy", NULL, 0U);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s2-copy-key-write", got_write);
	plain = mock_find_written("text/plain");
	check("s2-copy-key-plain", plain != NULL && strcmp(plain->data, "hello world") == 0);

	/* Password field: Ctrl+A then Ctrl+C must not deliver anything to the clipboard. */
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 215.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("c", "KeyC", NULL, BROWSER_MOD_CTRL);
	pump(REST_MS);
	check("s2-password-no-write", mock.writes == writes_before);
}

/* Suite 3: Ctrl+X, Shift+Delete, readOnly refusal, and Ctrl+Z undo. */
static void
test_cut(void)
{
	const struct mock_form *plain;
	const struct mock_form *html;
	size_t mark;
	unsigned writes_before;
	int got_write;

	/* Input: Ctrl+A then Ctrl+X removes text, writes to clipboard, and Ctrl+Z restores it. */
	reset_frame();
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 90.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s3-input-cut-write", got_write);
	plain = mock_find_written("text/plain");
	check("s3-input-cut-plain", plain != NULL && strcmp(plain->data, "hello world") == 0);
	probe_frame(&mark);
	check("s3-input-cut-cleared", strstr(console_log + mark, "inp=\"\"") != NULL);

	/* Ctrl+Z restores the cut text in the input. */
	send_key("z", "KeyZ", NULL, BROWSER_MOD_CTRL);
	probe_frame(&mark);
	check("s3-input-cut-undo", strstr(console_log + mark, "inp=\"hello world\"") != NULL);

	/* Shift+Delete also cuts the input selection. */
	mock_reset_written();
	writes_before = mock.writes;
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("Delete", "Delete", NULL, BROWSER_MOD_SHIFT);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s3-shift-delete-write", got_write);
	probe_frame(&mark);
	check("s3-shift-delete-cleared", strstr(console_log + mark, "inp=\"\"") != NULL);

	/* Contenteditable: Ctrl+A then Ctrl+X sends plain and html and clears content. */
	reset_frame();
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 185.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s3-ce-cut-write", got_write);
	plain = mock_find_written("text/plain");
	html = mock_find_written("text/html");
	check("s3-ce-cut-plain", plain != NULL && strcmp(plain->data, "bold text") == 0);
	check("s3-ce-cut-html", html != NULL && strstr(html->data, "<b") != NULL && strstr(html->data, "bold") != NULL);
	probe_frame(&mark);
	check("s3-ce-cut-cleared", strstr(console_log + mark, "ce_text=\"\"") != NULL);

	/* Textarea: Ctrl+A then Ctrl+X clears text, writes to clipboard, and Ctrl+Z restores it. */
	reset_frame();
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 145.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s3-ta-cut-write", got_write);
	probe_frame(&mark);
	check("s3-ta-cut-cleared", strstr(console_log + mark, "ta=\"\"") != NULL);
	send_key("z", "KeyZ", NULL, BROWSER_MOD_CTRL);
	probe_frame(&mark);
	check("s3-ta-cut-undo", strstr(console_log + mark, "ta=\"line1\\nline2\"") != NULL);

	/* Named Cut key cuts the textarea selection. */
	mock_reset_written();
	writes_before = mock.writes;
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("Cut", "Cut", NULL, 0U);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s3-cut-key-write", got_write);
	probe_frame(&mark);
	check("s3-cut-key-cleared", strstr(console_log + mark, "ta=\"\"") != NULL);

	/* Read-only input: Ctrl+A then Ctrl+X leaves the value intact and writes nothing. */
	mock_reset_written();
	writes_before = mock.writes;
	click(40.0f, 240.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	pump(REST_MS);
	check("s3-readonly-no-write", mock.writes == writes_before);
	probe_frame(&mark);
	check("s3-readonly-unchanged", strstr(console_log + mark, "ro=\"locked\"") != NULL);
}

/* Suite 4: Immediate-answer paste in input, textarea, contenteditable, Ctrl+Shift+V, and preventDefault listener. */
static void
test_paste_immediate(void)
{
	size_t mark;
	unsigned reads_before;
	int got_read;
	int got_prevent;

	/* Configures immediate clipboard responses offering both HTML and plain text. */
	mock.mode = MOCK_READ_IMMEDIATE;
	mock_offer_clear();
	mock_offer_add("text/html", "<i>rich</i>");
	mock_offer_add("text/plain", "plain");

	/* Input: Ctrl+V pastes plain text. */
	clear_frame();
	reads_before = mock.reads;
	click(40.0f, 90.0f);
	send_key("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s4-input-paste-read", got_read);
	probe_frame(&mark);
	check("s4-input-paste-value", strstr(console_log + mark, "inp=\"plain\"") != NULL);

	/* Textarea: Shift+Insert pastes plain text. */
	reads_before = mock.reads;
	click(40.0f, 145.0f);
	send_key("Insert", "Insert", NULL, BROWSER_MOD_SHIFT);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s4-textarea-shift-insert-read", got_read);
	probe_frame(&mark);
	check("s4-textarea-shift-insert-value", strstr(console_log + mark, "ta=\"plain\"") != NULL);

	/* Named Paste key pastes plain text into the input. */
	clear_frame();
	reads_before = mock.reads;
	click(40.0f, 90.0f);
	send_key("Paste", "Paste", NULL, 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s4-paste-key-read", got_read);
	probe_frame(&mark);
	check("s4-paste-key-value", strstr(console_log + mark, "inp=\"plain\"") != NULL);

	/* Contenteditable: Ctrl+V pastes rich HTML. */
	reads_before = mock.reads;
	click(40.0f, 185.0f);
	send_key("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s4-ce-paste-html-read", got_read);
	probe_frame(&mark);
	check("s4-ce-paste-html-value",
	      strstr(console_log + mark, "ce_text=\"rich\"") != NULL &&
	      strstr(console_log + mark, "ce_html=\"<i>rich</i>\"") != NULL);

	/* Contenteditable: Ctrl+Shift+V requests plain text only and inserts no HTML tag. */
	clear_frame();
	reads_before = mock.reads;
	click(40.0f, 185.0f);
	send_key("V", "KeyV", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s4-ce-plain-paste-read", got_read);
	check("s4-ce-plain-paste-asked-plain-only",
	      mock.last_read_type_count == 1U && strcmp(mock.last_read_types[0], "text/plain") == 0);
	probe_frame(&mark);
	check("s4-ce-plain-paste-value",
	      strstr(console_log + mark, "ce_text=\"plain\"") != NULL &&
	      strstr(console_log + mark, "<i>") == NULL);

	/* Paste listener calling preventDefault receives clipboardData and suppresses insertion. */
	reset_frame();
	reads_before = mock.reads;
	mark = console_used;
	click(160.0f, 290.0f);
	send_key("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s4-prevent-paste-read", got_read);
	got_prevent = wait_log(mark, "F PASTE_PREVENT plain=\"plain\"", CLIP_WAIT_MS);
	check("s4-prevent-paste-event", got_prevent);
	probe_frame(&mark);
	check("s4-prevent-paste-value-kept", strstr(console_log + mark, "pbox=\"keep\"") != NULL);
}

/* Suite 5: Deferred-answer paste preserves order of subsequent keys, Enter, mouse presses, and drops presses whose target changed. */
static void
test_paste_deferred(void)
{
	size_t mark;
	uint64_t session;
	unsigned reads_before;
	int got_read;
	int arrived;

	/* Deferred mode: paste waits until mock_answer_pending is invoked. */
	mock.mode = MOCK_READ_DEFERRED;
	mock_offer_clear();
	mock_offer_add("text/plain", "PASTE");

	/* Textarea: Ctrl+V followed immediately by 'x', Enter, 'y' must yield "PASTEx\ny". */
	clear_frame();
	click(40.0f, 145.0f);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("x", "KeyX", "x", 0U);
	send_key_no_pump("Enter", "Enter", NULL, 0U);
	send_key_no_pump("y", "KeyY", "y", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-deferred-keys-read", got_read);
	pump(150.0);

	/* Answers the deferred read and checks the resulting order. */
	mock_answer_pending(0);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-deferred-keys-order", strstr(console_log + mark, "ta=\"PASTEx\\ny\"") != NULL);

	/* Mouse press while paste waits: Ctrl+V in inp, then click inp2 and type 'm'. */
	clear_frame();
	mock_offer_clear();
	mock_offer_add("text/plain", "FIRST");
	click(40.0f, 90.0f);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	click_no_pump(40.0f, 115.0f);
	send_key_no_pump("m", "KeyM", "m", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-deferred-press-read", got_read);
	pump(150.0);

	/* Answers the deferred read: FIRST lands in inp, and the held press moves 'm' to inp2. */
	mock_answer_pending(0);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-deferred-press-order",
	      strstr(console_log + mark, "inp=\"FIRST\"") != NULL &&
	      strstr(console_log + mark, "inp2=\"m\"") != NULL);

	/* IME text commit queued behind a deferred paste preserves order and updates text_done on drain. */
	clear_frame();
	mock_offer_clear();
	mock_offer_add("text/plain", "CLIP");
	click(40.0f, 90.0f);
	pump(REST_MS);
	reads_before = mock.reads;
	session = browser_view_text_session(view);
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	(void)browser_view_commit_text_in(view, session, "IME", 0U, 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-deferred-ime-read", got_read);
	pump(150.0);
	mock_answer_pending(0);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-deferred-ime-order", strstr(console_log + mark, "inp=\"CLIPIME\"") != NULL);

	/* Held mouse click on an element replaced before drain is dropped along with its release and trailing key. */
	clear_frame();
	mock_offer_clear();
	mock_offer_add("text/plain", "PASTE");
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F7", "F7", NULL, 0U);
	arrived = wait_log(mark, "F SWAP_ARMED", WAIT_MS);
	check("s5-held-click-swap-armed", arrived);
	pump(100.0);
	reads_before = mock.reads;
	mark = console_used;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-held-click-swap-read", got_read);
	click_no_pump(295.0f, 95.0f);
	send_key_no_pump("q", "KeyQ", "q", 0U);
	pump(150.0);
	mock_answer_pending(0);
	arrived = wait_log(mark, "F SWAPPED", CLIP_WAIT_MS);
	check("s5-held-click-swapped", arrived);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-held-click-changed-dropped",
	      strstr(console_log + mark, "sw_a=0") != NULL &&
	      strstr(console_log + mark, "sw_b=0") != NULL);
	check("s5-held-click-astray-key-dropped",
	      strstr(console_log + mark, "inp=\"PASTE\"") != NULL);

	/* Held touch tap on an element replaced before drain is also dropped along with its trailing key. */
	clear_frame();
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F7", "F7", NULL, 0U);
	arrived = wait_log(mark, "F SWAP_ARMED", WAIT_MS);
	check("s5-held-tap-swap-armed", arrived);
	pump(100.0);
	reads_before = mock.reads;
	mark = console_used;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-held-tap-swap-read", got_read);
	(void)browser_view_touch_tap(view, 1U, 295.0f, 95.0f, 0, 0U);
	send_key_no_pump("q", "KeyQ", "q", 0U);
	pump(150.0);
	mock_answer_pending(0);
	arrived = wait_log(mark, "F SWAPPED", CLIP_WAIT_MS);
	check("s5-held-tap-swapped", arrived);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-held-tap-changed-dropped",
	      strstr(console_log + mark, "sw_a=0") != NULL &&
	      strstr(console_log + mark, "sw_b=0") != NULL &&
	      strstr(console_log + mark, "inp=\"PASTE\"") != NULL);

	/* Held mouse click on an element that stays in place still runs when drained. */
	clear_frame();
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F8", "F8", NULL, 0U);
	arrived = wait_log(mark, "F SWAP_RESET", WAIT_MS);
	check("s5-held-click-same-reset", arrived);
	pump(100.0);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-held-click-same-read", got_read);
	click_no_pump(295.0f, 95.0f);
	pump(150.0);
	mock_answer_pending(0);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-held-click-same-ran",
	      strstr(console_log + mark, "sw_a=1") != NULL &&
	      strstr(console_log + mark, "sw_b=0") != NULL &&
	      strstr(console_log + mark, "inp=\"PASTE\"") != NULL);

	/* A subsequent held click on an unchanged element clears astray so keys after it run. */
	clear_frame();
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F7", "F7", NULL, 0U);
	arrived = wait_log(mark, "F SWAP_ARMED", WAIT_MS);
	check("s5-held-click-recover-armed", arrived);
	pump(100.0);
	reads_before = mock.reads;
	mark = console_used;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s5-held-click-recover-read", got_read);
	click_no_pump(295.0f, 95.0f);
	send_key_no_pump("q", "KeyQ", "q", 0U);
	click_no_pump(40.0f, 115.0f);
	send_key_no_pump("w", "KeyW", "w", 0U);
	pump(150.0);
	mock_answer_pending(0);
	arrived = wait_log(mark, "F SWAPPED", CLIP_WAIT_MS);
	check("s5-held-click-recover-swapped", arrived);
	pump(REST_MS);
	probe_frame(&mark);
	check("s5-held-click-recover-state",
	      strstr(console_log + mark, "sw_a=0") != NULL &&
	      strstr(console_log + mark, "sw_b=0") != NULL &&
	      strstr(console_log + mark, "inp=\"PASTE\"") != NULL &&
	      strstr(console_log + mark, "inp2=\"w\"") != NULL);

	/* Restores immediate mode for subsequent suites. */
	mock.mode = MOCK_READ_IMMEDIATE;
}

/* Suite 6: Silent program causes timeout cancellation, shares the deadline across held pastes, and drops repeats until a fresh press. */
static void
test_paste_timeout(void)
{
	size_t mark;
	double started;
	double main_started;
	double main_elapsed;
	double frame_started;
	double frame_elapsed;
	double shared_started;
	double shared_elapsed;
	unsigned reads_before;
	unsigned cancels_before;
	int index;
	int got_read;
	int got_cancel;
	int main_got;
	int frame_got;
	int shared_got;

	/* Configures silent mode where reads are never answered. */
	mock.mode = MOCK_READ_SILENT;
	clear_frame();
	click(40.0f, 90.0f);
	reads_before = mock.reads;
	cancels_before = mock.cancels;
	started = now_ms();
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("a", "KeyA", "a", 0U);
	send_key_no_pump("b", "KeyB", "b", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s6-silent-read-sent", got_read);

	/* Waits past the clipboard timeout for cancellation and held-key drain. */
	got_cancel = wait_cancels(cancels_before + 1U, 4500.0);
	check("s6-silent-read-canceled", got_cancel);
	check("s6-silent-waited-timeout", now_ms() - started >= 1500.0);
	pump(REST_MS);
	probe_frame(&mark);
	check("s6-silent-keys-flushed", strstr(console_log + mark, "inp=\"ab\"") != NULL);

	/* Measures 5x Ctrl+V + '!' on the main page under a silent program as the reference wait time. */
	click(40.0f, 20.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("Backspace", "Backspace", NULL, 0U);
	reads_before = mock.reads;
	cancels_before = mock.cancels;
	mark = console_used;
	main_started = now_ms();
	for (index = 0; index < 5; index++)
		send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("!", "Digit1", "!", 0U);
	main_got = wait_log(mark, "T GOT_BANG", 12000.0);
	main_elapsed = now_ms() - main_started;
	got_cancel = wait_cancels(cancels_before + 1U, 1500.0);
	pump(REST_MS);
	check("s6-main-5paste-delivered", main_got);
	check("s6-main-5paste-one-read", mock.reads == reads_before + 1U);
	check("s6-main-5paste-one-cancel", got_cancel && mock.cancels == cancels_before + 1U);
	check("s6-main-5paste-elapsed", main_elapsed >= 1500.0 && main_elapsed < 4500.0);

	/* Verifies 5x Ctrl+V + '!' in the cross-origin frame finishes in one wait window like the main page. */
	clear_frame();
	click(40.0f, 90.0f);
	reads_before = mock.reads;
	cancels_before = mock.cancels;
	mark = console_used;
	frame_started = now_ms();
	for (index = 0; index < 5; index++)
		send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("!", "Digit1", "!", 0U);
	frame_got = wait_log(mark, "F GOT_BANG", 12500.0);
	frame_elapsed = now_ms() - frame_started;
	got_cancel = wait_cancels(cancels_before + 1U, 1500.0);
	pump(REST_MS);
	check("s6-frame-5paste-delivered", frame_got);
	check("s6-frame-5paste-one-read", mock.reads == reads_before + 1U);
	check("s6-frame-5paste-one-cancel", got_cancel && mock.cancels == cancels_before + 1U);
	check("s6-frame-5paste-comparable-time",
	      frame_elapsed >= 1500.0 && frame_elapsed < 4500.0 && frame_elapsed <= main_elapsed + 1500.0);

	/* Verifies a key repeat after timeout does not ask the program again. */
	reads_before = mock.reads;
	(void)browser_view_key(view, "v", "KeyV", NULL, 1, 1, BROWSER_MOD_CTRL);
	(void)browser_view_key(view, "v", "KeyV", NULL, 0, 0, BROWSER_MOD_CTRL);
	pump(REST_MS);
	check("s6-frame-repeat-after-lost-dropped", mock.reads == reads_before);

	/* Verifies a fresh non-repeat press outside a drain clears lost and resumes pasting. */
	mock.mode = MOCK_READ_IMMEDIATE;
	mock_offer_clear();
	mock_offer_add("text/plain", "RECOVER");
	reads_before = mock.reads;
	send_key("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s6-frame-fresh-press-recovers-read", got_read);
	probe_frame(&mark);
	check("s6-frame-fresh-press-recovers-value", strstr(console_log + mark, "inp=\"!RECOVER\"") != NULL);

	/* Verifies a second paste started during drain reuses the first paste's remaining deadline. */
	clear_frame();
	click(40.0f, 90.0f);
	mock.mode = MOCK_READ_DEFERRED;
	mock_offer_clear();
	mock_offer_add("text/plain", "ONE");
	reads_before = mock.reads;
	cancels_before = mock.cancels;
	mark = console_used;
	shared_started = now_ms();
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("!", "Digit1", "!", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s6-shared-first-read", got_read);
	pump(1000.0);
	mock.mode = MOCK_READ_SILENT;
	mock_answer_pending(0);
	got_read = wait_reads(reads_before + 2U, CLIP_WAIT_MS);
	check("s6-shared-second-read", got_read);
	shared_got = wait_log(mark, "F GOT_ONE_BANG", 4500.0);
	shared_elapsed = now_ms() - shared_started;
	got_cancel = wait_cancels(cancels_before + 1U, 1500.0);
	check("s6-shared-delivered", shared_got);
	check("s6-shared-reused-deadline", shared_elapsed >= 1500.0 && shared_elapsed < 2800.0);
	check("s6-shared-second-canceled", got_cancel);

	/* Restores immediate mode. */
	mock.mode = MOCK_READ_IMMEDIATE;
}

/* Suite 7: Lifecycle changes (same-origin nav, cross-origin move, main focus, iframe removal) during a pending paste. */
static void
test_paste_lifecycle(void)
{
	size_t mark;
	unsigned reads_before;
	int got_read;
	int arrived;

	/* Uses deferred mode so every transition interrupts a live pending read with held inputs. */
	mock.mode = MOCK_READ_DEFERRED;
	mock_offer_clear();
	mock_offer_add("text/plain", "LATE");

	/* 7a: Frame navigates to another same-origin page while paste and inputs wait. */
	clear_frame();
	click(40.0f, 90.0f);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("k", "KeyK", "k", 0U);
	click_no_pump(40.0f, 115.0f);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s7a-nav-read", got_read);
	mark = console_used;
	click(45.0f, 45.0f);
	arrived = wait_log(mark, "O READY", WAIT_MS);
	check("s7a-nav-loaded", arrived);
	mock_answer_pending(0);
	pump(REST_MS);

	/* Verifies the new page in the frame responds cleanly after the late answer. */
	click(200.0f, 90.0f);
	send_key("x", "KeyX", "x", 0U);
	mark = console_used;
	send_key_no_pump("F2", "F2", NULL, 0U);
	arrived = wait_log(mark, "O STATE alt=\"altx\"", WAIT_MS);
	check("s7a-nav-usable", arrived);

	/* 7b: Starts a pending paste in other.html, then moves the frame to a third origin. */
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("k", "KeyK", "k", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s7b-cross-read", got_read);
	mark = console_used;
	click(120.0f, 45.0f);
	arrived = wait_log(mark, "H READY", WAIT_MS);
	check("s7b-cross-loaded", arrived);
	mock_answer_pending(0);
	pump(REST_MS);

	/* 7c: Recreates primary frame, starts a pending paste, then moves focus to the main page. */
	mark = console_used;
	click(270.0f, 45.0f);
	arrived = wait_log(mark, "F READY", WAIT_MS);
	check("s7c-recreate-ready", arrived);
	pump(REST_MS);
	clear_frame();
	click(40.0f, 90.0f);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s7c-blur-read", got_read);
	click(40.0f, 20.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("W", "KeyW", "W", 0U);
	mock_answer_pending(0);
	pump(REST_MS);
	mark = console_used;
	send_key_no_pump("F5", "F5", NULL, 0U);
	arrived = wait_log(mark, "T STATE topinp=\"W\"", WAIT_MS);
	check("s7c-main-kept-input", arrived);
	click(40.0f, 90.0f);
	probe_frame(&mark);
	check("s7c-frame-did-not-paste-unfocused", strstr(console_log + mark, "inp=\"\"") != NULL);

	/* 7d: Starts a pending paste, removes the iframe from DOM, then delivers the late answer. */
	click(40.0f, 90.0f);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("q", "KeyQ", "q", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s7d-remove-read", got_read);
	mark = console_used;
	click(195.0f, 45.0f);
	arrived = wait_log(mark, "T REMOVED", WAIT_MS);
	check("s7d-removed", arrived);
	mock_answer_pending(0);
	pump(REST_MS);

	/* Recreates the primary frame for the remaining suites. */
	mark = console_used;
	click(270.0f, 45.0f);
	arrived = wait_log(mark, "F READY", WAIT_MS);
	check("s7-restore-frame", arrived);
	pump(REST_MS);
	mock.mode = MOCK_READ_IMMEDIATE;
}

/* Suite 8: keydown preventDefault suppresses clipboard shortcuts, and navigator.clipboard.readText stays denied. */
static void
test_prevent_and_api(void)
{
	size_t mark;
	unsigned writes_before;
	unsigned reads_before;
	unsigned asks_before;
	int toggled;
	int rejected;

	/* Enables keydown preventDefault on clipboard shortcuts inside the frame. */
	mock.mode = MOCK_READ_IMMEDIATE;
	mock_offer_clear();
	mock_offer_add("text/plain", "SHOULD_NOT_PASTE");
	reset_frame();
	click(40.0f, 90.0f);
	mark = console_used;
	send_key_no_pump("F6", "F6", NULL, 0U);
	toggled = wait_log(mark, "F BLOCK=1", WAIT_MS);
	check("s8-block-enabled", toggled);

	/* Ctrl+A, Ctrl+C, Ctrl+X, and Ctrl+V must all do nothing when keydown is canceled. */
	writes_before = mock.writes;
	reads_before = mock.reads;
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("c", "KeyC", NULL, BROWSER_MOD_CTRL);
	send_key("x", "KeyX", NULL, BROWSER_MOD_CTRL);
	send_key("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	pump(REST_MS);
	check("s8-keydown-prevent-no-write", mock.writes == writes_before);
	check("s8-keydown-prevent-no-read", mock.reads == reads_before);
	probe_frame(&mark);
	check("s8-keydown-prevent-value-intact", strstr(console_log + mark, "inp=\"hello world\"") != NULL);

	/* Disables blocking again. */
	mark = console_used;
	send_key_no_pump("F6", "F6", NULL, 0U);
	toggled = wait_log(mark, "F BLOCK=0", WAIT_MS);
	check("s8-block-disabled", toggled);

	/* Clicking the readText button inside the cross-origin frame rejects without prompting the program. */
	asks_before = mock.ask_reads;
	reads_before = mock.reads;
	mark = console_used;
	click(60.0f, 290.0f);
	rejected = wait_log(mark, "F READTEXT_REJECTED", WAIT_MS);
	check("s8-readtext-rejected", rejected);
	check("s8-readtext-no-program-ask", mock.ask_reads == asks_before && mock.reads == reads_before);
}

/* Suite 9: Main page copy, cut, and immediate/deferred paste remain intact. */
static void
test_main_page(void)
{
	const struct mock_form *plain;
	size_t mark;
	unsigned writes_before;
	unsigned reads_before;
	int got_write;
	int got_read;
	int arrived;

	/* Selects all and copies from the main page's input. */
	mock.mode = MOCK_READ_IMMEDIATE;
	click(40.0f, 20.0f);
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("T", "KeyT", "T", 0U);
	send_key("O", "KeyO", "O", 0U);
	send_key("P", "KeyP", "P", 0U);
	mock_reset_written();
	writes_before = mock.writes;
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	send_key("c", "KeyC", NULL, BROWSER_MOD_CTRL);
	got_write = wait_writes(writes_before + 1U, CLIP_WAIT_MS);
	check("s9-main-copy-write", got_write);
	plain = mock_find_written("text/plain");
	check("s9-main-copy-plain", plain != NULL && strcmp(plain->data, "TOP") == 0);

	/* Pastes into the main page's input in deferred mode with a trailing key. */
	mock.mode = MOCK_READ_DEFERRED;
	mock_offer_clear();
	mock_offer_add("text/plain", "MAIN");
	send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
	reads_before = mock.reads;
	send_key_no_pump("v", "KeyV", NULL, BROWSER_MOD_CTRL);
	send_key_no_pump("z", "KeyZ", "z", 0U);
	got_read = wait_reads(reads_before + 1U, CLIP_WAIT_MS);
	check("s9-main-paste-read", got_read);
	pump(150.0);
	mock_answer_pending(0);
	pump(REST_MS);
	mark = console_used;
	send_key_no_pump("F5", "F5", NULL, 0U);
	arrived = wait_log(mark, "T STATE topinp=\"MAINz\"", WAIT_MS);
	check("s9-main-paste-order", arrived);
	mock.mode = MOCK_READ_IMMEDIATE;
}

/* Creates a threaded test view, loads url, and waits for both the main page and cross-origin frame. */
static int
create_test_view(
	const char *url,
	void *stack_base,
	int with_clipboard)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	int loaded_main;
	int loaded_frame;
	int error;

	/* Configures callbacks for a multi-threaded view. */
	memset(&callbacks, 0, sizeof(callbacks));
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	callbacks.console = console_cb;
	if (with_clipboard)
		callbacks.clipboard = clipboard_cb;

	/* Configures fonts and options, then creates the view. */
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	error = browser_view_create(&options, &view);
	if (error != 0)
		return 0;

	/* Focuses the view and loads the page. */
	(void)browser_view_focus(view, 1);
	clear_log();
	error = browser_view_load(view, url);
	if (error != 0) {
		browser_view_destroy(view);
		view = NULL;
		return 0;
	}

	/* Waits until both the main document and cross-origin iframe report ready. */
	loaded_main = wait_log(0U, "T READY", WAIT_MS);
	loaded_frame = wait_log(0U, "F READY", WAIT_MS);
	if (!loaded_main || !loaded_frame) {
		browser_view_destroy(view);
		view = NULL;
		return 0;
	}

	/* Lets initial layout settle before inputs are sent. */
	pump(100.0);

	/* Succeeded: view is loaded and ready for input. */
	return 1;
}

/* Suite 10: No-clipboard view refuses remote cut, and closing a view right after copy/cut has no data race. */
static void
test_close_after_copy(
	const char *url,
	void *stack_base)
{
	static const unsigned delays_us[] = {
		500U, 1000U, 2000U, 3000U, 5000U, 8000U, 12000U, 20000U
	};
	size_t mark;
	size_t index;
	int burst;
	int ready;
	int all_ready;
	int cut_kept;

	/* Verifies a view without a clipboard callback does not delete selected text on remote Ctrl+X. */
	ready = create_test_view(url, stack_base, 0);
	check("s10-noclip-view-ready", ready);
	if (ready) {
		click(40.0f, 90.0f);
		send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
		send_key("x", "KeyX", NULL, BROWSER_MOD_CTRL);
		probe_frame(&mark);

		/* Confirms the input text remained intact after the refused cut. */
		cut_kept = 0;
		if (strstr(console_log + mark, "inp=\"hello world\"") != NULL)
			cut_kept = 1;
		check("s10-noclip-cut-kept", cut_kept);
		browser_view_destroy(view);
		view = NULL;
	}

	/* Exercises remote copy and cut immediately before browser_view_destroy across varied timings. */
	all_ready = 1;
	mock.mode = MOCK_READ_IMMEDIATE;
	for (index = 0U; index < sizeof(delays_us) / sizeof(delays_us[0]); index++) {
		ready = create_test_view(url, stack_base, 1);
		if (!ready) {
			all_ready = 0;
			break;
		}

		/* Focuses the frame input, selects all, and queues a burst of copies or a cut. */
		click(40.0f, 90.0f);
		send_key("a", "KeyA", NULL, BROWSER_MOD_CTRL);
		if ((index & 1U) == 0U) {
			for (burst = 0; burst < 24; burst++)
				send_key_no_pump("c", "KeyC", NULL, BROWSER_MOD_CTRL);
		} else {
			for (burst = 0; burst < 12; burst++)
				send_key_no_pump("c", "KeyC", NULL, BROWSER_MOD_CTRL);
			send_key_no_pump("x", "KeyX", NULL, BROWSER_MOD_CTRL);
		}

		/* Tears down the view while the frame thread is actively processing the clipboard writes. */
		usleep(delays_us[index]);
		browser_view_destroy(view);
		view = NULL;
	}

	/* Verifies every teardown-race iteration loaded and destroyed cleanly. */
	check("s10-close-after-copy-completed", all_ready);
}
