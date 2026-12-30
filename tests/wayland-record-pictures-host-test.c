/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recording's pictures
 * (userland/desktop/wayland/record-pictures.c) on a Vulkan device (Mesa's
 * software device when the script finds it).
 *
 * A frame is simulated: a picture is put into an image in the layout the
 * compositor's drawn image is in, the pictures' copy is recorded into a
 * list, the list is replayed and submitted under the queue's lock, and the
 * frame is said to be done.  Four slots are given: one of GPU memory
 * exported by the device, three of shared memory.  Every picture a slot
 * receives is compared, byte by byte, with the CPU's NV12 of the picture
 * that was drawn.  Slots not given back make pictures dropped, of which the
 * newest must still arrive; a lane held at the queue must not make any call
 * of the main thread take more than 2 ms.  A recording of a rectangle of a
 * larger drawn image, red everywhere else, must hold not a pixel of the red,
 * shrunk or not.
 */

#include "userland/desktop/wayland/record-pictures.h"
#include "tests/record-nv12-reference.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* The recorded picture: not a multiple of 16, so that the coded rows and columns past it are checked. */
#define TEST_WIDTH		642U
#define TEST_HEIGHT		362U
#define TEST_CODED_WIDTH	656U
#define TEST_CODED_HEIGHT	368U

/* The slots' plane layout: a padded pitch, and a gap before the CbCr plane. */
#define TEST_PITCH		(TEST_CODED_WIDTH + 64U)
#define TEST_OFFSET_CHROMA	(TEST_PITCH * TEST_CODED_HEIGHT + 128U)
#define TEST_SLOT_BYTES		(TEST_OFFSET_CHROMA + TEST_PITCH * TEST_CODED_HEIGHT / 2U)
#define TEST_SLOTS		4U

/*
 * The drawn image of the rectangle's cases, and where the rectangle lies in
 * it (even, as the chosen areas are): large enough for twice the recorded size.
 */
#define TEST_AREA_SOURCE_WIDTH	1400U
#define TEST_AREA_SOURCE_HEIGHT	800U
#define TEST_AREA_X		38
#define TEST_AREA_Y		22

/* The longest a test waits for the device, in nanoseconds, and for the lane, in milliseconds. */
#define TEST_WAIT_NS		20000000000ULL
#define TEST_LANE_MS		20000

/* The longest one call of the main thread may take while the lane is held, in microseconds. */
#define TEST_CALL_US		2000

/* The Vulkan device of the test, as the compositor has it. */
struct test_device {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	pthread_mutex_t lock;
};

/* The drawn image of the compositor's frames, and the buffer its pictures are uploaded from. */
struct test_source {
	VkImage image;
	VkDeviceMemory memory;
	VkBuffer upload;
	VkDeviceMemory upload_memory;
	uint8_t *mapped;
};

/* What one slot's memory is, as the test reads it: the bytes, and the descriptor given. */
struct test_slot {
	uint8_t *bytes;
	int descriptor;
	VkBuffer buffer;
	VkDeviceMemory memory;
};

/* One picture the send callback was given. */
struct test_sent {
	uint32_t slot;
	int64_t time_ns;
};

/* The pictures sent so far, in their order. */
static struct test_sent test_sent[1024];
static unsigned test_sent_count;

/* The checks made and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The longest call of the main thread seen while the lane was held, in microseconds. */
static long test_longest_us;

static void test_check(int passed, const char *what);
static void test_vk(VkResult result, const char *what);
static uint32_t test_memory_type(const struct test_device *device, uint32_t bits, VkMemoryPropertyFlags wanted);
static void test_device_open(struct test_device *device);
static void test_source_open(const struct test_device *device, struct test_source *source, uint32_t width, uint32_t height);
static void test_pattern(uint8_t *pixels, unsigned seed);
static unsigned test_draw(struct test_device *device, const struct test_source *source, struct kwl_record_pictures *pictures, struct kwl_list *list, const VkRect2D *area, uint32_t width, uint32_t height, VkImageLayout layout, int locked);
static unsigned test_frame(struct test_device *device, const struct test_source *source, struct kwl_record_pictures *pictures, struct kwl_list *list, unsigned seed, VkImageLayout layout, int locked);
static void test_slot_shared(struct kwl_record_pictures *pictures, struct test_slot *slot, uint32_t index);
static void test_slot_gpu(const struct test_device *device, struct kwl_record_pictures *pictures, struct test_slot *slot, uint32_t index);
static void test_slot_message(struct record_slot *message, uint32_t index, uint32_t kind, uint32_t type);
static void test_send(void *context, uint32_t slot, int64_t time_ns);
static int test_pump(struct kwl_record_pictures *pictures, int wake, unsigned count);
static void test_verify(const struct test_slot *slot, unsigned seed, const char *what);
static long test_now_us(void);
static void test_timed(long started, const char *what);
static void test_stream(struct test_device *device, const struct test_source *source, struct kwl_record_pictures *pictures, struct test_slot *slots, int wake);
static void test_held_lane(struct test_device *device, const struct test_source *source, struct kwl_record_pictures *pictures, struct test_slot *slots, int wake);
static void test_no_slot(struct test_device *device, const struct test_source *source, struct kwl_record_pictures *pictures, struct test_slot *slots, int wake);
static void test_refused(struct kwl_record_pictures *pictures);
static void test_area(struct test_device *device, struct kwl_record_pictures *pictures, struct test_slot *slots, int wake);
static void test_area_case(struct test_device *device, const struct test_source *source, struct kwl_record_pictures *pictures, struct test_slot *slots, int wake, uint32_t width, uint32_t height, const uint8_t *inside, const uint8_t *expected, const char *what);
static void test_compare(const struct test_slot *slot, const uint8_t *pixels, unsigned seed, const char *what);

/*
 * Runs every case and prints the count of the checks.
 */
int
main(void)
{
	struct test_device device;
	struct test_source source;
	struct test_slot slots[TEST_SLOTS];
	struct kwl_record_device record;
	struct kwl_record_pictures *pictures;
	struct kwl_record_pictures *refused;
	struct kwl_nv12_size size;
	uint32_t index;
	int wake[2];
	int error;

	/* The device, the drawn image and the lane's wake pipe. */
	test_device_open(&device);
	test_source_open(&device, &source, TEST_WIDTH, TEST_HEIGHT);
	error = pipe2(wake, O_NONBLOCK);
	test_check(error == 0, "wake pipe");

	/* The pictures of the test's size, as READY gives it. */
	memset(&record, 0, sizeof(record));
	record.physical = device.physical;
	record.device = device.device;
	record.queue = device.queue;
	record.family = device.family;
	record.queue_lock = &device.lock;
	memset(&size, 0, sizeof(size));
	size.width = TEST_WIDTH;
	size.height = TEST_HEIGHT;
	size.coded_width = TEST_CODED_WIDTH;
	size.coded_height = TEST_CODED_HEIGHT;

	/* A format the frame cannot be copied from is refused. */
	error = kwl_record_pictures_open(&record, &size, VK_FORMAT_R8G8B8A8_UINT, wake[1], &refused);
	test_check(error == ENOTSUP && refused == NULL, "a format that cannot be copied is refused");
	error = kwl_record_pictures_open(&record, &size, VK_FORMAT_R8G8B8A8_UNORM, wake[1], &pictures);
	test_check(error == 0, "pictures open");
	if (error != 0)
		return 1;

	/* One slot of GPU memory, three of shared memory. */
	test_slot_gpu(&device, pictures, &slots[0], 0U);
	for (index = 1U; index < TEST_SLOTS; index++)
		test_slot_shared(pictures, &slots[index], index);
	test_refused(pictures);

	/* The cases. */
	test_stream(&device, &source, pictures, slots, wake[0]);
	test_held_lane(&device, &source, pictures, slots, wake[0]);
	test_no_slot(&device, &source, pictures, slots, wake[0]);
	test_area(&device, pictures, slots, wake[0]);
	test_check(kwl_record_pictures_error(pictures) == 0, "no conversion failed");

	/* Closed with a picture on the lane: it waits and sends nothing. */
	{
		struct kwl_list list;
		unsigned grab;
		unsigned before;

		memset(&list, 0, sizeof(list));
		for (index = 0U; index < TEST_SLOTS; index++)
			(void)kwl_record_pictures_release(pictures, index);
		(void)test_pump(pictures, wake[0], test_sent_count);
		grab = test_frame(&device, &source, pictures, &list, 999U, VK_IMAGE_LAYOUT_GENERAL, 0);
		test_check(grab != 0U, "a grab before the close");
		before = test_sent_count;
		kwl_record_pictures_drawn(pictures, grab, 0, 1);
		kwl_record_pictures_close(pictures);
		test_check(test_sent_count == before, "the close sends nothing");
		kwl_list_free(&list);
	}

	/* The test's own objects. */
	for (index = 0U; index < TEST_SLOTS; index++) {
		if (slots[index].buffer != VK_NULL_HANDLE) {
			vkDestroyBuffer(device.device, slots[index].buffer, NULL);
			vkFreeMemory(device.device, slots[index].memory, NULL);
		} else {
			(void)munmap(slots[index].bytes, TEST_SLOT_BYTES);
		}
		(void)close(slots[index].descriptor);
	}
	vkDestroyImage(device.device, source.image, NULL);
	vkFreeMemory(device.device, source.memory, NULL);
	vkDestroyBuffer(device.device, source.upload, NULL);
	vkFreeMemory(device.device, source.upload_memory, NULL);
	vkDestroyFence(device.device, device.fence, NULL);
	vkDestroyCommandPool(device.device, device.pool, NULL);
	vkDestroyDevice(device.device, NULL);
	vkDestroyInstance(device.instance, NULL);

	printf("wayland-record-pictures-host-test: longest held-lane call %ld us\n", test_longest_us);
	printf("wayland-record-pictures-host-test: %s (%u checks, %u failed)\n", test_failures == 0U ? "PASS" : "FAIL", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}

/* Counts a check, and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Ends the test on a Vulkan failure. */
static void
test_vk(
	VkResult result,
	const char *what)
{
	if (result != VK_SUCCESS) {
		printf("FAIL: %s: VkResult %d\n", what, (int)result);
		exit(1);
	}
}

/* Finds a memory type of the device with the wanted properties among bits. */
static uint32_t
test_memory_type(
	const struct test_device *device,
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	vkGetPhysicalDeviceMemoryProperties(device->physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}
	printf("FAIL: no memory type\n");
	exit(1);
}

/* Makes the instance, a device with external memory, its queue, a command buffer, a fence and the queue's lock. */
static void
test_device_open(
	struct test_device *device)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkPhysicalDevice physicals[4];
	VkPhysicalDeviceProperties properties;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	const char *extensions[2];
	float priority;
	uint32_t count;
	VkResult result;

	memset(device, 0, sizeof(*device));
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	test_vk(vkCreateInstance(&instance, NULL, &device->instance), "instance");
	count = 4U;
	result = vkEnumeratePhysicalDevices(device->instance, &count, physicals);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U) {
		printf("FAIL: no Vulkan device\n");
		exit(1);
	}
	device->physical = physicals[0];
	vkGetPhysicalDeviceProperties(device->physical, &properties);
	printf("wayland-record-pictures-host-test: device %s\n", properties.deviceName);

	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	extensions[0] = VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME;
	extensions[1] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1U;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = 2U;
	info.ppEnabledExtensionNames = extensions;
	test_vk(vkCreateDevice(device->physical, &info, NULL, &device->device), "device");
	vkGetDeviceQueue(device->device, 0U, 0U, &device->queue);

	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	test_vk(vkCreateCommandPool(device->device, &pool, NULL, &device->pool), "pool");
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = device->pool;
	allocate.commandBufferCount = 1U;
	test_vk(vkAllocateCommandBuffers(device->device, &allocate, &device->command), "command buffer");
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	test_vk(vkCreateFence(device->device, &fence, NULL, &device->fence), "fence");
	(void)pthread_mutex_init(&device->lock, NULL);
}

/* Makes the drawn image and the mapped buffer its pictures are written into. */
static void
test_source_open(
	const struct test_device *device,
	struct test_source *source,
	uint32_t width,
	uint32_t height)
{
	VkImageCreateInfo image;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	void *mapped;

	memset(source, 0, sizeof(*source));
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = VK_FORMAT_R8G8B8A8_UNORM;
	image.extent.width = width;
	image.extent.height = height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	test_vk(vkCreateImage(device->device, &image, NULL, &source->image), "source");
	vkGetImageMemoryRequirements(device->device, source->image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = test_memory_type(device, requirements.memoryTypeBits, 0U);
	test_vk(vkAllocateMemory(device->device, &allocate, NULL, &source->memory), "source memory");
	test_vk(vkBindImageMemory(device->device, source->image, source->memory, 0U), "source bind");

	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)width * height * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	test_vk(vkCreateBuffer(device->device, &buffer, NULL, &source->upload), "upload");
	vkGetBufferMemoryRequirements(device->device, source->upload, &requirements);
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = test_memory_type(device, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	test_vk(vkAllocateMemory(device->device, &allocate, NULL, &source->upload_memory), "upload memory");
	test_vk(vkBindBufferMemory(device->device, source->upload, source->upload_memory, 0U), "upload bind");
	test_vk(vkMapMemory(device->device, source->upload_memory, 0U, VK_WHOLE_SIZE, 0U, &mapped), "upload map");
	source->mapped = mapped;
}

/* Fills a picture that differs from every other seed's: gradients and noise. */
static void
test_pattern(
	uint8_t *pixels,
	unsigned seed)
{
	uint32_t column;
	uint32_t row;
	uint32_t state;
	uint8_t *pixel;

	state = 0x9e3779b9U * (seed + 1U);
	for (row = 0U; row < TEST_HEIGHT; row++) {
		for (column = 0U; column < TEST_WIDTH; column++) {
			pixel = pixels + ((size_t)row * TEST_WIDTH + column) * 4U;
			state = state * 1664525U + 1013904223U;
			pixel[0] = (uint8_t)(column + seed * 7U);
			pixel[1] = (uint8_t)(row + seed * 13U);
			pixel[2] = (uint8_t)(state >> 24);
			pixel[3] = 255U;
		}
	}
}

/*
 * Draws a frame of a seed's picture into the source in a layout, records the
 * recording's copy after it as the compositor does, submits and waits.
 * locked says the caller holds the queue's lock already.  Returns the grab
 * the copy went into, plus 1, or 0.
 */
static unsigned
test_frame(
	struct test_device *device,
	const struct test_source *source,
	struct kwl_record_pictures *pictures,
	struct kwl_list *list,
	unsigned seed,
	VkImageLayout layout,
	int locked)
{
	VkRect2D whole;
	unsigned grab;

	test_pattern(source->mapped, seed);
	memset(&whole, 0, sizeof(whole));
	whole.extent.width = TEST_WIDTH;
	whole.extent.height = TEST_HEIGHT;
	grab = test_draw(device, source, pictures, list, &whole, TEST_WIDTH, TEST_HEIGHT, layout, locked);

	/* Succeeded: the grab, or 0. */
	return grab;
}

/*
 * Records the recording's copy of a rectangle of the source (width by height,
 * whose picture is in its mapped buffer) as the compositor does, then submits
 * and waits.  locked says the caller holds the queue's lock already.
 */
static unsigned
test_draw(
	struct test_device *device,
	const struct test_source *source,
	struct kwl_record_pictures *pictures,
	struct kwl_list *list,
	const VkRect2D *area,
	uint32_t width,
	uint32_t height,
	VkImageLayout layout,
	int locked)
{
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	unsigned grab;
	long started;

	/* The recording's copy, recorded into the list on the main thread, timed. */
	kwl_list_reset(list);
	started = test_now_us();
	grab = kwl_record_pictures_draw(pictures, list, source->image, layout, area);
	test_timed(started, "draw");

	/* The drawn picture, then the list's commands. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	test_vk(vkBeginCommandBuffer(device->command, &begin), "frame begin");
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = source->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(device->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(device->command, source->upload, source->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = layout;
	vkCmdPipelineBarrier(device->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	kwl_list_replay(list, device->command);
	test_vk(vkEndCommandBuffer(device->command), "frame end");

	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &device->command;
	if (!locked)
		(void)pthread_mutex_lock(&device->lock);
	test_vk(vkQueueSubmit(device->queue, 1U, &submit, device->fence), "frame submit");
	if (!locked)
		(void)pthread_mutex_unlock(&device->lock);
	test_vk(vkWaitForFences(device->device, 1U, &device->fence, VK_TRUE, TEST_WAIT_NS), "frame wait");
	test_vk(vkResetFences(device->device, 1U, &device->fence), "frame reset");
	return grab;
}

/* Gives a slot of shared memory, filled with a mark, and keeps a mapping of it. */
static void
test_slot_shared(
	struct kwl_record_pictures *pictures,
	struct test_slot *slot,
	uint32_t index)
{
	struct record_slot message;
	void *map;
	int descriptor;
	int error;

	memset(slot, 0, sizeof(*slot));
	descriptor = memfd_create("slot", MFD_CLOEXEC);
	test_check(descriptor >= 0, "memfd");
	error = ftruncate(descriptor, (off_t)TEST_SLOT_BYTES);
	test_check(error == 0, "memfd size");
	map = mmap(NULL, TEST_SLOT_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
	test_check(map != MAP_FAILED, "memfd map");
	slot->bytes = map;
	slot->descriptor = descriptor;
	memset(slot->bytes, 0x5a, TEST_SLOT_BYTES);
	test_slot_message(&message, index, RECORD_SLOT_SHARED, 0U);
	error = kwl_record_pictures_slot(pictures, &message, descriptor);
	test_check(error == 0, "shared slot taken");
}

/* Gives a slot of GPU memory the device exports, as an encoder's slot is, and keeps a mapping of it. */
static void
test_slot_gpu(
	const struct test_device *device,
	struct kwl_record_pictures *pictures,
	struct test_slot *slot,
	uint32_t index)
{
	VkExternalMemoryBufferCreateInfo external;
	VkExportMemoryAllocateInfo exported;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkMemoryGetFdInfoKHR get;
	PFN_vkGetMemoryFdKHR get_fd;
	struct record_slot message;
	void *mapped;
	int descriptor;
	int error;

	memset(slot, 0, sizeof(*slot));
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.pNext = &external;
	buffer.size = TEST_SLOT_BYTES;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	test_vk(vkCreateBuffer(device->device, &buffer, NULL, &slot->buffer), "slot buffer");
	vkGetBufferMemoryRequirements(device->device, slot->buffer, &requirements);
	memset(&exported, 0, sizeof(exported));
	exported.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	exported.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &exported;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = test_memory_type(device, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	test_vk(vkAllocateMemory(device->device, &allocate, NULL, &slot->memory), "slot memory");
	test_vk(vkBindBufferMemory(device->device, slot->buffer, slot->memory, 0U), "slot bind");
	test_vk(vkMapMemory(device->device, slot->memory, 0U, VK_WHOLE_SIZE, 0U, &mapped), "slot map");
	slot->bytes = mapped;
	memset(slot->bytes, 0x5a, TEST_SLOT_BYTES);

	memset(&get, 0, sizeof(get));
	get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	get.memory = slot->memory;
	get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(device->device, "vkGetMemoryFdKHR");
	test_check(get_fd != NULL, "vkGetMemoryFdKHR");
	test_vk(get_fd(device->device, &get, &descriptor), "slot fd");
	slot->descriptor = descriptor;
	test_slot_message(&message, index, RECORD_SLOT_GPU, allocate.memoryTypeIndex);
	message.bytes = requirements.size;
	error = kwl_record_pictures_slot(pictures, &message, descriptor);
	test_check(error == 0, "GPU slot taken");
}

/* Writes a SLOT message of the test's plane layout. */
static void
test_slot_message(
	struct record_slot *message,
	uint32_t index,
	uint32_t kind,
	uint32_t type)
{
	memset(message, 0, sizeof(*message));
	record_header_set(&message->header, RECORD_SLOT, sizeof(*message));
	message->index = index;
	message->kind = kind;
	message->memory_type = type;
	message->bytes = TEST_SLOT_BYTES;
	message->offset[0] = 0U;
	message->offset[1] = TEST_OFFSET_CHROMA;
	message->pitch[0] = TEST_PITCH;
	message->pitch[1] = TEST_PITCH;
}

/* Sets a header as record-wire.c does (the test links no socket code). */
void
record_header_set(
	struct record_header *header,
	unsigned type,
	size_t size)
{
	header->type = (uint16_t)type;
	header->size = (uint16_t)size;
	header->version = RECORD_VERSION;
}

/* Keeps a picture the pictures sent. */
static void
test_send(
	void *context,
	uint32_t slot,
	int64_t time_ns)
{
	(void)context;
	if (test_sent_count < 1024U) {
		test_sent[test_sent_count].slot = slot;
		test_sent[test_sent_count].time_ns = time_ns;
		test_sent_count++;
	}
}

/* Takes the lane's results until count pictures were sent in all: 1 when they came. */
static int
test_pump(
	struct kwl_record_pictures *pictures,
	int wake,
	unsigned count)
{
	struct pollfd polled;
	char bytes[64];
	long started;
	long deadline;
	long call;

	started = test_now_us();
	deadline = started + (long)TEST_LANE_MS * 1000L;
	for (;;) {
		call = test_now_us();
		kwl_record_pictures_take(pictures, test_send, NULL);
		test_timed(call, "take");
		if (test_sent_count >= count && kwl_record_pictures_in_flight(pictures) == 0U)
			return 1;
		if (test_now_us() > deadline)
			return 0;
		polled.fd = wake;
		polled.events = POLLIN;
		(void)poll(&polled, 1, 100);
		while (read(wake, bytes, sizeof(bytes)) > 0) {
		}
	}
}

/* Compares a slot's planes with the CPU's NV12 of a seed's picture, and checks the padding was left. */
static void
test_verify(
	const struct test_slot *slot,
	unsigned seed,
	const char *what)
{
	static uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4U];

	test_pattern(pixels, seed);
	test_compare(slot, pixels, seed, what);
}

/* Compares a slot's planes with the CPU's NV12 of a picture of the recorded size, and checks the padding was left. */
static void
test_compare(
	const struct test_slot *slot,
	const uint8_t *pixels,
	unsigned seed,
	const char *what)
{
	static uint8_t luma[TEST_CODED_WIDTH * TEST_CODED_HEIGHT];
	static uint8_t chroma[TEST_CODED_WIDTH * TEST_CODED_HEIGHT / 2U];
	struct record_nv12_picture picture;
	struct record_nv12_difference difference;

	picture.pixels = pixels;
	picture.stride = TEST_WIDTH * 4U;
	picture.width = TEST_WIDTH;
	picture.height = TEST_HEIGHT;
	picture.bgra = 0;
	record_nv12_expected(&picture, TEST_CODED_WIDTH, TEST_CODED_HEIGHT, luma, chroma);
	memset(&difference, 0, sizeof(difference));
	record_nv12_compare(slot->bytes, TEST_PITCH, luma, TEST_CODED_WIDTH, TEST_CODED_HEIGHT, 0U, &difference);
	record_nv12_compare(slot->bytes + TEST_OFFSET_CHROMA, TEST_PITCH, chroma, TEST_CODED_WIDTH, TEST_CODED_HEIGHT / 2U, 1U, &difference);
	if (difference.over != 0U)
		printf("%s: seed %u: %llu bytes off, worst %u at plane %u %u,%u\n", what, seed, (unsigned long long)difference.over, difference.worst, difference.plane, difference.column, difference.row);
	test_check(difference.over == 0U, what);

	/* The bytes between the planes are not the pass's. */
	test_check(slot->bytes[TEST_OFFSET_CHROMA - 1U] == 0x5aU, "the gap before CbCr is left");
}

/* Gives the monotonic time in microseconds. */
static long
test_now_us(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long)now.tv_sec * 1000000L + now.tv_nsec / 1000L;
}

/* Notes how long a main thread's call took. */
static void
test_timed(
	long started,
	const char *what)
{
	long took;

	(void)what;
	took = test_now_us() - started;
	if (took > test_longest_us)
		test_longest_us = took;
}

/* Sixty pictures one after another, each checked and given back: every one arrives, in its time order. */
static void
test_stream(
	struct test_device *device,
	const struct test_source *source,
	struct kwl_record_pictures *pictures,
	struct test_slot *slots,
	int wake)
{
	struct kwl_list list;
	unsigned seed;
	unsigned grab;
	unsigned before;
	uint32_t slot;
	int came;
	VkImageLayout layout;

	memset(&list, 0, sizeof(list));
	for (seed = 0U; seed < 60U; seed++) {
		/* The two layouts the drawn image may be in: the turned output's, and another. */
		layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		if ((seed % 2U) != 0U)
			layout = VK_IMAGE_LAYOUT_GENERAL;
		grab = test_frame(device, source, pictures, &list, seed, layout, 0);
		test_check(grab != 0U, "a grab for each picture");
		before = test_sent_count;
		kwl_record_pictures_drawn(pictures, grab, 0, (int64_t)seed * 1000000);
		came = test_pump(pictures, wake, before + 1U);
		test_check(came && test_sent_count == before + 1U, "the picture was sent once");
		if (!came)
			break;
		slot = test_sent[before].slot;
		test_check(test_sent[before].time_ns == (int64_t)seed * 1000000, "its time");
		test_verify(&slots[slot], seed, "stream picture");
		test_check(kwl_record_pictures_release(pictures, slot) == 0, "release");
	}

	/* A failed frame sends nothing and gives its grab back. */
	grab = test_frame(device, source, pictures, &list, 70U, VK_IMAGE_LAYOUT_GENERAL, 0);
	test_check(grab != 0U, "a grab for the failed frame");
	before = test_sent_count;
	kwl_record_pictures_drawn(pictures, grab, 1, 70);
	test_check(kwl_record_pictures_in_flight(pictures) == 0U && test_sent_count == before, "a failed frame sends nothing");
	test_check(kwl_record_pictures_drawable(pictures) != 0U, "its grab is free again");

	/* The last picture again, with a new time, while nothing changes. */
	grab = test_frame(device, source, pictures, &list, 71U, VK_IMAGE_LAYOUT_GENERAL, 0);
	before = test_sent_count;
	kwl_record_pictures_drawn(pictures, grab, 0, 71);
	(void)test_pump(pictures, wake, before + 1U);
	test_check(kwl_record_pictures_release(pictures, test_sent[before].slot) == 0, "release before the resend");
	before = test_sent_count;
	test_check(kwl_record_pictures_resend(pictures, 72) == 1, "resend");
	came = test_pump(pictures, wake, before + 1U);
	test_check(came && test_sent[before].time_ns == 72, "the picture came again at the new time");
	if (came) {
		test_verify(&slots[test_sent[before].slot], 71U, "resent picture");
		test_check(kwl_record_pictures_release(pictures, test_sent[before].slot) == 0, "release the resent");
	}
	kwl_list_free(&list);
}

/* The lane held at the queue: no call of the main thread waits, and the pictures arrive once it goes on. */
static void
test_held_lane(
	struct test_device *device,
	const struct test_source *source,
	struct kwl_record_pictures *pictures,
	struct test_slot *slots,
	int wake)
{
	struct kwl_list list;
	unsigned first;
	unsigned second;
	unsigned third;
	unsigned before;
	unsigned index;
	long started;
	int came;

	memset(&list, 0, sizeof(list));
	test_longest_us = 0;
	before = test_sent_count;

	/* The queue is the test's: the lane's submissions wait. */
	(void)pthread_mutex_lock(&device->lock);

	first = test_frame(device, source, pictures, &list, 100U, VK_IMAGE_LAYOUT_GENERAL, 1);
	started = test_now_us();
	kwl_record_pictures_drawn(pictures, first, 0, 100);
	test_timed(started, "drawn");
	second = test_frame(device, source, pictures, &list, 101U, VK_IMAGE_LAYOUT_GENERAL, 1);
	started = test_now_us();
	kwl_record_pictures_drawn(pictures, second, 0, 101);
	test_timed(started, "drawn");
	third = test_frame(device, source, pictures, &list, 102U, VK_IMAGE_LAYOUT_GENERAL, 1);
	test_check(first != 0U && second != 0U && third == 0U, "with both grabs on the lane a picture is dropped");
	started = test_now_us();
	kwl_record_pictures_take(pictures, test_send, NULL);
	test_timed(started, "take");
	started = test_now_us();
	test_check(kwl_record_pictures_resend(pictures, 103) == 0, "no resend while pictures are on their way");
	test_timed(started, "resend");
	test_check(test_longest_us < TEST_CALL_US, "no call of the main thread waits for a held lane");

	(void)pthread_mutex_unlock(&device->lock);

	came = test_pump(pictures, wake, before + 2U);
	test_check(came && test_sent_count == before + 2U, "both pictures arrive in their order");
	if (came) {
		test_check(test_sent[before].time_ns == 100 && test_sent[before + 1U].time_ns == 101, "their order");
		test_verify(&slots[test_sent[before].slot], 100U, "held picture 1");
		test_verify(&slots[test_sent[before + 1U].slot], 101U, "held picture 2");
		for (index = before; index < test_sent_count; index++)
			test_check(kwl_record_pictures_release(pictures, test_sent[index].slot) == 0, "release held");
	}
	kwl_list_free(&list);
}

/* No slot given back: pictures wait, only the newest of them, and it arrives when a slot comes back. */
static void
test_no_slot(
	struct test_device *device,
	const struct test_source *source,
	struct kwl_record_pictures *pictures,
	struct test_slot *slots,
	int wake)
{
	struct kwl_list list;
	unsigned grab;
	unsigned seed;
	unsigned before;
	uint32_t lent;
	int came;

	memset(&list, 0, sizeof(list));

	/* Every slot goes to the recorder and stays there. */
	before = test_sent_count;
	for (seed = 200U; seed < 200U + TEST_SLOTS; seed++) {
		grab = test_frame(device, source, pictures, &list, seed, VK_IMAGE_LAYOUT_GENERAL, 0);
		kwl_record_pictures_drawn(pictures, grab, 0, (int64_t)seed);
		(void)test_pump(pictures, wake, before + seed - 200U + 1U);
	}
	test_check(test_sent_count == before + TEST_SLOTS, "all the slots lent");
	lent = test_sent[before].slot;

	/* Pictures with no slot wait; a newer one replaces the older. */
	for (seed = 300U; seed < 303U; seed++) {
		grab = test_frame(device, source, pictures, &list, seed, VK_IMAGE_LAYOUT_GENERAL, 0);
		if (grab != 0U)
			kwl_record_pictures_drawn(pictures, grab, 0, (int64_t)seed);
		kwl_record_pictures_take(pictures, test_send, NULL);
	}
	test_check(test_sent_count == before + TEST_SLOTS, "nothing goes without a slot");
	test_check(kwl_record_pictures_resend(pictures, 400) == 0, "no resend with a picture waiting");

	/* The newest arrives when a slot comes back: the last change is never lost. */
	before = test_sent_count;
	test_check(kwl_record_pictures_release(pictures, lent) == 0, "a slot comes back");
	came = test_pump(pictures, wake, before + 1U);
	test_check(came && test_sent_count == before + 1U && test_sent[before].time_ns == 302, "the newest picture arrives");
	if (came)
		test_verify(&slots[test_sent[before].slot], 302U, "newest picture");
	test_check(kwl_record_pictures_resend(pictures, 401) == 0, "no resend with no slot");
	kwl_list_free(&list);
}

/* Messages that do not describe a slot, and a slot not lent given back, are refused. */
static void
test_refused(
	struct kwl_record_pictures *pictures)
{
	struct record_slot message;
	int descriptor;

	descriptor = memfd_create("refused", MFD_CLOEXEC);
	test_slot_message(&message, 1U, RECORD_SLOT_SHARED, 0U);
	test_check(kwl_record_pictures_slot(pictures, &message, descriptor) == EPROTO, "a slot given twice");
	test_slot_message(&message, RECORD_SLOTS_MAX, RECORD_SLOT_SHARED, 0U);
	test_check(kwl_record_pictures_slot(pictures, &message, descriptor) == EPROTO, "an index past the most");
	test_slot_message(&message, 5U, 3U, 0U);
	test_check(kwl_record_pictures_slot(pictures, &message, descriptor) == EPROTO, "an unknown kind");
	test_slot_message(&message, 5U, RECORD_SLOT_SHARED, 0U);
	message.offset[1] = TEST_SLOT_BYTES;
	test_check(kwl_record_pictures_slot(pictures, &message, descriptor) == EPROTO, "a plane past the memory");
	test_slot_message(&message, 5U, RECORD_SLOT_SHARED, 0U);
	message.pitch[0] = TEST_CODED_WIDTH - 4U;
	test_check(kwl_record_pictures_slot(pictures, &message, descriptor) == EPROTO, "a pitch narrower than the picture");
	test_slot_message(&message, 5U, RECORD_SLOT_SHARED, 0U);
	test_check(kwl_record_pictures_slot(pictures, &message, -1) == EPROTO, "a slot without its descriptor");
	test_check(kwl_record_pictures_release(pictures, 0U) == EPROTO, "a slot not lent given back");
	(void)close(descriptor);
}

/*
 * Recordings of a rectangle of a larger drawn image that is red everywhere
 * else: the recorded size as it is (a pattern, compared byte for byte), half
 * the rectangle's size (a pattern of 2x2 blocks, whose halving is exact), and
 * another shrinking (one colour, which a pixel of red would change).
 */
static void
test_area(
	struct test_device *device,
	struct kwl_record_pictures *pictures,
	struct test_slot *slots,
	int wake)
{
	static uint8_t pattern[TEST_WIDTH * TEST_HEIGHT * 4U];
	static uint8_t doubled[TEST_WIDTH * 2U * TEST_HEIGHT * 2U * 4U];
	static uint8_t plain[1000U * 564U * 4U];
	static uint8_t plain_expected[TEST_WIDTH * TEST_HEIGHT * 4U];
	struct test_source source;
	uint32_t column;
	uint32_t row;
	uint32_t index;
	uint8_t *pixel;

	/* Every slot back, then a source large enough. */
	for (index = 0U; index < TEST_SLOTS; index++)
		(void)kwl_record_pictures_release(pictures, index);
	(void)test_pump(pictures, wake, test_sent_count);
	test_source_open(device, &source, TEST_AREA_SOURCE_WIDTH, TEST_AREA_SOURCE_HEIGHT);

	/* The rectangle at the recorded size. */
	test_pattern(pattern, 500U);
	test_area_case(device, &source, pictures, slots, wake, TEST_WIDTH, TEST_HEIGHT, pattern, pattern, "an area at its own size");

	/* Twice the recorded size: every block of 2x2 is one pixel of the pattern. */
	for (row = 0U; row < TEST_HEIGHT * 2U; row++) {
		for (column = 0U; column < TEST_WIDTH * 2U; column++) {
			memcpy(doubled + ((size_t)row * TEST_WIDTH * 2U + column) * 4U,
			    pattern + ((size_t)(row / 2U) * TEST_WIDTH + column / 2U) * 4U, 4U);
		}
	}
	test_area_case(device, &source, pictures, slots, wake, TEST_WIDTH * 2U, TEST_HEIGHT * 2U, doubled, pattern, "an area shrunk to half");

	/* Another shrinking, one colour inside. */
	for (index = 0U; index < 1000U * 564U; index++) {
		pixel = plain + (size_t)index * 4U;
		pixel[0] = 0U;
		pixel[1] = 180U;
		pixel[2] = 60U;
		pixel[3] = 255U;
	}
	for (index = 0U; index < TEST_WIDTH * TEST_HEIGHT; index++)
		memcpy(plain_expected + (size_t)index * 4U, plain, 4U);
	test_area_case(device, &source, pictures, slots, wake, 1000U, 564U, plain, plain_expected, "an area shrunk unevenly");

	vkDestroyImage(device->device, source.image, NULL);
	vkFreeMemory(device->device, source.memory, NULL);
	vkDestroyBuffer(device->device, source.upload, NULL);
	vkFreeMemory(device->device, source.upload_memory, NULL);
}

/* Records a rectangle holding inside, red around it, and compares what arrives with expected. */
static void
test_area_case(
	struct test_device *device,
	const struct test_source *source,
	struct kwl_record_pictures *pictures,
	struct test_slot *slots,
	int wake,
	uint32_t width,
	uint32_t height,
	const uint8_t *inside,
	const uint8_t *expected,
	const char *what)
{
	struct kwl_list list;
	VkRect2D area;
	uint32_t column;
	uint32_t row;
	uint8_t *pixel;
	unsigned grab;
	unsigned before;
	int came;

	/* Red everywhere, the rectangle's picture inside it. */
	for (row = 0U; row < TEST_AREA_SOURCE_HEIGHT; row++) {
		for (column = 0U; column < TEST_AREA_SOURCE_WIDTH; column++) {
			pixel = source->mapped + ((size_t)row * TEST_AREA_SOURCE_WIDTH + column) * 4U;
			pixel[0] = 255U;
			pixel[1] = 0U;
			pixel[2] = 0U;
			pixel[3] = 255U;
		}
	}
	for (row = 0U; row < height; row++)
		memcpy(source->mapped + ((size_t)(row + TEST_AREA_Y) * TEST_AREA_SOURCE_WIDTH + TEST_AREA_X) * 4U,
		    inside + (size_t)row * width * 4U, (size_t)width * 4U);

	memset(&area, 0, sizeof(area));
	area.offset.x = TEST_AREA_X;
	area.offset.y = TEST_AREA_Y;
	area.extent.width = width;
	area.extent.height = height;
	memset(&list, 0, sizeof(list));
	grab = test_draw(device, source, pictures, &list, &area, TEST_AREA_SOURCE_WIDTH, TEST_AREA_SOURCE_HEIGHT, VK_IMAGE_LAYOUT_GENERAL, 0);
	test_check(grab != 0U, "a grab for the area");
	before = test_sent_count;
	kwl_record_pictures_drawn(pictures, grab, 0, 500);
	came = test_pump(pictures, wake, before + 1U);
	test_check(came, "the area's picture arrives");
	if (came) {
		test_compare(&slots[test_sent[before].slot], expected, 500U, what);
		test_check(kwl_record_pictures_release(pictures, test_sent[before].slot) == 0, "release the area's");
	}
	kwl_list_free(&list);
}
