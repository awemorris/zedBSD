/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the recording's NV12 pass
 * (userland/desktop/wayland/record-nv12.c) on a Vulkan device (Mesa's
 * software device, lavapipe, when the script finds it).
 *
 * For each size and channel order: a picture is made, copied (scaled when it
 * is larger than the recorded size) into the picture the pass reads, that
 * picture is read back, the pass writes its NV12 into a host buffer, and every
 * byte of both planes is compared with the CPU's computation
 * (record-nv12-reference.c).  The bytes around the planes must stay as they
 * were.  Known colours are checked against values worked out by hand, the
 * fitted sizes against the rule, the limit of sources, and a buffer imported
 * from another device as an encoder's slot is.
 */

#define _DEFAULT_SOURCE

#include "userland/desktop/wayland/record-nv12.h"
#include "tests/record-nv12-reference.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The bytes a row of a plane is padded by, the bytes before and between the planes, and the filling of what the pass must not write. */
#define TEST_PITCH_PADDING	64U
#define TEST_PLANE_OFFSET	32U
#define TEST_PLANE_GAP		64U
#define TEST_FILL		0xa5U

/* The longest a test waits for the device, in nanoseconds. */
#define TEST_WAIT_NS		20000000000ULL

/* A Vulkan device with a graphics queue, the memory it has, and one command buffer with its fence. */
struct test_device {
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
};

/* An image with its memory and view. */
struct test_image {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	uint32_t width;
	uint32_t height;
};

/* A host visible buffer, mapped for its whole life. */
struct test_buffer {
	VkBuffer buffer;
	VkDeviceMemory memory;
	uint8_t *mapped;
	VkDeviceSize bytes;
};

/* The instance every device of the test comes from. */
static VkInstance test_instance;

/* The checks that failed so far, which decide the exit status. */
static unsigned test_failures;

static void test_check(int passed, const char *what);
static void test_vk(VkResult result, const char *what);
static uint32_t test_memory_type(const struct test_device *device, uint32_t bits, VkMemoryPropertyFlags wanted);
static void test_device_open(struct test_device *device, VkPhysicalDevice physical, int external);
static void test_device_close(struct test_device *device);
static void test_image_create(const struct test_device *device, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage, struct test_image *image);
static void test_image_destroy(const struct test_device *device, struct test_image *image);
static void test_buffer_create(const struct test_device *device, VkDeviceSize bytes, VkBufferUsageFlags usage, struct test_buffer *buffer);
static void test_buffer_destroy(const struct test_device *device, struct test_buffer *buffer);
static void test_begin(const struct test_device *device);
static void test_finish(const struct test_device *device);
static void test_image_barrier(VkCommandBuffer command, VkImage image, VkImageLayout from, VkImageLayout to);
static void test_prepare(const struct test_device *device, const uint8_t *pixels, uint32_t source_width, uint32_t source_height, const struct test_image *source, const struct test_image *grab, struct test_buffer *upload, struct test_buffer *readback);
static void test_pattern(uint8_t *pixels, uint32_t width, uint32_t height);
static void test_target(const struct kwl_nv12_size *size, struct kwl_nv12_target *target, VkDeviceSize *bytes);
static void test_verify(const uint8_t *mapped, VkDeviceSize bytes, const struct kwl_nv12_target *target, const struct kwl_nv12_size *size, const struct record_nv12_picture *picture, const char *what);
static void test_size(const struct test_device *device, uint32_t width, uint32_t height, uint32_t longest, VkFormat format, const char *what);
static void test_colours(const struct test_device *device);
static void test_fit(void);
static void test_sources(const struct test_device *device);
static void test_external(VkPhysicalDevice physical);

/*
 * Runs every case on the first device that draws, and prints PASS or FAIL.
 */
int
main(void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkPhysicalDevice physicals[4];
	VkPhysicalDeviceProperties properties;
	struct test_device device;
	VkResult result;
	uint32_t count;

	/* A Vulkan 1.1 instance, for the external queue family and memory. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	test_vk(vkCreateInstance(&instance, NULL, &test_instance), "instance");

	/* The first device of the loader. */
	count = 4U;
	result = vkEnumeratePhysicalDevices(test_instance, &count, physicals);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U) {
		printf("record-nv12: no Vulkan device\n");
		return 1;
	}
	vkGetPhysicalDeviceProperties(physicals[0], &properties);
	printf("record-nv12: device %s\n", properties.deviceName);
	test_device_open(&device, physicals[0], 0);

	/* The sizes of the design, in both channel orders. */
	test_fit();
	test_size(&device, 1920U, 1200U, 1920U, VK_FORMAT_R8G8B8A8_UNORM, "1920x1200 rgba");
	test_size(&device, 1920U, 1200U, 1920U, VK_FORMAT_B8G8R8A8_UNORM, "1920x1200 bgra");
	test_size(&device, 1366U, 768U, 1920U, VK_FORMAT_R8G8B8A8_UNORM, "1366x768 rgba");
	test_size(&device, 1366U, 768U, 1920U, VK_FORMAT_B8G8R8A8_UNORM, "1366x768 bgra");
	test_size(&device, 130U, 98U, 1920U, VK_FORMAT_R8G8B8A8_UNORM, "130x98 rgba");
	test_size(&device, 130U, 98U, 1920U, VK_FORMAT_B8G8R8A8_UNORM, "130x98 bgra");
	test_size(&device, 3840U, 2160U, 1920U, VK_FORMAT_R8G8B8A8_UNORM, "3840x2160 rgba");
	test_size(&device, 3840U, 2160U, 1920U, VK_FORMAT_B8G8R8A8_UNORM, "3840x2160 bgra");

	/* Known colours, the limit of sources and the imported target. */
	test_colours(&device);
	test_sources(&device);
	test_device_close(&device);
	test_external(physicals[0]);

	/* The verdict. */
	vkDestroyInstance(test_instance, NULL);
	if (test_failures != 0U) {
		printf("record-nv12: %u checks failed\n", test_failures);
		return 1;
	}
	printf("record-nv12: all checks passed\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Counts a failed check and names it. */
static void
test_check(
	int passed,
	const char *what)
{
	/* A passed check says nothing. */
	if (passed)
		return;

	printf("FAIL %s\n", what);
	test_failures++;
}

/* Stops the test on a Vulkan call that failed. */
static void
test_vk(
	VkResult result,
	const char *what)
{
	/* Success goes on. */
	if (result == VK_SUCCESS)
		return;

	printf("FAIL %s: VkResult %d\n", what, (int)result);
	exit(1);
}

/* Finds a memory type the bits allow with the wanted properties. */
static uint32_t
test_memory_type(
	const struct test_device *device,
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	/* The first allowed type with every wanted property. */
	vkGetPhysicalDeviceMemoryProperties(device->physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}

	printf("FAIL no memory type\n");
	exit(1);
}

/* Makes a device with one graphics queue, with the fd memory extensions when external. */
static void
test_device_open(
	struct test_device *device,
	VkPhysicalDevice physical,
	int external)
{
	VkQueueFamilyProperties families[8];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	const char *extensions[2];
	float priority;
	uint32_t count;
	uint32_t index;

	memset(device, 0, sizeof(*device));
	device->physical = physical;

	/* The first family that draws. */
	count = 8U;
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
	device->family = UINT32_MAX;
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U) {
			device->family = index;
			break;
		}
	}
	test_check(device->family != UINT32_MAX, "a graphics queue family");

	/* The device and its queue. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = device->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	extensions[0] = VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME;
	extensions[1] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1U;
	info.pQueueCreateInfos = &queue;
	if (external) {
		info.enabledExtensionCount = 2U;
		info.ppEnabledExtensionNames = extensions;
	}
	test_vk(vkCreateDevice(physical, &info, NULL, &device->device), "device");
	vkGetDeviceQueue(device->device, device->family, 0U, &device->queue);

	/* One command buffer and its fence. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = device->family;
	test_vk(vkCreateCommandPool(device->device, &pool, NULL, &device->pool), "pool");
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = device->pool;
	allocate.commandBufferCount = 1U;
	test_vk(vkAllocateCommandBuffers(device->device, &allocate, &device->command), "command buffer");
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	test_vk(vkCreateFence(device->device, &fence, NULL, &device->fence), "fence");
}

/* Destroys a device and what it made for itself. */
static void
test_device_close(
	struct test_device *device)
{
	vkDestroyFence(device->device, device->fence, NULL);
	vkDestroyCommandPool(device->device, device->pool, NULL);
	vkDestroyDevice(device->device, NULL);
}

/* Makes an optimal image with its memory and view. */
static void
test_image_create(
	const struct test_device *device,
	VkFormat format,
	uint32_t width,
	uint32_t height,
	VkImageUsageFlags usage,
	struct test_image *image)
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;

	memset(image, 0, sizeof(*image));
	image->width = width;
	image->height = height;

	/* The image. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = 1U;
	info.mipLevels = 1U;
	info.arrayLayers = 1U;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	test_vk(vkCreateImage(device->device, &info, NULL, &image->image), "image");

	/* Its memory and view. */
	vkGetImageMemoryRequirements(device->device, image->image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = test_memory_type(device, requirements.memoryTypeBits, 0U);
	test_vk(vkAllocateMemory(device->device, &allocate, NULL, &image->memory), "image memory");
	test_vk(vkBindImageMemory(device->device, image->image, image->memory, 0), "image bind");
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	test_vk(vkCreateImageView(device->device, &view, NULL, &image->view), "image view");
}

/* Destroys an image with its memory and view. */
static void
test_image_destroy(
	const struct test_device *device,
	struct test_image *image)
{
	vkDestroyImageView(device->device, image->view, NULL);
	vkDestroyImage(device->device, image->image, NULL);
	vkFreeMemory(device->device, image->memory, NULL);
}

/* Makes a host visible, coherent buffer and maps it. */
static void
test_buffer_create(
	const struct test_device *device,
	VkDeviceSize bytes,
	VkBufferUsageFlags usage,
	struct test_buffer *buffer)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	void *mapped;

	memset(buffer, 0, sizeof(*buffer));
	buffer->bytes = bytes;

	/* The buffer. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = bytes;
	info.usage = usage;
	test_vk(vkCreateBuffer(device->device, &info, NULL, &buffer->buffer), "buffer");

	/* Its memory, mapped. */
	vkGetBufferMemoryRequirements(device->device, buffer->buffer, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = test_memory_type(device, requirements.memoryTypeBits,
						    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	test_vk(vkAllocateMemory(device->device, &allocate, NULL, &buffer->memory), "buffer memory");
	test_vk(vkBindBufferMemory(device->device, buffer->buffer, buffer->memory, 0), "buffer bind");
	test_vk(vkMapMemory(device->device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &mapped), "map");
	buffer->mapped = mapped;
}

/* Destroys a mapped buffer. */
static void
test_buffer_destroy(
	const struct test_device *device,
	struct test_buffer *buffer)
{
	vkUnmapMemory(device->device, buffer->memory);
	vkDestroyBuffer(device->device, buffer->buffer, NULL);
	vkFreeMemory(device->device, buffer->memory, NULL);
}

/* Begins the device's command buffer. */
static void
test_begin(
	const struct test_device *device)
{
	VkCommandBufferBeginInfo begin;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	test_vk(vkBeginCommandBuffer(device->command, &begin), "begin");
}

/* Submits the command buffer and waits for it. */
static void
test_finish(
	const struct test_device *device)
{
	VkSubmitInfo submit;

	test_vk(vkEndCommandBuffer(device->command), "end");
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &device->command;
	test_vk(vkQueueSubmit(device->queue, 1U, &submit, device->fence), "submit");
	test_vk(vkWaitForFences(device->device, 1U, &device->fence, VK_TRUE, TEST_WAIT_NS), "wait");
	test_vk(vkResetFences(device->device, 1U, &device->fence), "reset");
}

/* Moves a whole image to a layout, after everything before and before everything after. */
static void
test_image_barrier(
	VkCommandBuffer command,
	VkImage image,
	VkImageLayout from,
	VkImageLayout to)
{
	VkImageMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(command,
			     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			     0, 0, NULL, 0, NULL, 1U, &barrier);
}

/*
 * Uploads the pixels into the source, copies it (scaled when the sizes
 * differ) into the grab, reads the grab back and leaves it readable by the
 * pass.
 */
static void
test_prepare(
	const struct test_device *device,
	const uint8_t *pixels,
	uint32_t source_width,
	uint32_t source_height,
	const struct test_image *source,
	const struct test_image *grab,
	struct test_buffer *upload,
	struct test_buffer *readback)
{
	VkBufferImageCopy copy;
	VkImageBlit blit;

	memcpy(upload->mapped, pixels, (size_t)source_width * source_height * 4U);

	/* The source picture. */
	test_begin(device);
	test_image_barrier(device->command, source->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = source_width;
	copy.imageExtent.height = source_height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(device->command, upload->buffer, source->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	test_image_barrier(device->command, source->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

	/* The grab, as the recording takes it from the drawn picture. */
	test_image_barrier(device->command, grab->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = 1U;
	blit.dstSubresource = blit.srcSubresource;
	blit.srcOffsets[1].x = (int32_t)source_width;
	blit.srcOffsets[1].y = (int32_t)source_height;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[1].x = (int32_t)grab->width;
	blit.dstOffsets[1].y = (int32_t)grab->height;
	blit.dstOffsets[1].z = 1;
	vkCmdBlitImage(device->command,
		       source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		       grab->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		       1U, &blit, VK_FILTER_LINEAR);
	test_image_barrier(device->command, grab->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

	/* What the pass reads, for the CPU's computation. */
	copy.imageExtent.width = grab->width;
	copy.imageExtent.height = grab->height;
	vkCmdCopyImageToBuffer(device->command, grab->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->buffer, 1U, &copy);
	test_image_barrier(device->command, grab->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	test_finish(device);
}

/* Fills pixels with gradients and noise, so that neighbours differ. */
static void
test_pattern(
	uint8_t *pixels,
	uint32_t width,
	uint32_t height)
{
	uint32_t state;
	uint32_t column;
	uint32_t row;
	uint8_t *pixel;

	/* A fixed generator, the same picture on every run. */
	state = 12345U;
	for (row = 0U; row < height; row++) {
		for (column = 0U; column < width; column++) {
			state = state * 1103515245U + 12345U;
			pixel = pixels + ((size_t)row * width + column) * 4U;
			pixel[0] = (uint8_t)(column * 255U / width);
			pixel[1] = (uint8_t)(row * 255U / height);
			pixel[2] = (uint8_t)(state >> 16);
			pixel[3] = 255U;
			if (((column / 7U) + (row / 5U)) % 3U == 0U) {
				pixel[0] = (uint8_t)(state >> 8);
				pixel[1] = (uint8_t)(state >> 24);
			}
		}
	}
}

/* Places the planes in a buffer with padding between and around them. */
static void
test_target(
	const struct kwl_nv12_size *size,
	struct kwl_nv12_target *target,
	VkDeviceSize *bytes)
{
	memset(target, 0, sizeof(*target));
	target->pitch[0] = (uint64_t)size->coded_width + TEST_PITCH_PADDING;
	target->pitch[1] = target->pitch[0];
	target->offset[0] = TEST_PLANE_OFFSET;
	target->offset[1] = target->offset[0] + target->pitch[0] * size->coded_height + TEST_PLANE_GAP;
	*bytes = target->offset[1] + target->pitch[1] * (size->coded_height / 2U) + TEST_PLANE_GAP;
}

/* Compares a buffer the pass wrote with the CPU's computation and checks the bytes outside the planes. */
static void
test_verify(
	const uint8_t *mapped,
	VkDeviceSize bytes,
	const struct kwl_nv12_target *target,
	const struct kwl_nv12_size *size,
	const struct record_nv12_picture *picture,
	const char *what)
{
	struct record_nv12_difference difference;
	uint8_t *luma;
	uint8_t *chroma;
	uint64_t changed;
	uint64_t index;
	uint64_t plane_rows;
	uint64_t inside;
	uint64_t at;
	uint32_t plane;

	/* The CPU's planes. */
	luma = malloc((size_t)size->coded_width * size->coded_height);
	chroma = malloc((size_t)size->coded_width * size->coded_height / 2U);
	test_check(luma != NULL && chroma != NULL, "memory for the computed planes");
	if (luma == NULL || chroma == NULL)
		exit(1);
	record_nv12_expected(picture, size->coded_width, size->coded_height, luma, chroma);

	/* Every byte of both planes. */
	memset(&difference, 0, sizeof(difference));
	record_nv12_compare(mapped + target->offset[0], (size_t)target->pitch[0], luma,
			    size->coded_width, size->coded_height, 0U, &difference);
	record_nv12_compare(mapped + target->offset[1], (size_t)target->pitch[1], chroma,
			    size->coded_width, size->coded_height / 2U, 1U, &difference);
	printf("%s: coded %ux%u worst difference %u, %llu bytes past %u\n",
	       what, size->coded_width, size->coded_height, difference.worst,
	       (unsigned long long)difference.over, RECORD_NV12_TOLERANCE);
	if (difference.over != 0U)
		printf("  first at plane %u column %u row %u\n", difference.plane, difference.column, difference.row);
	test_check(difference.over == 0U, what);

	/* Every byte outside the planes keeps its filling. */
	changed = 0U;
	for (index = 0U; index < bytes; index++) {
		inside = 0U;
		for (plane = 0U; plane < 2U; plane++) {
			plane_rows = size->coded_height;
			if (plane == 1U)
				plane_rows = size->coded_height / 2U;
			if (index < target->offset[plane])
				continue;
			at = index - target->offset[plane];
			if (at / target->pitch[plane] < plane_rows && at % target->pitch[plane] < size->coded_width)
				inside = 1U;
		}
		if (inside == 0U && mapped[index] != TEST_FILL)
			changed++;
	}
	if (changed != 0U)
		printf("  %llu bytes outside the planes were written\n", (unsigned long long)changed);
	test_check(changed == 0U, "nothing outside the planes is written");

	free(luma);
	free(chroma);
}

/* Runs one size and channel order through the pass and compares all of it. */
static void
test_size(
	const struct test_device *device,
	uint32_t width,
	uint32_t height,
	uint32_t longest,
	VkFormat format,
	const char *what)
{
	struct kwl_nv12_size size;
	struct kwl_nv12_target target;
	struct record_nv12_picture picture;
	struct test_image source;
	struct test_image grab;
	struct test_buffer upload;
	struct test_buffer readback;
	struct test_buffer output;
	struct kwl_nv12 *nv12;
	VkDescriptorSet set;
	VkDeviceSize bytes;
	uint8_t *pixels;

	/* The sizes, the pictures and the pass. */
	kwl_nv12_fit(width, height, longest, &size);
	test_image_create(device, format, width, height,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &source);
	test_image_create(device, format, size.width, size.height,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &grab);
	test_vk(kwl_nv12_open(device->physical, device->device, device->family, &size, &nv12), "open");
	test_vk(kwl_nv12_source(nv12, grab.view, &set), "source");
	test_target(&size, &target, &bytes);
	test_buffer_create(device, (VkDeviceSize)width * height * 4U, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &upload);
	test_buffer_create(device, (VkDeviceSize)size.width * size.height * 4U, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback);
	test_buffer_create(device, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &output);
	memset(output.mapped, TEST_FILL, (size_t)bytes);
	target.buffer = output.buffer;

	/* The picture, then the pass, twice: the second run reuses the pass. */
	pixels = malloc((size_t)width * height * 4U);
	if (pixels == NULL)
		exit(1);
	test_pattern(pixels, width, height);
	test_prepare(device, pixels, width, height, &source, &grab, &upload, &readback);
	test_begin(device);
	kwl_nv12_record(nv12, device->command, set, &target);
	test_finish(device);
	test_begin(device);
	kwl_nv12_record(nv12, device->command, set, &target);
	test_finish(device);

	/* What the CPU computes from the picture the pass read. */
	picture.pixels = readback.mapped;
	picture.stride = (size_t)size.width * 4U;
	picture.width = size.width;
	picture.height = size.height;
	picture.bgra = format == VK_FORMAT_B8G8R8A8_UNORM;
	test_verify(output.mapped, bytes, &target, &size, &picture, what);

	/* Everything of this size. */
	free(pixels);
	kwl_nv12_close(nv12);
	test_buffer_destroy(device, &upload);
	test_buffer_destroy(device, &readback);
	test_buffer_destroy(device, &output);
	test_image_destroy(device, &source);
	test_image_destroy(device, &grab);
}

/*
 * Plain colours, whose codes are worked out by hand from the formulas:
 * white 235 128 128, black 16 128 128, red 63 102 240, green 173 42 26,
 * blue 32 240 118 (Y, Cb, Cr).
 */
static void
test_colours(
	const struct test_device *device)
{
	static const struct {
		const char *name;
		uint8_t rgb[3];
		uint8_t expected[3];
	} colours[5] = {
		{ "white", { 255, 255, 255 }, { 235, 128, 128 } },
		{ "black", { 0, 0, 0 }, { 16, 128, 128 } },
		{ "red", { 255, 0, 0 }, { 63, 102, 240 } },
		{ "green", { 0, 255, 0 }, { 173, 42, 26 } },
		{ "blue", { 0, 0, 255 }, { 32, 240, 118 } }
	};
	struct kwl_nv12_size size;
	struct kwl_nv12_target target;
	struct test_image source;
	struct test_image grab;
	struct test_buffer upload;
	struct test_buffer readback;
	struct test_buffer output;
	struct kwl_nv12 *nv12;
	VkDescriptorSet set;
	VkDeviceSize bytes;
	uint8_t pixels[32U * 32U * 4U];
	uint8_t seen[3];
	unsigned colour;
	uint32_t index;
	unsigned channel;
	int apart;

	/* A small picture of one colour. */
	kwl_nv12_fit(32U, 32U, 0U, &size);
	test_image_create(device, VK_FORMAT_R8G8B8A8_UNORM, 32U, 32U,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &source);
	test_image_create(device, VK_FORMAT_R8G8B8A8_UNORM, 32U, 32U,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &grab);
	test_vk(kwl_nv12_open(device->physical, device->device, device->family, &size, &nv12), "open colours");
	test_vk(kwl_nv12_source(nv12, grab.view, &set), "source colours");
	test_target(&size, &target, &bytes);
	test_buffer_create(device, sizeof(pixels), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &upload);
	test_buffer_create(device, sizeof(pixels), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback);
	test_buffer_create(device, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &output);
	target.buffer = output.buffer;

	for (colour = 0U; colour < 5U; colour++) {
		/* The colour over the whole picture. */
		for (index = 0U; index < 32U * 32U; index++) {
			pixels[index * 4U] = colours[colour].rgb[0];
			pixels[index * 4U + 1U] = colours[colour].rgb[1];
			pixels[index * 4U + 2U] = colours[colour].rgb[2];
			pixels[index * 4U + 3U] = 255U;
		}
		test_prepare(device, pixels, 32U, 32U, &source, &grab, &upload, &readback);
		test_begin(device);
		kwl_nv12_record(nv12, device->command, set, &target);
		test_finish(device);

		/* The first byte of each plane, one level of rounding allowed. */
		seen[0] = output.mapped[target.offset[0]];
		seen[1] = output.mapped[target.offset[1]];
		seen[2] = output.mapped[target.offset[1] + 1U];
		printf("colour %s: Y %u Cb %u Cr %u\n", colours[colour].name, seen[0], seen[1], seen[2]);
		for (channel = 0U; channel < 3U; channel++) {
			apart = (int)seen[channel] - (int)colours[colour].expected[channel];
			test_check(apart >= -1 && apart <= 1, colours[colour].name);
		}
	}

	kwl_nv12_close(nv12);
	test_buffer_destroy(device, &upload);
	test_buffer_destroy(device, &readback);
	test_buffer_destroy(device, &output);
	test_image_destroy(device, &source);
	test_image_destroy(device, &grab);
}

/* The sizes recorded, from the rule: longest side at most the limit, even, coded to 16. */
static void
test_fit(void)
{
	static const uint32_t cases[9][7] = {
		/* width, height, longest, then width, height, coded width, coded height */
		{ 1920U, 1200U, 1920U, 1920U, 1200U, 1920U, 1200U },
		{ 1366U, 768U, 1920U, 1366U, 768U, 1376U, 768U },
		{ 130U, 98U, 1920U, 130U, 98U, 144U, 112U },
		{ 3840U, 2160U, 1920U, 1920U, 1080U, 1920U, 1088U },
		{ 2880U, 1800U, 0U, 2880U, 1800U, 2880U, 1808U },
		{ 2880U, 1800U, 1920U, 1920U, 1200U, 1920U, 1200U },
		{ 1921U, 1081U, 1920U, 1920U, 1080U, 1920U, 1088U },
		{ 1365U, 767U, 1920U, 1364U, 766U, 1376U, 768U },
		{ 100U, 3000U, 1920U, 64U, 1920U, 64U, 1920U }
	};
	struct kwl_nv12_size size;
	unsigned index;

	/* Each case against the rule worked out by hand. */
	for (index = 0U; index < 9U; index++) {
		kwl_nv12_fit(cases[index][0], cases[index][1], cases[index][2], &size);
		test_check(size.width == cases[index][3] && size.height == cases[index][4] &&
			   size.coded_width == cases[index][5] && size.coded_height == cases[index][6],
			   "fitted size");
	}
}

/* A pass takes KWL_NV12_SOURCES pictures and refuses one more. */
static void
test_sources(
	const struct test_device *device)
{
	struct kwl_nv12_size size;
	struct test_image image;
	struct kwl_nv12 *nv12;
	VkDescriptorSet set;
	VkResult result;
	unsigned index;

	kwl_nv12_fit(32U, 32U, 0U, &size);
	test_image_create(device, VK_FORMAT_R8G8B8A8_UNORM, 32U, 32U, VK_IMAGE_USAGE_SAMPLED_BIT, &image);
	test_vk(kwl_nv12_open(device->physical, device->device, device->family, &size, &nv12), "open sources");
	for (index = 0U; index < KWL_NV12_SOURCES; index++)
		test_vk(kwl_nv12_source(nv12, image.view, &set), "a source within the limit");
	result = kwl_nv12_source(nv12, image.view, &set);
	test_check(result != VK_SUCCESS && set == VK_NULL_HANDLE, "a source past the limit is refused");
	kwl_nv12_close(nv12);
	test_image_destroy(device, &image);
}

/*
 * The slot path: one device exports the memory of a buffer, the recording's
 * device imports it with kwl_nv12_import, writes it as an external target,
 * and the first device reads the bytes.
 */
static void
test_external(
	VkPhysicalDevice physical)
{
	VkExternalMemoryBufferCreateInfo external;
	VkExportMemoryAllocateInfo export;
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkMemoryGetFdInfoKHR get;
	PFN_vkGetMemoryFdKHR get_memory_fd;
	struct test_device owner;
	struct test_device writer;
	struct kwl_nv12_size size;
	struct kwl_nv12_target target;
	struct record_nv12_picture picture;
	struct test_image source;
	struct test_image grab;
	struct test_buffer upload;
	struct test_buffer readback;
	struct kwl_nv12 *nv12;
	VkBuffer exported;
	VkDeviceMemory exported_memory;
	VkBuffer imported;
	VkDeviceMemory imported_memory;
	VkDescriptorSet set;
	VkDeviceSize bytes;
	uint8_t *pixels;
	void *mapped;
	uint32_t type;
	int fd;

	test_device_open(&owner, physical, 1);
	test_device_open(&writer, physical, 1);
	kwl_nv12_fit(130U, 98U, 0U, &size);
	test_target(&size, &target, &bytes);
	target.external = 1;

	/* The owner's exportable buffer and its fd, as an encoder's slot is. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.pNext = &external;
	info.size = bytes;
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	test_vk(vkCreateBuffer(owner.device, &info, NULL, &exported), "exported buffer");
	vkGetBufferMemoryRequirements(owner.device, exported, &requirements);
	type = test_memory_type(&owner, requirements.memoryTypeBits,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	memset(&export, 0, sizeof(export));
	export.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	export.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &export;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	test_vk(vkAllocateMemory(owner.device, &allocate, NULL, &exported_memory), "exported memory");
	test_vk(vkBindBufferMemory(owner.device, exported, exported_memory, 0), "exported bind");
	test_vk(vkMapMemory(owner.device, exported_memory, 0, VK_WHOLE_SIZE, 0, &mapped), "exported map");
	memset(mapped, TEST_FILL, (size_t)bytes);
	get_memory_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(owner.device, "vkGetMemoryFdKHR");
	test_check(get_memory_fd != NULL, "vkGetMemoryFdKHR");
	if (get_memory_fd == NULL)
		exit(1);
	memset(&get, 0, sizeof(get));
	get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	get.memory = exported_memory;
	get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	test_vk(get_memory_fd(owner.device, &get, &fd), "export fd");

	/* The recording's import of it: the fd stays the caller's. */
	test_vk(kwl_nv12_import(writer.physical, writer.device, fd, requirements.size, type, &imported, &imported_memory), "import");
	test_check(close(fd) == 0, "the fd is still the caller's after the import");

	/* The pass writes through the imported buffer. */
	test_image_create(&writer, VK_FORMAT_R8G8B8A8_UNORM, 130U, 98U,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &source);
	test_image_create(&writer, VK_FORMAT_R8G8B8A8_UNORM, size.width, size.height,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &grab);
	test_vk(kwl_nv12_open(writer.physical, writer.device, writer.family, &size, &nv12), "open external");
	test_vk(kwl_nv12_source(nv12, grab.view, &set), "source external");
	test_buffer_create(&writer, 130U * 98U * 4U, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &upload);
	test_buffer_create(&writer, 130U * 98U * 4U, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback);
	pixels = malloc(130U * 98U * 4U);
	if (pixels == NULL)
		exit(1);
	test_pattern(pixels, 130U, 98U);
	test_prepare(&writer, pixels, 130U, 98U, &source, &grab, &upload, &readback);
	target.buffer = imported;
	test_begin(&writer);
	kwl_nv12_record(nv12, writer.command, set, &target);
	test_finish(&writer);

	/* The owner's view of the bytes. */
	picture.pixels = readback.mapped;
	picture.stride = 130U * 4U;
	picture.width = 130U;
	picture.height = 98U;
	picture.bgra = 0;
	test_verify(mapped, bytes, &target, &size, &picture, "external 130x98");

	free(pixels);
	kwl_nv12_close(nv12);
	vkDestroyBuffer(writer.device, imported, NULL);
	vkFreeMemory(writer.device, imported_memory, NULL);
	test_buffer_destroy(&writer, &upload);
	test_buffer_destroy(&writer, &readback);
	test_image_destroy(&writer, &source);
	test_image_destroy(&writer, &grab);
	vkUnmapMemory(owner.device, exported_memory);
	vkDestroyBuffer(owner.device, exported, NULL);
	vkFreeMemory(owner.device, exported_memory, NULL);
	test_device_close(&writer);
	test_device_close(&owner);
}
