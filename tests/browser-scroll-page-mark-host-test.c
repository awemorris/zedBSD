/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the thumb that shows the page's place while the person
 * scrolls it (libbrowser), in a view of its own threads, drawn with the CPU
 * and on a GPU (lavapipe): there is none at rest and after a scroll a script makes at once;
 * the first drawing at a scroll the program placed has it, also while the
 * view's thread is held up; it is as long and as far down as the view is in
 * the document; it goes a second after the last scroll, and the drawing
 * thread is told; the page is neither laid out nor painted for any of it; and
 * a page the person cannot scroll, one that asks for no scrollbar, and one
 * that fits have none.
 *
 *   browser-scroll-page-mark-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-scroll-page-mark-host-
 * test.sh.  Prints one line per failed check and a summary.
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

#define WIDTH		200U
#define HEIGHT		300U
#define PIXELS		(WIDTH * HEIGHT)

/* The thumb: its columns, its color over white, and how long it shows after a scroll. */
#define MARK_LEFT	192U
#define MARK_RIGHT	198U
#define MARK_GRAY	0xA6U
#define MARK_MS		1000

static unsigned checks;
static unsigned failures;
static volatile unsigned wake_count;

/* Where a picture has the thumb: its rows from top up to bottom (0, 0: none), and how many other pixels are in the right half. */
struct mark {
	unsigned top;
	unsigned bottom;
	unsigned stray;
};

static void
check(int condition, const char *page, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", page, what);
	}
}

static void
frame_wake(void *context)
{
	(void)context;
	__atomic_fetch_add(&wake_count, 1U, __ATOMIC_SEQ_CST);
}

/* Runs the view's side of the program for a while. */
static void
run_for(struct browser_view *view, int milliseconds)
{
	int step;

	for (step = 0; step < milliseconds; step += 5) {
		browser_view_process(view);
		usleep(5000);
	}
}

/* A counter of the view's, or -1. */
static long long
stat_of(struct browser_view *view, const char *name)
{
	struct browser_stats stats;
	unsigned index;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	if (browser_view_stats(view, &stats) != 0)
		return -1;
	for (index = 0; index < stats.count; index++)
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	return -1;
}

/*
 * Draws the latest committed frame of a view into the image of the
 * offscreen on its GPU and reads it back (what the window's drawing thread
 * does, with a fence in place of a present).  Reports 0 or an error.
 */
static int
render_gpu(struct browser_view *view, struct browser_offscreen *offscreen, const struct browser_gpu *gpu, const struct browser_target *target, uint32_t *pixels)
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

	/* The commands, from the queue family the view draws with. */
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
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}

	/* The frame recorded between the begin and the end. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(commands, &begin);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}
	error = browser_view_render(view, target, commands, &serial);
	result = vkEndCommandBuffer(commands);
	if (error == 0 && result != VK_SUCCESS)
		error = EIO;
	if (error != 0) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return error;
	}

	/* Submitted on the device's queue and waited for. */
	memset(&fence_info, 0, sizeof(fence_info));
	fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(gpu->device, &fence_info, NULL, &fence);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}
	vkGetDeviceQueue(gpu->device, gpu->queue_family, 0, &queue);
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &commands;
	result = vkQueueSubmit(queue, 1, &submit, fence);
	if (result == VK_SUCCESS)
		result = vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, UINT64_MAX);
	vkDestroyFence(gpu->device, fence, NULL);
	vkDestroyCommandPool(gpu->device, pool, NULL);
	if (result != VK_SUCCESS)
		return EIO;

	/* The image's pixels. */
	memset(&failure, 0, sizeof(failure));
	error = browser_offscreen_read(offscreen, pixels, (size_t)WIDTH * sizeof(uint32_t), &failure);
	if (error != 0)
		return error;

	/* Succeeded: the pixels hold the frame. */
	return 0;
}

/* Finds the thumb in a picture of a white page (what the pages draw is left of it). */
static struct mark
find_mark(const uint32_t *picture)
{
	struct mark mark;
	unsigned middle;
	unsigned x;
	unsigned y;

	memset(&mark, 0, sizeof(mark));
	middle = (MARK_LEFT + MARK_RIGHT) / 2U;
	for (y = 0; y < HEIGHT; y++) {
		if ((picture[y * WIDTH + middle] & 0xFFU) == MARK_GRAY) {
			if (mark.bottom == 0U)
				mark.top = y;
			mark.bottom = y + 1U;
		}
		for (x = 100U; x < WIDTH; x++)
			if ((x < MARK_LEFT || x >= MARK_RIGHT) && (picture[y * WIDTH + x] & 0xFFFFFFU) != 0xFFFFFFU)
				mark.stray++;
	}
	return mark;
}

/* The view under test, what draws it, and the page's name for the lines. */
struct bench {
	struct browser_view *view;
	struct browser_offscreen *offscreen;
	struct browser_gpu gpu;
	struct browser_target target;
	const char *page;
	uint32_t pixels[PIXELS];
};

/* Draws the view's latest frame into the pixels, on the GPU when there is one. */
static int
draw(struct bench *bench)
{
	if (bench->offscreen != NULL)
		return render_gpu(bench->view, bench->offscreen, &bench->gpu, &bench->target, bench->pixels);
	return browser_view_render_pixels(bench->view, bench->pixels, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
}

/* Draws the view and checks where the thumb is (top and bottom 0: none), a pixel of rounding allowed. */
static void
expect(struct bench *bench, const char *what, unsigned top, unsigned bottom)
{
	struct mark mark;
	char text[256];
	int error;
	int good;

	error = draw(bench);
	mark = find_mark(bench->pixels);
	good = error == 0 && mark.stray == 0U && mark.top + 1U >= top && mark.top <= top + 1U && mark.bottom + 1U >= bottom && mark.bottom <= bottom + 1U;
	if (top == bottom)
		good = error == 0 && mark.stray == 0U && mark.bottom == 0U;
	snprintf(text, sizeof(text), "%s: %s: the thumb is from %u to %u, expected %u to %u (%u pixels elsewhere, error %d)",
	    bench->offscreen != NULL ? "gpu" : "cpu", what, mark.top, mark.bottom, top, bottom, mark.stray, error);
	check(good, bench->page, text);
}

/* Opens a page in a new view. */
static int
open_page(struct bench *bench, const struct browser_fonts *fonts, const char *directory, const char *name, const char *head, const char *body)
{
	struct browser_view_options options;
	char path[1024];
	FILE *file;
	int error;

	snprintf(path, sizeof(path), "%s/%s.html", directory, name);
	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	fprintf(file, "<!DOCTYPE html><style>html{background:#fff}body{margin:0}%s</style>%s", head, body);
	fclose(file);
	bench->page = name;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = frame_wake;
	error = browser_view_create(&options, &bench->view);
	if (error != 0)
		return error;
	if (bench->offscreen != NULL)
		browser_view_set_gpu(bench->view, &bench->gpu);
	error = browser_view_load(bench->view, path);
	run_for(bench->view, 400);
	return error;
}

static void
close_page(struct bench *bench)
{
	browser_view_set_gpu(bench->view, NULL);
	browser_view_destroy(bench->view);
	bench->view = NULL;
}

/* A page three views high (the thumb is a third of the track of 296 pixels, 98), scrolled by the program, a script and a wheel. */
static void
test_place(struct bench *bench, const struct browser_fonts *fonts, const char *directory)
{
	long long paints;
	long long layouts;
	unsigned wakes;
	int index;
	int error;

	error = open_page(bench, fonts, directory, "tall", "",
	    "<div style=\"height:900px\"></div><script>onkeydown=function(e){if(e.key=='s')scrollTo(0,300);if(e.key=='m')scrollTo({top:0,behavior:'smooth'});"
	    "if(e.key=='a'){var t=Date.now();while(Date.now()-t<400);}}</script>");
	check(error == 0, bench->page, "the page is shown");
	expect(bench, "at rest", 0U, 0U);
	paints = stat_of(bench->view, "paint.us");
	layouts = stat_of(bench->view, "layout.count");

	/* While the view's thread is held up the drawing has it at the placed scroll, and after the thread has run the scroll too. */
	(void)browser_view_key(bench->view, "a", "KeyA", "a", 1, 0, 0);
	usleep(50000);
	(void)browser_view_scroll_to(bench->view, 0.0, 300.0);
	expect(bench, "at a scroll the page has not heard of", 101U, 199U);
	run_for(bench->view, 600);
	expect(bench, "once the page has heard of it", 101U, 199U);
	expect(bench, "drawn again", 101U, 199U);

	/* It goes a second after the last scroll, and the drawing thread is told. */
	wakes = __atomic_load_n(&wake_count, __ATOMIC_SEQ_CST);
	run_for(bench->view, MARK_MS + 200);
	check(__atomic_load_n(&wake_count, __ATOMIC_SEQ_CST) != wakes, bench->page, "the drawing thread is told that it goes");
	expect(bench, "a second later", 0U, 0U);

	/* A wheel to the end. */
	(void)browser_view_wheel(bench->view, 50.0f, 50.0f, 0.0f, 9000.0f, 0U);
	run_for(bench->view, 100);
	expect(bench, "at the end", 200U, 298U);
	check(stat_of(bench->view, "paint.us") == paints, bench->page, "nothing is painted for it");
	check(stat_of(bench->view, "layout.count") == layouts, bench->page, "nothing is laid out for it");

	/* A scroll a script makes at once shows none. */
	run_for(bench->view, MARK_MS + 200);
	(void)browser_view_key(bench->view, "s", "KeyS", "s", 1, 0, 0);
	run_for(bench->view, 200);
	check(browser_view_scroll_y(bench->view) == 300.0, bench->page, "the script scrolled the page");
	expect(bench, "after a script's scroll", 0U, 0U);

	/* One that moves by itself shows it, as an element's does. */
	(void)browser_view_key(bench->view, "m", "KeyM", "m", 1, 0, 0);
	for (index = 0; index < 90; index++) {
		run_for(bench->view, 10);
		(void)draw(bench);
		browser_view_presented(bench->view, 0U);
	}
	check(browser_view_scroll_y(bench->view) == 0.0, bench->page, "the script's smooth scroll ended");
	expect(bench, "after a script's smooth scroll", 2U, 100U);
	close_page(bench);
}

/* A page whose only change is a canvas, so that the GPU draws the same instances again: the thumb comes and goes over them. */
static void
test_live(struct bench *bench, const struct browser_fonts *fonts, const char *directory)
{
	long long replays;
	int index;
	int error;

	error = open_page(bench, fonts, directory, "live", "",
	    "<canvas id=c width=50 height=50 style=\"position:fixed;left:0;top:0\"></canvas><div style=\"height:900px\"></div><script>"
	    "var n=0,g=c.getContext('2d');setInterval(function(){g.fillStyle=n++%2?'#f00':'#00f';g.fillRect(0,0,50,50)},20)</script>");
	check(error == 0, bench->page, "the page is shown");
	replays = stat_of(bench->view, "gpu.replay.count");
	(void)browser_view_scroll_to(bench->view, 0.0, 300.0);
	for (index = 0; index < 8; index++) {
		run_for(bench->view, 50);
		expect(bench, "while the canvas changes", 101U, 199U);
	}
	run_for(bench->view, MARK_MS);
	for (index = 0; index < 4; index++) {
		run_for(bench->view, 50);
		expect(bench, "a second later", 0U, 0U);
	}
	if (bench->offscreen != NULL)
		check(stat_of(bench->view, "gpu.replay.count") > replays, bench->page, "the GPU drew the same instances again");
	close_page(bench);
}

/* A page that shows no thumb: the program places a scroll, and nothing is over the page. */
static void
test_none(struct bench *bench, const struct browser_fonts *fonts, const char *directory, const char *name, const char *head, int height)
{
	char body[128];
	int error;

	snprintf(body, sizeof(body), "<div style=\"height:%dpx\"></div>", height);
	error = open_page(bench, fonts, directory, name, head, body);
	check(error == 0, bench->page, "the page is shown");
	(void)browser_view_scroll_to(bench->view, 0.0, 300.0);
	expect(bench, "at the placed scroll", 0U, 0U);
	run_for(bench->view, 100);
	expect(bench, "after it", 0U, 0U);
	close_page(bench);
}

int
main(int argc, char **argv)
{
	struct browser_gpu_failure failure;
	struct browser_fonts fonts;
	struct bench *bench;
	int gpu;
	int error;

	if (argc < 2)
		return 2;
	error = browser_threads_set(browser_threads_posix());
	bench = calloc(1, sizeof(*bench));
	if (error != 0 || bench == NULL)
		return 2;
	setenv("XDG_DATA_HOME", argv[1], 1);
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* Everything with the CPU, then on the GPU. */
	for (gpu = 0; gpu < 2; gpu++) {
		if (gpu) {
			memset(&failure, 0, sizeof(failure));
			error = browser_offscreen_create(WIDTH, HEIGHT, &bench->offscreen, &failure);
			check(error == 0, "gpu", "the offscreen image is made");
			if (error != 0)
				break;
			browser_offscreen_target(bench->offscreen, &bench->gpu, &bench->target);
		}
		test_place(bench, &fonts, argv[1]);
		test_live(bench, &fonts, argv[1]);
		test_none(bench, &fonts, argv[1], "held", "html{overflow:hidden}", 900);
		test_none(bench, &fonts, argv[1], "no-bar", "html{scrollbar-width:none}", 900);
		test_none(bench, &fonts, argv[1], "fits", "", 200);
	}
	if (bench->offscreen != NULL)
		browser_offscreen_destroy(bench->offscreen);
	free(bench);
	printf("browser-scroll-page-mark-host-test: %u checks, %u failed\n", checks, failures);
	printf(failures != 0 ? "FAIL\n" : "PASS\n");
	return failures != 0;
}
