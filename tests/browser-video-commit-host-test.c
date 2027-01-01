/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the browser's video goes with the commit of its own
 * frame (userland/desktop/browser/shell/present.c, video.c).  A present's
 * commit is sent later by a thread of the system's Vulkan; the Vulkan of
 * this test sends a present's commit when its fence is waited for, or when
 * the test says so.  A place told before the commit of the present before
 * was sent would go with that one, one frame too early: each case counts
 * the commits sent when the video is told its place.
 *
 * Built and run by tests/browser-video-commit-host-test.sh.
 */

#include "shell/internal.h"

#include <stdio.h>
#include <string.h>

/* The presents made and the commits of them sent so far (the presents before sent_presents). */
static unsigned made_presents;
static unsigned sent_presents;

/* The fence each present carried, by its number (0 for none), and the fences that were signaled and not reset. */
#define TEST_PRESENTS	64U
static uintptr_t present_fences[TEST_PRESENTS];
static int signaled[64];

/* The fences made, whose handles count from 1. */
static uintptr_t made_fences;

/* Whether the commits are stuck (no wait brings them), and the submissions and the waits for a present's fence made. */
static int stuck;
static unsigned submits;
static unsigned waits;

/* The layer the next frame tells of, and whether it tells of one. */
static struct browser_video_layer shown_layer;
static size_t shown_count;

/* The places the video was told, and what was true at the last one. */
static unsigned places;
static int place_y;
static int place_shown;
static unsigned place_sent;
static unsigned place_submits;

/* The presenter, the window's video and the thread's state the program has. */
static struct shell_present present;
static struct shell_target targets[1];
static struct shell_video video;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static void test_send(unsigned count);
static VkResult test_frame(int y);
static void case_place_goes_with_its_frame(void);
static void case_still_video_does_not_wait(void);
static void case_hidden_goes_with_its_frame(void);
static void case_stuck_commit_is_left(void);
static void case_fences_come_back(void);
static void case_cpu_does_not_wait(void);

/* The clock stands still. */
uint64_t
kl_clock_us(
	void)
{
	return 1000000U;
}

/* The frame's fence is always done; a present's brings its commit, and those before it. */
VkResult
vkWaitForFences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout)
{
	uintptr_t name;
	unsigned index;

	(void)device;
	(void)count;
	(void)all;
	(void)timeout;

	/* The frame's own fence, which the test leaves without a handle. */
	name = (uintptr_t)fences[0];
	if (name == 0U)
		return VK_SUCCESS;

	/* The fence of a present that is not sent yet. */
	for (index = sent_presents; index < made_presents; index++) {
		if (present_fences[index] != name)
			continue;
		waits++;
		if (stuck)
			return VK_TIMEOUT;
		test_send(index + 1U);
		return VK_SUCCESS;
	}

	/* Any other is done. */
	return VK_SUCCESS;
}

/* Whether a present's fence was signaled. */
VkResult
vkGetFenceStatus(
	VkDevice device,
	VkFence fence)
{
	(void)device;
	if (signaled[(uintptr_t)fence])
		return VK_SUCCESS;
	return VK_NOT_READY;
}

/* Makes a fence unsignaled. */
VkResult
vkResetFences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences)
{
	(void)device;
	(void)count;
	signaled[(uintptr_t)fences[0]] = 0;
	return VK_SUCCESS;
}

/* There is always an image. */
VkResult
vkAcquireNextImageKHR(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint64_t timeout,
	VkSemaphore semaphore,
	VkFence fence,
	uint32_t *image)
{
	(void)device;
	(void)swapchain;
	(void)timeout;
	(void)semaphore;
	(void)fence;
	*image = 0U;
	return VK_SUCCESS;
}

/* The command buffer starts over. */
VkResult
vkResetCommandBuffer(
	VkCommandBuffer command,
	VkCommandBufferResetFlags flags)
{
	(void)command;
	(void)flags;
	return VK_SUCCESS;
}

/* The recording begins. */
VkResult
vkBeginCommandBuffer(
	VkCommandBuffer command,
	const VkCommandBufferBeginInfo *info)
{
	(void)command;
	(void)info;
	return VK_SUCCESS;
}

/* The recording ends. */
VkResult
vkEndCommandBuffer(
	VkCommandBuffer command)
{
	(void)command;
	return VK_SUCCESS;
}

/* The frame's work is submitted. */
VkResult
vkQueueSubmit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submit,
	VkFence fence)
{
	(void)queue;
	(void)count;
	(void)submit;
	(void)fence;
	submits++;
	return VK_SUCCESS;
}

/* The present is queued: its commit is sent later. */
VkResult
vkQueuePresentKHR(
	VkQueue queue,
	const VkPresentInfoKHR *info)
{
	const VkSwapchainPresentFenceInfoEXT *fences;

	(void)queue;

	/* The fence it carries, when it carries one. */
	fences = info->pNext;
	present_fences[made_presents] = 0U;
	if (fences != NULL)
		present_fences[made_presents] = (uintptr_t)fences->pFences[0];
	made_presents++;
	return VK_SUCCESS;
}

/* The view draws nothing here. */
int
browser_view_render(
	struct browser_view *view,
	const struct browser_target *target,
	VkCommandBuffer command,
	uint64_t *serial)
{
	(void)view;
	(void)target;
	(void)command;
	*serial = 1U;
	return 0;
}

/* The page stands still. */
double
browser_view_drawn_scroll_y(
	const struct browser_view *view)
{
	(void)view;
	return 0.0;
}

/* The view hears of the submission. */
void
browser_view_submitted(
	struct browser_view *view,
	int submitted)
{
	(void)view;
	(void)submitted;
}

/* The layers of the frame just drawn. */
int
browser_view_video_layers(
	struct browser_view *view,
	struct browser_video_layer *layers,
	size_t capacity,
	size_t *count)
{
	(void)view;
	(void)capacity;
	layers[0] = shown_layer;
	*count = shown_count;
	return 0;
}

/* The video is told a place. */
int
kl_video_place(
	struct kl_video *called_video,
	const struct kl_video_place *place,
	const struct kl_video_picture *picture)
{
	(void)called_video;
	(void)picture;
	places++;
	place_y = place->y;
	place_shown = place->shown;
	place_sent = sent_presents;
	place_submits = submits;
	return 0;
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

/* A presenter with its fences, a video in the GPU's way, and no present made. */
static void
test_reset(
	void)
{
	size_t index;

	/* Nothing was presented, and nothing is stuck. */
	made_presents = 0U;
	sent_presents = 0U;
	made_fences = 0U;
	stuck = 0;
	submits = 0U;
	waits = 0U;
	places = 0U;
	place_y = 0;
	place_shown = 0;
	place_sent = 0U;
	memset(present_fences, 0, sizeof(present_fences));
	memset(signaled, 0, sizeof(signaled));

	/* The presenter, whose fences are made as its commands are. */
	memset(&present, 0, sizeof(present));
	present.fences_ok = 1;
	present.extent.width = 800U;
	present.extent.height = 600U;
	present.targets = targets;
	for (index = 0; index < sizeof(present.video_fence) / sizeof(present.video_fence[0]); index++) {
		made_fences++;
		present.video_fence[index] = (VkFence)made_fences;
	}

	/* The video, which the drawing thread places. */
	memset(&video, 0, sizeof(video));
	video.kl = (struct kl_video *)&video;
	video.present = &present;
	video.await = -1;
	video.sync = 1;

	/* A picture of 400 x 225 is shown from the first frame on. */
	memset(&shown_layer, 0, sizeof(shown_layer));
	shown_layer.shown = 1;
	shown_layer.width = 400;
	shown_layer.height = 225;
	shown_count = 1;
}

/* Sends the commits of the first count presents: their fences are signaled. */
static void
test_send(
	unsigned count)
{
	/* Each present not sent yet. */
	for (; sent_presents < count; sent_presents++)
		signaled[present_fences[sent_presents]] = 1;
}

/* Draws and presents a frame whose hole is at a height. */
static VkResult
test_frame(
	int y)
{
	uint64_t serial;
	VkResult result;

	/* The frame, as the drawing thread makes it. */
	shown_layer.y = y;
	result = shell_present_frame(&present, NULL, NULL, NULL, NULL, &video, &serial);
	return result;
}

/* A video that moves with each frame is told each place once the commit before its frame's was sent. */
static void
case_place_goes_with_its_frame(
	void)
{
	unsigned frame;

	/* The first frame: no present is before it. */
	test_reset();
	(void)test_frame(10);
	check(places == 1U && place_y == 10, "moves: the first place is told");

	/* Each later one: the commits of all the presents before it were sent, and its own work was submitted. */
	for (frame = 2U; frame <= 12U; frame++) {
		(void)test_frame((int)frame * 10);
		check(places == frame && place_y == (int)frame * 10, "moves: each place is told");
		check(place_sent == frame - 1U, "moves: the place is told after the commit of the frame before");
		check(place_submits == frame, "moves: the frame's work does not wait");
	}
	check(made_presents == 12U, "moves: every frame is presented");
}

/* A video that stands still delays no present, and its next place still waits for the last one. */
static void
case_still_video_does_not_wait(
	void)
{
	unsigned frame;

	/* Six frames with the video in one place. */
	test_reset();
	for (frame = 1U; frame <= 6U; frame++)
		(void)test_frame(10);
	check(places == 1U, "still: one place is told");
	check(waits == 0U, "still: no present waits");

	/* It moves: every commit so far was sent first. */
	(void)test_frame(20);
	check(places == 2U && place_sent == 6U, "still: the next place waits for the present before it");
}

/* A video scrolled out of sight goes with the frame that has no hole. */
static void
case_hidden_goes_with_its_frame(
	void)
{
	/* Two frames show it, the third does not. */
	test_reset();
	(void)test_frame(10);
	(void)test_frame(20);
	shown_layer.shown = 0;
	(void)test_frame(20);
	check(places == 3U && place_shown == 0, "hidden: it is told");
	check(place_sent == 2U, "hidden: after the commit of the last frame with the hole");
}

/* A commit that does not come (no one shows the window) holds no frame for good. */
static void
case_stuck_commit_is_left(
	void)
{
	VkResult result;

	/* The second frame waits once and goes on. */
	test_reset();
	(void)test_frame(10);
	stuck = 1;
	result = test_frame(20);
	check(result == VK_SUCCESS, "stuck: the frame is presented");
	check(waits == 1U, "stuck: one wait");
	check(places == 2U && place_y == 20, "stuck: the place is told all the same");
}

/* Presents whose commits stay behind use up the fences; they come back once the commits are sent. */
static void
case_fences_come_back(
	void)
{
	unsigned frame;

	/* More presents than fences, none of them sent: the later ones go without. */
	test_reset();
	for (frame = 0U; frame < 12U; frame++)
		(void)test_frame(10);
	check(made_presents == 12U && present_fences[11] == 0U, "fences: a present goes without when all wait");

	/* The commits are sent: the next present has one again. */
	test_send(12U);
	(void)test_frame(10);
	check(present_fences[12] != 0U, "fences: the next present has one again");
}

/* The CPU's way commits the window itself: nothing is waited for. */
static void
case_cpu_does_not_wait(
	void)
{
	struct shell_video_frame frame;

	/* A frame of the CPU's with the video in a new place, after a present that was not sent. */
	test_reset();
	(void)test_frame(10);
	video.present = NULL;
	memset(&frame, 0, sizeof(frame));
	frame.layers[0] = shown_layer;
	frame.layers[0].y = 40;
	frame.count = 1;
	shell_video_cpu_place(&video, &frame);
	check(places == 2U && place_y == 40, "cpu: the place is told");
	check(waits == 0U, "cpu: nothing is waited for");
}

/* Runs the cases and reports them. */
int
main(
	void)
{
	/* Runs each case with a presenter of its own. */
	case_place_goes_with_its_frame();
	case_still_video_does_not_wait();
	case_hidden_goes_with_its_frame();
	case_stuck_commit_is_left();
	case_fences_come_back();
	case_cpu_does_not_wait();

	/* Says that a check failed. */
	if (failures != 0U) {
		printf("browser-video-commit-host-test: FAIL (%u checks, %u failed)\n", checks, failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-video-commit-host-test: PASS (%u checks, 0 failed)\n", checks);
	return 0;
}
