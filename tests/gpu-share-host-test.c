/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of shared images (gpu/share.h) on the host's Vulkan, with three
 * instances and devices of their own: the maker's, a drawer's that fills an
 * image and releases it to the external queue family, and a reader's that
 * takes it and reads it back.  Built and run by gpu-share-host-test.sh.
 */

#include "gpu/share.h"

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The largest picture the test reads and writes, a side. */
#define SIDE_LIMIT		4096U

/* The times the same image is drawn and read again. */
#define REPEATS			100U

/* The images made, imported and freed to see that no descriptor is left. */
#define DESCRIPTOR_ROUNDS	1000U

/* One user of shared images: its instance, device, queue, a command buffer and a buffer the host reads and writes. */
struct side {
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
	uint8_t *map;
};

/* A shared image as one device holds it. */
struct held {
	VkImage image;
	VkDeviceMemory memory;
};

/* The checks that failed. */
static unsigned failures;

static void check(int passed, const char *name);
static int open_instance(int extensions, VkInstance *instance, VkPhysicalDevice *physical);
static int side_open(struct side *side, int extensions);
static void side_close(struct side *side);
static int side_begin(struct side *side);
static int side_run(struct side *side);
static void side_barrier(struct side *side, VkImage image, VkImageLayout from, VkImageLayout to, uint32_t source, uint32_t destination, VkAccessFlags before, VkAccessFlags after, VkPipelineStageFlags from_stage, VkPipelineStageFlags to_stage);
static uint32_t color_of(uint32_t x, uint32_t y, uint32_t seed);
static int side_draw(struct side *side, const struct held *held, uint32_t width, uint32_t height, uint32_t seed);
static int side_read(struct side *side, const struct held *held, uint32_t width, uint32_t height, int acquire);
static int picture_matches(const struct side *side, uint32_t width, uint32_t height, uint32_t seed);
static int side_import(struct side *side, const struct gpu_share_layout *layout, int descriptor, struct held *held);
static void side_drop(struct side *side, struct held *held);
static unsigned count_descriptors(void);
static void test_sizes(struct gpu_share *share, struct side *drawer, struct side *reader);
static void test_repeats(struct gpu_share *share, struct side *drawer, struct side *reader);
static void test_drawer_lost(struct gpu_share *share, struct side *drawer, struct side *reader);
static void test_descriptors(struct gpu_share *share, struct side *reader);
static void test_errors(struct gpu_share *share, struct side *reader);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	struct side drawer;
	struct side reader;
	struct gpu_share *share;
	int error;

	/* The reader, standing for the page's renderer, and the drawer. */
	error = side_open(&reader, 1);
	if (error != 0) {
		printf("no usable Vulkan device\n");
		return 1;
	}
	error = side_open(&drawer, 1);
	if (error != 0) {
		printf("no usable Vulkan device\n");
		return 1;
	}

	/* The maker, on the reader's physical device. */
	error = gpu_share_usable(reader.instance, reader.physical);
	check(error == 1, "the reader's device can share");
	error = gpu_share_open(reader.instance, reader.physical, &share);
	check(error == 0, "the maker opens");
	if (error != 0) {
		printf("gpu_share_open: %s\n", strerror(error));
		return 1;
	}

	/* The cases. */
	test_sizes(share, &drawer, &reader);
	test_repeats(share, &drawer, &reader);
	test_drawer_lost(share, &drawer, &reader);
	test_descriptors(share, &reader);
	test_errors(share, &reader);

	/* The end. */
	gpu_share_close(share);
	side_close(&drawer);
	side_close(&reader);
	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check that failed and names it. */
static void
check(
	int passed,
	const char *name)
{
	if (passed) {
		printf("ok: %s\n", name);
		return;
	}
	failures++;
	printf("FAIL: %s\n", name);
}

/* Makes an instance, with or without the instance extensions of sharing, and takes its first physical device. */
static int
open_instance(
	int extensions,
	VkInstance *instance,
	VkPhysicalDevice *physical)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	uint32_t count;
	VkResult result;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	if (extensions) {
		create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
		create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	}
	result = vkCreateInstance(&create, NULL, instance);
	if (result != VK_SUCCESS)
		return EIO;
	count = 1U;
	result = vkEnumeratePhysicalDevices(*instance, &count, physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U)
		return ENODEV;
	return 0;
}

/* Opens one user of shared images, with or without the extensions. */
static int
side_open(
	struct side *side,
	int extensions)
{
	VkQueueFamilyProperties families[16];
	VkPhysicalDeviceMemoryProperties memory;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo commands;
	VkFenceCreateInfo fence;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkMemoryPropertyFlags wanted;
	float priority;
	uint32_t count;
	uint32_t index;
	uint32_t bit;
	void *map;
	int error;
	VkResult result;

	/* The instance and the physical device. */
	memset(side, 0, sizeof(*side));
	error = open_instance(extensions, &side->instance, &side->physical);
	if (error != 0)
		return error;

	/* A queue family that draws. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(side->physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
			break;
	}
	if (index == count)
		return ENODEV;
	side->family = index;

	/* The device. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = side->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	if (extensions) {
		create.enabledExtensionCount = GPU_SHARE_EXTENSIONS;
		create.ppEnabledExtensionNames = gpu_share_extensions;
	}
	result = vkCreateDevice(side->physical, &create, NULL, &side->device);
	if (result != VK_SUCCESS)
		return EIO;
	vkGetDeviceQueue(side->device, side->family, 0U, &side->queue);

	/* The command buffer and its fence. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = side->family;
	result = vkCreateCommandPool(side->device, &pool, NULL, &side->pool);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&commands, 0, sizeof(commands));
	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	commands.commandPool = side->pool;
	commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	commands.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(side->device, &commands, &side->command);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(side->device, &fence, NULL, &side->fence);
	if (result != VK_SUCCESS)
		return EIO;

	/* A buffer of the largest picture, which the host reads and writes. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)SIDE_LIMIT * SIDE_LIMIT * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	result = vkCreateBuffer(side->device, &buffer, NULL, &side->buffer);
	if (result != VK_SUCCESS)
		return EIO;
	vkGetBufferMemoryRequirements(side->device, side->buffer, &requirements);
	vkGetPhysicalDeviceMemoryProperties(side->physical, &memory);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		bit = 1U << index;
		if ((requirements.memoryTypeBits & bit) != 0U && (memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}
	if (index == memory.memoryTypeCount)
		return ENODEV;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(side->device, &allocate, NULL, &side->buffer_memory);
	if (result != VK_SUCCESS)
		return ENOMEM;
	result = vkBindBufferMemory(side->device, side->buffer, side->buffer_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkMapMemory(side->device, side->buffer_memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (result != VK_SUCCESS)
		return EIO;
	side->map = map;
	return 0;
}

/* Closes one user. */
static void
side_close(
	struct side *side)
{
	vkDestroyBuffer(side->device, side->buffer, NULL);
	vkFreeMemory(side->device, side->buffer_memory, NULL);
	vkDestroyFence(side->device, side->fence, NULL);
	vkDestroyCommandPool(side->device, side->pool, NULL);
	vkDestroyDevice(side->device, NULL);
	vkDestroyInstance(side->instance, NULL);
	memset(side, 0, sizeof(*side));
}

/* Begins the command buffer. */
static int
side_begin(
	struct side *side)
{
	VkCommandBufferBeginInfo begin;
	VkResult result;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(side->command, &begin);
	if (result != VK_SUCCESS)
		return EIO;
	return 0;
}

/* Ends and submits the command buffer, and waits for it. */
static int
side_run(
	struct side *side)
{
	VkSubmitInfo submit;
	VkResult result;

	result = vkEndCommandBuffer(side->command);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &side->command;
	result = vkQueueSubmit(side->queue, 1U, &submit, side->fence);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkWaitForFences(side->device, 1U, &side->fence, VK_TRUE, UINT64_MAX);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkResetFences(side->device, 1U, &side->fence);
	if (result != VK_SUCCESS)
		return EIO;
	return 0;
}

/* Records one barrier of an image. */
static void
side_barrier(
	struct side *side,
	VkImage image,
	VkImageLayout from,
	VkImageLayout to,
	uint32_t source,
	uint32_t destination,
	VkAccessFlags before,
	VkAccessFlags after,
	VkPipelineStageFlags from_stage,
	VkPipelineStageFlags to_stage)
{
	VkImageMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = before;
	barrier.dstAccessMask = after;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = source;
	barrier.dstQueueFamilyIndex = destination;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(side->command, from_stage, to_stage, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/* The color of a pixel of a drawing: a grid of cells whose color tells the seed. */
static uint32_t
color_of(
	uint32_t x,
	uint32_t y,
	uint32_t seed)
{
	uint32_t red;
	uint32_t green;
	uint32_t blue;

	red = (x / 16U * 37U + seed) & 0xffU;
	green = (y / 16U * 53U + seed * 3U) & 0xffU;
	blue = (seed * 7U + x + y) & 0xffU;
	return red | green << 8 | blue << 16 | 0xff000000U;
}

/* Draws the grid into a shared image and releases it to the external family, as a drawer does. */
static int
side_draw(
	struct side *side,
	const struct held *held,
	uint32_t width,
	uint32_t height,
	uint32_t seed)
{
	VkBufferImageCopy copy;
	uint32_t *pixels;
	uint32_t x;
	uint32_t y;
	int error;

	/* The picture in the buffer. */
	pixels = (uint32_t *)(void *)side->map;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++)
			pixels[(size_t)y * width + x] = color_of(x, y, seed);
	}

	/* Copied in, left as a drawn image and released. */
	error = side_begin(side);
	if (error != 0)
		return error;
	side_barrier(side, held->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0U, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(side->command, side->buffer, held->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	side_barrier(side, held->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	side_barrier(side, held->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
		side->family, VK_QUEUE_FAMILY_EXTERNAL, VK_ACCESS_SHADER_READ_BIT, 0U,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
	return side_run(side);
}

/* Reads a shared image back, taking it from the external family first when it holds a new picture. */
static int
side_read(
	struct side *side,
	const struct held *held,
	uint32_t width,
	uint32_t height,
	int acquire)
{
	VkBufferImageCopy copy;
	VkBufferMemoryBarrier written;
	int error;

	memset(side->map, 0, (size_t)width * height * 4U);
	error = side_begin(side);
	if (error != 0)
		return error;
	if (acquire) {
		side_barrier(side, held->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_QUEUE_FAMILY_EXTERNAL, side->family, 0U, VK_ACCESS_TRANSFER_READ_BIT,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	}
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(side->command, held->image, VK_IMAGE_LAYOUT_GENERAL, side->buffer, 1U, &copy);
	memset(&written, 0, sizeof(written));
	written.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	written.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	written.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.buffer = side->buffer;
	written.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(side->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, NULL, 1U, &written, 0U, NULL);
	return side_run(side);
}

/* Tells whether every pixel read back is the grid of a seed. */
static int
picture_matches(
	const struct side *side,
	uint32_t width,
	uint32_t height,
	uint32_t seed)
{
	const uint32_t *pixels;
	uint32_t x;
	uint32_t y;
	uint32_t expected;

	pixels = (const uint32_t *)(const void *)side->map;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			expected = color_of(x, y, seed);
			if (pixels[(size_t)y * width + x] != expected) {
				printf("pixel %u,%u of %ux%u: %08x, expected %08x\n", x, y, width, height,
					pixels[(size_t)y * width + x], expected);
				return 0;
			}
		}
	}
	return 1;
}

/* Imports a shared image into one user. */
static int
side_import(
	struct side *side,
	const struct gpu_share_layout *layout,
	int descriptor,
	struct held *held)
{
	return gpu_share_import(side->physical, side->device, layout, descriptor, &held->image, &held->memory);
}

/* Lets an imported image go. */
static void
side_drop(
	struct side *side,
	struct held *held)
{
	vkDestroyImage(side->device, held->image, NULL);
	vkFreeMemory(side->device, held->memory, NULL);
	memset(held, 0, sizeof(*held));
}

/* The open descriptors of the process. */
static unsigned
count_descriptors(
	void)
{
	DIR *directory;
	struct dirent *entry;
	unsigned count;

	count = 0U;
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}
	closedir(directory);
	return count;
}

/* Three sizes: the drawer writes a grid and the reader reads all of it. */
static void
test_sizes(
	struct gpu_share *share,
	struct side *drawer,
	struct side *reader)
{
	static const uint32_t sizes[3][2] = {
		{ 300U, 150U },
		{ 1U, 1U },
		{ 4096U, 4096U }
	};
	struct gpu_share_layout layout;
	struct held drawn;
	struct held read;
	char name[64];
	uint32_t width;
	uint32_t height;
	unsigned index;
	int descriptor;
	int error;
	int matches;

	for (index = 0U; index < 3U; index++) {
		width = sizes[index][0];
		height = sizes[index][1];
		error = gpu_share_make(share, width, height, &layout, &descriptor);
		if (error == 0)
			error = side_import(drawer, &layout, descriptor, &drawn);
		if (error == 0)
			error = side_import(reader, &layout, descriptor, &read);
		if (error == 0)
			error = side_draw(drawer, &drawn, width, height, index + 1U);
		if (error == 0)
			error = side_read(reader, &read, width, height, 1);
		matches = 0;
		if (error == 0)
			matches = picture_matches(reader, width, height, index + 1U);
		snprintf(name, sizeof(name), "%ux%u drawn by one device is read by another", width, height);
		check(error == 0 && matches, name);
		if (error != 0) {
			printf("error: %s\n", strerror(error));
			continue;
		}
		close(descriptor);
		side_drop(drawer, &drawn);
		side_drop(reader, &read);
	}
}

/* The same image drawn and read again and again. */
static void
test_repeats(
	struct gpu_share *share,
	struct side *drawer,
	struct side *reader)
{
	struct gpu_share_layout layout;
	struct held drawn;
	struct held read;
	uint32_t round;
	unsigned wrong;
	int descriptor;
	int error;
	int matches;

	error = gpu_share_make(share, 300U, 150U, &layout, &descriptor);
	if (error == 0)
		error = side_import(drawer, &layout, descriptor, &drawn);
	if (error == 0)
		error = side_import(reader, &layout, descriptor, &read);
	if (error != 0) {
		check(0, "an image for the repeats");
		return;
	}
	wrong = 0U;
	for (round = 0U; round < REPEATS; round++) {
		error = side_draw(drawer, &drawn, 300U, 150U, round * 11U);
		if (error == 0)
			error = side_read(reader, &read, 300U, 150U, 1);
		matches = 0;
		if (error == 0)
			matches = picture_matches(reader, 300U, 150U, round * 11U);
		if (!matches)
			wrong++;
	}
	check(wrong == 0U, "100 pictures of one image are each read");
	close(descriptor);
	side_drop(drawer, &drawn);
	side_drop(reader, &read);
}

/* The drawer's device goes; the reader still reads its last picture, even one it imports after. */
static void
test_drawer_lost(
	struct gpu_share *share,
	struct side *drawer,
	struct side *reader)
{
	struct gpu_share_layout layout;
	struct held drawn;
	struct held read;
	struct held late;
	int descriptor;
	int error;
	int matches;

	error = gpu_share_make(share, 300U, 150U, &layout, &descriptor);
	if (error == 0)
		error = side_import(drawer, &layout, descriptor, &drawn);
	if (error == 0)
		error = side_import(reader, &layout, descriptor, &read);
	if (error == 0)
		error = side_draw(drawer, &drawn, 300U, 150U, 77U);
	if (error == 0)
		error = side_read(reader, &read, 300U, 150U, 1);
	if (error != 0) {
		check(0, "a picture before the drawer goes");
		return;
	}

	/* The drawer's image and device go. */
	side_drop(drawer, &drawn);
	side_close(drawer);
	error = side_read(reader, &read, 300U, 150U, 0);
	matches = 0;
	if (error == 0)
		matches = picture_matches(reader, 300U, 150U, 77U);
	check(error == 0 && matches, "the picture stays after the drawer's device is destroyed");

	/* A later import of the same memory reads it too. */
	error = side_import(reader, &layout, descriptor, &late);
	if (error == 0)
		error = side_read(reader, &late, 300U, 150U, 1);
	matches = 0;
	if (error == 0)
		matches = picture_matches(reader, 300U, 150U, 77U);
	check(error == 0 && matches, "a later import reads the lost drawer's picture");
	close(descriptor);
	side_drop(reader, &read);
	side_drop(reader, &late);

	/* A drawer again for the rest. */
	error = side_open(drawer, 1);
	check(error == 0, "a new drawer");
}

/* Making, importing and freeing many images leaves no descriptor open. */
static void
test_descriptors(
	struct gpu_share *share,
	struct side *reader)
{
	struct gpu_share_layout layout;
	struct held read;
	unsigned before;
	unsigned after;
	unsigned round;
	unsigned wrong;
	int descriptor;
	int error;

	before = count_descriptors();
	wrong = 0U;
	for (round = 0U; round < DESCRIPTOR_ROUNDS; round++) {
		error = gpu_share_make(share, 64U, 64U, &layout, &descriptor);
		if (error == 0) {
			error = side_import(reader, &layout, descriptor, &read);
			if (error == 0)
				side_drop(reader, &read);
			close(descriptor);
		}
		if (error != 0)
			wrong++;
	}
	after = count_descriptors();
	printf("descriptors: %u before, %u after\n", before, after);
	check(wrong == 0U, "1000 images are made, imported and freed");
	check(before == after, "no descriptor is left open");
}

/* What is refused, and with which error. */
static void
test_errors(
	struct gpu_share *share,
	struct side *reader)
{
	struct gpu_share_layout layout;
	struct gpu_share_layout wrong;
	struct gpu_share *other;
	struct side plain;
	struct held read;
	int descriptor;
	int error;
	int usable;

	/* Empty and too large sizes. */
	error = gpu_share_make(share, 0U, 10U, &layout, &descriptor);
	check(error == EINVAL && descriptor == -1, "a width of 0 is EINVAL");
	error = gpu_share_make(share, 10U, 0U, &layout, &descriptor);
	check(error == EINVAL, "a height of 0 is EINVAL");
	error = gpu_share_make(share, 1U << 20, 1U, &layout, &descriptor);
	check(error == EINVAL, "a width past the device's limit is EINVAL");

	/* A layout that does not fit the memory, and no descriptor. */
	error = gpu_share_make(share, 32U, 32U, &layout, &descriptor);
	check(error == 0, "an image for the errors");
	if (error != 0)
		return;
	wrong = layout;
	wrong.bytes += 4096U;
	error = side_import(reader, &wrong, descriptor, &read);
	check(error == EINVAL, "a size that is not the image's is EINVAL");
	error = side_import(reader, &layout, -1, &read);
	check(error == EINVAL, "no descriptor is EINVAL");

	/* A device made without the extensions, and an instance without them. */
	error = side_open(&plain, 0);
	check(error == 0, "a plain device");
	if (error != 0)
		return;
	usable = gpu_share_usable(plain.instance, plain.physical);
	check(usable == 0, "an instance without the extensions is not usable");
	error = side_import(&plain, &layout, descriptor, &read);
	check(error == ENOTSUP, "a device without the extensions cannot import (ENOTSUP)");
	error = gpu_share_open(plain.instance, plain.physical, &other);
	check(error == 0, "the maker finds the device of an instance without the extensions");
	gpu_share_close(other);
	side_close(&plain);
	close(descriptor);
}
