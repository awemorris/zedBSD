/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When the browser shell's drawing thread (render.c) says that a card is in
 * the window: with the first frame the card is in that was presented, on the
 * CPU's way and on the GPU's, not when the card is given, nor by a frame of
 * the card before.  The view and the presenter are the test's, and the view's
 * drawing can be held so that a frame is under way when the cards change.
 */

#include "shell/internal.h"
#include "userland/desktop/portable.h"

#include <stdio.h>
#include <string.h>

/* The window's size, and the card's. */
#define TEST_WIDTH	64U
#define TEST_HEIGHT	48U
#define TEST_CARD	8U

/* The longest the test waits for the drawing thread, in milliseconds. */
#define TEST_WAIT_MS	5000U

static struct shell_render render;
static struct shell_present present;
static const struct shell_tab *const tab = (const struct shell_tab *)&present;
static uint32_t card[TEST_CARD * TEST_CARD];
static int held;
static int turns;
static int drawing;
static int drawn;
static int failures;

static void check(int ok, const char *what);
static void wait_drawn(int count);
static int show(void);
static void test_cpu(void);
static void test_gpu(int copy);
static void test_place(void);

/* The view's frame; while the test holds them, each waits for its turn. */
int
browser_view_render_pixels(
	struct browser_view *view,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	size_t stride)
{
	(void)view;
	memset(pixels, 0, (size_t)height * stride);
	(void)width;
	portable_atomic_store(&drawing, 1, PORTABLE_RELEASE);
	while (portable_atomic_load(&held, PORTABLE_ACQUIRE) && portable_atomic_load(&turns, PORTABLE_ACQUIRE) == 0)
		kl_thread_sleep(1U);
	if (portable_atomic_load(&held, PORTABLE_ACQUIRE))
		(void)portable_atomic_fetch_sub(&turns, 1, PORTABLE_ACQ_REL);
	portable_atomic_store(&drawing, 0, PORTABLE_RELEASE);
	return 0;
}

/* The GPU's frame, presented at once. */
VkResult
shell_present_frame(
	struct shell_present *target,
	struct browser_view *view,
	const struct shell_overlay *strip,
	const struct shell_overlay *bar,
	const struct shell_overlay *overlay,
	struct shell_video *video,
	uint64_t *serial)
{
	(void)target;
	(void)view;
	(void)strip;
	(void)bar;
	(void)overlay;
	(void)video;
	*serial = 1U;
	return VK_SUCCESS;
}

/* The scroll a frame was drawn at. */
double
browser_view_drawn_scroll_y(
	const struct browser_view *view)
{
	(void)view;
	return 0.0;
}

/* The page's animation frames: none. */
void
browser_view_presented(
	struct browser_view *view,
	uint64_t serial)
{
	(void)view;
	(void)serial;
}

/* The swapchain keeps its size. */
VkResult
shell_present_resize(
	struct shell_present *target,
	struct browser_view *view,
	uint32_t width,
	uint32_t height)
{
	(void)target;
	(void)view;
	(void)width;
	(void)height;
	return VK_SUCCESS;
}

/* No failure is one of memory. */
int
shell_present_memory_error(
	VkResult result)
{
	(void)result;
	return 0;
}

/* Never dropped. */
void
shell_present_drop(
	struct shell_present *target,
	struct browser_view *view)
{
	(void)target;
	(void)view;
}

/* No video is under the window. */
int
shell_video_gpu_deadline(
	const struct shell_video *video)
{
	(void)video;
	return -1;
}

int
shell_video_gpu_step(
	struct shell_video *video,
	int *redraw)
{
	(void)video;
	*redraw = 0;
	return 0;
}

void
shell_video_cpu_layers(
	struct shell_video *video,
	struct shell_video_frame *frame)
{
	(void)video;
	(void)frame;
}

void
shell_video_cpu_merge(
	struct shell_video_frame *from,
	struct shell_video_frame *to)
{
	(void)from;
	(void)to;
}

void
shell_video_frame_release(
	struct shell_video_frame *frame)
{
	(void)frame;
}

/* The drawing thread drew a frame. */
static void
woken(
	void *context)
{
	(void)context;
	(void)portable_atomic_fetch_add(&drawn, 1, PORTABLE_ACQ_REL);
}

/* The window's events while the thread ends: none. */
static void
pump(
	void *context)
{
	(void)context;
	kl_thread_sleep(1U);
}

/* Counts a failed check. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Waits until the drawing thread told of as many frames in all. */
static void
wait_drawn(
	int count)
{
	unsigned waited;

	for (waited = 0U; waited < TEST_WAIT_MS; waited++) {
		if (portable_atomic_load(&drawn, PORTABLE_ACQUIRE) >= count)
			return;
		kl_thread_sleep(1U);
	}
	check(0, "a frame is drawn");
}

/* Shows the CPU's frame drawn last, as the window's thread does; says whether it was a new one. */
static int
show(void)
{
	int fresh;

	(void)shell_render_cpu_frame(&render, &fresh);
	if (fresh)
		shell_render_presented(&render, 0U);
	return fresh;
}

/* The CPU's way: the window's thread presents each frame. */
static void
test_cpu(void)
{
	uint64_t first;
	unsigned waited;
	int fresh;

	/* A frame without a card. */
	drawn = 0;
	check(shell_render_init(&render) == 0, "the lock is made");
	shell_render_select(&render, tab);
	shell_render_resize(&render, TEST_WIDTH, TEST_HEIGHT, 0, 0U);
	check(shell_render_start(&render, NULL, NULL, NULL, woken, NULL) == 0, "the thread starts");
	shell_render_frame_wake(&render, tab);
	wait_drawn(1);
	check(show() && shell_render_card_us(&render) == 0U, "no card, none shown");

	/* A card: not shown when it is given, nor when its frame is drawn, but when that is presented. */
	shell_render_overlay(&render, card, TEST_CARD, TEST_CARD, SHELL_OVERLAY_MIDDLE);
	check(shell_render_card_us(&render) == 0U, "a card given is not shown yet");
	wait_drawn(2);
	check(shell_render_card_us(&render) == 0U, "a card drawn is not shown yet");
	fresh = show();
	first = shell_render_card_us(&render);
	check(fresh && first != 0U, "a card presented is shown");

	/* Drawn again (a button's light): the same card, shown since then. */
	shell_render_overlay(&render, card, TEST_CARD, TEST_CARD, SHELL_OVERLAY_MIDDLE);
	wait_drawn(3);
	check(show() && shell_render_card_us(&render) == first, "the card drawn again is the same card");

	/* Another card while a frame with the first is under way: that frame does not show the new one. */
	portable_atomic_store(&held, 1, PORTABLE_RELEASE);
	shell_render_frame_wake(&render, tab);
	for (waited = 0U; waited < TEST_WAIT_MS && !portable_atomic_load(&drawing, PORTABLE_ACQUIRE); waited++)
		kl_thread_sleep(1U);
	shell_render_overlay(&render, NULL, 0U, 0U, SHELL_OVERLAY_MIDDLE);
	shell_render_overlay(&render, card, TEST_CARD, TEST_CARD, SHELL_OVERLAY_MIDDLE);
	portable_atomic_store(&turns, 1, PORTABLE_RELEASE);
	wait_drawn(4);
	check(show() && shell_render_card_us(&render) == 0U, "a frame with the card before does not show the new one");
	portable_atomic_store(&held, 0, PORTABLE_RELEASE);
	wait_drawn(5);
	check(show() && shell_render_card_us(&render) > first, "its own frame does");

	/* The end. */
	shell_render_stop(&render, pump, NULL);
	shell_render_close(&render);
}

/* The GPU's way: the drawing thread presents; images that take no copies show no card. */
static void
test_gpu(
	int copy)
{
	uint64_t shown_us;

	drawn = 0;
	memset(&present, 0, sizeof(present));
	present.swapchain = (VkSwapchainKHR)(uintptr_t)&present;
	present.extent.width = TEST_WIDTH;
	present.extent.height = TEST_HEIGHT;
	present.copy = copy;
	check(shell_render_init(&render) == 0, "the lock is made");
	shell_render_select(&render, tab);
	shell_render_resize(&render, TEST_WIDTH, TEST_HEIGHT, 0, 0U);
	check(shell_render_start(&render, NULL, NULL, &present, woken, NULL) == 0, "the thread starts");
	shell_render_frame_wake(&render, tab);
	wait_drawn(1);
	check(shell_render_card_us(&render) == 0U, "no card, none shown by the GPU");
	portable_atomic_store(&render.told, 0, PORTABLE_RELEASE);
	shell_render_overlay(&render, card, TEST_CARD, TEST_CARD, SHELL_OVERLAY_MIDDLE);
	wait_drawn(2);
	shown_us = shell_render_card_us(&render);
	if (copy) {
		check(shown_us != 0U, "the GPU's present shows the card");
	} else {
		check(shown_us == 0U, "a card that cannot be copied is not shown");
	}

	/* The end. */
	shell_render_stop(&render, pump, NULL);
	shell_render_close(&render);
}

/* Where a bar held to the right edge goes: below the row's rows, cut to a narrow frame from its left. */
static void
test_place(void)
{
	struct shell_overlay bar;
	struct kl_rect place;

	memset(&bar, 0, sizeof(bar));
	bar.width = 300U;
	bar.height = 40U;
	bar.right = 0;
	bar.top = 36;
	shell_render_place_overlay(&bar, 800U, 600U, &place);
	check(place.x == 500 && place.y == 36 && place.width == 300 && place.height == 40, "a bar is at the right below the row");
	bar.width = 900U;
	shell_render_place_overlay(&bar, 800U, 600U, &place);
	check(place.x == 0 && place.width == 800, "a wider bar is cut to the frame");
}

int
main(void)
{
	test_place();
	test_cpu();
	test_gpu(1);
	test_gpu(0);
	if (failures != 0) {
		printf("browser-shell-card-shown-host-test: FAIL (%d checks)\n", failures);
		return 1;
	}
	printf("browser-shell-card-shown-host-test: PASS\n");
	return 0;
}
