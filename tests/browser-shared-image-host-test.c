/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of pages that show shared images (paint/shared-image.h), on the
 * host's Vulkan: a device of its own draws pictures into shared images, and
 * the GPU renderer draws display lists whose image items show them.  Built and
 * run by browser-shared-image-host-test.sh, linked with the engine's objects.
 */

#include "gpu/share.h"
#include "paint/paint.h"
#include "paint/gpu.h"
#include "paint/layer.h"
#include "paint/shared-image.h"
#include "canvas/canvas-log.h"
#include "image/image.h"

#include <browser/browser.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The page drawn. */
#define WIDTH		200
#define HEIGHT		120

/* The shared image drawn into: four quadrants. */
#define PICTURE_WIDTH	64U
#define PICTURE_HEIGHT	48U

/* The colors of the page and of the quadrants as the drawer stores them (R, G, B, A bytes, premultiplied), and as the page shows them. */
#define CANVAS_COLOR	0xffffffffU
#define TEXEL_RED	0xff0000ffU
#define TEXEL_GREEN	0xff00ff00U
#define TEXEL_BLUE	0xffff0000U
#define TEXEL_HALF	0x80404040U
#define SHOWN_RED	0xffff0000U
#define SHOWN_GREEN	0xff00ff00U
#define SHOWN_BLUE	0xff0000ffU
#define SHOWN_HALF	0xffbfbfbfU

/* The device that draws into the shared images, apart from the page's. */
struct drawer {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkBuffer buffer;
	VkDeviceMemory buffer_memory;
	uint32_t *map;
};

/* One shared image as the drawer holds it, and whether it may be drawn into. */
struct picture {
	struct paint_shared_image *shared;
	VkImage image;
	VkDeviceMemory memory;
	int ready;
	unsigned freed;
};

/* The page's renderer: its device, its renderer and a framebuffer over its image. */
struct page {
	struct paint_offscreen offscreen;
	struct paint_gpu gpu;
	VkFramebuffer framebuffer;
	uint32_t *pixels;
};

/* The checks that failed. */
static unsigned failures;
static unsigned checks;

static void check(int passed, const char *name);
static int drawer_open(struct drawer *drawer);
static void drawer_close(struct drawer *drawer);
static int drawer_run(struct drawer *drawer);
static void drawer_barrier(struct drawer *drawer, VkImage image, VkImageLayout from, VkImageLayout to, uint32_t source, uint32_t destination);
static int drawer_draw(struct drawer *drawer, struct picture *picture, const uint32_t *quadrants);
static void picture_told(void *context, struct paint_shared_image *image);
static int picture_make(struct drawer *drawer, struct gpu_share *share, struct picture *picture);
static void picture_close(struct drawer *drawer, struct picture *picture);
static int page_open(struct page *page);
static void page_close(struct page *page);
static void list_make(struct paint_list *list);
static void list_add(struct paint_list *list, int kind, int x, int y, int width, int height, const struct img_bitmap *image);
static int page_draw(struct page *page, const struct paint_list *list);
static uint32_t page_pixel(const struct page *page, int x, int y);
static int near_color(uint32_t pixel, uint32_t expected);
static int quadrants_shown(const struct page *page, int left, int top, int scale, const uint32_t *colors);
static void test_drawing(struct drawer *drawer, struct gpu_share *share, struct page *page);
static void test_frames(struct drawer *drawer, struct gpu_share *share, struct page *page);
static void test_release(struct drawer *drawer, struct gpu_share *share, struct page *page);
static void test_unread(struct drawer *drawer, struct gpu_share *share, struct page *page);
static void test_room(struct drawer *drawer, struct gpu_share *share, struct page *page);
static void test_offscreen_flags(void);

/* The quadrants' texels and how the page shows them. */
static const uint32_t stored[4] = { TEXEL_RED, TEXEL_GREEN, TEXEL_BLUE, TEXEL_HALF };
static const uint32_t shown[4] = { SHOWN_RED, SHOWN_GREEN, SHOWN_BLUE, SHOWN_HALF };

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	static struct page page;
	struct drawer drawer;
	struct gpu_share *share;
	int error;

	/* The page's renderer. */
	error = page_open(&page);
	if (error != 0) {
		printf("no usable Vulkan device\n");
		return 1;
	}
	check(page.offscreen.shared_images == 1, "the page's device reads images of other devices");
	check(page.gpu.shared_images == 1, "the renderer reads shared images");

	/* The drawer, and the maker on the page's device. */
	error = drawer_open(&drawer);
	if (error != 0) {
		printf("no drawing device\n");
		return 1;
	}
	error = gpu_share_open(page.offscreen.instance, page.offscreen.physical, &share);
	check(error == 0, "the maker opens");
	if (error != 0)
		return 1;

	/* The cases. */
	test_drawing(&drawer, share, &page);
	test_frames(&drawer, share, &page);
	test_release(&drawer, share, &page);
	test_unread(&drawer, share, &page);
	test_room(&drawer, share, &page);
	test_offscreen_flags();

	/* The end. */
	gpu_share_close(share);
	drawer_close(&drawer);
	page_close(&page);
	printf("%u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check and names one that failed. */
static void
check(
	int passed,
	const char *name)
{
	checks++;
	if (passed) {
		printf("ok: %s\n", name);
		return;
	}
	failures++;
	printf("FAIL: %s\n", name);
}

/* Opens the drawer: an instance and a device with the extensions of shared images. */
static int
drawer_open(
	struct drawer *drawer)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo commands;
	VkFenceCreateInfo fence;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkQueueFamilyProperties families[16];
	const char *operation;
	float priority;
	uint32_t count;
	uint32_t index;
	void *map;
	VkResult result;

	/* The instance and the first device with a queue that draws. */
	memset(drawer, 0, sizeof(*drawer));
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	instance.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	instance.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&instance, NULL, &drawer->instance);
	if (result != VK_SUCCESS)
		return EIO;
	count = 1U;
	result = vkEnumeratePhysicalDevices(drawer->instance, &count, &drawer->physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U)
		return ENODEV;
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(drawer->physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
			break;
	}
	if (index == count)
		return ENODEV;
	drawer->family = index;
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = drawer->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	create.enabledExtensionCount = GPU_SHARE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_extensions;
	result = vkCreateDevice(drawer->physical, &create, NULL, &drawer->device);
	if (result != VK_SUCCESS)
		return EIO;
	vkGetDeviceQueue(drawer->device, drawer->family, 0U, &drawer->queue);

	/* The command buffer, its fence and the buffer the pictures are copied from. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = drawer->family;
	result = vkCreateCommandPool(drawer->device, &pool, NULL, &drawer->pool);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&commands, 0, sizeof(commands));
	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	commands.commandPool = drawer->pool;
	commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	commands.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(drawer->device, &commands, &drawer->command);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(drawer->device, &fence, NULL, &drawer->fence);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = PICTURE_WIDTH * PICTURE_HEIGHT * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	result = vkCreateBuffer(drawer->device, &buffer, NULL, &drawer->buffer);
	if (result != VK_SUCCESS)
		return EIO;
	vkGetBufferMemoryRequirements(drawer->device, drawer->buffer, &requirements);
	operation = NULL;
	result = paint_gpu_memory(drawer->physical, drawer->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &drawer->buffer_memory, &operation);
	if (result != VK_SUCCESS)
		return ENOMEM;
	result = vkBindBufferMemory(drawer->device, drawer->buffer, drawer->buffer_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkMapMemory(drawer->device, drawer->buffer_memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (result != VK_SUCCESS)
		return EIO;
	drawer->map = map;
	return 0;
}

/* Closes the drawer. */
static void
drawer_close(
	struct drawer *drawer)
{
	vkDestroyBuffer(drawer->device, drawer->buffer, NULL);
	vkFreeMemory(drawer->device, drawer->buffer_memory, NULL);
	vkDestroyFence(drawer->device, drawer->fence, NULL);
	vkDestroyCommandPool(drawer->device, drawer->pool, NULL);
	vkDestroyDevice(drawer->device, NULL);
	vkDestroyInstance(drawer->instance, NULL);
}

/* Ends, submits and waits for the drawer's commands. */
static int
drawer_run(
	struct drawer *drawer)
{
	VkSubmitInfo submit;
	VkResult result;

	result = vkEndCommandBuffer(drawer->command);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &drawer->command;
	result = vkQueueSubmit(drawer->queue, 1U, &submit, drawer->fence);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkWaitForFences(drawer->device, 1U, &drawer->fence, VK_TRUE, UINT64_MAX);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkResetFences(drawer->device, 1U, &drawer->fence);
	if (result != VK_SUCCESS)
		return EIO;
	return 0;
}

/* Records one barrier of the drawer's image. */
static void
drawer_barrier(
	struct drawer *drawer,
	VkImage image,
	VkImageLayout from,
	VkImageLayout to,
	uint32_t source,
	uint32_t destination)
{
	VkImageMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = source;
	barrier.dstQueueFamilyIndex = destination;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(drawer->command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/* Draws the four quadrants into a picture and releases it to the external queue family. */
static int
drawer_draw(
	struct drawer *drawer,
	struct picture *picture,
	const uint32_t *quadrants)
{
	VkCommandBufferBeginInfo begin;
	VkBufferImageCopy copy;
	uint32_t x;
	uint32_t y;
	uint32_t quadrant;
	VkResult result;

	for (y = 0U; y < PICTURE_HEIGHT; y++) {
		for (x = 0U; x < PICTURE_WIDTH; x++) {
			quadrant = (x >= PICTURE_WIDTH / 2U ? 1U : 0U) + (y >= PICTURE_HEIGHT / 2U ? 2U : 0U);
			drawer->map[(size_t)y * PICTURE_WIDTH + x] = quadrants[quadrant];
		}
	}
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	result = vkBeginCommandBuffer(drawer->command, &begin);
	if (result != VK_SUCCESS)
		return EIO;
	drawer_barrier(drawer, picture->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = PICTURE_WIDTH;
	copy.imageExtent.height = PICTURE_HEIGHT;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(drawer->command, drawer->buffer, picture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	drawer_barrier(drawer, picture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
	drawer_barrier(drawer, picture->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, drawer->family, VK_QUEUE_FAMILY_EXTERNAL);
	picture->ready = 0;
	return drawer_run(drawer);
}

/* The telling that a picture's image may be drawn into again. */
static void
picture_told(
	void *context,
	struct paint_shared_image *image)
{
	struct picture *picture;

	(void)image;
	picture = context;
	picture->ready = 1;
	picture->freed++;
}

/* Makes one shared image and imports it into the drawer. */
static int
picture_make(
	struct drawer *drawer,
	struct gpu_share *share,
	struct picture *picture)
{
	struct gpu_share_layout layout;
	int descriptor;
	int error;

	memset(picture, 0, sizeof(*picture));
	error = gpu_share_make(share, PICTURE_WIDTH, PICTURE_HEIGHT, &layout, &descriptor);
	if (error != 0)
		return error;
	error = gpu_share_import(drawer->physical, drawer->device, &layout, descriptor, &picture->image, &picture->memory);
	if (error != 0)
		return error;
	error = paint_shared_image_make(&layout, descriptor, picture_told, picture, &picture->shared);
	if (error != 0)
		return error;
	picture->ready = 1;
	return 0;
}

/* Lets a picture go: the maker's hold, and the drawer's image. */
static void
picture_close(
	struct drawer *drawer,
	struct picture *picture)
{
	paint_shared_image_release(picture->shared);
	vkDestroyImage(drawer->device, picture->image, NULL);
	vkFreeMemory(drawer->device, picture->memory, NULL);
}

/* Opens the page's renderer: a device and image of its own, as a view does. */
static int
page_open(
	struct page *page)
{
	VkFramebufferCreateInfo framebuffer;
	VkResult result;
	int usable;

	result = paint_offscreen_open(&page->offscreen, WIDTH, HEIGHT);
	if (result != VK_SUCCESS)
		return EIO;
	result = paint_gpu_open(&page->gpu, page->offscreen.instance, page->offscreen.physical, page->offscreen.family, page->offscreen.device,
		page->offscreen.format, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, PAINT_GPU_LAYER_BUDGET_DEFAULT);
	if (result != VK_SUCCESS)
		return EIO;
	usable = gpu_share_usable(page->offscreen.instance, page->offscreen.physical);
	page->gpu.shared_images = page->offscreen.shared_images && usable;
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = page->gpu.pass;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &page->offscreen.view;
	framebuffer.width = WIDTH;
	framebuffer.height = HEIGHT;
	framebuffer.layers = 1U;
	result = vkCreateFramebuffer(page->offscreen.device, &framebuffer, NULL, &page->framebuffer);
	if (result != VK_SUCCESS)
		return EIO;
	page->pixels = malloc((size_t)WIDTH * HEIGHT * sizeof(uint32_t));
	if (page->pixels == NULL)
		return ENOMEM;
	return 0;
}

/* Closes the page's renderer. */
static void
page_close(
	struct page *page)
{
	vkDestroyFramebuffer(page->offscreen.device, page->framebuffer, NULL);
	paint_gpu_close(&page->gpu);
	paint_offscreen_close(&page->offscreen);
	free(page->pixels);
}

/* An empty list on a white canvas. */
static void
list_make(
	struct paint_list *list)
{
	memset(list, 0, sizeof(*list));
	wb_vector_init(&list->items, sizeof(struct paint_item));
	list->canvas_color = CANVAS_COLOR;
}

/* Adds one item of a rectangle in pixels. */
static void
list_add(
	struct paint_list *list,
	int kind,
	int x,
	int y,
	int width,
	int height,
	const struct img_bitmap *image)
{
	struct paint_item item;

	memset(&item, 0, sizeof(item));
	item.kind = kind;
	item.color = 0xff000000U;
	item.x = layout_from_px((float)x);
	item.y = layout_from_px((float)y);
	item.width = layout_from_px((float)width);
	item.height = layout_from_px((float)height);
	item.image = image;
	(void)wb_vector_push(&list->items, &item);
}

/* Draws a list with the page's renderer and reads the pixels back. */
static int
page_draw(
	struct page *page,
	const struct paint_list *list)
{
	VkExtent2D extent;
	VkResult result;

	extent.width = WIDTH;
	extent.height = HEIGHT;
	result = paint_gpu_draw(&page->gpu, list, NULL, 0, page->framebuffer, extent, VK_NULL_HANDLE, VK_NULL_HANDLE, NULL);
	if (result != VK_SUCCESS) {
		printf("paint_gpu_draw: %d (%s)\n", (int)result, page->gpu.operation);
		return EIO;
	}
	result = paint_offscreen_read(&page->offscreen, page->pixels, (size_t)WIDTH * sizeof(uint32_t));
	if (result != VK_SUCCESS)
		return EIO;
	return 0;
}

/* One pixel of the page. */
static uint32_t
page_pixel(
	const struct page *page,
	int x,
	int y)
{
	return page->pixels[(size_t)y * WIDTH + (size_t)x];
}

/* Whether two pixels differ by at most 1 in each channel. */
static int
near_color(
	uint32_t pixel,
	uint32_t expected)
{
	int shift;
	int difference;

	for (shift = 0; shift < 32; shift += 8) {
		difference = abs((int)((pixel >> shift) & 0xffU) - (int)((expected >> shift) & 0xffU));
		if (difference > 1)
			return 0;
	}
	return 1;
}

/*
 * Whether the picture drawn at (left, top) at a scale shows the four colors:
 * the middle of each quadrant, and the canvas just outside the picture.
 */
static int
quadrants_shown(
	const struct page *page,
	int left,
	int top,
	int scale,
	const uint32_t *colors)
{
	int width;
	int height;
	int quadrant;
	int x;
	int y;
	int passed;
	int matched;
	uint32_t seen;

	width = (int)PICTURE_WIDTH * scale;
	height = (int)PICTURE_HEIGHT * scale;
	passed = 1;
	for (quadrant = 0; quadrant < 4; quadrant++) {
		x = left + width / 4 + (quadrant & 1) * (width / 2);
		y = top + height / 4 + (quadrant >> 1) * (height / 2);
		if (x >= WIDTH || y >= HEIGHT)
			continue;
		seen = page_pixel(page, x, y);
		matched = near_color(seen, colors[quadrant]);
		if (!matched) {
			printf("quadrant %d at %d,%d: %08x, expected %08x\n", quadrant, x, y, seen, colors[quadrant]);
			passed = 0;
		}
	}

	/* The canvas just left and just right of the picture. */
	if (left > 0) {
		seen = page_pixel(page, left - 1, top + height / 4);
		matched = near_color(seen, CANVAS_COLOR);
		if (!matched)
			passed = 0;
	}
	if (left + width < WIDTH) {
		seen = page_pixel(page, left + width, top + height / 4);
		matched = near_color(seen, CANVAS_COLOR);
		if (!matched)
			passed = 0;
	}

	/* Succeeded: whether all of it matched. */
	return passed;
}

/* One image item of a shared image, at its size, twice as large, and cut by a clip. */
static void
test_drawing(
	struct drawer *drawer,
	struct gpu_share *share,
	struct page *page)
{
	struct picture picture;
	struct img_bitmap bitmap;
	struct paint_list list;
	int error;

	error = picture_make(drawer, share, &picture);
	if (error == 0)
		error = drawer_draw(drawer, &picture, stored);
	if (error == 0)
		error = paint_shared_image_bitmap(picture.shared, 1U, &bitmap);
	check(error == 0, "a picture drawn and a bitmap of it");
	if (error != 0)
		return;

	/* At its size. */
	list_make(&list);
	list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmap);
	error = page_draw(page, &list);
	check(error == 0 && quadrants_shown(page, 10, 10, 1, shown), "an image item of a shared image, at its size");
	check(error == 0 && near_color(page_pixel(page, 10, 10), SHOWN_RED) && near_color(page_pixel(page, 73, 57), SHOWN_HALF),
		"its corner pixels are the picture's corners");

	/* Twice as large. */
	wb_vector_clear(&list.items);
	list_add(&list, PAINT_IMAGE, 20, 8, 128, 96, &bitmap);
	error = page_draw(page, &list);
	check(error == 0 && quadrants_shown(page, 20, 8, 2, shown), "the same, twice as large");

	/* Cut by a clip: only the right half of the top is left. */
	wb_vector_clear(&list.items);
	list_add(&list, PAINT_CLIP, 42, 10, 32, 24, NULL);
	list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmap);
	list_add(&list, PAINT_UNCLIP, 0, 0, 0, 0, NULL);
	error = page_draw(page, &list);
	check(error == 0 && near_color(page_pixel(page, 58, 20), SHOWN_GREEN) && near_color(page_pixel(page, 20, 20), CANVAS_COLOR) &&
		near_color(page_pixel(page, 58, 45), CANVAS_COLOR), "the same, cut by a clip");

	wb_vector_release(&list.items);
	img_bitmap_release(&bitmap);
	check(picture.freed == 1U, "the maker is told once when the bitmap goes");
	picture_close(drawer, &picture);
}

/* Thirty frames over three images in turn, as a canvas hands them on. */
static void
test_frames(
	struct drawer *drawer,
	struct gpu_share *share,
	struct page *page)
{
	struct picture pictures[3];
	struct img_bitmap bitmaps[2];
	struct paint_list list;
	struct picture *picture;
	uint32_t colors[4];
	uint32_t expected[4];
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	unsigned wrong;
	unsigned replays;
	int held;
	int now;
	int frame;
	int index;
	int quadrant;
	int shown;
	int error;

	for (index = 0; index < 3; index++) {
		error = picture_make(drawer, share, &pictures[index]);
		if (error != 0) {
			check(0, "three pictures");
			return;
		}
	}
	list_make(&list);
	list.lineage = 77U;
	wrong = 0U;
	replays = 0U;
	held = -1;
	for (frame = 0; frame < 30; frame++) {
		picture = &pictures[frame % 3];
		if (!picture->ready) {
			printf("frame %d: the image is not free to draw\n", frame);
			wrong++;
		}
		red = (uint32_t)(frame * 8);
		green = (uint32_t)(255 - frame * 8);
		blue = (uint32_t)(frame * 5 + 40);
		for (quadrant = 0; quadrant < 4; quadrant++) {
			colors[quadrant] = 0xff000000U | blue << 16 | green << 8 | (red + (uint32_t)quadrant);
			expected[quadrant] = 0xff000000U | (red + (uint32_t)quadrant) << 16 | green << 8 | blue;
		}
		error = drawer_draw(drawer, picture, colors);
		now = frame & 1;
		if (error == 0)
			error = paint_shared_image_bitmap(picture->shared, 5U, &bitmaps[now]);
		if (error != 0) {
			wrong++;
			break;
		}

		/* The list of the new frame, and the last frame's commit let go. */
		wb_vector_clear(&list.items);
		list.lineage++;
		list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmaps[now]);
		error = page_draw(page, &list);
		if (held >= 0)
			img_bitmap_release(&bitmaps[held]);
		held = now;
		shown = 0;
		if (error == 0)
			shown = quadrants_shown(page, 10, 10, 1, expected);
		if (!shown)
			wrong++;

		/* The same list again: a frame drawn again from what was staged, which holds the image too. */
		error = page_draw(page, &list);
		shown = 0;
		if (error == 0)
			shown = quadrants_shown(page, 10, 10, 1, expected);
		if (!shown)
			wrong++;
		if (page->gpu.replayed)
			replays++;
	}
	check(wrong == 0U, "30 frames each show their own picture of three images in turn");
	check(replays == 30U, "a frame of the same list is drawn again from what was staged");
	if (held >= 0)
		img_bitmap_release(&bitmaps[held]);
	wb_vector_release(&list.items);

	/* Each image was told free once for each frame it was in. */
	check(pictures[0].freed == 10U && pictures[1].freed == 10U && pictures[2].freed == 10U, "the maker is told of each picture let go, once");
	for (index = 0; index < 3; index++)
		picture_close(drawer, &pictures[index]);
}

/* The commit goes while the frame that reads the image has not finished: the maker is told only after it. */
static void
test_release(
	struct drawer *drawer,
	struct gpu_share *share,
	struct page *page)
{
	struct picture picture;
	struct img_bitmap bitmap;
	struct paint_list list;
	VkExtent2D extent;
	VkCommandBufferBeginInfo begin;
	VkSubmitInfo submit;
	VkResult result;
	unsigned before;
	unsigned during;
	int error;

	error = picture_make(drawer, share, &picture);
	if (error == 0)
		error = drawer_draw(drawer, &picture, stored);
	if (error == 0)
		error = paint_shared_image_bitmap(picture.shared, 2U, &bitmap);
	if (error != 0) {
		check(0, "a picture for the release");
		return;
	}
	list_make(&list);
	list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmap);

	/* Staged and recorded, as a view records into its program's commands. */
	extent.width = WIDTH;
	extent.height = HEIGHT;
	result = paint_gpu_prepare(&page->gpu, &list, NULL, 0, extent, NULL);
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	if (result == VK_SUCCESS)
		result = vkResetCommandBuffer(page->offscreen.command, 0U);
	if (result == VK_SUCCESS)
		result = vkBeginCommandBuffer(page->offscreen.command, &begin);
	if (result != VK_SUCCESS) {
		check(0, "the frame for the release");
		return;
	}
	paint_gpu_record(&page->gpu, page->offscreen.command, &list, page->framebuffer, extent);
	result = vkEndCommandBuffer(page->offscreen.command);

	/* The commit goes before the frame runs. */
	before = picture.freed;
	img_bitmap_release(&bitmap);
	wb_vector_release(&list.items);
	during = picture.freed;
	check(result == VK_SUCCESS && before == 0U && during == 0U, "the maker is not told while the frame holds the image");

	/* The frame runs and finishes. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &page->offscreen.command;
	result = vkQueueSubmit(page->offscreen.queue, 1U, &submit, VK_NULL_HANDLE);
	if (result == VK_SUCCESS)
		result = vkQueueWaitIdle(page->offscreen.queue);
	paint_gpu_frame_done(&page->gpu, 1);
	check(result == VK_SUCCESS && picture.freed == 1U, "the maker is told once after the frame finished");
	paint_gpu_frame_done(&page->gpu, 1);
	check(picture.freed == 1U, "and not again");

	/* A frame drawn again from what was staged holds the image too. */
	list_make(&list);
	list.lineage = 500U;
	error = paint_shared_image_bitmap(picture.shared, 2U, &bitmap);
	if (error != 0) {
		check(0, "a bitmap for the frame drawn again");
		return;
	}
	list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmap);
	error = page_draw(page, &list);
	result = VK_ERROR_UNKNOWN;
	if (error == 0)
		result = paint_gpu_prepare(&page->gpu, &list, NULL, 0, extent, NULL);
	check(result == VK_SUCCESS && page->gpu.replayed, "the frame of the same list is drawn again");
	img_bitmap_release(&bitmap);
	wb_vector_release(&list.items);
	check(picture.freed == 1U, "the maker is not told while the frame drawn again holds the image");
	paint_gpu_frame_done(&page->gpu, 0);
	check(picture.freed == 2U, "the maker is told once that frame is given up");

	/* The maker lets go while a bitmap still holds the image: nothing more is told. */
	error = paint_shared_image_bitmap(picture.shared, 2U, &bitmap);
	check(error == 0, "another bitmap");
	picture_close(drawer, &picture);
	img_bitmap_release(&bitmap);
	check(picture.freed == 2U, "nothing is told after the maker released");
}

/* A device that reads no shared images, the CPU renderer and an image that cannot be imported draw nothing. */
static void
test_unread(
	struct drawer *drawer,
	struct gpu_share *share,
	struct page *page)
{
	struct picture picture;
	struct img_bitmap bitmap;
	struct img_bitmap broken_bitmap;
	struct img_bitmap seen;
	struct paint_list list;
	struct paint_bitmap cpu;
	struct gpu_share_layout layout;
	struct paint_shared_image *broken;
	unsigned blocked;
	int descriptor;
	int reads;
	int empty;
	uint32_t seen_pixel;
	int frame;
	int error;

	error = picture_make(drawer, share, &picture);
	if (error == 0)
		error = drawer_draw(drawer, &picture, stored);
	if (error == 0)
		error = paint_shared_image_bitmap(picture.shared, 3U, &bitmap);
	if (error != 0) {
		check(0, "a picture for the unread cases");
		return;
	}
	list_make(&list);
	list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmap);

	/* A renderer of a device without the flag. */
	reads = page->gpu.shared_images;
	page->gpu.shared_images = 0;
	error = page_draw(page, &list);
	check(error == 0 && near_color(page_pixel(page, 26, 22), CANVAS_COLOR) && near_color(page_pixel(page, 58, 46), CANVAS_COLOR),
		"a device without the flag draws nothing for the item");
	page->gpu.shared_images = reads;

	/* The CPU renderer. */
	error = paint_bitmap_create(&cpu, WIDTH, HEIGHT);
	if (error == 0) {
		error = paint_software(&list, NULL, 0, &cpu, NULL);
		check(error == 0 && cpu.pixels[22 * WIDTH + 26] == CANVAS_COLOR, "the CPU renderer draws nothing for the item");
		paint_bitmap_release(&cpu);
	}

	/* The pixels that stand for it on the CPU: its size, all transparent. */
	error = canvas_shown(&bitmap, &seen);
	check(error == 0 && seen.width == 64 && seen.height == 48 && seen.pixels != NULL && seen.pixels[0] == 0U &&
		seen.pixels[64 * 48 - 1] == 0U, "the CPU's picture of it is transparent");

	/* An image whose layout does not fit its memory cannot be imported: tried in four frames, then left out. */
	error = gpu_share_make(share, PICTURE_WIDTH, PICTURE_HEIGHT, &layout, &descriptor);
	if (error != 0) {
		check(0, "a descriptor for the broken image");
		return;
	}
	layout.bytes += 4096U;
	error = paint_shared_image_make(&layout, descriptor, NULL, NULL, &broken);
	if (error == 0)
		error = paint_shared_image_bitmap(broken, 4U, &broken_bitmap);
	check(error == 0, "a broken image");
	if (error != 0)
		return;
	wb_vector_clear(&list.items);
	list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &broken_bitmap);
	list.lineage = 900U;
	blocked = 0U;
	for (frame = 0; frame < 8; frame++) {
		error = page_draw(page, &list);
		if (error != 0)
			break;
		seen_pixel = page_pixel(page, 26, 22);
		empty = near_color(seen_pixel, CANVAS_COLOR);
		if (!empty)
			break;
		if (page->gpu.image_missing)
			blocked++;
	}
	check(frame == 8, "an image that cannot be imported draws nothing, frame after frame");
	check(blocked == 3U, "the next frames try it again three times");

	wb_vector_release(&list.items);
	img_bitmap_release(&broken_bitmap);
	paint_shared_image_release(broken);
	img_bitmap_release(&bitmap);
	picture_close(drawer, &picture);
}

/* More images than the renderer keeps: the oldest make room, and each shows its own picture. */
static void
test_room(
	struct drawer *drawer,
	struct gpu_share *share,
	struct page *page)
{
	struct picture picture;
	struct img_bitmap bitmap;
	struct paint_list list;
	uint32_t colors[4];
	uint32_t expected[4];
	unsigned wrong;
	int number;
	int quadrant;
	int shown;
	int error;

	wrong = 0U;
	list_make(&list);
	for (number = 0; number < (int)PAINT_GPU_SHARED_MAX + 8; number++) {
		for (quadrant = 0; quadrant < 4; quadrant++) {
			colors[quadrant] = 0xff000000U | (uint32_t)(number * 3) | (uint32_t)(quadrant * 60) << 8;
			expected[quadrant] = 0xff000000U | (uint32_t)(number * 3) << 16 | (uint32_t)(quadrant * 60) << 8;
		}
		error = picture_make(drawer, share, &picture);
		if (error == 0)
			error = drawer_draw(drawer, &picture, colors);
		if (error == 0)
			error = paint_shared_image_bitmap(picture.shared, 6U, &bitmap);
		if (error != 0) {
			wrong++;
			break;
		}
		wb_vector_clear(&list.items);
		list_add(&list, PAINT_IMAGE, 10, 10, 64, 48, &bitmap);
		error = page_draw(page, &list);
		shown = 0;
		if (error == 0)
			shown = quadrants_shown(page, 10, 10, 1, expected);
		if (!shown)
			wrong++;
		img_bitmap_release(&bitmap);
		picture_close(drawer, &picture);
	}
	check(wrong == 0U, "more images than the renderer keeps each show their picture");
	wb_vector_release(&list.items);
}

/* A view's offscreen device tells that it reads shared images. */
static void
test_offscreen_flags(
	void)
{
	struct browser_offscreen *offscreen;
	struct browser_gpu gpu;
	struct browser_target target;
	struct browser_gpu_failure failure;
	int error;

	error = browser_offscreen_create(64, 64, &offscreen, &failure);
	if (error != 0) {
		check(0, "an offscreen of the engine's");
		return;
	}
	memset(&gpu, 0, sizeof(gpu));
	memset(&target, 0, sizeof(target));
	browser_offscreen_target(offscreen, &gpu, &target);
	check(gpu.flags == BROWSER_GPU_SHARED_IMAGES, "the offscreen's GPU says it reads shared images");
	browser_offscreen_destroy(offscreen);
}
