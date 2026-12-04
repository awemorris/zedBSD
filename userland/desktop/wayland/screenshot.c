/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Full-screen screenshot capture triggered by Shift+Super+S: requests a
 * composed frame, copies the swapchain image via Vulkan transfer readback
 * into a host-visible buffer, and writes an 8-bit RGB PNG on a detached
 * worker thread.
 */

#include "kwl.h"
#include "compose.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SCREENSHOT_IDLE		0
#define SCREENSHOT_REQUESTED	1
#define SCREENSHOT_RECORDED	2

#define SCREENSHOT_STORED_MAX	65535U
#define SCREENSHOT_LATEST_PATH	"/tmp/keiland-screenshot.png"
#define SCREENSHOT_LATEST_TMP	"/tmp/keiland-screenshot.png.tmp"

struct screenshot_state {
	int stage;
	VkBuffer buffer;
	VkDeviceMemory memory;
	VkDeviceSize size;
	uint32_t width;
	uint32_t height;
};

struct screenshot_job {
	uint8_t *pixels;
	uint32_t width;
	uint32_t height;
	int bgr;
	char path[512];
};

static struct screenshot_state screenshot = {
	SCREENSHOT_IDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, 0U, 0U
};

static void
screenshot_put32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24U);
	bytes[1] = (uint8_t)(value >> 16U);
	bytes[2] = (uint8_t)(value >> 8U);
	bytes[3] = (uint8_t)value;
}

static uint32_t
screenshot_crc(
	uint32_t crc,
	const uint8_t *data,
	size_t size)
{
	size_t index;
	unsigned bit;

	for (index = 0U; index < size; index++) {
		crc ^= data[index];
		for (bit = 0U; bit < 8U; bit++)
			crc = (crc >> 1U) ^ (0xedb88320U & (0U - (crc & 1U)));
	}
	return crc;
}

static int
screenshot_chunk(
	FILE *file,
	const char *type,
	const uint8_t *data,
	size_t size)
{
	uint8_t word[4];
	uint32_t crc;

	screenshot_put32(word, (uint32_t)size);
	if (fwrite(word, 1U, 4U, file) != 4U)
		return EIO;
	if (fwrite(type, 1U, 4U, file) != 4U)
		return EIO;
	if (size != 0U && fwrite(data, 1U, size, file) != size)
		return EIO;
	crc = screenshot_crc(0xffffffffU, (const uint8_t *)type, 4U);
	if (size != 0U)
		crc = screenshot_crc(crc, data, size);
	screenshot_put32(word, crc ^ 0xffffffffU);
	if (fwrite(word, 1U, 4U, file) != 4U)
		return EIO;
	return 0;
}

static int
screenshot_encode_png(
	const uint8_t *pixels,
	uint32_t width,
	uint32_t height,
	int bgr,
	uint8_t **out_stream,
	size_t *out_size)
{
	uint8_t *raw;
	uint8_t *stream;
	size_t raw_size;
	size_t blocks;
	size_t stream_size;
	size_t offset;
	size_t at;
	size_t part;
	size_t row;
	size_t column;
	uint32_t a;
	uint32_t b;

	raw_size = (size_t)height * (1U + (size_t)width * 3U);
	raw = malloc(raw_size);
	if (raw == NULL)
		return ENOMEM;
	at = 0U;
	for (row = 0U; row < height; row++) {
		raw[at++] = 0U;
		for (column = 0U; column < width; column++) {
			offset = (row * width + column) * 4U;
			raw[at++] = pixels[offset + (bgr ? 2U : 0U)];
			raw[at++] = pixels[offset + 1U];
			raw[at++] = pixels[offset + (bgr ? 0U : 2U)];
		}
	}

	blocks = (raw_size + SCREENSHOT_STORED_MAX - 1U) / SCREENSHOT_STORED_MAX;
	stream_size = 2U + blocks * 5U + raw_size + 4U;
	stream = malloc(stream_size);
	if (stream == NULL) {
		free(raw);
		return ENOMEM;
	}
	stream[0] = 0x78U;
	stream[1] = 0x01U;
	at = 2U;
	for (offset = 0U; offset < raw_size; offset += part) {
		part = raw_size - offset;
		if (part > SCREENSHOT_STORED_MAX)
			part = SCREENSHOT_STORED_MAX;
		stream[at++] = (uint8_t)(offset + part == raw_size ? 1U : 0U);
		stream[at++] = (uint8_t)part;
		stream[at++] = (uint8_t)(part >> 8U);
		stream[at++] = (uint8_t)~part;
		stream[at++] = (uint8_t)(~part >> 8U);
		memcpy(stream + at, raw + offset, part);
		at += part;
	}
	a = 1U;
	b = 0U;
	for (offset = 0U; offset < raw_size; offset++) {
		a = (a + raw[offset]) % 65521U;
		b = (b + a) % 65521U;
	}
	screenshot_put32(stream + at, (b << 16U) | a);
	at += 4U;
	free(raw);

	*out_stream = stream;
	*out_size = at;
	return 0;
}

static int
screenshot_write_file(
	const char *path,
	uint32_t width,
	uint32_t height,
	const uint8_t *stream,
	size_t stream_size)
{
	static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	uint8_t header[13];
	FILE *file;
	int error;

	file = fopen(path, "wb");
	if (file == NULL)
		return errno;
	screenshot_put32(header, width);
	screenshot_put32(header + 4U, height);
	header[8] = 8U;
	header[9] = 2U;
	header[10] = 0U;
	header[11] = 0U;
	header[12] = 0U;
	error = fwrite(signature, 1U, sizeof(signature), file) == sizeof(signature) ? 0 : EIO;
	if (error == 0)
		error = screenshot_chunk(file, "IHDR", header, sizeof(header));
	if (error == 0)
		error = screenshot_chunk(file, "IDAT", stream, stream_size);
	if (error == 0)
		error = screenshot_chunk(file, "IEND", NULL, 0U);
	if (fclose(file) != 0 && error == 0)
		error = EIO;
	return error;
}

static void *
screenshot_worker(
	void *argument)
{
	struct screenshot_job *job;
	uint8_t *stream;
	size_t stream_size;
	int error;

	job = argument;
	stream = NULL;
	stream_size = 0U;
	error = screenshot_encode_png(job->pixels, job->width, job->height, job->bgr, &stream, &stream_size);
	free(job->pixels);
	if (error != 0) {
		printf("KWL SCREENSHOT encode error=%d\n", error);
		free(job);
		return NULL;
	}

	error = screenshot_write_file(SCREENSHOT_LATEST_TMP, job->width, job->height, stream, stream_size);
	if (error == 0 && rename(SCREENSHOT_LATEST_TMP, SCREENSHOT_LATEST_PATH) != 0)
		error = errno;
	if (error != 0)
		(void)unlink(SCREENSHOT_LATEST_TMP);

	if (job->path[0] != '\0') {
		int saved_error = screenshot_write_file(job->path, job->width, job->height, stream, stream_size);
		if (saved_error == 0) {
			printf("KWL SCREENSHOT saved=%s latest=%s width=%u height=%u\n",
			    job->path, SCREENSHOT_LATEST_PATH, job->width, job->height);
		} else {
			printf("KWL SCREENSHOT path=%s error=%d latest=%s latest_error=%d width=%u height=%u\n",
			    job->path, saved_error, SCREENSHOT_LATEST_PATH, error, job->width, job->height);
		}
	} else {
		printf("KWL SCREENSHOT latest=%s error=%d width=%u height=%u\n",
		    SCREENSHOT_LATEST_PATH, error, job->width, job->height);
	}
	fflush(stdout);

	free(stream);
	free(job);
	return NULL;
}

static void
screenshot_buffer_free(
	struct kwl_compose *compose)
{
	if (compose == NULL || compose->device == VK_NULL_HANDLE)
		return;
	if (screenshot.buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(compose->device, screenshot.buffer, NULL);
	if (screenshot.memory != VK_NULL_HANDLE)
		vkFreeMemory(compose->device, screenshot.memory, NULL);
	screenshot.buffer = VK_NULL_HANDLE;
	screenshot.memory = VK_NULL_HANDLE;
	screenshot.size = 0;
	screenshot.width = 0U;
	screenshot.height = 0U;
}

static int
screenshot_buffer(
	struct kwl_compose *compose)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkPhysicalDeviceMemoryProperties memory;
	VkMemoryAllocateInfo allocate;
	VkDeviceSize size;
	uint32_t wanted;
	uint32_t index;
	VkResult result;

	size = (VkDeviceSize)compose->output.width * compose->output.height * 4U;
	if (screenshot.buffer != VK_NULL_HANDLE &&
	    screenshot.width == compose->output.width &&
	    screenshot.height == compose->output.height)
		return 0;

	screenshot_buffer_free(compose);
	screenshot.width = compose->output.width;
	screenshot.height = compose->output.height;
	screenshot.size = size;

	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = size;
	create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(compose->device, &create, NULL, &screenshot.buffer);
	if (result != VK_SUCCESS) {
		screenshot.buffer = VK_NULL_HANDLE;
		return EIO;
	}

	vkGetBufferMemoryRequirements(compose->device, screenshot.buffer, &requirements);
	vkGetPhysicalDeviceMemoryProperties(compose->physical, &memory);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		if ((requirements.memoryTypeBits & (1U << index)) != 0U &&
		    (memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}
	if (index == memory.memoryTypeCount) {
		screenshot_buffer_free(compose);
		return EIO;
	}

	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(compose->device, &allocate, NULL, &screenshot.memory);
	if (result == VK_SUCCESS)
		result = vkBindBufferMemory(compose->device, screenshot.buffer, screenshot.memory, 0U);
	if (result != VK_SUCCESS) {
		screenshot_buffer_free(compose);
		return EIO;
	}
	return 0;
}

static void
screenshot_build_path(
	char *out,
	size_t out_size)
{
	const char *home;
	time_t now;
	struct tm tm_now;
	char stamp[32];

	now = time(NULL);
	if (localtime_r(&now, &tm_now) == NULL)
		snprintf(stamp, sizeof(stamp), "%llu", (unsigned long long)now);
	else
		strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm_now);

	home = getenv("HOME");
	if (home != NULL && home[0] != '\0') {
		char dir[384];
		snprintf(dir, sizeof(dir), "%s/Pictures", home);
		(void)mkdir(dir, 0755);
		snprintf(out, out_size, "%s/screenshot-%s.png", dir, stamp);
		return;
	}
	snprintf(out, out_size, "/tmp/screenshot-%s.png", stamp);
}

int
kwl_screenshot_waiting(void)
{
	return screenshot.stage == SCREENSHOT_REQUESTED;
}

void
kwl_screenshot_trigger(
	struct kwl_server *server)
{
	int error;

	if (server == NULL || server->compose == NULL || server->compose->device == VK_NULL_HANDLE)
		return;
	if (!server->compose->readback) {
		printf("KWL SCREENSHOT error=unreadable\n");
		return;
	}
	if (screenshot.stage != SCREENSHOT_IDLE)
		return;

	error = screenshot_buffer(server->compose);
	if (error != 0) {
		printf("KWL SCREENSHOT error=buffer errno=%d\n", error);
		return;
	}

	screenshot.stage = SCREENSHOT_REQUESTED;
	server->dirty = 1;
	printf("KWL SCREENSHOT requested width=%u height=%u\n", screenshot.width, screenshot.height);
}

void
kwl_screenshot_record(
	struct kwl_server *server,
	struct kwl_list *command,
	VkImage image)
{
	VkImageMemoryBarrier barrier;
	VkBufferMemoryBarrier visible;
	VkBufferImageCopy copy;

	(void)server;
	if (screenshot.stage != SCREENSHOT_REQUESTED)
		return;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	    VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = screenshot.width;
	copy.imageExtent.height = screenshot.height;
	copy.imageExtent.depth = 1U;
	kwl_list_copy_image_to_buffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	    screenshot.buffer, 1U, &copy);

	memset(&visible, 0, sizeof(visible));
	visible.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	visible.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	visible.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	visible.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	visible.buffer = screenshot.buffer;
	visible.size = VK_WHOLE_SIZE;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, NULL, 1U, &visible, 0U, NULL);

	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	screenshot.stage = SCREENSHOT_RECORDED;
}

void
kwl_screenshot_complete(
	struct kwl_server *server)
{
	struct screenshot_job *job;
	void *map;
	VkResult result;
	VkFormat format;
	pthread_t thread;
	pthread_attr_t attr;
	int bgr;
	int error;

	if (screenshot.stage != SCREENSHOT_RECORDED)
		return;
	screenshot.stage = SCREENSHOT_IDLE;

	format = server->compose->format;
	if (format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB &&
	    format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_B8G8R8A8_SRGB) {
		printf("KWL SCREENSHOT error=format %d\n", (int)format);
		return;
	}
	bgr = (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB);

	result = vkMapMemory(server->compose->device, screenshot.memory, 0U, screenshot.size, 0U, &map);
	if (result != VK_SUCCESS) {
		printf("KWL SCREENSHOT error=map %d\n", (int)result);
		return;
	}

	job = calloc(1U, sizeof(*job));
	if (job != NULL)
		job->pixels = malloc((size_t)screenshot.size);
	if (job == NULL || job->pixels == NULL) {
		vkUnmapMemory(server->compose->device, screenshot.memory);
		if (job != NULL) {
			free(job->pixels);
			free(job);
		}
		printf("KWL SCREENSHOT error=nomem\n");
		return;
	}

	memcpy(job->pixels, map, (size_t)screenshot.size);
	vkUnmapMemory(server->compose->device, screenshot.memory);
	job->width = screenshot.width;
	job->height = screenshot.height;
	job->bgr = bgr;
	screenshot_build_path(job->path, sizeof(job->path));

	if (pthread_attr_init(&attr) == 0) {
		(void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		error = pthread_create(&thread, &attr, screenshot_worker, job);
		(void)pthread_attr_destroy(&attr);
		if (error == 0)
			return;
	}
	(void)screenshot_worker(job);
}

void
kwl_screenshot_close(
	struct kwl_server *server)
{
	if (server != NULL && server->compose != NULL)
		screenshot_buffer_free(server->compose);
	screenshot.stage = SCREENSHOT_IDLE;
}
