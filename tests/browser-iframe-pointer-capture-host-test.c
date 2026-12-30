/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for same-process iframe pointer capture during an active button
 * press: press inside an iframe and release outside (and the reverse), 3-level
 * nested iframes, scrolled and CSS-transformed iframes, two-button sequences,
 * explicit setPointerCapture precedence, the click of a far release, and
 * lifetime cleanup (iframe removal with GC, iframe navigation, document.open,
 * parent navigation, release outside window, pointer leave, and focus loss).
 *
 *   browser-iframe-pointer-capture-host-test WORK_DIR
 *
 * Run from the repository root by
 * tests/browser-iframe-pointer-capture-host-test.sh.  Last line: PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VIEW_WIDTH	800U
#define VIEW_HEIGHT	600U
#define LOG_CAP		65536U

/* Captured console output from the current test step. */
static char log_buf[LOG_CAP];
static size_t log_len;

/* Counts of checked assertions and failures. */
static int checks_run;
static int checks_failed;

/* Forward declarations. */
static void on_console(void *ctx, struct browser_view *view, int level, const char *text, size_t len);
static void log_reset(void);
static void turn(struct browser_view *view);
static void send_key(struct browser_view *view, const char *key);
static int load_page(struct browser_view *view, const char *dir, const char *name);
static void check_contains(const char *label, const char *needle);
static void check_absent(const char *label, const char *needle);
static void check_order(const char *label, const char *first, const char *second);
static int write_html(const char *dir, const char *name, const char *body);
static int write_all_pages(const char *dir);

int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
	const char *dir;
	int error;

	/* Requires the temporary working directory for generated HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s WORK_DIR\n", argv[0]);
		return 2;
	}
	dir = argv[1];

	/* Writes all HTML test fixtures into the working directory. */
	error = write_all_pages(dir);
	if (error != 0) {
		printf("FAIL (write_all_pages)\n");
		return 1;
	}

	/* Initializes the browser view with POSIX threads and console capture. */
	browser_threads_set(browser_threads_posix());
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = on_console;
	memset(&fonts, 0, sizeof(fonts));
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = PORTABLE_FRAME_ADDRESS();
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL (browser_view_create %d)\n", error);
		return 1;
	}
	(void)browser_view_focus(view, 1);

	/* Case 1: press inside iframe, move left (negative coords) and right (outside), release outside, then move. */
	error = load_page(view, dir, "basic.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_move(view, 80.0f, 50.0f, 0U);
	turn(view);
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 5.0f, 5.0f, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case1:down", "in:pointerdown@in(60,30|60,30)");
	check_contains("case1:neg-move", "in:pointermove@HTML(-15,-15|-15,-15)");
	check_contains("case1:out-pmove", "in:pointermove@HTML(280,30|280,30)");
	check_contains("case1:out-mmove", "in:mousemove@HTML(280,30|280,30)");
	check_contains("case1:out-pup", "in:pointerup@HTML(280,30|280,30)");
	check_contains("case1:out-mup", "in:mouseup@HTML(280,30|280,30)");
	check_contains("case1:click", "in:click@HTML(280,30|280,30)");
	check_absent("case1:no-outer-during-press", "out:pointermove");
	check_absent("case1:no-outer-up", "out:pointerup");
	log_reset();
	(void)browser_view_pointer_move(view, 310.0f, 50.0f, 0U);
	turn(view);
	check_contains("case1:after-release-outer", "out:pointermove@out(310,50|310,50)");
	check_absent("case1:after-release-no-inner", "in:pointermove");

	/* Case 2: reverse (press outside, move over iframe, release over iframe, then move inside iframe). */
	log_reset();
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 80.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case2:down", "out:pointerdown@out(300,50|300,50)");
	check_contains("case2:pmove-iframe", "out:pointermove@f(80,50|80,50)");
	check_contains("case2:mmove-iframe", "out:mousemove@f(80,50|80,50)");
	check_contains("case2:pup-iframe", "out:pointerup@f(80,50|80,50)");
	check_contains("case2:mup-iframe", "out:mouseup@f(80,50|80,50)");
	check_contains("case2:click-outer", "out:click@BODY(80,50|80,50)");
	check_absent("case2:no-inner-during-press", "in:pointermove");
	check_absent("case2:no-inner-up", "in:pointerup");
	log_reset();
	(void)browser_view_pointer_move(view, 90.0f, 50.0f, 0U);
	turn(view);
	check_contains("case2:after-release-inner", "in:pointermove@in(70,30|70,30)");

	/* Case 3: a release far from its press (more than 4px) in the one document clicks what both are in. */
	log_reset();
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	log_reset();
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 360.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 360.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case3:same-doc-up", "out:mouseup@out(360,50|360,50)");
	check_contains("case3:same-doc-click", "out:click@out(360,50|360,50)");

	/* Case 4: explicit setPointerCapture takes precedence over pressed document fallback. */
	error = load_page(view, dir, "capture.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case4:cap-move", "in:pointermove@in(280,30|280,30)");
	check_contains("case4:cap-up", "in:pointerup@in(280,30|280,30)");
	check_absent("case4:not-html", "in:pointermove@HTML");

	/* Case 5: 3-level nested iframes (parent -> child -> grandchild). */
	error = load_page(view, dir, "nested.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_button(view, 70.0f, 70.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 220.0f, 70.0f, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 380.0f, 70.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 380.0f, 70.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case5:grand-down", "g:pointerdown@gin(20,20|20,20)");
	check_contains("case5:grand-over-child", "g:pointermove@HTML(170,20|170,20)");
	check_contains("case5:grand-over-parent", "g:pointermove@HTML(330,20|330,20)");
	check_contains("case5:grand-up", "g:pointerup@HTML(330,20|330,20)");
	check_contains("case5:grand-click", "g:click@HTML(330,20|330,20)");
	check_absent("case5:no-child", "c:pointermove");
	check_absent("case5:no-parent", "p:pointermove");
	log_reset();
	(void)browser_view_pointer_move(view, 390.0f, 70.0f, 0U);
	turn(view);
	check_contains("case5:after-release-parent", "p:pointermove@pout(390,70|390,70)");

	/* Case 6 & 7: scrolled iframe and CSS transform: scale(2) iframe. */
	error = load_page(view, dir, "scroll-scale.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_button(view, 60.0f, 60.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 260.0f, 150.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 260.0f, 150.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case6:scroll-down", "scr:pointerdown@tall(40,40|90,140)");
	check_contains("case6:scroll-move-html", "scr:pointermove@HTML(240,130|290,230)");
	check_contains("case6:scroll-up-html", "scr:pointerup@HTML(240,130|290,230)");
	check_contains("case6:scroll-click-html", "scr:click@HTML(240,130|290,230)");
	check_absent("case6:scroll-not-tall-outside", "scr:pointermove@tall");
	log_reset();
	(void)browser_view_pointer_button(view, 60.0f, 240.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 260.0f, 240.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 260.0f, 240.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case7:scale-down", "tr:pointerdown@sc(20,20|20,20)");
	check_contains("case7:scale-move-html", "tr:pointermove@HTML(120,20|120,20)");
	check_contains("case7:scale-up-html", "tr:pointerup@HTML(120,20|120,20)");
	check_contains("case7:scale-click-html", "tr:click@HTML(120,20|120,20)");

	/* Case 8: two buttons held concurrently until both are released. */
	error = load_page(view, dir, "basic.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_SECONDARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	log_reset();
	(void)browser_view_pointer_move(view, 310.0f, 50.0f, 0U);
	turn(view);
	check_contains("case8:still-held-inner", "in:pointermove@HTML(290,30|290,30)");
	check_absent("case8:still-held-no-outer", "out:pointermove");
	log_reset();
	(void)browser_view_pointer_button(view, 310.0f, 50.0f, BROWSER_BUTTON_SECONDARY, 0, 0U);
	turn(view);
	check_contains("case8:final-release-inner", "in:pointerup@HTML(290,30|290,30)");
	log_reset();
	(void)browser_view_pointer_move(view, 320.0f, 50.0f, 0U);
	turn(view);
	check_contains("case8:all-released-outer", "out:pointermove@out(320,50|320,50)");
	check_absent("case8:all-released-no-inner", "in:pointermove");

	/* Case 9a: iframe removed during press + GC pressure, then move and release. */
	error = load_page(view, dir, "life.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	send_key(view, "R");
	log_reset();
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 300.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case9a:removed-move-outer", "out:pointermove@out(300,50|300,50)");
	check_contains("case9a:removed-up-outer", "out:pointerup@out(300,50|300,50)");
	check_absent("case9a:removed-no-inner", "in:pointermove");

	/* Case 9b: iframe removed inside pointermove handler + GC pressure. */
	error = load_page(view, dir, "life.html");
	if (error != 0)
		goto fail;
	send_key(view, "H");
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	log_reset();
	(void)browser_view_pointer_move(view, 310.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 310.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case9b:handler-remove-outer", "out:pointermove@out(310,50|310,50)");
	check_contains("case9b:handler-remove-up", "out:pointerup@out(310,50|310,50)");
	check_absent("case9b:handler-remove-no-inner", "in:pointermove");

	/* Case 10: iframe navigated inside pointermove handler. */
	error = load_page(view, dir, "life.html");
	if (error != 0)
		goto fail;
	send_key(view, "N");
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	(void)browser_view_settle(view, 500, BROWSER_SETTLE_LAYOUT);
	log_reset();
	(void)browser_view_pointer_move(view, 310.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 310.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case10:nav-move-outer", "out:pointermove@out(310,50|310,50)");
	check_contains("case10:nav-up-outer", "out:pointerup@out(310,50|310,50)");
	check_absent("case10:nav-no-old-inner", "in:pointermove");

	/* Case 11: document.open() called on pressed iframe inside pointermove handler. */
	error = load_page(view, dir, "life.html");
	if (error != 0)
		goto fail;
	send_key(view, "O");
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	log_reset();
	(void)browser_view_pointer_move(view, 310.0f, 50.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 310.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case11:docopen-move-outer", "out:pointermove@out(310,50|310,50)");
	check_contains("case11:docopen-up-outer", "out:pointerup@out(310,50|310,50)");
	check_absent("case11:docopen-no-newin", "newin:pointermove");

	/* Case 12: parent navigation triggered inside pointermove handler. */
	error = load_page(view, dir, "life.html");
	if (error != 0)
		goto fail;
	send_key(view, "P");
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	browser_view_process(view);
	(void)browser_view_settle(view, 1000, BROWSER_SETTLE_LAYOUT);
	log_reset();
	(void)browser_view_pointer_move(view, 100.0f, 100.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, 100.0f, 100.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case12:parent-nav-page2", "p2:pointermove@p2box");
	check_absent("case12:parent-nav-no-old", "in:pointermove");

	/* Case 13a: release outside window bounds clears pressed state. */
	error = load_page(view, dir, "basic.html");
	if (error != 0)
		goto fail;
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_move(view, -20.0f, -20.0f, 0U);
	turn(view);
	(void)browser_view_pointer_button(view, -20.0f, -20.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	turn(view);
	check_contains("case13a:outside-win-up", "in:pointerup@HTML(-40,-40|-40,-40)");
	log_reset();
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	check_contains("case13a:after-outside-win-outer", "out:pointermove@out(300,50|300,50)");
	check_absent("case13a:after-outside-win-no-inner", "in:pointermove");

	/* Case 13b: pointer leave during press clears pressed state. */
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_pointer_leave(view);
	turn(view);
	log_reset();
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	check_contains("case13b:after-leave-outer", "out:pointermove@out(300,50|300,50)");
	check_absent("case13b:after-leave-no-inner", "in:pointermove");

	/* Case 13c: window focus loss (blur) during press clears pressed state. */
	log_reset();
	(void)browser_view_pointer_button(view, 80.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	turn(view);
	(void)browser_view_focus(view, 0);
	turn(view);
	(void)browser_view_focus(view, 1);
	turn(view);
	log_reset();
	(void)browser_view_pointer_move(view, 300.0f, 50.0f, 0U);
	turn(view);
	check_contains("case13c:after-blur-outer", "out:pointermove@out(300,50|300,50)");
	check_absent("case13c:after-blur-no-inner", "in:pointermove");
	check_order("case13c:order", "out:pointermove@out", "out:mousemove@out");

	/* Destroys the view and reports the summary. */
	browser_view_destroy(view);
	if (checks_failed != 0) {
		printf("FAIL (%d/%d checks failed)\n", checks_failed, checks_run);
		return 1;
	}
	printf("PASS (%d/%d checks passed)\n", checks_run, checks_run);
	return 0;

fail:
	browser_view_destroy(view);
	printf("FAIL (load_page error %d)\n", error);
	return 1;
}

/* Appends a console line to the capture buffer. */
static void
on_console(
	void *ctx,
	struct browser_view *view,
	int level,
	const char *text,
	size_t len)
{
	size_t avail;

	(void)ctx;
	(void)view;
	(void)level;

	/* Keeps room for a trailing newline and NUL terminator. */
	if (log_len + 2U >= LOG_CAP)
		return;
	avail = LOG_CAP - log_len - 2U;
	if (len > avail)
		len = avail;
	memcpy(log_buf + log_len, text, len);
	log_len += len;
	log_buf[log_len++] = '\n';
	log_buf[log_len] = '\0';
}

/* Clears the console capture buffer. */
static void
log_reset(void)
{
	log_len = 0U;
	log_buf[0] = '\0';
}

/* Settles layout and pending tasks after an input event. */
static void
turn(
	struct browser_view *view)
{
	(void)browser_view_settle(view, 100, BROWSER_SETTLE_LAYOUT);
}

/* Sends a single key press to trigger a test action in the page. */
static void
send_key(
	struct browser_view *view,
	const char *key)
{
	(void)browser_view_key(view, key, "KeyA", "", 1, 0, 0U);
	turn(view);
}

/* Loads a named HTML fixture from the working directory. */
static int
load_page(
	struct browser_view *view,
	const char *dir,
	const char *name)
{
	char path[1024];
	int written;
	int error;

	written = snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 1;
	error = browser_view_load(view, path);
	if (error != 0)
		return error;
	(void)browser_view_settle(view, 2000, BROWSER_SETTLE_LAYOUT);
	return 0;
}

/* Verifies that a substring is present in the captured console output. */
static void
check_contains(
	const char *label,
	const char *needle)
{
	checks_run++;
	if (strstr(log_buf, needle) == NULL) {
		checks_failed++;
		fprintf(stderr, "FAIL %s: missing '%s'\n  got: %s\n", label, needle, log_buf);
	}
}

/* Verifies that a substring is absent from the captured console output. */
static void
check_absent(
	const char *label,
	const char *needle)
{
	checks_run++;
	if (strstr(log_buf, needle) != NULL) {
		checks_failed++;
		fprintf(stderr, "FAIL %s: unexpected '%s'\n  got: %s\n", label, needle, log_buf);
	}
}

/* Verifies that the first substring appears before the second. */
static void
check_order(
	const char *label,
	const char *first,
	const char *second)
{
	const char *p1;
	const char *p2;

	checks_run++;
	p1 = strstr(log_buf, first);
	p2 = strstr(log_buf, second);
	if (p1 == NULL || p2 == NULL || p1 >= p2) {
		checks_failed++;
		fprintf(stderr, "FAIL %s: order '%s' before '%s' failed\n  got: %s\n", label, first, second, log_buf);
	}
}

/* Writes one HTML fixture file into the working directory. */
static int
write_html(
	const char *dir,
	const char *name,
	const char *body)
{
	char path[1024];
	FILE *fp;
	int written;

	written = snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 1;
	fp = fopen(path, "wb");
	if (fp == NULL)
		return 1;
	fputs(body, fp);
	if (fclose(fp) != 0)
		return 1;
	return 0;
}

/* Generates all HTML fixtures used by the test suite. */
static int
write_all_pages(
	const char *dir)
{
	static const char basic_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\">"
		"<iframe id=\"f\" style=\"position:absolute;left:20px;top:20px;width:200px;height:150px;border:0\" "
		"srcdoc=\"<!DOCTYPE html><html><body style='margin:0'><div id='in' style='width:200px;height:150px'>in</div></body></html>\"></iframe>"
		"<div id=\"out\" style=\"position:absolute;left:260px;top:20px;width:200px;height:150px\">out</div>"
		"<script>"
		"function hook(doc, tag) {"
		"  ['pointerdown','mousedown','pointermove','mousemove','pointerup','mouseup','click'].forEach(function(t) {"
		"    doc.addEventListener(t, function(e) {"
		"      var id = e.target.id || e.target.tagName;"
		"      console.log(tag + ':' + t + '@' + id + '(' + Math.round(e.clientX) + ',' + Math.round(e.clientY) + '|' + Math.round(e.pageX) + ',' + Math.round(e.pageY) + ')');"
		"    }, true);"
		"  });"
		"}"
		"hook(document, 'out');"
		"document.getElementById('f').addEventListener('load', function() {"
		"  hook(document.getElementById('f').contentDocument, 'in');"
		"});"
		"</script></body></html>";

	static const char capture_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\">"
		"<iframe id=\"f\" style=\"position:absolute;left:20px;top:20px;width:200px;height:150px;border:0\" "
		"srcdoc=\"<!DOCTYPE html><html><body style='margin:0'><div id='in' style='width:200px;height:150px'>in</div></body></html>\"></iframe>"
		"<div id=\"out\" style=\"position:absolute;left:260px;top:20px;width:200px;height:150px\">out</div>"
		"<script>"
		"document.getElementById('f').addEventListener('load', function() {"
		"  var d = document.getElementById('f').contentDocument;"
		"  var el = d.getElementById('in');"
		"  el.addEventListener('pointerdown', function(e) { el.setPointerCapture(e.pointerId); });"
		"  ['pointermove','pointerup'].forEach(function(t) {"
		"    d.addEventListener(t, function(e) {"
		"      var id = e.target.id || e.target.tagName;"
		"      console.log('in:' + t + '@' + id + '(' + Math.round(e.clientX) + ',' + Math.round(e.clientY) + '|' + Math.round(e.pageX) + ',' + Math.round(e.pageY) + ')');"
		"    }, true);"
		"  });"
		"});"
		"</script></body></html>";

	static const char nested_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\">"
		"<iframe id=\"child\" style=\"position:absolute;left:20px;top:20px;width:300px;height:200px;border:0\"></iframe>"
		"<div id=\"pout\" style=\"position:absolute;left:360px;top:20px;width:100px;height:100px\">pout</div>"
		"<script>"
		"function hook(doc, tag) {"
		"  ['pointerdown','pointermove','pointerup','click'].forEach(function(t) {"
		"    doc.addEventListener(t, function(e) {"
		"      var id = e.target.id || e.target.tagName;"
		"      console.log(tag + ':' + t + '@' + id + '(' + Math.round(e.clientX) + ',' + Math.round(e.clientY) + '|' + Math.round(e.pageX) + ',' + Math.round(e.pageY) + ')');"
		"    }, true);"
		"  });"
		"}"
		"hook(document, 'p');"
		"var cdoc = document.getElementById('child').contentDocument;"
		"cdoc.open();"
		"cdoc.write(\"<!DOCTYPE html><html><body style='margin:0'><iframe id='grand' style='position:absolute;left:30px;top:30px;width:120px;height:100px;border:0'></iframe><div id='cout' style='position:absolute;left:180px;top:30px;width:100px;height:100px'>cout</div></body></html>\");"
		"cdoc.close();"
		"hook(cdoc, 'c');"
		"var gdoc = cdoc.getElementById('grand').contentDocument;"
		"gdoc.open();"
		"gdoc.write(\"<!DOCTYPE html><html><body style='margin:0'><div id='gin' style='width:120px;height:100px'>gin</div></body></html>\");"
		"gdoc.close();"
		"hook(gdoc, 'g');"
		"</script></body></html>";

	/* The scrolled frame's text is not selectable: a selection's drag out of the frame would scroll it further. */
	static const char scroll_scale_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\">"
		"<iframe id=\"fs\" style=\"position:absolute;left:20px;top:20px;width:200px;height:100px;border:0\" "
		"srcdoc=\"<!DOCTYPE html><html><body style='margin:0;user-select:none'><div id='tall' style='width:400px;height:400px'>tall</div></body></html>\"></iframe>"
		"<iframe id=\"ft\" style=\"position:absolute;left:20px;top:200px;width:100px;height:100px;border:0;transform:scale(2);transform-origin:0 0\" "
		"srcdoc=\"<!DOCTYPE html><html><body style='margin:0'><div id='sc' style='width:100px;height:100px'>sc</div></body></html>\"></iframe>"
		"<script>"
		"function hook(doc, tag) {"
		"  ['pointerdown','pointermove','pointerup','click'].forEach(function(t) {"
		"    doc.addEventListener(t, function(e) {"
		"      var id = e.target.id || e.target.tagName;"
		"      console.log(tag + ':' + t + '@' + id + '(' + Math.round(e.clientX) + ',' + Math.round(e.clientY) + '|' + Math.round(e.pageX) + ',' + Math.round(e.pageY) + ')');"
		"    }, true);"
		"  });"
		"}"
		"var fs = document.getElementById('fs');"
		"fs.addEventListener('load', function() {"
		"  fs.contentWindow.scrollTo(50, 100);"
		"  hook(fs.contentDocument, 'scr');"
		"});"
		"var ft = document.getElementById('ft');"
		"ft.addEventListener('load', function() {"
		"  hook(ft.contentDocument, 'tr');"
		"});"
		"</script></body></html>";

	static const char life_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\">"
		"<iframe id=\"f\" style=\"position:absolute;left:20px;top:20px;width:200px;height:150px;border:0\" "
		"srcdoc=\"<!DOCTYPE html><html><body style='margin:0'><div id='in' style='width:200px;height:150px'>in</div></body></html>\"></iframe>"
		"<div id=\"out\" style=\"position:absolute;left:260px;top:20px;width:200px;height:150px\">out</div>"
		"<script>"
		"var mode = '';"
		"var done = false;"
		"function churn() {"
		"  var arr = [];"
		"  for (var i = 0; i < 4000; i++) arr.push({ a: i, s: 'x' + i });"
		"  return arr.length;"
		"}"
		"function hook(doc, tag) {"
		"  ['pointerdown','pointermove','pointerup','mouseup','click'].forEach(function(t) {"
		"    doc.addEventListener(t, function(e) {"
		"      var id = e.target.id || e.target.tagName;"
		"      console.log(tag + ':' + t + '@' + id + '(' + Math.round(e.clientX) + ',' + Math.round(e.clientY) + '|' + Math.round(e.pageX) + ',' + Math.round(e.pageY) + ')');"
		"      if (tag === 'in' && t === 'pointermove' && !done) {"
		"        if (mode === 'H') {"
		"          done = true;"
		"          document.getElementById('f').remove();"
		"          churn();"
		"        } else if (mode === 'N') {"
		"          done = true;"
		"          var fr = document.getElementById('f');"
		"          fr.removeAttribute('srcdoc');"
		"          fr.src = 'nav-child.html';"
		"        } else if (mode === 'O') {"
		"          done = true;"
		"          var idoc = document.getElementById('f').contentDocument;"
		"          idoc.open();"
		"          idoc.write('<!DOCTYPE html><html><body style=\"margin:0\"><div id=\"newin\" style=\"width:200px;height:150px\">new</div></body></html>');"
		"          idoc.close();"
		"          hook(idoc, 'newin');"
		"        } else if (mode === 'P') {"
		"          done = true;"
		"          window.location.href = 'page2.html';"
		"        }"
		"      }"
		"    }, true);"
		"  });"
		"}"
		"hook(document, 'out');"
		"function onKey(e) {"
		"  if (e.key === 'R') { var fr = document.getElementById('f'); if (fr) fr.remove(); churn(); }"
		"  else { mode = e.key; }"
		"}"
		"document.addEventListener('keydown', onKey);"
		"document.getElementById('f').addEventListener('load', function() {"
		"  var d = document.getElementById('f').contentDocument;"
		"  if (d && d.getElementById('in')) {"
		"    hook(d, 'in');"
		"    d.addEventListener('keydown', onKey);"
		"  }"
		"});"
		"</script></body></html>";

	static const char nav_child_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\"><div id=\"naved\" style=\"width:200px;height:150px\">naved</div></body></html>";

	static const char page2_html[] =
		"<!DOCTYPE html><html><body style=\"margin:0\">"
		"<div id=\"p2box\" style=\"width:400px;height:400px\">page2</div>"
		"<script>"
		"document.addEventListener('pointermove', function(e) {"
		"  var id = e.target.id || e.target.tagName;"
		"  console.log('p2:pointermove@' + id);"
		"}, true);"
		"</script></body></html>";

	if (write_html(dir, "basic.html", basic_html) != 0)
		return 1;
	if (write_html(dir, "capture.html", capture_html) != 0)
		return 1;
	if (write_html(dir, "nested.html", nested_html) != 0)
		return 1;
	if (write_html(dir, "scroll-scale.html", scroll_scale_html) != 0)
		return 1;
	if (write_html(dir, "life.html", life_html) != 0)
		return 1;
	if (write_html(dir, "nav-child.html", nav_child_html) != 0)
		return 1;
	if (write_html(dir, "page2.html", page2_html) != 0)
		return 1;

	/* Succeeded: all HTML fixtures were written. */
	return 0;
}
