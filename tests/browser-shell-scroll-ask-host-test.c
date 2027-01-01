/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how the browser's drawing thread gets the scroll of a
 * frame (browser/shell/render.c, with libkeiland's threads and the CPU's
 * way): it asks just before it draws, and the frame is drawn once the page
 * committed a frame with the scroll placed, at once when the scroll stays,
 * and a little later when no answer comes.  Nothing is asked while nothing
 * moves the page, and a stop does not wait for an answer.
 *
 * Built and run by tests/browser-shell-scroll-ask-host-test.sh.
 */

#include "shell/internal.h"
#include "userland/desktop/portable.h"

#include <stdio.h>
#include <string.h>

/* The window's size. */
#define TEST_WIDTH	64U
#define TEST_HEIGHT	48U

/* How long a case waits for the drawing thread at most, in milliseconds. */
#define TEST_WAIT_MS	2000U

/* The drawing thread's state, and a tab it draws. */
static struct shell_render render;
static const struct shell_tab *const tab = (const struct shell_tab *)&render;

/* The scroll the page's last frame has, and the one the last frame was drawn at; both threads use them. */
static int page_scroll;
static int drawn_scroll;

/* How many frames were drawn; the drawing thread moves it. */
static int drawn;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void woken(void *context);
static void pump(void *context);
static void check(int condition, const char *name);
static int test_asked(void);
static void test_drawn(int count);
static void test_commit(int scroll);
static void test_begin(void);
static void test_end(void);
static void case_still_page_asks_nothing(void);
static void case_frame_has_the_scroll(void);
static void case_scroll_that_stays(void);
static void case_busy_window_is_left(void);
static void case_stop_ends_the_wait(void);

/* The view's drawing: the page's last frame. */
int
browser_view_render_pixels(
	struct browser_view *view,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	size_t stride)
{
	int scroll;

	(void)view;
	(void)width;

	/* The frame, and the scroll it shows. */
	memset(pixels, 0, (size_t)height * stride);
	scroll = portable_atomic_load(&page_scroll, PORTABLE_ACQUIRE);
	portable_atomic_store(&drawn_scroll, scroll, PORTABLE_RELEASE);
	(void)portable_atomic_fetch_add(&drawn, 1, PORTABLE_ACQ_REL);
	return 0;
}

/* The scroll a frame was drawn at. */
double
browser_view_drawn_scroll_y(
	const struct browser_view *view)
{
	(void)view;
	return 0.0;
}

/* The frames of the video under the window: none. */
void
shell_video_frame_release(
	struct shell_video_frame *frame)
{
	(void)frame;
}

/* The drawing thread's wake: the test looks by itself, so the next one is told too. */
static void
woken(
	void *context)
{
	(void)context;
	portable_atomic_store(&render.told, 0, PORTABLE_RELEASE);
}

/* The window's events while the thread ends: none. */
static void
pump(
	void *context)
{
	(void)context;
	kl_thread_sleep(1U);
}

/* Counts a check and says one that failed. */
static void
check(
	int condition,
	const char *name)
{
	/* One that holds says nothing. */
	checks++;
	if (condition)
		return;

	/* One that failed is counted and named. */
	failures++;
	printf("FAIL: %s\n", name);
}

/* Waits a moment for the drawing thread's question; reports whether it came. */
static int
test_asked(
	void)
{
	unsigned tries;
	int asked;

	/* Looks without a sleep, for the question is open only a little while. */
	for (tries = 0U; tries < 1000000U; tries++) {
		asked = shell_render_scroll_asked(&render);
		if (asked)
			return 1;
	}
	return 0;
}

/* Waits until as many frames were drawn in all. */
static void
test_drawn(
	int count)
{
	unsigned waited;
	int frames;

	/* Looks each millisecond. */
	for (waited = 0U; waited < TEST_WAIT_MS; waited++) {
		frames = portable_atomic_load(&drawn, PORTABLE_ACQUIRE);
		if (frames >= count)
			return;
		kl_thread_sleep(1U);
	}
	check(0, "a frame is drawn");
}

/* The page commits a frame with a scroll. */
static void
test_commit(
	int scroll)
{
	/* The frame, then the view's wake. */
	portable_atomic_store(&page_scroll, scroll, PORTABLE_RELEASE);
	shell_render_frame_wake(&render, tab);
}

/* Starts the drawing thread with a frame at scroll 0 drawn. */
static void
test_begin(
	void)
{
	int error;

	/* Nothing was drawn. */
	drawn = 0;
	drawn_scroll = -1;
	error = shell_render_init(&render);
	check(error == 0, "the lock is made");

	/* The thread, in the CPU's way. */
	shell_render_select(&render, tab);
	shell_render_resize(&render, TEST_WIDTH, TEST_HEIGHT, 0, 0U);
	error = shell_render_start(&render, NULL, NULL, NULL, woken, NULL);
	check(error == 0, "the thread starts");
	test_commit(0);
	test_drawn(1);
}

/* Stops the thread and gives its memory back. */
static void
test_end(
	void)
{
	/* The thread first. */
	shell_render_stop(&render, pump, NULL);
	shell_render_close(&render);
}

/* A page nothing moves is drawn without a question. */
static void
case_still_page_asks_nothing(
	void)
{
	/* The first frame was drawn, and one more is. */
	test_begin();
	test_commit(5);
	test_drawn(2);
	check(portable_atomic_load(&drawn_scroll, PORTABLE_ACQUIRE) == 5, "still: the frame is drawn without an answer");
	test_end();
}

/* A frame of a page that moves is drawn with the scroll placed for it, not with the page's frame before. */
static void
case_frame_has_the_scroll(
	void)
{
	unsigned long commits;
	int asked;

	/* A frame is wanted: it asks. */
	test_begin();
	shell_render_scroll_follow(&render, 1);
	test_commit(10);
	asked = test_asked();
	check(asked, "moves: the frame asks for its scroll");

	/* The scroll is placed; the frame waits for the page's with it. */
	commits = shell_render_commits(&render);
	shell_render_scroll_answer(&render, commits, 1);
	check(portable_atomic_load(&drawn, PORTABLE_ACQUIRE) == 1, "moves: nothing is drawn before the page's frame");
	test_commit(20);
	test_drawn(2);
	check(portable_atomic_load(&drawn_scroll, PORTABLE_ACQUIRE) == 20, "moves: the frame has the scroll placed for it");
	test_end();
}

/* A scroll that stays where it is holds no frame. */
static void
case_scroll_that_stays(
	void)
{
	unsigned long commits;
	int asked;

	/* The answer says that nothing moved. */
	test_begin();
	shell_render_scroll_follow(&render, 1);
	test_commit(10);
	asked = test_asked();
	check(asked, "stays: the frame asks");
	commits = shell_render_commits(&render);
	shell_render_scroll_answer(&render, commits, 0);
	test_drawn(2);
	check(portable_atomic_load(&drawn_scroll, PORTABLE_ACQUIRE) == 10, "stays: the frame is the page's last");

	/* The question is closed. */
	asked = shell_render_scroll_asked(&render);
	check(!asked, "stays: nothing is asked any more");
	test_end();
}

/* A window's thread that does not answer holds the frame only a little. */
static void
case_busy_window_is_left(
	void)
{
	uint64_t begin;
	uint64_t waited;

	/* No one answers. */
	test_begin();
	shell_render_scroll_follow(&render, 1);
	begin = kl_clock_us();
	test_commit(10);
	test_drawn(2);
	waited = kl_clock_us() - begin;
	check(waited >= 3000U, "busy: the frame waits for its scroll");
	check(waited < 100000U, "busy: the frame is drawn without an answer");
	test_end();
}

/* A stop while a frame waits ends the thread. */
static void
case_stop_ends_the_wait(
	void)
{
	int asked;

	/* The question is open as the thread is stopped. */
	test_begin();
	shell_render_scroll_follow(&render, 1);
	test_commit(10);
	asked = test_asked();
	check(asked, "stop: the frame asks");
	test_end();
}

/* Runs the cases and reports them. */
int
main(
	void)
{
	/* Runs each case with a thread of its own. */
	case_still_page_asks_nothing();
	case_frame_has_the_scroll();
	case_scroll_that_stays();
	case_busy_window_is_left();
	case_stop_ends_the_wait();

	/* Says that a check failed. */
	if (failures != 0U) {
		printf("browser-shell-scroll-ask-host-test: FAIL (%u checks, %u failed)\n", checks, failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-shell-scroll-ask-host-test: PASS (%u checks, 0 failed)\n", checks);
	return 0;
}
