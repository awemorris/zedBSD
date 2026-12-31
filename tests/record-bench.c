/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Times the work of recording the screen: a picture made into NV12 by the
 * recording's GPU pass and encoded by libmedia, and libmedia's AAC encoder.
 *
 *   record-bench MODE WIDTH HEIGHT FRAMES FPS QP [KEEP]
 *   record-bench aac
 *
 * MODE hw writes into the hardware encoder's GPU images (slots), sw into host
 * memory that goes to the software encoder.  WIDTH and HEIGHT are the source
 * picture's size; the recorded size is its longest side brought to at most
 * 1920 (record-nv12.h).  FRAMES pictures of each of four kinds (a text page
 * with one line changing, the same page scrolling, a page that does not
 * change, a pattern moving everywhere) are run at once (FPS 0) or one every
 * 1/FPS second.  QP is the quantizer.  With KEEP each kind's stream is left
 * in KEEP-KIND.h264.
 *
 * Each line gives median/95th percentile/maximum milliseconds: blit (the
 * source copied into the picture read), convert (the NV12 pass), copy (the
 * software path's copy out of the GPU's buffer), encode (send to packet) and
 * their total; the key picture's bytes, the mean bytes of the other pictures,
 * the stream's rate at 30 pictures a second, and the pictures whose work did
 * not end by the next one's time.  Before the timed pictures the first picture
 * is converted once and every byte compared with the CPU's computation
 * (record-nv12-reference.c); check=ok says none differed by more than the
 * tolerance.
 *
 * Exit status: 0 done, 1 failed, 2 wrong arguments or no hardware encoder.
 */

#define _DEFAULT_SOURCE

#include "userland/desktop/libmedia/media-aac-encoder.h"
#include "userland/desktop/libmedia/media-encoder.h"
#include "userland/desktop/wayland/record-nv12.h"
#include "tests/record-nv12-reference.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The longest side recorded, the rate the stream is timed with, and the most encoder slots. */
#define BENCH_LONGEST		1920U
#define BENCH_STREAM_RATE	30U
#define BENCH_SLOTS		8U

/* The longest the device is waited for, in nanoseconds. */
#define BENCH_WAIT_NS		10000000000ULL

/* The AAC run: the stream's rate, channels, bit rate and length in seconds. */
#define BENCH_AAC_RATE		48000U
#define BENCH_AAC_CHANNELS	2U
#define BENCH_AAC_BITRATE	128000U
#define BENCH_AAC_SECONDS	60U

/* The exit status of wrong arguments or a machine without the asked encoder. */
#define BENCH_UNAVAILABLE	2

/* The kinds of picture. */
enum bench_kind {
	BENCH_LINE,
	BENCH_SCROLL,
	BENCH_STILL,
	BENCH_PATTERN,
	BENCH_KINDS
};

/* What the command line asks for. */
struct bench_options {
	int hardware;
	uint32_t width;
	uint32_t height;
	unsigned frames;
	unsigned fps;
	unsigned qp;
	const char *keep;
};

/* The program's own Vulkan device: one graphics queue and one command buffer with its fence. */
struct bench_gpu {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
};

/* An optimal image with its memory and view. */
struct bench_image {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
};

/* A buffer with its memory, mapped while it lives (mapped is NULL when it is not). */
struct bench_buffer {
	VkBuffer buffer;
	VkDeviceMemory memory;
	uint8_t *mapped;
};

/*
 * The pictures of one recorded size: the source as a display draws it (BGRA),
 * the grab the recording copies it into (RGBA), the host buffers that carry
 * them, the pass, and its descriptor of the grab.
 */
struct bench_pictures {
	struct bench_image source;
	struct bench_image grab;
	struct bench_buffer upload;
	struct bench_buffer readback;
	struct bench_buffer host;
	struct kwl_nv12 *nv12;
	VkDescriptorSet set;
};

/*
 * One encoder and where the pass writes for it: the slots' memory imported as
 * buffers (hardware), or one target in the host buffer (software).
 */
struct bench_encoder {
	struct media_encoder *encoder;
	unsigned slot_count;
	struct bench_buffer slot[BENCH_SLOTS];
	struct kwl_nv12_target target[BENCH_SLOTS];
};

/* The milliseconds of every picture of one kind, one array for each part of the work. */
struct bench_times {
	double *blit;
	double *convert;
	double *copy;
	double *encode;
	double *total;
};

/* The names of the kinds, in the order of enum bench_kind. */
static const char *const bench_kind_names[BENCH_KINDS] = { "line", "scroll", "still", "pattern" };

static int bench_parse(int argc, char **argv, struct bench_options *options);
static int bench_aac(void);
static double bench_now_ms(clockid_t clock);
static int bench_check_vk(VkResult result, const char *what);
static int bench_find_hardware(struct media_encoder_info *row);
static int bench_gpu_open(struct bench_gpu *gpu, const struct media_encoder_info *wanted);
static void bench_gpu_close(struct bench_gpu *gpu);
static int bench_memory_type(const struct bench_gpu *gpu, uint32_t bits, VkMemoryPropertyFlags wanted, uint32_t *type);
static int bench_image_create(const struct bench_gpu *gpu, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage, struct bench_image *image);
static void bench_image_destroy(const struct bench_gpu *gpu, struct bench_image *image);
static int bench_buffer_create(const struct bench_gpu *gpu, VkDeviceSize bytes, VkBufferUsageFlags usage, int cached, struct bench_buffer *buffer);
static void bench_buffer_destroy(const struct bench_gpu *gpu, struct bench_buffer *buffer);
static int bench_pictures_create(const struct bench_gpu *gpu, const struct bench_options *options, const struct kwl_nv12_size *size, struct bench_pictures *pictures);
static void bench_pictures_destroy(const struct bench_gpu *gpu, struct bench_pictures *pictures);
static int bench_encoder_create(const struct bench_gpu *gpu, const struct bench_options *options, const struct media_encoder_info *row, const struct kwl_nv12_size *size, const struct bench_pictures *pictures, struct bench_encoder *encoder);
static void bench_encoder_destroy(const struct bench_gpu *gpu, struct bench_encoder *encoder);
static int bench_begin(const struct bench_gpu *gpu);
static int bench_submit(const struct bench_gpu *gpu, double *elapsed);
static void bench_image_barrier(VkCommandBuffer command, VkImage image, VkImageLayout from, VkImageLayout to);
static void bench_record_blit(VkCommandBuffer command, const struct bench_options *options, const struct kwl_nv12_size *size, const struct bench_pictures *pictures);
static int bench_upload(const struct bench_gpu *gpu, const struct bench_options *options, const uint8_t *canvas, const struct bench_pictures *pictures);
static uint8_t bench_text_pixel(uint32_t column, uint32_t row, uint32_t seed);
static void bench_paint(uint8_t *canvas, uint32_t width, uint32_t height, enum bench_kind kind, unsigned number);
static void bench_paint_text(uint8_t *canvas, uint32_t width, uint32_t first, uint32_t rows, uint32_t shift, uint32_t changed);
static int bench_check(const struct bench_gpu *gpu, const struct bench_options *options, const struct kwl_nv12_size *size, const uint8_t *canvas, const struct bench_pictures *pictures, struct bench_encoder *encoder, struct record_nv12_difference *difference);
static int bench_picture(const struct bench_gpu *gpu, const struct bench_options *options, const struct kwl_nv12_size *size, const struct bench_pictures *pictures, struct bench_encoder *encoder, uint8_t *planes, unsigned number, struct bench_times *times, struct media_encoded *packet);
static int bench_kind(const struct bench_gpu *gpu, const struct bench_options *options, const struct media_encoder_info *row, const struct kwl_nv12_size *size, const struct bench_pictures *pictures, enum bench_kind kind, uint8_t *canvas, struct record_nv12_difference *difference);
static int bench_compare_ms(const void *left, const void *right);
static void bench_print_ms(const char *name, const double *values, unsigned count);

/*
 * Runs the asked measurement.
 */
int
main(
	int argc,
	char **argv)
{
	struct bench_options options;
	struct media_encoder_info row;
	struct record_nv12_difference difference;
	struct bench_gpu gpu;
	struct bench_pictures pictures;
	struct kwl_nv12_size size;
	uint8_t *canvas;
	enum bench_kind kind;
	int status;
	int parsed;
	int sound;

	/* The sound's run has no arguments of its own. */
	sound = 1;
	if (argc == 2)
		sound = strcmp(argv[1], "aac");
	if (sound == 0) {
		status = bench_aac();
		return status;
	}
	parsed = bench_parse(argc, argv, &options);
	if (!parsed) {
		fprintf(stderr, "usage: record-bench hw|sw WIDTH HEIGHT FRAMES FPS QP [KEEP]\n       record-bench aac\n");
		return BENCH_UNAVAILABLE;
	}

	/* A hardware run needs an encoder that takes GPU pictures. */
	memset(&row, 0, sizeof(row));
	if (options.hardware) {
		status = bench_find_hardware(&row);
		if (status != 0) {
			printf("RECBENCH no hardware encoder\n");
			return BENCH_UNAVAILABLE;
		}
	}

	/* The device the pictures are drawn and converted on. */
	status = bench_gpu_open(&gpu, options.hardware ? &row : NULL);
	if (status != 0)
		return 1;

	/* The recorded size and the pictures of it. */
	kwl_nv12_fit(options.width, options.height, BENCH_LONGEST, &size);
	status = bench_pictures_create(&gpu, &options, &size, &pictures);
	if (status != 0) {
		bench_gpu_close(&gpu);
		return 1;
	}
	canvas = malloc((size_t)options.width * options.height * 4U);
	if (canvas == NULL) {
		fprintf(stderr, "record-bench: no memory for the picture\n");
		bench_pictures_destroy(&gpu, &pictures);
		bench_gpu_close(&gpu);
		return 1;
	}

	/* Each kind of picture, with an encoder of its own. */
	memset(&difference, 0, sizeof(difference));
	status = 0;
	for (kind = BENCH_LINE; kind < BENCH_KINDS; kind++) {
		status = bench_kind(&gpu, &options, &row, &size, &pictures, kind, canvas, &difference);
		if (status != 0)
			break;
	}

	/* What the first picture's bytes said. */
	if (status == 0) {
		if (difference.over == 0U) {
			printf("RECBENCH check=ok\n");
		} else {
			printf("RECBENCH check=failed bytes=%llu worst=%u plane=%u column=%u row=%u\n",
			       (unsigned long long)difference.over, difference.worst, difference.plane,
			       difference.column, difference.row);
			status = 1;
		}
	}

	free(canvas);
	bench_pictures_destroy(&gpu, &pictures);
	bench_gpu_close(&gpu);

	/* A failed run or check is a failure. */
	if (status != 0)
		return 1;

	/* Succeeded: every kind was measured and the check passed. */
	return 0;
}

/* Reads the arguments, 1 when they are whole and in range. */
static int
bench_parse(
	int argc,
	char **argv,
	struct bench_options *options)
{
	int hardware;
	int software;

	memset(options, 0, sizeof(*options));
	if (argc != 7 && argc != 8)
		return 0;

	/* The mode. */
	hardware = strcmp(argv[1], "hw");
	software = strcmp(argv[1], "sw");
	if (hardware == 0)
		options->hardware = 1;
	else if (software != 0)
		return 0;

	/* The numbers. */
	options->width = (uint32_t)strtoul(argv[2], NULL, 10);
	options->height = (uint32_t)strtoul(argv[3], NULL, 10);
	options->frames = (unsigned)strtoul(argv[4], NULL, 10);
	options->fps = (unsigned)strtoul(argv[5], NULL, 10);
	options->qp = (unsigned)strtoul(argv[6], NULL, 10);
	if (argc == 8)
		options->keep = argv[7];

	/* The encoder takes sides of 16 or more, and a run needs a key picture and one more. */
	if (options->width < 16U || options->width > 16384U)
		return 0;
	if (options->height < 16U || options->height > 16384U)
		return 0;
	if (options->frames < 2U || options->qp > 51U)
		return 0;

	/* Whole arguments. */
	return 1;
}

/* Encodes a minute of generated sound and prints the processor time it took. */
static int
bench_aac(void)
{
	struct media_aac_encoder *encoder;
	int16_t pcm[MEDIA_AAC_FRAME_SAMPLES * BENCH_AAC_CHANNELS];
	uint8_t unit[MEDIA_AAC_UNIT_MAX];
	uint32_t state;
	uint64_t sample;
	uint64_t samples;
	size_t length;
	double spent;
	double start;
	unsigned index;
	int low;
	int high;
	int error;

	error = media_aac_encoder_create(BENCH_AAC_RATE, BENCH_AAC_CHANNELS, BENCH_AAC_BITRATE, &encoder);
	if (error != 0) {
		printf("RECBENCH aac no encoder error=%d\n", error);
		return 1;
	}

	/* Two tones and a little noise, the same on every run. */
	samples = (uint64_t)BENCH_AAC_RATE * BENCH_AAC_SECONDS;
	state = 12345U;
	spent = 0.0;
	for (sample = 0U; sample < samples; sample += MEDIA_AAC_FRAME_SAMPLES) {
		for (index = 0U; index < MEDIA_AAC_FRAME_SAMPLES; index++) {
			state = state * 1103515245U + 12345U;
			low = (int)((sample + index) % 109U) * 300 - 16000;
			high = (int)((sample + index) % 37U) * 500 - 9000;
			pcm[index * 2U] = (int16_t)(low / 2 + (int)((state >> 20) % 512U) - 256);
			pcm[index * 2U + 1U] = (int16_t)(high / 2 + (int)((state >> 8) % 512U) - 256);
		}
		start = bench_now_ms(CLOCK_PROCESS_CPUTIME_ID);
		error = media_aac_encode(encoder, pcm, unit, sizeof(unit), &length);
		spent += bench_now_ms(CLOCK_PROCESS_CPUTIME_ID) - start;
		if (error != 0) {
			printf("RECBENCH aac encode error=%d\n", error);
			media_aac_encoder_destroy(encoder);
			return 1;
		}
	}
	media_aac_encoder_destroy(encoder);

	printf("RECBENCH aac seconds=%u cpu_ms=%.0f per_second_ms=%.2f\n",
	       BENCH_AAC_SECONDS, spent, spent / BENCH_AAC_SECONDS);

	/* Succeeded: the sound was encoded. */
	return 0;
}

/* Reads a clock in milliseconds. */
static double
bench_now_ms(
	clockid_t clock)
{
	struct timespec now;

	clock_gettime(clock, &now);

	/* Milliseconds, with the fraction. */
	return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1000000.0;
}

/* Reports a failed Vulkan call, 1 when it failed. */
static int
bench_check_vk(
	VkResult result,
	const char *what)
{
	if (result == VK_SUCCESS)
		return 0;

	printf("RECBENCH %s failed VkResult=%d\n", what, (int)result);

	/* The call failed. */
	return 1;
}

/* Finds a hardware H.264 encoder that takes GPU pictures, 0 and *row when there is one. */
static int
bench_find_hardware(
	struct media_encoder_info *row)
{
	struct media_encoder_info rows[16];
	unsigned count;
	unsigned index;
	int error;

	/* Every back end on every device. */
	error = media_encoder_query(MEDIA_CODEC_H264, rows, 16U, &count);
	if (error != 0)
		return error;
	if (count > 16U)
		count = 16U;

	/* The first hardware one with GPU input. */
	for (index = 0U; index < count; index++) {
		if (rows[index].kind != MEDIA_ENCODER_HARDWARE)
			continue;
		if ((rows[index].inputs & MEDIA_ENCODER_INPUT_GPU_NV12) == 0U)
			continue;
		*row = rows[index];
		return 0;
	}

	/* No such encoder. */
	return ENODEV;
}

/*
 * Opens a graphics device; with `wanted`, the one of the encoder's UUIDs, with
 * the extensions that import its slots' memory.
 */
static int
bench_gpu_open(
	struct bench_gpu *gpu,
	const struct media_encoder_info *wanted)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkPhysicalDevice physicals[8];
	VkPhysicalDeviceIDProperties identity;
	VkPhysicalDeviceProperties2 properties;
	VkQueueFamilyProperties families[8];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	const char *extensions[2];
	float priority;
	uint32_t count;
	uint32_t family_count;
	uint32_t index;
	uint32_t family;
	VkResult result;
	int other_device;
	int other_driver;
	int failed;

	memset(gpu, 0, sizeof(*gpu));

	/* Vulkan 1.1 has the external queue family and the identity. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	result = vkCreateInstance(&instance, NULL, &gpu->instance);
	failed = bench_check_vk(result, "vkCreateInstance");
	if (failed)
		return 1;
	count = 8U;
	result = vkEnumeratePhysicalDevices(gpu->instance, &count, physicals);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		count = 0U;

	/* The device of the encoder, or the first that draws. */
	for (index = 0U; index < count; index++) {
		memset(&identity, 0, sizeof(identity));
		identity.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
		memset(&properties, 0, sizeof(properties));
		properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		properties.pNext = &identity;
		vkGetPhysicalDeviceProperties2(physicals[index], &properties);
		if (wanted != NULL) {
			other_device = memcmp(identity.deviceUUID, wanted->device_uuid, VK_UUID_SIZE);
			other_driver = memcmp(identity.driverUUID, wanted->driver_uuid, VK_UUID_SIZE);
			if (other_device != 0 || other_driver != 0)
				continue;
		}
		family_count = 8U;
		vkGetPhysicalDeviceQueueFamilyProperties(physicals[index], &family_count, families);
		for (family = 0U; family < family_count; family++) {
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
				break;
		}
		if (family == family_count)
			continue;
		gpu->physical = physicals[index];
		gpu->family = family;
		memcpy(gpu->name, properties.properties.deviceName, sizeof(gpu->name));
		break;
	}
	if (gpu->physical == VK_NULL_HANDLE) {
		printf("RECBENCH no Vulkan device for the encoder\n");
		bench_gpu_close(gpu);
		return 1;
	}

	/* The device and its queue. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = gpu->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	extensions[0] = VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME;
	extensions[1] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	if (wanted != NULL) {
		device.enabledExtensionCount = 2U;
		device.ppEnabledExtensionNames = extensions;
	}
	result = vkCreateDevice(gpu->physical, &device, NULL, &gpu->device);
	failed = bench_check_vk(result, "vkCreateDevice");
	if (failed) {
		bench_gpu_close(gpu);
		return 1;
	}
	vkGetDeviceQueue(gpu->device, gpu->family, 0U, &gpu->queue);

	/* One command buffer and its fence. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = gpu->family;
	result = vkCreateCommandPool(gpu->device, &pool, NULL, &gpu->pool);
	failed = bench_check_vk(result, "vkCreateCommandPool");
	if (!failed) {
		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = gpu->pool;
		allocate.commandBufferCount = 1U;
		result = vkAllocateCommandBuffers(gpu->device, &allocate, &gpu->command);
		failed = bench_check_vk(result, "vkAllocateCommandBuffers");
	}
	if (!failed) {
		memset(&fence, 0, sizeof(fence));
		fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		result = vkCreateFence(gpu->device, &fence, NULL, &gpu->fence);
		failed = bench_check_vk(result, "vkCreateFence");
	}
	if (failed) {
		bench_gpu_close(gpu);
		return 1;
	}

	/* Succeeded: the device is ready. */
	return 0;
}

/* Destroys what the device has. */
static void
bench_gpu_close(
	struct bench_gpu *gpu)
{
	if (gpu->device != VK_NULL_HANDLE) {
		if (gpu->fence != VK_NULL_HANDLE)
			vkDestroyFence(gpu->device, gpu->fence, NULL);
		if (gpu->pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(gpu->device, gpu->pool, NULL);
		vkDestroyDevice(gpu->device, NULL);
	}
	if (gpu->instance != VK_NULL_HANDLE)
		vkDestroyInstance(gpu->instance, NULL);
	memset(gpu, 0, sizeof(*gpu));
}

/* Finds a memory type the bits allow with the wanted properties, 1 when there is one. */
static int
bench_memory_type(
	const struct bench_gpu *gpu,
	uint32_t bits,
	VkMemoryPropertyFlags wanted,
	uint32_t *type)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	vkGetPhysicalDeviceMemoryProperties(gpu->physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;
		if ((properties.memoryTypes[index].propertyFlags & wanted) != wanted)
			continue;
		*type = index;
		return 1;
	}

	/* No type has them. */
	return 0;
}

/* Makes an optimal image on the device, with its view. */
static int
bench_image_create(
	const struct bench_gpu *gpu,
	VkFormat format,
	uint32_t width,
	uint32_t height,
	VkImageUsageFlags usage,
	struct bench_image *image)
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	uint32_t type;
	VkResult result;
	int found;
	int failed;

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
	result = vkCreateImage(gpu->device, &info, NULL, &image->image);
	failed = bench_check_vk(result, "vkCreateImage");
	if (failed)
		return 1;

	/* Its memory, on the device when there is such a type. */
	vkGetImageMemoryRequirements(gpu->device, image->image, &requirements);
	found = bench_memory_type(gpu, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type);
	if (!found)
		found = bench_memory_type(gpu, requirements.memoryTypeBits, 0U, &type);
	if (!found)
		return 1;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(gpu->device, &allocate, NULL, &image->memory);
	failed = bench_check_vk(result, "vkAllocateMemory image");
	if (failed)
		return 1;
	result = vkBindImageMemory(gpu->device, image->image, image->memory, 0);
	failed = bench_check_vk(result, "vkBindImageMemory");
	if (failed)
		return 1;

	/* Its view. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(gpu->device, &view, NULL, &image->view);
	failed = bench_check_vk(result, "vkCreateImageView");
	if (failed)
		return 1;

	/* Succeeded: the image is ready. */
	return 0;
}

/* Destroys an image; unset members are null and ignored by Vulkan. */
static void
bench_image_destroy(
	const struct bench_gpu *gpu,
	struct bench_image *image)
{
	vkDestroyImageView(gpu->device, image->view, NULL);
	vkDestroyImage(gpu->device, image->image, NULL);
	vkFreeMemory(gpu->device, image->memory, NULL);
	memset(image, 0, sizeof(*image));
}

/*
 * Makes a mapped, coherent host buffer; with `cached`, in cached memory when
 * there is such a type (the processor reads it).
 */
static int
bench_buffer_create(
	const struct bench_gpu *gpu,
	VkDeviceSize bytes,
	VkBufferUsageFlags usage,
	int cached,
	struct bench_buffer *buffer)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkMemoryPropertyFlags wanted;
	void *mapped;
	uint32_t type;
	VkResult result;
	int found;
	int failed;

	/* The buffer. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = bytes;
	info.usage = usage;
	result = vkCreateBuffer(gpu->device, &info, NULL, &buffer->buffer);
	failed = bench_check_vk(result, "vkCreateBuffer");
	if (failed)
		return 1;

	/* Its memory. */
	vkGetBufferMemoryRequirements(gpu->device, buffer->buffer, &requirements);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	found = 0;
	if (cached)
		found = bench_memory_type(gpu, requirements.memoryTypeBits, wanted | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &type);
	if (!found)
		found = bench_memory_type(gpu, requirements.memoryTypeBits, wanted, &type);
	if (!found) {
		printf("RECBENCH no host memory type\n");
		return 1;
	}
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(gpu->device, &allocate, NULL, &buffer->memory);
	failed = bench_check_vk(result, "vkAllocateMemory buffer");
	if (failed)
		return 1;
	result = vkBindBufferMemory(gpu->device, buffer->buffer, buffer->memory, 0);
	failed = bench_check_vk(result, "vkBindBufferMemory");
	if (failed)
		return 1;
	result = vkMapMemory(gpu->device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &mapped);
	failed = bench_check_vk(result, "vkMapMemory");
	if (failed)
		return 1;
	buffer->mapped = mapped;

	/* Succeeded: the buffer is mapped. */
	return 0;
}

/* Destroys a buffer; unset members are null and ignored by Vulkan. */
static void
bench_buffer_destroy(
	const struct bench_gpu *gpu,
	struct bench_buffer *buffer)
{
	if (buffer->mapped != NULL)
		vkUnmapMemory(gpu->device, buffer->memory);
	vkDestroyBuffer(gpu->device, buffer->buffer, NULL);
	vkFreeMemory(gpu->device, buffer->memory, NULL);
	memset(buffer, 0, sizeof(*buffer));
}

/* Makes the source, the grab, their host buffers and the pass of the recorded size. */
static int
bench_pictures_create(
	const struct bench_gpu *gpu,
	const struct bench_options *options,
	const struct kwl_nv12_size *size,
	struct bench_pictures *pictures)
{
	VkDeviceSize source_bytes;
	VkDeviceSize grab_bytes;
	VkDeviceSize nv12_bytes;
	VkResult result;
	int failed;

	memset(pictures, 0, sizeof(*pictures));
	source_bytes = (VkDeviceSize)options->width * options->height * 4U;
	grab_bytes = (VkDeviceSize)size->width * size->height * 4U;
	nv12_bytes = (VkDeviceSize)size->coded_width * size->coded_height * 3U / 2U;

	/* The source as a display draws it, and the grab it is copied into. */
	failed = bench_image_create(gpu, VK_FORMAT_B8G8R8A8_UNORM, options->width, options->height,
				    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &pictures->source);
	if (!failed)
		failed = bench_image_create(gpu, VK_FORMAT_R8G8B8A8_UNORM, size->width, size->height,
					    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
					    &pictures->grab);

	/* The buffers: the source's pixels, the grab read back, the software's NV12. */
	if (!failed)
		failed = bench_buffer_create(gpu, source_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, &pictures->upload);
	if (!failed)
		failed = bench_buffer_create(gpu, grab_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1, &pictures->readback);
	if (!failed)
		failed = bench_buffer_create(gpu, nv12_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1, &pictures->host);

	/* The pass. */
	if (!failed) {
		result = kwl_nv12_open(gpu->physical, gpu->device, gpu->family, size, &pictures->nv12);
		failed = bench_check_vk(result, "kwl_nv12_open");
	}
	if (!failed) {
		result = kwl_nv12_source(pictures->nv12, pictures->grab.view, &pictures->set);
		failed = bench_check_vk(result, "kwl_nv12_source");
	}
	if (failed) {
		bench_pictures_destroy(gpu, pictures);
		return 1;
	}

	/* Succeeded: the pictures are ready. */
	return 0;
}

/* Destroys the pictures and the pass. */
static void
bench_pictures_destroy(
	const struct bench_gpu *gpu,
	struct bench_pictures *pictures)
{
	kwl_nv12_close(pictures->nv12);
	bench_buffer_destroy(gpu, &pictures->upload);
	bench_buffer_destroy(gpu, &pictures->readback);
	bench_buffer_destroy(gpu, &pictures->host);
	bench_image_destroy(gpu, &pictures->source);
	bench_image_destroy(gpu, &pictures->grab);
	memset(pictures, 0, sizeof(*pictures));
}

/*
 * Opens the encoder of one run, and names where the pass writes: each slot's
 * memory imported (hardware), or the host buffer (software).
 */
static int
bench_encoder_create(
	const struct bench_gpu *gpu,
	const struct bench_options *options,
	const struct media_encoder_info *row,
	const struct kwl_nv12_size *size,
	const struct bench_pictures *pictures,
	struct bench_encoder *encoder)
{
	struct media_encoder_config config;
	struct media_encoder_slot slots[BENCH_SLOTS];
	void *mapped;
	unsigned count;
	unsigned index;
	unsigned plane;
	VkResult result;
	int error;
	int failed;

	memset(encoder, 0, sizeof(*encoder));

	/* A recording: constant quantizer, one key picture at the start, BT.709 limited range. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = size->width;
	config.height = size->height;
	config.rate_num = BENCH_STREAM_RATE;
	config.rate_den = 1U;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = options->qp;
	config.key_interval = UINT32_MAX;
	config.purpose = MEDIA_ENCODER_RECORDING;
	config.output = MEDIA_ENCODER_ANNEX_B;
	config.colour_description = 1;
	config.primaries = 1U;
	config.transfer = 1U;
	config.matrix = 1U;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.allow = MEDIA_ENCODER_SOFTWARE;
	if (options->hardware) {
		config.input = MEDIA_ENCODER_INPUT_GPU_NV12;
		config.allow = MEDIA_ENCODER_HARDWARE;
		memcpy(config.device_uuid, row->device_uuid, sizeof(config.device_uuid));
		memcpy(config.driver_uuid, row->driver_uuid, sizeof(config.driver_uuid));
	}
	error = media_encoder_create(&config, &encoder->encoder);
	if (error != 0) {
		printf("RECBENCH media_encoder_create failed error=%d size=%ux%u\n", error, size->width, size->height);
		return 1;
	}

	/* The software path converts into the host buffer, rows without padding. */
	if (!options->hardware) {
		encoder->target[0].buffer = pictures->host.buffer;
		encoder->target[0].offset[0] = 0U;
		encoder->target[0].offset[1] = (uint64_t)size->coded_width * size->coded_height;
		encoder->target[0].pitch[0] = size->coded_width;
		encoder->target[0].pitch[1] = size->coded_width;
		return 0;
	}

	/* The hardware path writes each slot's memory, imported and mapped for the check. */
	error = media_encoder_slots(encoder->encoder, slots, BENCH_SLOTS, &count);
	if (error != 0 || count > BENCH_SLOTS) {
		printf("RECBENCH media_encoder_slots failed error=%d count=%u\n", error, count);
		return 1;
	}
	for (index = 0U; index < count; index++) {
		for (plane = 0U; plane < 2U; plane++) {
			if ((slots[index].plane_offset[plane] % 4U) != 0U || (slots[index].plane_pitch[plane] % 4U) != 0U) {
				printf("RECBENCH slot plane not on 4 bytes\n");
				return 1;
			}
			encoder->target[index].offset[plane] = slots[index].plane_offset[plane];
			encoder->target[index].pitch[plane] = slots[index].plane_pitch[plane];
		}
		result = kwl_nv12_import(gpu->physical, gpu->device, slots[index].fd, slots[index].memory_bytes,
					 slots[index].memory_type, &encoder->slot[index].buffer, &encoder->slot[index].memory);
		failed = bench_check_vk(result, "kwl_nv12_import");
		if (failed)
			return 1;
		result = vkMapMemory(gpu->device, encoder->slot[index].memory, 0, VK_WHOLE_SIZE, 0, &mapped);
		failed = bench_check_vk(result, "vkMapMemory slot");
		if (failed)
			return 1;
		encoder->slot[index].mapped = mapped;
		encoder->target[index].buffer = encoder->slot[index].buffer;
		encoder->target[index].external = 1;
		encoder->slot_count++;
	}

	/* Succeeded: the encoder and its slots are ready. */
	return 0;
}

/* Releases the imported slots before the encoder closes, as the encoder asks. */
static void
bench_encoder_destroy(
	const struct bench_gpu *gpu,
	struct bench_encoder *encoder)
{
	unsigned index;

	for (index = 0U; index < BENCH_SLOTS; index++)
		bench_buffer_destroy(gpu, &encoder->slot[index]);
	media_encoder_close(encoder->encoder);
	memset(encoder, 0, sizeof(*encoder));
}

/* Begins the command buffer. */
static int
bench_begin(
	const struct bench_gpu *gpu)
{
	VkCommandBufferBeginInfo begin;
	VkResult result;
	int failed;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(gpu->command, &begin);
	failed = bench_check_vk(result, "vkBeginCommandBuffer");
	if (failed)
		return 1;

	/* Succeeded: commands may be recorded. */
	return 0;
}

/* Ends and submits the command buffer, waits for it, and gives the milliseconds from submit to fence. */
static int
bench_submit(
	const struct bench_gpu *gpu,
	double *elapsed)
{
	VkSubmitInfo submit;
	VkResult result;
	double start;
	int failed;

	result = vkEndCommandBuffer(gpu->command);
	failed = bench_check_vk(result, "vkEndCommandBuffer");
	if (failed)
		return 1;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &gpu->command;

	/* The time from the submission to the fence. */
	start = bench_now_ms(CLOCK_MONOTONIC);
	result = vkQueueSubmit(gpu->queue, 1U, &submit, gpu->fence);
	failed = bench_check_vk(result, "vkQueueSubmit");
	if (failed)
		return 1;
	result = vkWaitForFences(gpu->device, 1U, &gpu->fence, VK_TRUE, BENCH_WAIT_NS);
	failed = bench_check_vk(result, "vkWaitForFences");
	if (failed)
		return 1;
	if (elapsed != NULL)
		*elapsed = bench_now_ms(CLOCK_MONOTONIC) - start;
	result = vkResetFences(gpu->device, 1U, &gpu->fence);
	failed = bench_check_vk(result, "vkResetFences");
	if (failed)
		return 1;

	/* Succeeded: the work is done. */
	return 0;
}

/* Moves a whole image to a layout, after all earlier work and before all later work. */
static void
bench_image_barrier(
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

/* Records the copy of the drawn source into the grab, scaled to the recorded size, leaving the grab read by the pass. */
static void
bench_record_blit(
	VkCommandBuffer command,
	const struct bench_options *options,
	const struct kwl_nv12_size *size,
	const struct bench_pictures *pictures)
{
	VkImageBlit blit;

	bench_image_barrier(command, pictures->grab.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = 1U;
	blit.dstSubresource = blit.srcSubresource;
	blit.srcOffsets[1].x = (int32_t)options->width;
	blit.srcOffsets[1].y = (int32_t)options->height;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[1].x = (int32_t)size->width;
	blit.dstOffsets[1].y = (int32_t)size->height;
	blit.dstOffsets[1].z = 1;
	vkCmdBlitImage(command,
		       pictures->source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		       pictures->grab.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		       1U, &blit, VK_FILTER_LINEAR);
	bench_image_barrier(command, pictures->grab.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* Puts the painted picture into the source image (not timed: the display would have drawn it). */
static int
bench_upload(
	const struct bench_gpu *gpu,
	const struct bench_options *options,
	const uint8_t *canvas,
	const struct bench_pictures *pictures)
{
	VkBufferImageCopy copy;
	int failed;

	memcpy(pictures->upload.mapped, canvas, (size_t)options->width * options->height * 4U);
	failed = bench_begin(gpu);
	if (failed)
		return 1;
	bench_image_barrier(gpu->command, pictures->source.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = options->width;
	copy.imageExtent.height = options->height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(gpu->command, pictures->upload.buffer, pictures->source.image,
			       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	bench_image_barrier(gpu->command, pictures->source.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	failed = bench_submit(gpu, NULL);
	if (failed)
		return 1;

	/* Succeeded: the source holds the picture. */
	return 0;
}

/* A pseudo glyph's gray: 8 by 16 cells, about a third dark, antialiased edges. */
static uint8_t
bench_text_pixel(
	uint32_t column,
	uint32_t row,
	uint32_t seed)
{
	uint32_t cell;
	uint32_t bit;

	/* The space between the lines of text. */
	if (row % 20U >= 14U)
		return 235U;

	/* A cell is blank one time in six. */
	cell = (column / 9U) * 7919U + (row / 20U) * 104729U + seed;
	cell = cell * 1103515245U + 12345U;
	if ((cell >> 16) % 6U == 0U)
		return 235U;

	/* The strokes of the glyph. */
	bit = (cell >> 8) ^ ((row % 20U) / 2U * 37U) ^ ((column % 9U) / 2U * 101U);
	bit = bit * 2654435761U;
	if ((bit >> 28) < 5U)
		return 30U;
	if ((bit >> 28) < 7U)
		return 130U;

	/* The paper. */
	return 235U;
}

/*
 * Paints the text of rows [first, first + rows) into a BGRA canvas, the text
 * scrolled by shift rows; changed gives the line of text number 10 a new
 * content.
 */
static void
bench_paint_text(
	uint8_t *canvas,
	uint32_t width,
	uint32_t first,
	uint32_t rows,
	uint32_t shift,
	uint32_t changed)
{
	uint8_t *pixel;
	uint32_t column;
	uint32_t row;
	uint32_t seed;
	uint8_t gray;

	for (row = first; row < first + rows; row++) {
		seed = 0U;
		if (row / 20U == 10U)
			seed = changed;
		for (column = 0U; column < width; column++) {
			gray = bench_text_pixel(column, row + shift, seed);
			pixel = canvas + ((size_t)row * width + column) * 4U;
			pixel[0] = gray;
			pixel[1] = gray;
			pixel[2] = gray;
			pixel[3] = 255U;
		}
	}
}

/*
 * Paints picture number `number` of a kind into the canvas, which holds
 * picture number - 1 of the same kind when number is above 0: only what
 * changes is painted, so painting does not take the recording's time.
 */
static void
bench_paint(
	uint8_t *canvas,
	uint32_t width,
	uint32_t height,
	enum bench_kind kind,
	unsigned number)
{
	uint8_t *pixel;
	uint32_t column;
	uint32_t row;
	uint32_t band;
	uint32_t value;
	uint32_t tint;

	/* A still page is painted once; a line page changes one line. */
	if (kind == BENCH_LINE || kind == BENCH_STILL) {
		if (number == 0U) {
			bench_paint_text(canvas, width, 0U, height, 0U, 0U);
			return;
		}
		if (kind == BENCH_STILL)
			return;
		band = 20U;
		if (height > 200U) {
			if (height - 200U < band)
				band = height - 200U;
			bench_paint_text(canvas, width, 200U, band, 0U, number);
		}
		return;
	}

	/* A scrolling page moves up eight rows and paints the new bottom. */
	if (kind == BENCH_SCROLL) {
		if (number == 0U || height <= 8U) {
			bench_paint_text(canvas, width, 0U, height, number * 8U, 0U);
			return;
		}
		memmove(canvas, canvas + (size_t)width * 8U * 4U, (size_t)width * (height - 8U) * 4U);
		bench_paint_text(canvas, width, height - 8U, 8U, number * 8U, 0U);
		return;
	}

	/* A pattern that moves everywhere, with a tint in red and blue. */
	for (row = 0U; row < height; row++) {
		for (column = 0U; column < width; column++) {
			value = 16U + ((column * 3U + number * 5U) ^ (row * 2U + number * 3U)) % 200U;
			tint = (column / 2U + row / 2U + number * 2U) % 56U;
			pixel = canvas + ((size_t)row * width + column) * 4U;
			pixel[0] = (uint8_t)(value + tint);
			pixel[1] = (uint8_t)value;
			pixel[2] = (uint8_t)(value + 55U - tint);
			pixel[3] = 255U;
		}
	}
}

/*
 * Converts the canvas's picture once, outside the timed pictures, and compares
 * every byte the pass wrote with the CPU's computation from the grab read
 * back.
 */
static int
bench_check(
	const struct bench_gpu *gpu,
	const struct bench_options *options,
	const struct kwl_nv12_size *size,
	const uint8_t *canvas,
	const struct bench_pictures *pictures,
	struct bench_encoder *encoder,
	struct record_nv12_difference *difference)
{
	struct record_nv12_picture picture;
	VkBufferImageCopy copy;
	VkMemoryBarrier host;
	VkMappedMemoryRange range;
	const struct kwl_nv12_target *target;
	const uint8_t *written;
	uint8_t *luma;
	uint8_t *chroma;
	unsigned slot;
	VkResult result;
	int failed;
	int error;

	/* The picture in the source, and a slot for it. */
	failed = bench_upload(gpu, options, canvas, pictures);
	if (failed)
		return 1;
	slot = 0U;
	if (options->hardware) {
		error = media_encoder_acquire(encoder->encoder, &slot);
		if (error != 0) {
			printf("RECBENCH media_encoder_acquire failed error=%d\n", error);
			return 1;
		}
	}
	target = &encoder->target[slot];

	/* Blit, convert, read the grab back, and let the host read the written bytes. */
	failed = bench_begin(gpu);
	if (failed)
		return 1;
	bench_record_blit(gpu->command, options, size, pictures);
	kwl_nv12_record(pictures->nv12, gpu->command, pictures->set, target);
	bench_image_barrier(gpu->command, pictures->grab.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = size->width;
	copy.imageExtent.height = size->height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(gpu->command, pictures->grab.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			       pictures->readback.buffer, 1U, &copy);
	memset(&host, 0, sizeof(host));
	host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	vkCmdPipelineBarrier(gpu->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
			     0, 1U, &host, 0, NULL, 0, NULL);
	failed = bench_submit(gpu, NULL);
	if (failed)
		return 1;

	/* The written bytes, from the slot or the host buffer. */
	written = pictures->host.mapped;
	if (options->hardware) {
		memset(&range, 0, sizeof(range));
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = encoder->slot[slot].memory;
		range.size = VK_WHOLE_SIZE;
		result = vkInvalidateMappedMemoryRanges(gpu->device, 1U, &range);
		failed = bench_check_vk(result, "vkInvalidateMappedMemoryRanges");
		if (failed)
			return 1;
		written = encoder->slot[slot].mapped;
	}

	/* The CPU's computation of the picture the pass read, compared byte by byte. */
	luma = malloc((size_t)size->coded_width * size->coded_height);
	chroma = malloc((size_t)size->coded_width * size->coded_height / 2U);
	if (luma == NULL || chroma == NULL) {
		free(luma);
		free(chroma);
		printf("RECBENCH no memory for the check\n");
		return 1;
	}
	picture.pixels = pictures->readback.mapped;
	picture.stride = (size_t)size->width * 4U;
	picture.width = size->width;
	picture.height = size->height;
	picture.bgra = 0;
	record_nv12_expected(&picture, size->coded_width, size->coded_height, luma, chroma);
	record_nv12_compare(written + target->offset[0], (size_t)target->pitch[0], luma,
			    size->coded_width, size->coded_height, 0U, difference);
	record_nv12_compare(written + target->offset[1], (size_t)target->pitch[1], chroma,
			    size->coded_width, size->coded_height / 2U, 1U, difference);
	free(luma);
	free(chroma);

	/* The slot goes back unencoded. */
	if (options->hardware) {
		error = media_encoder_send_slot(encoder->encoder, slot, 0, MEDIA_ENCODE_DISCARD);
		if (error != 0) {
			printf("RECBENCH discard failed error=%d\n", error);
			return 1;
		}
	}

	/* Succeeded: the difference is recorded. */
	return 0;
}

/*
 * Times one picture, already in the source: blit, convert, copy (software) and
 * encode, into times at number.
 */
static int
bench_picture(
	const struct bench_gpu *gpu,
	const struct bench_options *options,
	const struct kwl_nv12_size *size,
	const struct bench_pictures *pictures,
	struct bench_encoder *encoder,
	uint8_t *planes,
	unsigned number,
	struct bench_times *times,
	struct media_encoded *packet)
{
	struct media_encoder_picture picture;
	size_t luma_bytes;
	unsigned slot;
	double start;
	int64_t time_us;
	int failed;
	int error;

	/* Where the pass writes: a free slot of the encoder, or the host buffer. */
	slot = 0U;
	if (options->hardware) {
		error = media_encoder_acquire(encoder->encoder, &slot);
		if (error != 0) {
			printf("RECBENCH media_encoder_acquire failed error=%d\n", error);
			return 1;
		}
	}

	/* The blit, submitted alone. */
	failed = bench_begin(gpu);
	if (failed)
		return 1;
	bench_record_blit(gpu->command, options, size, pictures);
	failed = bench_submit(gpu, &times->blit[number]);
	if (failed)
		return 1;

	/* The NV12 pass, submitted alone. */
	failed = bench_begin(gpu);
	if (failed)
		return 1;
	kwl_nv12_record(pictures->nv12, gpu->command, pictures->set, &encoder->target[slot]);
	failed = bench_submit(gpu, &times->convert[number]);
	if (failed)
		return 1;

	/* The software path copies the bytes out before it encodes them. */
	luma_bytes = (size_t)size->coded_width * size->coded_height;
	times->copy[number] = 0.0;
	if (!options->hardware) {
		start = bench_now_ms(CLOCK_MONOTONIC);
		memcpy(planes, pictures->host.mapped, luma_bytes + luma_bytes / 2U);
		times->copy[number] = bench_now_ms(CLOCK_MONOTONIC) - start;
	}

	/* The encode, from the send to the packet. */
	time_us = (int64_t)number * 1000000 / BENCH_STREAM_RATE;
	start = bench_now_ms(CLOCK_MONOTONIC);
	if (options->hardware) {
		error = media_encoder_send_slot(encoder->encoder, slot, time_us, 0U);
	} else {
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = planes;
		picture.plane[1] = planes + luma_bytes;
		picture.stride[0] = size->coded_width;
		picture.stride[1] = size->coded_width;
		error = media_encoder_send(encoder->encoder, &picture, time_us, 0U);
	}
	if (error == 0)
		error = media_encoder_receive(encoder->encoder, 0U, packet);
	times->encode[number] = bench_now_ms(CLOCK_MONOTONIC) - start;
	if (error != 0) {
		printf("RECBENCH encode failed picture=%u error=%d\n", number, error);
		return 1;
	}
	times->total[number] = times->blit[number] + times->convert[number] + times->copy[number] + times->encode[number];

	/* Succeeded: the packet is the picture's. */
	return 0;
}

/* Runs all pictures of one kind through a fresh encoder and prints its line. */
static int
bench_kind(
	const struct bench_gpu *gpu,
	const struct bench_options *options,
	const struct media_encoder_info *row,
	const struct kwl_nv12_size *size,
	const struct bench_pictures *pictures,
	enum bench_kind kind,
	uint8_t *canvas,
	struct record_nv12_difference *difference)
{
	struct bench_encoder encoder;
	struct bench_times times;
	struct media_encoded packet;
	struct timespec wake;
	FILE *stream;
	char path[512];
	uint8_t *planes;
	double *values;
	double period_ms;
	double next_ms;
	double now_ms;
	uint64_t key_bytes;
	uint64_t p_bytes;
	uint64_t all_bytes;
	unsigned p_count;
	unsigned late;
	unsigned number;
	int failed;

	/* The encoder, and on the first kind the header line and the byte check. */
	failed = bench_encoder_create(gpu, options, row, size, pictures, &encoder);
	if (failed) {
		bench_encoder_destroy(gpu, &encoder);
		return 1;
	}
	if (kind == BENCH_LINE) {
		printf("RECBENCH device=\"%s\" backend=%s source=%ux%u coded=%ux%u slots=%u\n",
		       gpu->name, media_encoder_backend(encoder.encoder), options->width, options->height,
		       size->coded_width, size->coded_height, encoder.slot_count);
		bench_paint(canvas, options->width, options->height, kind, 0U);
		failed = bench_check(gpu, options, size, canvas, pictures, &encoder, difference);
		if (failed) {
			bench_encoder_destroy(gpu, &encoder);
			return 1;
		}
	}

	/* The room for every picture's times, and the software path's planes. */
	values = malloc((size_t)options->frames * 5U * sizeof(*values));
	planes = malloc((size_t)size->coded_width * size->coded_height * 3U / 2U);
	if (values == NULL || planes == NULL) {
		printf("RECBENCH no memory for the run\n");
		free(values);
		free(planes);
		bench_encoder_destroy(gpu, &encoder);
		return 1;
	}
	times.blit = values;
	times.convert = values + options->frames;
	times.copy = values + (size_t)options->frames * 2U;
	times.encode = values + (size_t)options->frames * 3U;
	times.total = values + (size_t)options->frames * 4U;

	/* The stream kept for decoding. */
	stream = NULL;
	if (options->keep != NULL) {
		snprintf(path, sizeof(path), "%s-%s.h264", options->keep, bench_kind_names[kind]);
		stream = fopen(path, "wb");
		if (stream == NULL)
			printf("RECBENCH cannot write %s\n", path);
	}

	/* Every picture, at once or one each period. */
	key_bytes = 0U;
	p_bytes = 0U;
	all_bytes = 0U;
	p_count = 0U;
	late = 0U;
	period_ms = 0.0;
	if (options->fps != 0U)
		period_ms = 1000.0 / options->fps;
	next_ms = bench_now_ms(CLOCK_MONOTONIC);
	for (number = 0U; number < options->frames; number++) {
		/* The picture the display would have drawn, painted before its time. */
		bench_paint(canvas, options->width, options->height, kind, number);
		failed = bench_upload(gpu, options, canvas, pictures);
		if (failed)
			break;
		if (options->fps != 0U) {
			now_ms = bench_now_ms(CLOCK_MONOTONIC);
			if (now_ms < next_ms) {
				wake.tv_sec = (time_t)(next_ms / 1000.0);
				wake.tv_nsec = (long)((next_ms - (double)wake.tv_sec * 1000.0) * 1000000.0);
				(void)clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, NULL);
			} else {
				next_ms = now_ms;
			}
		}
		failed = bench_picture(gpu, options, size, pictures, &encoder, planes, number, &times, &packet);
		if (failed)
			break;

		/* A picture whose work passed the next one's time is late. */
		if (options->fps != 0U) {
			next_ms += period_ms;
			if (bench_now_ms(CLOCK_MONOTONIC) > next_ms)
				late++;
		}
		all_bytes += packet.size;
		if ((packet.flags & MEDIA_ENCODED_KEY) != 0U) {
			key_bytes = packet.size;
		} else {
			p_bytes += packet.size;
			p_count++;
		}
		if (stream != NULL)
			(void)fwrite(packet.data, 1U, packet.size, stream);
	}

	/* The kind's line: the median, 95th percentile and largest of each part. */
	if (!failed) {
		if (p_count != 0U)
			p_bytes /= p_count;
		printf("RECBENCH kind=%s frames=%u", bench_kind_names[kind], options->frames);
		bench_print_ms("blit_ms", times.blit, options->frames);
		bench_print_ms("convert_ms", times.convert, options->frames);
		bench_print_ms("copy_ms", times.copy, options->frames);
		bench_print_ms("encode_ms", times.encode, options->frames);
		bench_print_ms("total_ms", times.total, options->frames);
		printf(" key_bytes=%llu p_bytes=%llu kbps30=%llu late=%u\n",
		       (unsigned long long)key_bytes, (unsigned long long)p_bytes,
		       (unsigned long long)(all_bytes * 8U * BENCH_STREAM_RATE / options->frames / 1000U), late);
		fflush(stdout);
	}
	if (stream != NULL)
		fclose(stream);
	free(values);
	free(planes);
	bench_encoder_destroy(gpu, &encoder);
	if (failed)
		return 1;

	/* Succeeded: the kind was measured. */
	return 0;
}

/* Orders two times for qsort. */
static int
bench_compare_ms(
	const void *left,
	const void *right)
{
	double first;
	double second;

	first = *(const double *)left;
	second = *(const double *)right;
	if (first < second)
		return -1;
	if (first > second)
		return 1;

	/* The same time. */
	return 0;
}

/* Prints " name=median/95th/max" of the times, sorting a copy. */
static void
bench_print_ms(
	const char *name,
	const double *values,
	unsigned count)
{
	double *sorted;
	unsigned percentile;

	sorted = malloc((size_t)count * sizeof(*sorted));
	if (sorted == NULL) {
		printf(" %s=?/?/?", name);
		return;
	}
	memcpy(sorted, values, (size_t)count * sizeof(*sorted));
	qsort(sorted, count, sizeof(*sorted), bench_compare_ms);

	/* The 95th percentile is the smallest time that 95 in a hundred do not pass. */
	percentile = (count * 95U + 99U) / 100U;
	printf(" %s=%.2f/%.2f/%.2f", name, sorted[count / 2U], sorted[percentile - 1U], sorted[count - 1U]);
	free(sorted);
}
