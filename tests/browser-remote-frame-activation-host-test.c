/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for cross-origin iframe user activation shared with the top-level
 * window (see browser-remote-frame-activation-host-test.sh, which serves the
 * test pages from separate loopback origins).
 *
 * Exercises click and Enter-key activation in a remote iframe, sibling and
 * unclicked isolation, five-second expiry, top-level navigation clearing,
 * single-use consumption across frame and top in both orders, on repeated
 * calls and when both ask at once, and isolation across separate views; that a
 * page hears activation from the time it is shown (while another is loading,
 * or after going back to one), sticky activation across the history,
 * showPicker() and navigator.userActivation; that one press of the mouse opens
 * one window; and a local file asked for.
 *
 *   browser-remote-frame-activation-host-test MAIN_PORT FRAME_PORT THIRD_PORT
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

/* Timing bounds, viewport size, and capture buffer limits. */
#define WAIT_MS		5000.0
#define EXPIRY_WAIT_MS	12000.0
#define REST_MS		250.0
#define VIEW_WIDTH	400
#define VIEW_HEIGHT	300
#define LOG_MAX		65536
#define URL_MAX		512
#define RACE_ROUNDS	400
#define RACE_REST_MS	20.0
#define HOLD_MS		150.0

/* Per-view recorded console output and open_window requests. */
struct view_state {
	struct browser_view *view;
	struct browser_callbacks callbacks;
	char log[LOG_MAX];
	size_t log_used;
	unsigned open_count;
	char last_open_url[URL_MAX];
};

/* Loopback ports of the three distinct origins served by the wrapper script. */
static unsigned main_port;
static unsigned frame_port;
static unsigned third_port;

/* Stack base captured in main for every view created during the run. */
static void *test_stack_base;

/* Shared font paths for test views. */
static struct browser_fonts test_fonts;

/* Counters of checks executed and failures recorded. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *source, const struct browser_clipboard_request *request);
static int open_window_cb(void *context, struct browser_view *source, const struct browser_open_request *request);
static double now_ms(void);
static void check(const char *label, int holds);
static void check_log(const struct view_state *state, const char *label, const char *needle);
static void check_url(const struct view_state *state, const char *label, const char *needle);
static int state_open(struct view_state *state);
static void state_close(struct view_state *state);
static void pump_one(struct view_state *state, double ms);
static int wait_log(struct view_state *state, size_t from, const char *needle, double timeout_ms);
static int wait_log_pair(struct view_state *first, struct view_state *second, struct view_state *target, size_t from, const char *needle, double timeout_ms);
static void click_view(struct view_state *state, float x, float y);
static void press_view(struct view_state *state, float x, float y);
static void hold_view(struct view_state *state, float x, float y);
static void send_key_view(struct view_state *state, const char *key, const char *code, const char *text);
static void format_url(char *buffer, size_t size, unsigned port, const char *path);
static void test_click_activates_top(void);
static void test_key_enter_activates_top(void);
static void test_siblings_not_activated(void);
static void test_message_without_click(void);
static void test_expiry_after_6s(void);
static void test_navigation_clears_activation(void);
static void test_consume_frame_then_top(void);
static void test_consume_top_then_frame(void);
static void test_consume_top_twice(void);
static void test_other_view_isolated(void);
static void test_loading_page_takes_no_activation(void);
static void test_restored_page_takes_no_activation(void);
static void test_sticky_across_history(int clicked);
static void test_both_ask_at_once(void);
static void test_show_picker_after_use(void);
static void test_user_activation_has_been_active(void);
static void test_one_press_one_window_across_frame(void);
static void test_one_press_one_window_in_top(void);
static void test_local_file_uses_activation(void);
static void test_local_file_from_frame(void);

/*
 * Runs every cross-origin frame user activation host test against the three
 * loopback origin ports passed on the command line.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* Captures the stack base before creating any multi-threaded view. */
	test_stack_base = PORTABLE_FRAME_ADDRESS();
	if (argc < 4) {
		fprintf(stderr, "usage: browser-remote-frame-activation-host-test MAIN_PORT FRAME_PORT THIRD_PORT\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Parses the three origin ports supplied by the server harness. */
	main_port = (unsigned)strtoul(argv[1], NULL, 10);
	frame_port = (unsigned)strtoul(argv[2], NULL, 10);
	third_port = (unsigned)strtoul(argv[3], NULL, 10);
	if (main_port == 0U || frame_port == 0U || third_port == 0U) {
		fprintf(stderr, "FAIL: invalid origin ports\n");
		return 2;
	}

	/* Installs the POSIX threading backend required for multi-threaded views. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Sets the local font paths used by every view in this run. */
	memset(&test_fonts, 0, sizeof(test_fonts));
	test_fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	test_fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	test_fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* Runs all activation scenarios in order. */
	test_click_activates_top();
	test_key_enter_activates_top();
	test_siblings_not_activated();
	test_message_without_click();
	test_expiry_after_6s();
	test_navigation_clears_activation();
	test_consume_frame_then_top();
	test_consume_top_then_frame();
	test_consume_top_twice();
	test_other_view_isolated();
	test_loading_page_takes_no_activation();
	test_restored_page_takes_no_activation();
	test_sticky_across_history(1);
	test_sticky_across_history(0);
	test_both_ask_at_once();
	test_show_picker_after_use();
	test_user_activation_has_been_active();
	test_one_press_one_window_across_frame();
	test_one_press_one_window_in_top();
	test_local_file_uses_activation();
	test_local_file_from_frame();

	/* Prints the summary line expected by the wrapper script. */
	printf("browser-remote-frame-activation-host-test: %s (%u of %u failed)\n",
	       failures == 0U ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Appends a console line from a view or any of its frames into that view's buffer. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	struct view_state *state;

	(void)source;
	(void)level;

	/* Keeps the message when space remains in the state's log buffer. */
	state = context;
	if (state->log_used + length + 2U > sizeof(state->log))
		return;
	memcpy(state->log + state->log_used, text, length);
	state->log_used += length;
	state->log[state->log_used++] = '\n';
	state->log[state->log_used] = '\0';
}

/* Accepts clipboard writes immediately so script clipboard checks reflect activation alone. */
static int
clipboard_cb(
	void *context,
	struct browser_view *source,
	const struct browser_clipboard_request *request)
{
	(void)context;

	/* Answers writes immediately with success and ignores cancels. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		(void)browser_view_clipboard_answer(source, request->id, 0, NULL, 0U);
		return 0;
	}
	if (request->operation == BROWSER_CLIPBOARD_CANCEL)
		return 0;

	/* Refuses other clipboard operations in this test. */
	return ENOTSUP;
}

/* Records each new-window request emitted by a view. */
static int
open_window_cb(
	void *context,
	struct browser_view *source,
	const struct browser_open_request *request)
{
	struct view_state *state;

	(void)source;

	/* Counts the request and records its destination URL. */
	state = context;
	state->open_count++;
	snprintf(state->last_open_url,
		 sizeof(state->last_open_url),
		 "%s",
		 request->url != NULL ? request->url : "");

	/* Succeeded: the request was observed. */
	return 0;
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

/* Records one boolean check and prints a diagnostic on failure. */
static void
check(
	const char *label,
	int holds)
{
	/* Counts every check and logs any failure. */
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s\n", label);
}

/* Checks that a view's console log contains needle. */
static void
check_log(
	const struct view_state *state,
	const char *label,
	const char *needle)
{
	const char *found;

	/* Searches the accumulated console output and records the result. */
	found = strstr(state->log, needle);
	check(label, found != NULL);
}

/* Checks that a view's last open_window URL contains needle. */
static void
check_url(
	const struct view_state *state,
	const char *label,
	const char *needle)
{
	const char *found;

	/* Searches the recorded open URL and records the result. */
	found = strstr(state->last_open_url, needle);
	check(label, found != NULL);
}

/* Creates a focused multi-threaded view with console, clipboard, and open_window callbacks. */
static int
state_open(
	struct view_state *state)
{
	struct browser_view_options options;
	int error;

	/* Initializes the state and binds callbacks to it. */
	memset(state, 0, sizeof(*state));
	memset(&options, 0, sizeof(options));
	state->callbacks.context = state;
	state->callbacks.console = console_cb;
	state->callbacks.clipboard = clipboard_cb;
	state->callbacks.open_window = open_window_cb;
	options.version = BROWSER_API_VERSION;
	options.fonts = &test_fonts;
	options.callbacks = &state->callbacks;
	options.stack_base = test_stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;

	/* Creates and focuses the view. */
	error = browser_view_create(&options, &state->view);
	if (error != 0)
		return error;
	(void)browser_view_focus(state->view, 1);

	/* Succeeded: the view is ready. */
	return 0;
}

/* Destroys a test view if it was created. */
static void
state_close(
	struct view_state *state)
{
	/* Releases the underlying view. */
	if (state->view != NULL) {
		browser_view_destroy(state->view);
		state->view = NULL;
	}
}

/* Pumps notifications on one view for the requested duration in milliseconds. */
static void
pump_one(
	struct view_state *state,
	double ms)
{
	double end;

	/* Polls notifications until the deadline passes. */
	end = now_ms() + ms;
	while (now_ms() < end) {
		browser_view_process(state->view);
		usleep(5000);
	}
}

/* Waits until needle appears in state->log starting at offset from. */
static int
wait_log(
	struct view_state *state,
	size_t from,
	const char *needle,
	double timeout_ms)
{
	double end;
	const char *found;

	/* Polls the view until the expected line arrives or timeout elapses. */
	end = now_ms() + timeout_ms;
	for (;;) {
		browser_view_process(state->view);
		if (from <= state->log_used) {
			found = strstr(state->log + from, needle);
			if (found != NULL)
				return 1;
		}
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Pumps two views together until needle appears in target's console log. */
static int
wait_log_pair(
	struct view_state *first,
	struct view_state *second,
	struct view_state *target,
	size_t from,
	const char *needle,
	double timeout_ms)
{
	double end;
	const char *found;

	/* Polls both views so neither stalls while waiting on the target. */
	end = now_ms() + timeout_ms;
	for (;;) {
		browser_view_process(first->view);
		browser_view_process(second->view);
		if (from <= target->log_used) {
			found = strstr(target->log + from, needle);
			if (found != NULL)
				return 1;
		}
		if (now_ms() >= end)
			return 0;
		usleep(5000);
	}
}

/* Sends a primary mouse click at (x, y) in view coordinates. */
static void
click_view(
	struct view_state *state,
	float x,
	float y)
{
	/* Clicks and lets delivery settle. */
	press_view(state, x, y);
	pump_one(state, REST_MS);
}

/* Moves the pointer to (x, y) and presses and releases the primary button there. */
static void
press_view(
	struct view_state *state,
	float x,
	float y)
{
	(void)browser_view_pointer_move(state->view, x, y, 0U);
	(void)browser_view_pointer_button(state->view, x, y, 0, 1, 0U);
	(void)browser_view_pointer_button(state->view, x, y, 0, 0, 0U);
}

/* Presses the primary button at (x, y), holds it for a while, then releases it and lets delivery settle. */
static void
hold_view(
	struct view_state *state,
	float x,
	float y)
{
	/* The release comes well after what the press set going has been answered. */
	(void)browser_view_pointer_move(state->view, x, y, 0U);
	(void)browser_view_pointer_button(state->view, x, y, 0, 1, 0U);
	pump_one(state, HOLD_MS);
	(void)browser_view_pointer_button(state->view, x, y, 0, 0, 0U);
	pump_one(state, REST_MS);
}

/* Presses and releases a key on the view. */
static void
send_key_view(
	struct view_state *state,
	const char *key,
	const char *code,
	const char *text)
{
	/* Sends keydown and keyup and lets delivery settle. */
	(void)browser_view_key(state->view, key, code, text, 1, 0, 0U);
	(void)browser_view_key(state->view, key, code, NULL, 0, 0, 0U);
	pump_one(state, REST_MS);
}

/* Formats a loopback HTTP URL for the given port and path. */
static void
format_url(
	char *buffer,
	size_t size,
	unsigned port,
	const char *path)
{
	/* Builds the full loopback URL. */
	snprintf(buffer, size, "http://127.0.0.1:%u/%s", port, path);
}

/* Checks that clicking a cross-origin iframe activates the top-level window. */
static void
test_click_activates_top(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Opens a fresh view and loads the click-activation test page. */
	error = state_open(&state);
	check("click-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "click.html");
	error = browser_view_load(state.view, url);
	check("click-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("click-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the button inside the cross-origin iframe and waits for top's report. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "CLICK DONE", WAIT_MS);
	check("click-done", done);
	pump_one(&state, REST_MS);

	/* Top should observe transient activation for clipboard and open exactly one window. */
	check_log(&state, "click-top-clipboard-ok", "CLICK CLIP_OK");
	check("click-top-open-count", state.open_count == 1U);
	check_url(&state, "click-top-open-url", "from=click");
	state_close(&state);
}

/* Checks that pressing Enter in a focused cross-origin iframe activates the top-level window. */
static void
test_key_enter_activates_top(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Opens a fresh view and loads the Enter-key activation test page. */
	error = state_open(&state);
	check("key-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "key.html");
	error = browser_view_load(state.view, url);
	check("key-load", error == 0);
	ready = wait_log(&state, 0U, "KEY FOCUSED", WAIT_MS);
	check("key-focused", ready);
	pump_one(&state, REST_MS);

	/* Confirms top was not activated merely by programmatic focus before Enter. */
	check_log(&state, "key-before-inactive", "KEY BEFORE_DENIED");

	/* Presses Enter in the focused cross-origin iframe and waits for top's report. */
	send_key_view(&state, "Enter", "Enter", "\r");
	done = wait_log(&state, 0U, "KEY DONE", WAIT_MS);
	check("key-done", done);
	pump_one(&state, REST_MS);

	/* Top should observe transient activation and open exactly one window. */
	check_log(&state, "key-top-clipboard-ok", "KEY CLIP_OK");
	check("key-top-open-count", state.open_count == 1U);
	check_url(&state, "key-top-open-url", "from=key");
	state_close(&state);
}

/* Checks that clicking one iframe does not activate sibling cross-origin or same-origin iframes. */
static void
test_siblings_not_activated(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Opens a fresh view with one clicked iframe and three unclicked siblings. */
	error = state_open(&state);
	check("siblings-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "siblings.html");
	error = browser_view_load(state.view, url);
	check("siblings-load", error == 0);
	ready = wait_log(&state, 0U, "SIB ALL_READY", WAIT_MS);
	check("siblings-all-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the first cross-origin iframe and waits for every sibling probe and top's check. */
	click_view(&state, 75.0f, 40.0f);
	done = wait_log(&state, 0U, "SIB ALL_DONE", WAIT_MS);
	check("siblings-all-done", done);
	pump_one(&state, REST_MS);

	/* None of the unclicked siblings may be active or open a window, while top is active. */
	check_log(&state, "sibling-cross-inactive", "SIB cross INACTIVE NotAllowedError");
	check_log(&state, "sibling-same-cluster-inactive", "SIB same_cluster INACTIVE NotAllowedError");
	check_log(&state, "sibling-same-top-inactive", "SIB same_top INACTIVE NotAllowedError");
	check("sibling-open-count-zero", state.open_count == 0U);
	check_log(&state, "sibling-top-still-active", "SIB TOP_OK");
	state_close(&state);
}

/* Checks that posting a message without user input does not activate the top-level window. */
static void
test_message_without_click(void)
{
	struct view_state state;
	char url[URL_MAX];
	int done;
	int error;

	/* Loads a page whose cross-origin iframe posts a message immediately on load. */
	error = state_open(&state);
	check("noclick-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "noclick.html");
	error = browser_view_load(state.view, url);
	check("noclick-load", error == 0);
	done = wait_log(&state, 0U, "NOCLICK DONE", WAIT_MS);
	check("noclick-done", done);
	pump_one(&state, REST_MS);

	/* Top must remain inactive and refuse to open a window. */
	check_log(&state, "noclick-clipboard-denied", "NOCLICK CLIP_DENIED");
	check("noclick-open-count-zero", state.open_count == 0U);
	state_close(&state);
}

/* Checks that transient activation given by a cross-origin iframe expires after six seconds. */
static void
test_expiry_after_6s(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int now_ok;
	int done;
	int error;

	/* Loads the expiry page and waits for the iframe to be ready. */
	error = state_open(&state);
	check("expiry-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "expiry.html");
	error = browser_view_load(state.view, url);
	check("expiry-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("expiry-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe, confirms immediate activation, then waits past five seconds. */
	click_view(&state, 100.0f, 50.0f);
	now_ok = wait_log(&state, 0U, "EXPIRY NOW_OK", WAIT_MS);
	check("expiry-now-active", now_ok);
	done = wait_log(&state, 0U, "EXPIRY LATE_DONE", EXPIRY_WAIT_MS);
	check("expiry-late-done", done);
	pump_one(&state, REST_MS);

	/* After six seconds transient activation must be gone and open must be refused. */
	check_log(&state, "expiry-late-denied", "EXPIRY LATE_DENIED");
	check("expiry-open-count-zero", state.open_count == 0U);
	state_close(&state);
}

/* Checks that navigating top to another page does not inherit the previous page's activation. */
static void
test_navigation_clears_activation(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads page one and waits for its cross-origin iframe. */
	error = state_open(&state);
	check("nav-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "nav1.html");
	error = browser_view_load(state.view, url);
	check("nav-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("nav-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe; page one verifies activation without consuming and navigates to page two. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "NAV2 DONE", WAIT_MS);
	check("nav-page2-done", done);
	pump_one(&state, REST_MS);

	/* Page one was active, while page two must see no activation and open no window. */
	check_log(&state, "nav-page1-active", "NAV1 OK");
	check_log(&state, "nav-page2-denied", "NAV2 DENIED");
	check("nav-open-count-zero", state.open_count == 0U);

	/* A click on page two's own button activates it, and the same write then succeeds. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "NAV2 AGAIN_", WAIT_MS);
	check("nav-page2-again-done", done);
	check_log(&state, "nav-page2-own-click-active", "NAV2 AGAIN_OK");
	state_close(&state);
}

/* Checks that an open in the iframe consumes activation so top's subsequent open is refused. */
static void
test_consume_frame_then_top(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the frame-first consumption page. */
	error = state_open(&state);
	check("ft-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "consume_ft.html");
	error = browser_view_load(state.view, url);
	check("ft-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("ft-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe, which opens a window and then asks top to open another. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "FT DONE", WAIT_MS);
	check("ft-done", done);
	pump_one(&state, REST_MS);

	/* Only the iframe's window request may reach the program. */
	check("ft-open-count-one", state.open_count == 1U);
	check_url(&state, "ft-open-url-frame", "from=frame1");
	check_log(&state, "ft-top-consumed", "FT CLIP_DENIED");
	state_close(&state);
}

/* Checks that an open in top consumes activation so the iframe's subsequent open is refused. */
static void
test_consume_top_then_frame(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the top-first consumption page. */
	error = state_open(&state);
	check("tf-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "consume_tf.html");
	error = browser_view_load(state.view, url);
	check("tf-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("tf-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe, which asks top to open a window and then opens one on reply. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "TF FRAME_DONE", WAIT_MS);
	check("tf-done", done);
	pump_one(&state, REST_MS);

	/* Only top's window request may reach the program. */
	check("tf-open-count-one", state.open_count == 1U);
	check_url(&state, "tf-open-url-top", "from=top1");
	state_close(&state);
}

/* Checks that two open calls in top after one iframe click open only one window. */
static void
test_consume_top_twice(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the repeated-open page. */
	error = state_open(&state);
	check("tt-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "consume_tt.html");
	error = browser_view_load(state.view, url);
	check("tt-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("tt-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe, which asks top to call window.open twice in a row. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "TT DONE", WAIT_MS);
	check("tt-done", done);
	pump_one(&state, REST_MS);

	/* Only the first window request may reach the program. */
	check("tt-open-count-one", state.open_count == 1U);
	check_url(&state, "tt-open-url-first", "from=first");
	state_close(&state);
}

/* Checks that activation in one view does not leak to another concurrently open view. */
static void
test_other_view_isolated(void)
{
	struct view_state first;
	struct view_state second;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Opens the second view first so its window exists before the first view is clicked. */
	error = state_open(&second);
	check("other-v2-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "other_v2.html");
	error = browser_view_load(second.view, url);
	check("other-v2-load", error == 0);
	ready = wait_log(&second, 0U, "V2 READY", WAIT_MS);
	check("other-v2-ready", ready);

	/* Opens the first view and waits for its cross-origin iframe. */
	error = state_open(&first);
	check("other-v1-create", error == 0);
	if (error != 0) {
		state_close(&second);
		return;
	}
	format_url(url, sizeof(url), main_port, "other_v1.html");
	error = browser_view_load(first.view, url);
	check("other-v1-load", error == 0);
	ready = wait_log_pair(&first, &second, &first, 0U, "F READY", WAIT_MS);
	check("other-v1-ready", ready);
	pump_one(&first, REST_MS);

	/* Clicks the iframe in view one; view one signals the server to release view two's check. */
	click_view(&first, 100.0f, 50.0f);
	done = wait_log_pair(&first, &second, &second, 0U, "V2 DONE", WAIT_MS);
	check("other-v2-done", done);
	pump_one(&second, REST_MS);

	/* View one must be active while view two remains inactive with zero window requests. */
	check_log(&first, "other-v1-active", "V1 CLIP_OK");
	check_log(&second, "other-v2-denied", "V2 CLIP_DENIED");
	check("other-v2-open-count-zero", second.open_count == 0U);
	state_close(&first);
	state_close(&second);
}

/*
 * Checks that a page whose script runs while it is loading takes no activation from a click on the iframe of the page still
 * shown, and takes its own from a click once it is shown.
 */
static void
test_loading_page_takes_no_activation(void)
{
	struct view_state state;
	char url[URL_MAX];
	unsigned before;
	int started;
	int clicked;
	int done;
	int shown;
	int error;

	/* Loads page A, which leaves for page B after its iframe is ready. */
	error = state_open(&state);
	check("loading-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "n1a.html");
	error = browser_view_load(state.view, url);
	check("loading-load", error == 0);
	started = wait_log(&state, 0U, "PB START", WAIT_MS);
	check("loading-page-b-started", started);

	/* Clicks page A's iframe while page B waits on its slow script, then waits for page B's report. */
	click_view(&state, 100.0f, 50.0f);
	clicked = wait_log(&state, 0U, "F CLICKED", WAIT_MS);
	check("loading-page-a-clicked", clicked);
	done = wait_log(&state, 0U, "PB DONE", WAIT_MS);
	check("loading-page-b-done", done);
	pump_one(&state, REST_MS);

	/* Page B opened nothing. */
	check("loading-page-b-open-count-zero", state.open_count == 0U);

	/* Page B is shown; a click on its own button opens its one window. */
	before = state.open_count;
	click_view(&state, 100.0f, 50.0f);
	shown = wait_log(&state, 0U, "N3 DONE", WAIT_MS);
	check("loading-page-b-click-done", shown);
	pump_one(&state, REST_MS);
	check("loading-page-b-click-opens-one", state.open_count - before == 1U);
	check_url(&state, "loading-page-b-click-url", "from=n3");
	state_close(&state);
}

/*
 * Checks that a page gone back to takes no activation from a click on the iframe of the page being left, heard by that
 * iframe while that page's pagehide runs.
 */
static void
test_restored_page_takes_no_activation(void)
{
	struct view_state state;
	char url[URL_MAX];
	int busy;
	int clicked;
	int done;
	int error;

	/* Loads page C, which leaves for page D, which keeps its iframe busy and goes back to C. */
	error = state_open(&state);
	check("restored-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "n2c.html");
	error = browser_view_load(state.view, url);
	check("restored-load", error == 0);
	busy = wait_log(&state, 0U, "F BUSY", WAIT_MS);
	check("restored-page-d-iframe-busy", busy);

	/* Clicks page D's busy iframe, which hears it while D's pagehide is at work, then waits for page C's report. */
	press_view(&state, 100.0f, 50.0f);
	clicked = wait_log(&state, 0U, "F CLICKED", WAIT_MS);
	check("restored-page-d-clicked", clicked);
	done = wait_log(&state, 0U, "PC DONE", WAIT_MS);
	check("restored-page-c-done", done);
	pump_one(&state, REST_MS);

	/* Page D's pagehide ran; page C came back as it was left and opened nothing. */
	check_log(&state, "restored-page-d-hidden", "PD HIDE");
	check_log(&state, "restored-page-c-persisted", "PC PERSISTED");
	check("restored-page-c-open-count-zero", state.open_count == 0U);
	state_close(&state);
}

/* Checks that a page gone back to keeps the sticky activation it had when it was left, clicked through its iframe or not. */
static void
test_sticky_across_history(
	int clicked)
{
	struct view_state state;
	char url[URL_MAX];
	int loaded;
	int done;
	int error;

	/* Loads page E, which leaves for page F on a click on its iframe or, unclicked, once the iframe is ready. */
	error = state_open(&state);
	check("sticky-view-create", error == 0);
	if (error != 0)
		return;
	if (clicked)
		format_url(url, sizeof(url), main_port, "n4e.html?click=1");
	else
		format_url(url, sizeof(url), main_port, "n4e.html?click=0");
	error = browser_view_load(state.view, url);
	check("sticky-load", error == 0);
	loaded = wait_log(&state, 0U, "PE LOADED", WAIT_MS);
	check("sticky-page-e-loaded", loaded);
	if (clicked) {
		pump_one(&state, REST_MS);
		click_view(&state, 100.0f, 50.0f);
	}

	/* Page F goes back; page E reports what it says of itself. */
	done = wait_log(&state, 0U, "PE HBA ", WAIT_MS);
	check("sticky-page-e-returned", done);
	pump_one(&state, REST_MS);
	if (clicked)
		check_log(&state, "sticky-clicked-has-been-active", "PE HBA true");
	else
		check_log(&state, "sticky-unclicked-never-active", "PE HBA false");

	state_close(&state);
}

/* Checks that, of the iframe and top asking for a window after one click, one and only one gets it, every time. */
static void
test_both_ask_at_once(void)
{
	struct view_state state;
	char url[URL_MAX];
	unsigned before;
	unsigned opened;
	unsigned most;
	size_t from;
	int round;
	int ready;
	int frame_done;
	int top_done;
	int finished;
	int error;

	/* Loads the page whose iframe and top both open a window on each click. */
	error = state_open(&state);
	check("race-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "r1.html");
	error = browser_view_load(state.view, url);
	check("race-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("race-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks over and over, each time waiting for both to finish and counting the windows the click opened. */
	most = 0U;
	finished = 0;
	for (round = 0; round < RACE_ROUNDS; round++) {
		from = state.log_used;
		before = state.open_count;
		press_view(&state, 100.0f, 50.0f);
		frame_done = wait_log(&state, from, "R FRAME_DONE", WAIT_MS);
		if (!frame_done)
			break;
		top_done = wait_log(&state, from, "R TOP_DONE", WAIT_MS);
		if (!top_done)
			break;
		pump_one(&state, RACE_REST_MS);

		opened = state.open_count - before;
		if (opened > most)
			most = opened;
		finished++;
	}

	/* Each click opened at most one window, and between them they opened one each. */
	printf("race: %u windows over %d clicks, at most %u at once\n", state.open_count, finished, most);
	check("race-all-rounds", finished == RACE_ROUNDS);
	check("race-at-most-one-each", most <= 1U);
	check("race-one-each", state.open_count == (unsigned)RACE_ROUNDS);
	state_close(&state);
}

/* Checks that showPicker() of a select and of a date input are refused once top has used the click's activation up. */
static void
test_show_picker_after_use(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the page whose top opens a window and then asks for both pickers. */
	error = state_open(&state);
	check("picker-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "p1.html");
	error = browser_view_load(state.view, url);
	check("picker-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("picker-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe and waits for top's report. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "P1 DONE", WAIT_MS);
	check("picker-done", done);
	pump_one(&state, REST_MS);

	/* One window, and neither picker. */
	check("picker-open-count-one", state.open_count == 1U);
	check_log(&state, "picker-select-refused", "P1 SELECT NotAllowedError");
	check_log(&state, "picker-date-refused", "P1 DATE NotAllowedError");
	state_close(&state);
}

/* Checks that top's navigator.userActivation.hasBeenActive hears a click on its iframe alone. */
static void
test_user_activation_has_been_active(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the page and waits for what it says before any click. */
	error = state_open(&state);
	check("activation-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "a1.html");
	error = browser_view_load(state.view, url);
	check("activation-load", error == 0);
	ready = wait_log(&state, 0U, "A1 BEFORE ", WAIT_MS);
	check("activation-before-done", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe and waits for what it says after. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "A1 AFTER ", WAIT_MS);
	check("activation-after-done", done);
	pump_one(&state, REST_MS);

	check_log(&state, "activation-before-false", "A1 BEFORE false");
	check_log(&state, "activation-after-true", "A1 AFTER true");
	state_close(&state);
}

/* Checks that a press on the iframe whose pointerdown has top open a window leaves none for the iframe's click. */
static void
test_one_press_one_window_across_frame(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int top_done;
	int frame_done;
	int error;

	/* Loads the page whose iframe asks top at its pointerdown. */
	error = state_open(&state);
	check("down-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "m1.html");
	error = browser_view_load(state.view, url);
	check("down-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("down-frame-ready", ready);
	pump_one(&state, REST_MS);

	/* Presses on the iframe and lets go later; both report. */
	hold_view(&state, 100.0f, 50.0f);
	top_done = wait_log(&state, 0U, "DN TOP_DONE", WAIT_MS);
	check("down-top-done", top_done);
	frame_done = wait_log(&state, 0U, "DN FRAME_DONE", WAIT_MS);
	check("down-frame-done", frame_done);
	pump_one(&state, REST_MS);

	/* Only top's window, asked at the pointerdown. */
	check("down-open-count-one", state.open_count == 1U);
	check_url(&state, "down-open-url-top", "from=downtop");
	state_close(&state);
}

/* Checks that one press in top, asking at its pointerdown and at its click, opens one window. */
static void
test_one_press_one_window_in_top(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int down_done;
	int click_done;
	int error;

	/* Loads the page whose button opens at pointerdown and at click. */
	error = state_open(&state);
	check("top-press-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "m2.html");
	error = browser_view_load(state.view, url);
	check("top-press-load", error == 0);
	ready = wait_log(&state, 0U, "PO READY", WAIT_MS);
	check("top-press-ready", ready);
	pump_one(&state, REST_MS);

	/* Presses the button and lets go later; both listeners report. */
	hold_view(&state, 100.0f, 50.0f);
	down_done = wait_log(&state, 0U, "PO DOWN", WAIT_MS);
	check("top-press-down-done", down_done);
	click_done = wait_log(&state, 0U, "PO CLICK", WAIT_MS);
	check("top-press-click-done", click_done);
	pump_one(&state, REST_MS);

	/* Only the window of the pointerdown. */
	check("top-press-open-count-one", state.open_count == 1U);
	check_url(&state, "top-press-open-url", "from=pointerdown");
	state_close(&state);
}

/* Checks that a local file asked for opens nothing and uses the click's activation up. */
static void
test_local_file_uses_activation(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the page whose button asks for a local file, then for a page. */
	error = state_open(&state);
	check("file-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "lf.html");
	error = browser_view_load(state.view, url);
	check("file-load", error == 0);
	ready = wait_log(&state, 0U, "LF READY", WAIT_MS);
	check("file-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks and waits for the report. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "LF DONE", WAIT_MS);
	check("file-done", done);
	pump_one(&state, REST_MS);

	/* Nothing opened, and the click has no activation left. */
	check_log(&state, "file-inactive", "LF ACTIVE false");
	check("file-open-count-zero", state.open_count == 0U);
	state_close(&state);
}

/* Checks that a local file an iframe asks for opens nothing and lets its script go on. */
static void
test_local_file_from_frame(void)
{
	struct view_state state;
	char url[URL_MAX];
	int ready;
	int done;
	int error;

	/* Loads the page whose iframe asks for a local file. */
	error = state_open(&state);
	check("frame-file-view-create", error == 0);
	if (error != 0)
		return;
	format_url(url, sizeof(url), main_port, "lff.html");
	error = browser_view_load(state.view, url);
	check("frame-file-load", error == 0);
	ready = wait_log(&state, 0U, "F READY", WAIT_MS);
	check("frame-file-ready", ready);
	pump_one(&state, REST_MS);

	/* Clicks the iframe and waits for the line after the request. */
	click_view(&state, 100.0f, 50.0f);
	done = wait_log(&state, 0U, "LF FRAME_AFTER", WAIT_MS);
	check("frame-file-script-goes-on", done);
	pump_one(&state, REST_MS);

	/* Nothing opened. */
	check("frame-file-open-count-zero", state.open_count == 0U);
	state_close(&state);
}
