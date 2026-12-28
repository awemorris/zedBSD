/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a drawing on the GPU (lavapipe) which could not give
 * every filtered box its filter asks to be drawn again, and that the asking
 * ends (libbrowser).  The GPU takes only so many passes of filters in one
 * frame and the CPU only so many pixels of url() programs, so a screen of
 * boxes with long filters is filled over more than one drawing: a view of
 * its own threads tells the drawing thread (frame_wake), a view of the
 * caller's thread its caller (the redraw callback), and each drawing draws
 * more boxes until all have their filters, after which nothing is asked.  Past
 * the pictures a frame has, the CPU draws the rest a few in each drawing,
 * keeping the ones it drew before without counting them again.  A box too
 * large for the CPU's budget, past the pictures a frame has, never gets its
 * filter; the asking ends then too.
 *
 *   browser-view-filter-wake-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-filter-wake-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * pages and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include <vulkan/vulkan.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		2880U
#define HEIGHT		1800U
#define PIXELS		(WIDTH * HEIGHT)
#define SHOWN_LIMIT_MS	20000.0
#define QUIET_MS	500.0
#define DRAWS_MOST	12U
#define STEPS		28
#define CARDS		60U
#define SMALL		150U
#define COSTLY		150U
#define TRANSFERS	8

static unsigned checks;
static unsigned failures;

/* How many times the view asked for another drawing: from the drawing thread's wake or the caller's callback. */
static volatile unsigned asked;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static double
now_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

static void
frame_wake(void *context)
{
	(void)context;
	__atomic_fetch_add(&asked, 1U, __ATOMIC_SEQ_CST);
}

static void
redraw(void *context, struct browser_view *view)
{
	(void)context;
	(void)view;
	__atomic_fetch_add(&asked, 1U, __ATOMIC_SEQ_CST);
}

static unsigned
asks(void)
{
	return __atomic_load_n(&asked, __ATOMIC_SEQ_CST);
}

/* Runs the view's work until it asks past a count or the time is out: 1 when it asked. */
static int
wait_ask(struct browser_view *view, unsigned before, double limit_ms)
{
	double end;

	end = now_ms() + limit_ms;
	for (;;) {
		browser_view_process(view);
		if (asks() > before)
			return 1;
		if (now_ms() > end)
			return 0;
		usleep(5000);
	}
}

/* Waits until the view has shown the page and asks nothing for a while. */
static int
wait_shown(struct browser_view *view)
{
	double end;

	end = now_ms() + SHOWN_LIMIT_MS;
	while (browser_view_url(view) == NULL) {
		browser_view_process(view);
		if (now_ms() > end)
			return 0;
		usleep(5000);
	}
	while (wait_ask(view, asks(), QUIET_MS)) {
		if (now_ms() > end)
			return 0;
	}
	return 1;
}

/* The color of the card of an index (0xRRGGBB, never white). */
static uint32_t
card_color(unsigned index)
{
	return ((180U + index % 70U) << 16) | ((index * 13U % 200U) << 8) | ((index * 29U % 200U));
}

/* A <filter> that moves its input STEPS pixels to the right, one pixel a step. */
static void
write_filter(FILE *file)
{
	int step;

	fprintf(file, "<!DOCTYPE html>\n<meta charset=\"utf-8\">\n<style>body { margin: 0; background: #fff; overflow: hidden; } "
	    "div { position: absolute; filter: url(#f); }</style>\n<svg width=\"0\" height=\"0\" style=\"position:absolute\"><filter id=\"f\">");
	for (step = 0; step < STEPS; step++)
		fprintf(file, "<feOffset dx=\"1\" dy=\"0\"/>");
	fprintf(file, "</filter></svg>\n");
}

/* A screen of CARDS cards of 248 by 240. */
static int
write_cards(const char *path)
{
	FILE *file;
	unsigned index;

	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	write_filter(file);
	for (index = 0; index < CARDS; index++)
		fprintf(file, "<div style=\"left:%upx;top:%upx;width:248px;height:240px;background:#%06x\"></div>\n",
		    20U + 288U * (index % 10U), 20U + 280U * (index / 10U), card_color(index));
	return fclose(file) == 0 ? 0 : EIO;
}

/* More small boxes than a frame has pictures, and after them one too large for the CPU's budget. */
static int
write_huge(const char *path)
{
	FILE *file;
	unsigned index;

	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	write_filter(file);
	for (index = 0; index < SMALL; index++)
		fprintf(file, "<div style=\"left:%upx;top:%upx;width:40px;height:40px;background:#%06x\"></div>\n",
		    20U + 56U * (index % 50U), 20U + 56U * (index / 50U), card_color(index));
	fprintf(file, "<div style=\"left:40px;top:300px;width:1500px;height:1400px;background:#2468ac\"></div>\n");
	return fclose(file) == 0 ? 0 : EIO;
}

/* The color of the costly box of an index (0xRRGGBB, every channel in the middle, so that a gamma changes it). */
static uint32_t
costly_color(unsigned index)
{
	return ((90U + index % 90U) << 16) | ((90U + index * 7U % 90U) << 8) | (90U + index * 13U % 90U);
}

/*
 * More boxes than a frame has pictures, each with a filter costly on the CPU
 * (TRANSFERS gammas), so that the CPU's budget takes only a few of the rest
 * in each drawing.
 */
static int
write_costly(const char *path)
{
	FILE *file;
	unsigned index;
	int step;

	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	fprintf(file, "<!DOCTYPE html>\n<meta charset=\"utf-8\">\n<style>body { margin: 0; background: #fff; overflow: hidden; } "
	    "div { position: absolute; width: 150px; height: 150px; filter: url(#g); }</style>\n"
	    "<svg width=\"0\" height=\"0\" style=\"position:absolute\"><filter id=\"g\" color-interpolation-filters=\"sRGB\">");
	for (step = 0; step < TRANSFERS; step++)
		fprintf(file, "<feComponentTransfer><feFuncR type=\"gamma\" exponent=\"1.1\"/><feFuncG type=\"gamma\" exponent=\"1.1\"/>"
		    "<feFuncB type=\"gamma\" exponent=\"1.1\"/></feComponentTransfer>");
	fprintf(file, "</filter></svg>\n");
	for (index = 0; index < COSTLY; index++)
		fprintf(file, "<div style=\"left:%upx;top:%upx;background:#%06x\"></div>\n",
		    20U + 180U * (index % 15U), 10U + 175U * (index / 15U), costly_color(index));
	return fclose(file) == 0 ? 0 : EIO;
}

static uint32_t
pixel_at(const uint32_t *picture, unsigned x, unsigned y)
{
	return picture[(size_t)y * WIDTH + x] & 0xffffffU;
}

/* How many cards are drawn with their filter (moved right: the left edge is white, past the right edge is the card). */
static unsigned
cards_filtered(const uint32_t *picture)
{
	unsigned count;
	unsigned index;
	unsigned x;
	unsigned y;

	count = 0;
	for (index = 0; index < CARDS; index++) {
		x = 20U + 288U * (index % 10U);
		y = 20U + 280U * (index / 10U);
		if (pixel_at(picture, x + 10U, y + 100U) == 0xffffffU && pixel_at(picture, x + 258U, y + 100U) == card_color(index))
			count++;
	}
	return count;
}

/* How many of the small boxes are drawn with their filter. */
static unsigned
small_filtered(const uint32_t *picture)
{
	unsigned count;
	unsigned index;
	unsigned x;
	unsigned y;

	count = 0;
	for (index = 0; index < SMALL; index++) {
		x = 20U + 56U * (index % 50U);
		y = 20U + 56U * (index / 50U);
		if (pixel_at(picture, x + 5U, y + 20U) == 0xffffffU && pixel_at(picture, x + 42U, y + 20U) == card_color(index))
			count++;
	}
	return count;
}

/* How many of the costly boxes are drawn with their filter (their color changed). */
static unsigned
costly_filtered(const uint32_t *picture)
{
	unsigned count;
	unsigned index;

	count = 0;
	for (index = 0; index < COSTLY; index++) {
		if (pixel_at(picture, 95U + 180U * (index % 15U), 85U + 175U * (index / 15U)) != costly_color(index))
			count++;
	}
	return count;
}

/*
 * Draws the view into the image of the offscreen on its GPU, as the window's
 * drawing thread (a view of its own threads) or a caller that records does,
 * tells it was submitted, and reads it back.  0 or an error.
 */
static int
render_gpu(struct browser_view *view, int own, struct browser_offscreen *offscreen, const struct browser_gpu *gpu, const struct browser_target *target, uint32_t *pixels)
{
	VkCommandPoolCreateInfo pool_info;
	VkCommandBufferAllocateInfo allocate;
	VkCommandBufferBeginInfo begin;
	VkFenceCreateInfo fence_info;
	VkSubmitInfo submit;
	VkCommandPool pool;
	VkCommandBuffer commands;
	VkFence fence;
	VkQueue queue;
	VkResult result;
	struct browser_gpu_failure failure;
	uint64_t serial;
	int error;

	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.queueFamilyIndex = gpu->queue_family;
	result = vkCreateCommandPool(gpu->device, &pool_info, NULL, &pool);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1;
	result = vkAllocateCommandBuffers(gpu->device, &allocate, &commands);
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (result == VK_SUCCESS)
		result = vkBeginCommandBuffer(commands, &begin);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}
	serial = 0;
	if (own)
		error = browser_view_render(view, target, commands, &serial);
	else
		error = browser_view_record(view, target, commands);
	result = vkEndCommandBuffer(commands);
	if (error == 0 && result != VK_SUCCESS)
		error = EIO;
	fence = VK_NULL_HANDLE;
	if (error == 0) {
		memset(&fence_info, 0, sizeof(fence_info));
		fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		result = vkCreateFence(gpu->device, &fence_info, NULL, &fence);
		vkGetDeviceQueue(gpu->device, gpu->queue_family, 0, &queue);
		memset(&submit, 0, sizeof(submit));
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &commands;
		if (result == VK_SUCCESS)
			result = vkQueueSubmit(queue, 1, &submit, fence);
		if (result == VK_SUCCESS)
			result = vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, UINT64_MAX);
		if (result != VK_SUCCESS)
			error = EIO;
		browser_view_submitted(view, result == VK_SUCCESS);
	}
	if (fence != VK_NULL_HANDLE)
		vkDestroyFence(gpu->device, fence, NULL);
	vkDestroyCommandPool(gpu->device, pool, NULL);
	if (error != 0)
		return error;

	memset(&failure, 0, sizeof(failure));
	return browser_offscreen_read(offscreen, pixels, (size_t)WIDTH * sizeof(uint32_t), &failure);
}

/*
 * Loads a page into a view on the GPU and draws it as long as the view asks,
 * then waits to see that it asks no more.  Reports the drawings made, or 0
 * when it could not be drawn, with the first and last pictures.
 */
static unsigned
draw_while_asked(const struct browser_fonts *fonts, int own, const char *path, uint32_t *first, uint32_t *last)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_offscreen *offscreen;
	struct browser_gpu_failure failure;
	struct browser_gpu gpu;
	struct browser_target target;
	struct browser_view *view;
	unsigned draws;
	unsigned before;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.redraw = redraw;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (own) {
		options.threading = BROWSER_THREADING_OWN;
		options.frame_wake = frame_wake;
	} else {
		options.callbacks = &callbacks;
	}
	error = browser_view_create(&options, &view);
	if (error != 0) {
		check(0, "the view is made");
		return 0;
	}
	memset(&failure, 0, sizeof(failure));
	error = browser_offscreen_create(WIDTH, HEIGHT, &offscreen, &failure);
	if (error != 0) {
		printf("  no offscreen (%d, %s, %d)\n", error, failure.operation != NULL ? failure.operation : "?", (int)failure.result);
		check(0, "the offscreen image is made");
		browser_view_destroy(view);
		return 0;
	}
	browser_offscreen_target(offscreen, &gpu, &target);
	browser_view_set_gpu(view, &gpu);
	error = browser_view_load(view, path);
	check(error == 0, "the view loads");
	if (own)
		check(wait_shown(view), "the page is shown");
	else
		check(browser_view_settle(view, 5000.0, 0U) == 0, "the page settles");

	/* Draws, and again while the drawing asked (the ask comes during the drawing, or a little after). */
	draws = 0;
	for (;;) {
		before = asks();
		error = render_gpu(view, own, offscreen, &gpu, &target, last);
		if (error != 0) {
			check(0, "the view is drawn");
			draws = 0;
			break;
		}
		draws++;
		if (draws == 1U)
			memcpy(first, last, (size_t)PIXELS * sizeof(uint32_t));
		if (!wait_ask(view, before, QUIET_MS))
			break;
		if (draws >= DRAWS_MOST) {
			check(0, "the view stops asking to be drawn");
			break;
		}
	}
	browser_view_set_gpu(view, NULL);
	browser_offscreen_destroy(offscreen);
	browser_view_destroy(view);
	return draws;
}

/* A screen of cards: filled over more than one drawing, then left alone. */
static void
test_cards(const struct browser_fonts *fonts, int own, const char *path, uint32_t *first, uint32_t *last)
{
	const char *kind;
	char what[256];
	unsigned draws;
	unsigned before;
	unsigned after;

	kind = own ? "own threads" : "caller's thread";
	draws = draw_while_asked(fonts, own, path, first, last);
	if (draws == 0U)
		return;
	before = cards_filtered(first);
	after = cards_filtered(last);
	printf("%s: %u drawings, %u cards filtered at first, %u at last\n", kind, draws, before, after);
	snprintf(what, sizeof(what), "%s: the first drawing leaves cards out (%u of %u drawn filtered)", kind, before, CARDS);
	check(before < CARDS, what);
	snprintf(what, sizeof(what), "%s: every card is filtered in the end (%u)", kind, after);
	check(after == CARDS, what);
	snprintf(what, sizeof(what), "%s: a few drawings fill the screen (%u)", kind, draws);
	check(draws >= 2U && draws <= 5U, what);
}

/* Costly boxes past the pictures of a frame: the CPU draws them a few at a time, keeping what it drew. */
static void
test_costly(const struct browser_fonts *fonts, const char *path, uint32_t *first, uint32_t *last)
{
	char what[256];
	unsigned draws;
	unsigned before;
	unsigned after;

	draws = draw_while_asked(fonts, 1, path, first, last);
	if (draws == 0U)
		return;
	before = costly_filtered(first);
	after = costly_filtered(last);
	printf("costly: %u drawings, %u boxes filtered at first, %u at last\n", draws, before, after);
	snprintf(what, sizeof(what), "costly: every box is filtered in the end (%u of %u)", after, COSTLY);
	check(before < COSTLY && after == COSTLY, what);
}

/* A box past both limits: the others are filtered, and the view stops asking. */
static void
test_huge(const struct browser_fonts *fonts, const char *path, uint32_t *first, uint32_t *last)
{
	char what[256];
	unsigned draws;
	unsigned small;

	draws = draw_while_asked(fonts, 1, path, first, last);
	if (draws == 0U)
		return;
	small = small_filtered(last);
	printf("huge: %u drawings, %u small boxes filtered at first, %u at last\n", draws, small_filtered(first), small);
	snprintf(what, sizeof(what), "huge: every small box is filtered (%u of %u)", small, SMALL);
	check(small == SMALL, what);
	check(pixel_at(last, 45U, 1000U) == 0x2468acU, "huge: the box past the budget is drawn without its filter");
	snprintf(what, sizeof(what), "huge: the asking ends (%u drawings)", draws);
	check(draws >= 2U && draws <= 3U, what);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char cards[1024];
	char huge[1024];
	char costly[1024];
	uint32_t *first;
	uint32_t *last;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-filter-wake-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(cards, sizeof(cards), "%s/cards.html", argv[1]);
	snprintf(huge, sizeof(huge), "%s/huge.html", argv[1]);
	snprintf(costly, sizeof(costly), "%s/costly.html", argv[1]);
	if (write_cards(cards) != 0 || write_huge(huge) != 0 || write_costly(costly) != 0) {
		printf("FAIL: the pages were not written\n");
		return 2;
	}
	first = calloc(PIXELS, sizeof(uint32_t));
	last = calloc(PIXELS, sizeof(uint32_t));
	if (first == NULL || last == NULL) {
		printf("FAIL: no memory for the pictures\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	test_cards(&fonts, 1, cards, first, last);
	test_costly(&fonts, costly, first, last);
	test_huge(&fonts, huge, first, last);
	test_cards(&fonts, 0, cards, first, last);

	free(first);
	free(last);
	printf("browser-view-filter-wake-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
