/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * nv12-cached-probe: checks that the GPU samples what the CPU wrote into a
 * cached NV12 picture, on the Raspberry Pi 5's cached memory type (test
 * images only).
 *
 * One device makes an NV12 picture as a program that hands pictures to the
 * compositor does, in the cached (not coherent) memory type, maps it, and
 * exports it.  A second device imports it as the compositor does and samples
 * its two planes into an RGBA8 target whose red is Y, green Cb and blue Cr,
 * which is copied into a coherent buffer.  Each round writes a picture whose
 * every byte differs from the round before, flushes the mapping
 * (vkFlushMappedMemoryRanges), draws, and compares every byte.
 *
 * With --no-flush the flush is left out: rounds that then differ show that the
 * check sees what reaches RAM.  With --coherent the picture is in the
 * coherent type, to check the sampling path apart from the cached type.
 *
 * Two modes check what a freed picture leaves behind.  With --reuse-read each
 * round writes the picture without flushing it, frees it, makes a new one and
 * samples it without writing: every byte must read as zero.  With
 * --reuse-write each round writes a picture without flushing it, frees it,
 * allocates the coherent type at the same size, writes that and reads it back
 * after pushing the CPU's caches with other data: it must not change.  Whether
 * the freed pages were handed out again cannot be seen from here, so their
 * line ends with reused_pages=unknown: a PASS says only that no stale byte
 * showed.
 *
 *   nv12-cached-probe [--size=WxH] [--rounds=N] [--no-flush] [--coherent]
 *                     [--reuse-read | --reuse-write]
 *
 * One line "NV12CACHED round=N bytes=N first=(x,y,channel) wrote=N read=N"
 * for each of the first rounds that differ, then
 * "NV12CACHED PASS|FAIL size=WxH type=N flush=N rounds=N bad_rounds=N
 * bad_bytes=N".  The exit status is 0 only on PASS.  A device without a
 * cached type prints "NV12CACHED SKIP no cached memory type".
 */

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_zedbsd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "shader.h"

/* The picture's default size and rounds, the fence's wait, and the rounds whose differences are printed. */
#define PROBE_WIDTH		1280U
#define PROBE_HEIGHT		720U
#define PROBE_ROUNDS		100U
#define PROBE_WAIT_NS		UINT64_C(10000000000)
#define PROBE_REPORTS		3U

/* The bytes written to push other lines out of the CPU's caches, and the wait after it. */
#define PROBE_EVICT_BYTES	(16U * 1024U * 1024U)
#define PROBE_SETTLE_US		20000U

/* The modes. */
#define PROBE_SAMPLE		0
#define PROBE_REUSE_READ	1
#define PROBE_REUSE_WRITE	2

/* The quad's two triangles in the target's unit square. */
static const float probe_corners[12] = {
	0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f,
	0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f
};

/*
 * The run: its options, its two devices, the picture on each, the target it
 * is drawn into and the buffers.  Every handle starts null and the process's
 * exit releases them.
 */
struct probe {
	uint32_t width;
	uint32_t height;
	uint32_t rounds;
	int flush;
	int coherent;
	int mode;

	VkInstance instance;
	VkPhysicalDevice physical;
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t coherent_type;
	uint32_t picture_type;

	VkDevice producer;
	VkImage produced;
	VkDeviceMemory produced_memory;
	uint8_t *mapped;
	VkDeviceSize picture_bytes;
	VkSubresourceLayout luma;
	VkSubresourceLayout chroma;
	int capability;

	VkDevice consumer;
	VkQueue queue;
	VkImage imported;
	VkDeviceMemory imported_memory;
	VkImageView luma_view;
	VkImageView chroma_view;
	VkSampler sampler;
	VkImage target;
	VkImageView target_view;
	VkBuffer corners;
	VkBuffer readback;
	VkDeviceMemory readback_memory;
	const uint8_t *read;
	VkDescriptorSetLayout set_layout;
	VkDescriptorSet set;
	VkPipelineLayout layout;
	VkRenderPass pass;
	VkFramebuffer framebuffer;
	VkPipeline pipeline;
	VkCommandBuffer commands;
	VkFence fence;
};

static int parse(struct probe *probe, int argc, char **argv);
static int open_instance(struct probe *probe);
static int open_device(struct probe *probe, VkDevice *device);
static int make_producer(struct probe *probe);
static int create_picture(struct probe *probe);
static void destroy_picture(struct probe *probe);
static void destroy_import(struct probe *probe);
static void write_descriptors(struct probe *probe);
static int layout_picture(struct probe *probe);
static int reuse_read(struct probe *probe);
static int reuse_write(struct probe *probe);
static int reuse_verdict(const struct probe *probe, const char *name, uint32_t bad_rounds, uint64_t bad_bytes);
static int make_consumer(struct probe *probe);
static int import_picture(struct probe *probe);
static int make_target(struct probe *probe);
static int make_buffers(struct probe *probe);
static int make_pipeline(struct probe *probe);
static int make_commands(struct probe *probe);
static int memory_for(VkDevice device, uint32_t type, uint64_t bytes, VkDeviceMemory *memory);
static int plane_view(struct probe *probe, VkFormat format, VkImageAspectFlagBits aspect, VkImageView *view);
static uint8_t pattern(uint32_t x, uint32_t y, uint32_t round, uint32_t channel);
static void write_picture(struct probe *probe, uint32_t round);
static int draw_round(struct probe *probe);
static uint64_t compare_round(const struct probe *probe, uint32_t round, int report, int zero);
static int check(const char *what, VkResult result);

/* Runs the rounds and prints the verdict. */
int
main(
	int argc,
	char **argv)
{
	struct probe probe;
	VkMappedMemoryRange range;
	uint64_t bad_bytes;
	uint64_t bytes;
	uint32_t bad_rounds;
	uint32_t round;
	VkResult result;
	int error;
	int status;

	/* The options. */
	memset(&probe, 0, sizeof(probe));
	probe.capability = -1;
	error = parse(&probe, argc, argv);
	if (error != 0) {
		fprintf(stderr, "usage: nv12-cached-probe [--size=WxH] [--rounds=N] [--no-flush] [--coherent] [--reuse-read | --reuse-write]\n");
		return 2;
	}

	/* The instance and the memory types; without the cached type there is nothing to check. */
	error = open_instance(&probe);
	if (error != 0)
		return 1;
	if (probe.picture_type == UINT32_MAX) {
		printf("NV12CACHED SKIP no cached memory type\n");
		return 1;
	}

	/* The reuse of a freed picture's pages is checked on its own. */
	if (probe.mode == PROBE_REUSE_WRITE) {
		status = reuse_write(&probe);
		return status;
	}

	/* The picture on the producer, then the consumer that imports and draws it. */
	error = make_producer(&probe);
	if (error != 0)
		return 1;
	error = make_consumer(&probe);
	if (error != 0)
		return 1;
	if (probe.mode == PROBE_REUSE_READ) {
		status = reuse_read(&probe);
		return status;
	}

	/* Each round: a new picture, the flush, the draw and the comparison. */
	bad_rounds = 0;
	bad_bytes = 0;
	for (round = 0; round < probe.rounds; round++) {
		write_picture(&probe, round);

		/* The flush that writes the CPU's lines back to RAM, which --no-flush leaves out. */
		if (probe.flush) {
			memset(&range, 0, sizeof(range));
			range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
			range.memory = probe.produced_memory;
			range.size = VK_WHOLE_SIZE;
			result = vkFlushMappedMemoryRanges(probe.producer, 1U, &range);
			status = check("vkFlushMappedMemoryRanges", result);
			if (status != 0)
				return 1;
		}

		/* The GPU's reading of the picture, and what it read. */
		error = draw_round(&probe);
		if (error != 0)
			return 1;
		status = 0;
		if (bad_rounds < PROBE_REPORTS)
			status = 1;
		bytes = compare_round(&probe, round, status, 0);
		if (bytes != 0) {
			bad_rounds++;
			bad_bytes += bytes;
		}
	}

	/* The verdict. */
	printf("NV12CACHED %s size=%ux%u type=%u flush=%d rounds=%u bad_rounds=%u bad_bytes=%llu\n",
	       bad_rounds == 0 ? "PASS" : "FAIL", probe.width, probe.height, probe.picture_type, probe.flush,
	       probe.rounds, bad_rounds, (unsigned long long)bad_bytes);
	status = 0;
	if (bad_rounds != 0)
		status = 1;

	/* Succeeded or not: the exit releases the devices. */
	return status;
}

/* Reads the options. */
static int
parse(
	struct probe *probe,
	int argc,
	char **argv)
{
	unsigned width;
	unsigned height;
	int index;
	int compared;
	int fields;

	probe->width = PROBE_WIDTH;
	probe->height = PROBE_HEIGHT;
	probe->rounds = PROBE_ROUNDS;
	probe->flush = 1;
	for (index = 1; index < argc; index++) {
		/* The flush left out. */
		compared = strcmp(argv[index], "--no-flush");
		if (compared == 0) {
			probe->flush = 0;
			continue;
		}

		/* A freed picture's pages, sampled or written again. */
		compared = strcmp(argv[index], "--reuse-read");
		if (compared == 0) {
			probe->mode = PROBE_REUSE_READ;
			continue;
		}
		compared = strcmp(argv[index], "--reuse-write");
		if (compared == 0) {
			probe->mode = PROBE_REUSE_WRITE;
			continue;
		}

		/* The picture in the coherent type. */
		compared = strcmp(argv[index], "--coherent");
		if (compared == 0) {
			probe->coherent = 1;
			continue;
		}

		/* The number of rounds. */
		compared = strncmp(argv[index], "--rounds=", 9);
		if (compared == 0) {
			probe->rounds = (uint32_t)strtoul(argv[index] + 9, NULL, 10);
			continue;
		}

		/* The size, both sides even and no larger than a picture here needs. */
		compared = strncmp(argv[index], "--size=", 7);
		if (compared != 0)
			return 1;
		fields = sscanf(argv[index] + 7, "%ux%u", &width, &height);
		if (fields != 2 || width < 2U || height < 2U || width > 4096U || height > 2160U || (width & 1U) != 0 || (height & 1U) != 0)
			return 1;
		probe->width = width;
		probe->height = height;
	}

	/* Succeeded: at least one round. */
	if (probe->rounds == 0)
		return 1;
	return 0;
}

/* Makes the instance, takes the first physical device and finds its coherent and cached types. */
static int
open_instance(
	struct probe *probe)
{
	static const char *const extensions[2] = {"VK_KHR_get_physical_device_properties2", "VK_KHR_external_memory_capabilities"};
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	uint32_t count;
	uint32_t index;
	VkMemoryPropertyFlags flags;
	VkResult result;
	int status;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "nv12-cached-probe";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	info.enabledExtensionCount = 2U;
	info.ppEnabledExtensionNames = extensions;
	result = vkCreateInstance(&info, NULL, &probe->instance);
	status = check("vkCreateInstance", result);
	if (status != 0)
		return 1;

	/* The first physical device. */
	count = 1;
	result = vkEnumeratePhysicalDevices(probe->instance, &count, &probe->physical);
	if (result != VK_INCOMPLETE) {
		status = check("vkEnumeratePhysicalDevices", result);
		if (status != 0)
			return 1;
	}
	if (count == 0) {
		printf("NV12CACHED FAIL no Vulkan device\n");
		return 1;
	}

	/* The first coherent mappable type, and the first cached mappable one that is not coherent. */
	vkGetPhysicalDeviceMemoryProperties(probe->physical, &probe->memory);
	probe->coherent_type = UINT32_MAX;
	probe->picture_type = UINT32_MAX;
	for (index = 0; index < probe->memory.memoryTypeCount; index++) {
		flags = probe->memory.memoryTypes[index].propertyFlags;
		printf("NV12CACHED type %u flags=0x%x\n", index, (unsigned)flags);
		if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
			continue;
		if ((flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0) {
			if (probe->coherent_type == UINT32_MAX)
				probe->coherent_type = index;
		} else if ((flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0 && probe->picture_type == UINT32_MAX) {
			probe->picture_type = index;
		}
	}
	if (probe->coherent_type == UINT32_MAX) {
		printf("NV12CACHED FAIL no coherent memory type\n");
		return 1;
	}
	if (probe->coherent)
		probe->picture_type = probe->coherent_type;

	/* Succeeded: the types are chosen (the cached one may be absent). */
	return 0;
}

/* Makes a device of one queue with the extensions an exported or imported picture needs. */
static int
open_device(
	struct probe *probe,
	VkDevice *device)
{
	static const char *const extensions[4] = {
		VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
		VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
		VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
		VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME
	};
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	float priority;
	VkResult result;
	int status;

	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueCount = 1;
	queue.pQueuePriorities = &priority;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = 4U;
	info.ppEnabledExtensionNames = extensions;
	result = vkCreateDevice(probe->physical, &info, NULL, device);
	status = check("vkCreateDevice", result);
	if (status != 0)
		return 1;

	/* Succeeded: the device is open. */
	return 0;
}

/* Opens the producer's device and makes the picture on it. */
static int
make_producer(
	struct probe *probe)
{
	int error;

	error = open_device(probe, &probe->producer);
	if (error != 0)
		return 1;
	error = create_picture(probe);
	if (error != 0)
		return 1;

	/* Succeeded: the picture is mapped and exported. */
	return 0;
}

/* Makes the picture as libmedia makes one it hands on, in the chosen type, mapped and exported as a capability. */
static int
create_picture(
	struct probe *probe)
{
	PFN_vkGetMemoryFdKHR get_fd;
	VkExternalMemoryImageCreateInfo external;
	VkImageCreateInfo create;
	VkMemoryDedicatedAllocateInfo dedicated;
	VkExportMemoryAllocateInfo export_info;
	VkMemoryAllocateInfo allocate;
	VkMemoryRequirements requirements;
	VkImageSubresource subresource;
	VkMemoryGetFdInfoKHR get;
	void *mapped;
	VkResult result;
	int status;

	/* The image, exportable, NV12 in optimal tiling. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.pNext = &external;
	create.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	create.extent.width = probe->width;
	create.extent.height = probe->height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(probe->producer, &create, NULL, &probe->produced);
	status = check("vkCreateImage (producer)", result);
	if (status != 0)
		return 1;

	/* The type must be one the image takes. */
	vkGetImageMemoryRequirements(probe->producer, probe->produced, &requirements);
	if (probe->picture_bytes == 0)
		printf("NV12CACHED picture types=0x%x size=%llu\n", requirements.memoryTypeBits, (unsigned long long)requirements.size);
	probe->picture_bytes = requirements.size;
	if ((requirements.memoryTypeBits & (1U << probe->picture_type)) == 0U) {
		printf("NV12CACHED FAIL the picture does not take type %u\n", probe->picture_type);
		return 1;
	}

	/* Its dedicated memory, exportable both ways, bound and mapped whole. */
	memset(&dedicated, 0, sizeof(dedicated));
	dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicated.image = probe->produced;
	memset(&export_info, 0, sizeof(export_info));
	export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	export_info.pNext = &dedicated;
	export_info.handleTypes = external.handleTypes;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &export_info;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = probe->picture_type;
	result = vkAllocateMemory(probe->producer, &allocate, NULL, &probe->produced_memory);
	status = check("vkAllocateMemory (producer)", result);
	if (status != 0)
		return 1;
	result = vkBindImageMemory(probe->producer, probe->produced, probe->produced_memory, 0U);
	status = check("vkBindImageMemory (producer)", result);
	if (status != 0)
		return 1;
	mapped = NULL;
	result = vkMapMemory(probe->producer, probe->produced_memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
	status = check("vkMapMemory", result);
	if (status != 0)
		return 1;
	probe->mapped = mapped;

	/* The planes' places. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT;
	vkGetImageSubresourceLayout(probe->producer, probe->produced, &subresource, &probe->luma);
	subresource.aspectMask = VK_IMAGE_ASPECT_PLANE_1_BIT;
	vkGetImageSubresourceLayout(probe->producer, probe->produced, &subresource, &probe->chroma);

	/* The capability another program imports. */
	get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(probe->producer, "vkGetMemoryFdKHR");
	if (get_fd == NULL) {
		printf("NV12CACHED FAIL no vkGetMemoryFdKHR\n");
		return 1;
	}
	memset(&get, 0, sizeof(get));
	get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	get.memory = probe->produced_memory;
	get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD;
	result = get_fd(probe->producer, &get, &probe->capability);
	status = check("vkGetMemoryFdKHR", result);
	if (status != 0)
		return 1;

	/* Succeeded: the picture is mapped and exported. */
	return 0;
}

/* Unmaps and frees the producer's picture, and closes a capability nothing imported. */
static void
destroy_picture(
	struct probe *probe)
{
	if (probe->capability >= 0)
		close(probe->capability);
	probe->capability = -1;
	vkUnmapMemory(probe->producer, probe->produced_memory);
	vkDestroyImage(probe->producer, probe->produced, NULL);
	vkFreeMemory(probe->producer, probe->produced_memory, NULL);
	probe->mapped = NULL;
}

/* Frees the consumer's import and its views, so the picture's pages can go. */
static void
destroy_import(
	struct probe *probe)
{
	vkDestroyImageView(probe->consumer, probe->luma_view, NULL);
	vkDestroyImageView(probe->consumer, probe->chroma_view, NULL);
	vkDestroyImage(probe->consumer, probe->imported, NULL);
	vkFreeMemory(probe->consumer, probe->imported_memory, NULL);
}

/* Makes the consumer and everything it draws the imported picture with. */
static int
make_consumer(
	struct probe *probe)
{
	int error;

	error = open_device(probe, &probe->consumer);
	if (error != 0)
		return 1;
	vkGetDeviceQueue(probe->consumer, 0U, 0U, &probe->queue);
	error = import_picture(probe);
	if (error != 0)
		return 1;
	error = make_target(probe);
	if (error != 0)
		return 1;
	error = make_buffers(probe);
	if (error != 0)
		return 1;
	error = make_pipeline(probe);
	if (error != 0)
		return 1;
	error = make_commands(probe);
	if (error != 0)
		return 1;

	/* Succeeded: the consumer is ready for the rounds. */
	return 0;
}

/* Imports the picture as the compositor imports a client's, with a view of each plane. */
static int
import_picture(
	struct probe *probe)
{
	VkExternalMemoryImageCreateInfo external;
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkMemoryDedicatedAllocateInfo dedicated;
	VkImportMemoryFdInfoKHR import_info;
	VkMemoryAllocateInfo allocate;
	VkSamplerCreateInfo sampler;
	VkResult result;
	int status;
	int error;

	/* The linear image the compositor makes of a client's picture. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.pNext = &external;
	create.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	create.extent.width = probe->width;
	create.extent.height = probe->height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_LINEAR;
	create.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(probe->consumer, &create, NULL, &probe->imported);
	status = check("vkCreateImage (consumer)", result);
	if (status != 0)
		return 1;
	vkGetImageMemoryRequirements(probe->consumer, probe->imported, &requirements);
	if ((requirements.memoryTypeBits & (1U << probe->picture_type)) == 0U) {
		printf("NV12CACHED FAIL the imported picture does not take type %u (0x%x)\n", probe->picture_type, requirements.memoryTypeBits);
		return 1;
	}

	/* The producer's memory, for this image alone, in the producer's type. */
	memset(&dedicated, 0, sizeof(dedicated));
	dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicated.image = probe->imported;
	memset(&import_info, 0, sizeof(import_info));
	import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
	import_info.pNext = &dedicated;
	import_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	import_info.fd = probe->capability;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &import_info;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = probe->picture_type;
	result = vkAllocateMemory(probe->consumer, &allocate, NULL, &probe->imported_memory);
	status = check("vkAllocateMemory (import)", result);
	if (status != 0)
		return 1;
	probe->capability = -1;
	result = vkBindImageMemory(probe->consumer, probe->imported, probe->imported_memory, 0U);
	status = check("vkBindImageMemory (import)", result);
	if (status != 0)
		return 1;

	/* The planes' views and the sampler that reads them texel for texel. */
	error = plane_view(probe, VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_PLANE_0_BIT, &probe->luma_view);
	if (error != 0)
		return 1;
	error = plane_view(probe, VK_FORMAT_R8G8_UNORM, VK_IMAGE_ASPECT_PLANE_1_BIT, &probe->chroma_view);
	if (error != 0)
		return 1;
	if (probe->sampler != VK_NULL_HANDLE)
		return 0;
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_NEAREST;
	sampler.minFilter = VK_FILTER_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	result = vkCreateSampler(probe->consumer, &sampler, NULL, &probe->sampler);
	status = check("vkCreateSampler", result);
	if (status != 0)
		return 1;

	/* Succeeded: the picture is imported. */
	return 0;
}

/* Makes one view of one plane of the imported picture. */
static int
plane_view(
	struct probe *probe,
	VkFormat format,
	VkImageAspectFlagBits aspect,
	VkImageView *view)
{
	VkImageViewCreateInfo info;
	VkResult result;
	int status;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = probe->imported;
	info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	info.format = format;
	info.subresourceRange.aspectMask = aspect;
	info.subresourceRange.levelCount = 1U;
	info.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(probe->consumer, &info, NULL, view);
	status = check("vkCreateImageView (plane)", result);
	if (status != 0)
		return 1;

	/* Succeeded: the view reads the plane. */
	return 0;
}

/* Allocates memory of a type on a device. */
static int
memory_for(
	VkDevice device,
	uint32_t type,
	uint64_t bytes,
	VkDeviceMemory *memory)
{
	VkMemoryAllocateInfo allocate;
	VkResult result;
	int status;

	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = bytes;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(device, &allocate, NULL, memory);
	status = check("vkAllocateMemory", result);
	if (status != 0)
		return 1;

	/* Succeeded: the memory is the caller's. */
	return 0;
}

/* Makes the RGBA8 target the picture is drawn into, its pass and its framebuffer. */
static int
make_target(
	struct probe *probe)
{
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkDeviceMemory memory;
	VkImageViewCreateInfo view;
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo pass;
	VkFramebufferCreateInfo framebuffer;
	VkResult result;
	int status;
	int error;

	/* The image and its memory. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = VK_FORMAT_R8G8B8A8_UNORM;
	create.extent.width = probe->width;
	create.extent.height = probe->height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(probe->consumer, &create, NULL, &probe->target);
	status = check("vkCreateImage (target)", result);
	if (status != 0)
		return 1;
	vkGetImageMemoryRequirements(probe->consumer, probe->target, &requirements);
	error = memory_for(probe->consumer, probe->coherent_type, requirements.size, &memory);
	if (error != 0)
		return 1;
	result = vkBindImageMemory(probe->consumer, probe->target, memory, 0U);
	status = check("vkBindImageMemory (target)", result);
	if (status != 0)
		return 1;

	/* The view the framebuffer draws into. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = probe->target;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_R8G8B8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(probe->consumer, &view, NULL, &probe->target_view);
	status = check("vkCreateImageView (target)", result);
	if (status != 0)
		return 1;

	/* A pass that draws every pixel and leaves the target ready to copy. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	reference.attachment = 0;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = 0;
	dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass.attachmentCount = 1U;
	pass.pAttachments = &attachment;
	pass.subpassCount = 1U;
	pass.pSubpasses = &subpass;
	pass.dependencyCount = 1U;
	pass.pDependencies = &dependency;
	result = vkCreateRenderPass(probe->consumer, &pass, NULL, &probe->pass);
	status = check("vkCreateRenderPass", result);
	if (status != 0)
		return 1;
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = probe->pass;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &probe->target_view;
	framebuffer.width = probe->width;
	framebuffer.height = probe->height;
	framebuffer.layers = 1U;
	result = vkCreateFramebuffer(probe->consumer, &framebuffer, NULL, &probe->framebuffer);
	status = check("vkCreateFramebuffer", result);
	if (status != 0)
		return 1;

	/* Succeeded: the target is ready. */
	return 0;
}

/* Makes the vertex buffer and the buffer the target is read back into, both coherent and mapped. */
static int
make_buffers(
	struct probe *probe)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkDeviceMemory memory;
	void *mapped;
	VkResult result;
	int status;
	int error;

	/* The quad's corners. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = sizeof(probe_corners);
	create.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(probe->consumer, &create, NULL, &probe->corners);
	status = check("vkCreateBuffer (corners)", result);
	if (status != 0)
		return 1;
	vkGetBufferMemoryRequirements(probe->consumer, probe->corners, &requirements);
	error = memory_for(probe->consumer, probe->coherent_type, requirements.size, &memory);
	if (error != 0)
		return 1;
	result = vkBindBufferMemory(probe->consumer, probe->corners, memory, 0U);
	status = check("vkBindBufferMemory (corners)", result);
	if (status != 0)
		return 1;
	result = vkMapMemory(probe->consumer, memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
	status = check("vkMapMemory (corners)", result);
	if (status != 0)
		return 1;
	memcpy(mapped, probe_corners, sizeof(probe_corners));

	/* The readback. */
	create.size = (VkDeviceSize)probe->width * probe->height * 4U;
	create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	result = vkCreateBuffer(probe->consumer, &create, NULL, &probe->readback);
	status = check("vkCreateBuffer (readback)", result);
	if (status != 0)
		return 1;
	vkGetBufferMemoryRequirements(probe->consumer, probe->readback, &requirements);
	error = memory_for(probe->consumer, probe->coherent_type, requirements.size, &probe->readback_memory);
	if (error != 0)
		return 1;
	result = vkBindBufferMemory(probe->consumer, probe->readback, probe->readback_memory, 0U);
	status = check("vkBindBufferMemory (readback)", result);
	if (status != 0)
		return 1;
	result = vkMapMemory(probe->consumer, probe->readback_memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
	status = check("vkMapMemory (readback)", result);
	if (status != 0)
		return 1;
	probe->read = mapped;

	/* Succeeded: both buffers are mapped. */
	return 0;
}

/* Makes the descriptor set of the two planes and the pipeline that draws them. */
static int
make_pipeline(
	struct probe *probe)
{
	VkDescriptorSetLayoutBinding bindings[2];
	VkDescriptorSetLayoutCreateInfo set_layout;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool_info;
	VkDescriptorPool pool;
	VkDescriptorSetAllocateInfo set_info;
	VkPipelineLayoutCreateInfo layout;
	VkShaderModuleCreateInfo module;
	VkShaderModule vertex;
	VkShaderModule fragment;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription attribute;
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkViewport viewport;
	VkRect2D scissor;
	VkPipelineViewportStateCreateInfo viewports;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState blend_attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkGraphicsPipelineCreateInfo pipeline;
	uint32_t index;
	VkResult result;
	int status;

	/* Two combined image samplers in the fragment shader. */
	memset(bindings, 0, sizeof(bindings));
	for (index = 0; index < 2U; index++) {
		bindings[index].binding = index;
		bindings[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		bindings[index].descriptorCount = 1U;
		bindings[index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	memset(&set_layout, 0, sizeof(set_layout));
	set_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_layout.bindingCount = 2U;
	set_layout.pBindings = bindings;
	result = vkCreateDescriptorSetLayout(probe->consumer, &set_layout, NULL, &probe->set_layout);
	status = check("vkCreateDescriptorSetLayout", result);
	if (status != 0)
		return 1;
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = 2U;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = 1U;
	pool_info.poolSizeCount = 1U;
	pool_info.pPoolSizes = &pool_size;
	result = vkCreateDescriptorPool(probe->consumer, &pool_info, NULL, &pool);
	status = check("vkCreateDescriptorPool", result);
	if (status != 0)
		return 1;
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	set_info.descriptorPool = pool;
	set_info.descriptorSetCount = 1U;
	set_info.pSetLayouts = &probe->set_layout;
	result = vkAllocateDescriptorSets(probe->consumer, &set_info, &probe->set);
	status = check("vkAllocateDescriptorSets", result);
	if (status != 0)
		return 1;

	write_descriptors(probe);

	/* The layout and the shaders. */
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1U;
	layout.pSetLayouts = &probe->set_layout;
	result = vkCreatePipelineLayout(probe->consumer, &layout, NULL, &probe->layout);
	status = check("vkCreatePipelineLayout", result);
	if (status != 0)
		return 1;
	memset(&module, 0, sizeof(module));
	module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module.codeSize = sizeof(probe_vertex_shader);
	module.pCode = probe_vertex_shader;
	result = vkCreateShaderModule(probe->consumer, &module, NULL, &vertex);
	status = check("vkCreateShaderModule (vertex)", result);
	if (status != 0)
		return 1;
	module.codeSize = sizeof(probe_fragment_shader);
	module.pCode = probe_fragment_shader;
	result = vkCreateShaderModule(probe->consumer, &module, NULL, &fragment);
	status = check("vkCreateShaderModule (fragment)", result);
	if (status != 0)
		return 1;
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex;
	stages[0].pName = "main";
	stages[1] = stages[0];
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment;

	/* The fixed state: triangles of the corners over the whole target, written as they are. */
	binding.binding = 0;
	binding.stride = 2U * sizeof(float);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	attribute.location = 0;
	attribute.binding = 0;
	attribute.format = VK_FORMAT_R32G32_SFLOAT;
	attribute.offset = 0;
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1U;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 1U;
	input.pVertexAttributeDescriptions = &attribute;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)probe->width;
	viewport.height = (float)probe->height;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = probe->width;
	scissor.extent.height = probe->height;
	memset(&viewports, 0, sizeof(viewports));
	viewports.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewports.viewportCount = 1U;
	viewports.pViewports = &viewport;
	viewports.scissorCount = 1U;
	viewports.pScissors = &scissor;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&blend_attachment, 0, sizeof(blend_attachment));
	blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &blend_attachment;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipeline.stageCount = 2U;
	pipeline.pStages = stages;
	pipeline.pVertexInputState = &input;
	pipeline.pInputAssemblyState = &assembly;
	pipeline.pViewportState = &viewports;
	pipeline.pRasterizationState = &raster;
	pipeline.pMultisampleState = &multisample;
	pipeline.pColorBlendState = &blend;
	pipeline.layout = probe->layout;
	pipeline.renderPass = probe->pass;
	result = vkCreateGraphicsPipelines(probe->consumer, VK_NULL_HANDLE, 1U, &pipeline, NULL, &probe->pipeline);
	status = check("vkCreateGraphicsPipelines", result);
	if (status != 0)
		return 1;

	/* Succeeded: the pipeline draws the planes. */
	return 0;
}

/* Writes the planes into their bindings, sampled in the general layout as the compositor samples them. */
static void
write_descriptors(
	struct probe *probe)
{
	VkDescriptorImageInfo images[2];
	VkWriteDescriptorSet writes[2];
	uint32_t index;

	memset(images, 0, sizeof(images));
	images[0].sampler = probe->sampler;
	images[0].imageView = probe->luma_view;
	images[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	images[1] = images[0];
	images[1].imageView = probe->chroma_view;
	memset(writes, 0, sizeof(writes));
	for (index = 0; index < 2U; index++) {
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = probe->set;
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1U;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[index].pImageInfo = &images[index];
	}
	vkUpdateDescriptorSets(probe->consumer, 2U, writes, 0U, NULL);
}

/* Makes the command buffer and fence, and moves the imported picture into the layout it is sampled in. */
static int
make_commands(
	struct probe *probe)
{
	VkCommandPoolCreateInfo pool_info;
	VkCommandPool pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	VkResult result;
	int status;

	/* The pool, whose buffers are recorded again each round, and the fence. */
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	result = vkCreateCommandPool(probe->consumer, &pool_info, NULL, &pool);
	status = check("vkCreateCommandPool", result);
	if (status != 0)
		return 1;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(probe->consumer, &allocate, &probe->commands);
	status = check("vkAllocateCommandBuffers", result);
	if (status != 0)
		return 1;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(probe->consumer, &fence, NULL, &probe->fence);
	status = check("vkCreateFence", result);
	if (status != 0)
		return 1;

	status = layout_picture(probe);
	if (status != 0)
		return 1;

	/* Succeeded: the rounds may draw. */
	return 0;
}

/* Moves the imported picture into the layout it is sampled in. */
static int
layout_picture(
	struct probe *probe)
{
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier;
	VkSubmitInfo submit;
	VkResult result;
	int status;

	/* The barrier, submitted and waited for. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(probe->commands, &begin);
	status = check("vkBeginCommandBuffer", result);
	if (status != 0)
		return 1;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = 0;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = probe->imported;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(probe->commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
	result = vkEndCommandBuffer(probe->commands);
	status = check("vkEndCommandBuffer", result);
	if (status != 0)
		return 1;

	/* The fence of an earlier round is signalled; it starts again unsignalled. */
	result = vkResetFences(probe->consumer, 1U, &probe->fence);
	status = check("vkResetFences", result);
	if (status != 0)
		return 1;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &probe->commands;
	result = vkQueueSubmit(probe->queue, 1U, &submit, probe->fence);
	status = check("vkQueueSubmit (layout)", result);
	if (status != 0)
		return 1;
	result = vkWaitForFences(probe->consumer, 1U, &probe->fence, VK_TRUE, PROBE_WAIT_NS);
	status = check("vkWaitForFences (layout)", result);
	if (status != 0)
		return 1;

	/* Succeeded: the picture is ready to sample. */
	return 0;
}

/* Gives the byte of the picture a round writes: every byte differs from the round before. */
static uint8_t
pattern(
	uint32_t x,
	uint32_t y,
	uint32_t round,
	uint32_t channel)
{
	uint32_t value;

	value = x * 7U + y * 13U + round * 31U + channel * 85U;
	return (uint8_t)value;
}

/* Writes a round's picture through the producer's mapping: the Y rows, then the CbCr rows. */
static void
write_picture(
	struct probe *probe,
	uint32_t round)
{
	uint8_t *row;
	uint32_t x;
	uint32_t y;

	for (y = 0; y < probe->height; y++) {
		row = probe->mapped + probe->luma.offset + (size_t)y * probe->luma.rowPitch;
		for (x = 0; x < probe->width; x++)
			row[x] = pattern(x, y, round, 0U);
	}
	for (y = 0; y < probe->height / 2U; y++) {
		row = probe->mapped + probe->chroma.offset + (size_t)y * probe->chroma.rowPitch;
		for (x = 0; x < probe->width / 2U; x++) {
			row[x * 2U] = pattern(x, y, round, 1U);
			row[x * 2U + 1U] = pattern(x, y, round, 2U);
		}
	}
}

/* Draws the imported picture into the target and copies the target into the readback buffer. */
static int
draw_round(
	struct probe *probe)
{
	VkCommandBufferBeginInfo begin;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkBufferImageCopy copy;
	VkBufferMemoryBarrier barrier;
	VkSubmitInfo submit;
	VkDeviceSize offset;
	VkResult result;
	int status;

	/* The pass. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(probe->commands, &begin);
	status = check("vkBeginCommandBuffer", result);
	if (status != 0)
		return 1;
	memset(&clear, 0, sizeof(clear));
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = probe->pass;
	pass.framebuffer = probe->framebuffer;
	pass.renderArea.extent.width = probe->width;
	pass.renderArea.extent.height = probe->height;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(probe->commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(probe->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, probe->pipeline);
	vkCmdBindDescriptorSets(probe->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, probe->layout, 0U, 1U, &probe->set, 0U, NULL);
	offset = 0;
	vkCmdBindVertexBuffers(probe->commands, 0U, 1U, &probe->corners, &offset);
	vkCmdDraw(probe->commands, 6U, 1U, 0U, 0U);
	vkCmdEndRenderPass(probe->commands);

	/* The copy, then the barrier that lets the CPU read it. */
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = probe->width;
	copy.imageExtent.height = probe->height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(probe->commands, probe->target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, probe->readback, 1U, &copy);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer = probe->readback;
	barrier.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(probe->commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &barrier, 0, NULL);
	result = vkEndCommandBuffer(probe->commands);
	status = check("vkEndCommandBuffer", result);
	if (status != 0)
		return 1;

	/* Submitted and waited for. */
	result = vkResetFences(probe->consumer, 1U, &probe->fence);
	status = check("vkResetFences", result);
	if (status != 0)
		return 1;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &probe->commands;
	result = vkQueueSubmit(probe->queue, 1U, &submit, probe->fence);
	status = check("vkQueueSubmit", result);
	if (status != 0)
		return 1;
	result = vkWaitForFences(probe->consumer, 1U, &probe->fence, VK_TRUE, PROBE_WAIT_NS);
	status = check("vkWaitForFences", result);
	if (status != 0)
		return 1;

	/* Succeeded: the readback holds what the GPU sampled. */
	return 0;
}

/* Counts the bytes of the readback that differ from the round's picture, or from zeros, printing the first when report is set. */
static uint64_t
compare_round(
	const struct probe *probe,
	uint32_t round,
	int report,
	int zero)
{
	const uint8_t *pixel;
	uint8_t wanted[4];
	uint64_t bad;
	uint32_t first_x;
	uint32_t first_y;
	uint32_t first_channel;
	uint8_t first_wrote;
	uint8_t first_read;
	uint32_t channel;
	uint32_t x;
	uint32_t y;

	bad = 0;
	first_x = 0;
	first_y = 0;
	first_channel = 0;
	first_wrote = 0;
	first_read = 0;
	wanted[3] = 255U;
	for (y = 0; y < probe->height; y++) {
		for (x = 0; x < probe->width; x++) {
			/* The pixel's own Y and its block's Cb and Cr. */
			wanted[0] = pattern(x, y, round, 0U);
			wanted[1] = pattern(x / 2U, y / 2U, round, 1U);
			wanted[2] = pattern(x / 2U, y / 2U, round, 2U);
			if (zero)
				memset(wanted, 0, 3U);
			pixel = probe->read + ((size_t)y * probe->width + x) * 4U;
			for (channel = 0; channel < 4U; channel++) {
				if (pixel[channel] == wanted[channel])
					continue;
				if (bad == 0) {
					first_x = x;
					first_y = y;
					first_channel = channel;
					first_wrote = wanted[channel];
					first_read = pixel[channel];
				}
				bad++;
			}
		}
	}

	/* The first difference of a round that has one. */
	if (bad != 0 && report) {
		printf("NV12CACHED round=%u bytes=%llu first=(%u,%u,%u) wrote=%u read=%u\n",
		       round, (unsigned long long)bad, first_x, first_y, first_channel, first_wrote, first_read);
	}

	/* Succeeded: the count of differing bytes. */
	return bad;
}

/*
 * Each round: the picture is written and freed without a flush, and a new one
 * of the same size is sampled unwritten, which must read as zero.
 */
static int
reuse_read(
	struct probe *probe)
{
	uint64_t bad_bytes;
	uint64_t bytes;
	uint32_t bad_rounds;
	uint32_t round;
	int report;
	int error;
	int status;

	bad_rounds = 0;
	bad_bytes = 0;
	for (round = 0; round < probe->rounds; round++) {
		/* The old picture's lines are left dirty, then both holders let it go. */
		write_picture(probe, round);
		destroy_import(probe);
		destroy_picture(probe);

		/* The new picture, sampled as it came. */
		error = create_picture(probe);
		if (error != 0)
			return 1;
		error = import_picture(probe);
		if (error != 0)
			return 1;
		write_descriptors(probe);
		error = layout_picture(probe);
		if (error != 0)
			return 1;
		error = draw_round(probe);
		if (error != 0)
			return 1;
		report = 0;
		if (bad_rounds < PROBE_REPORTS)
			report = 1;
		bytes = compare_round(probe, round, report, 1);
		if (bytes != 0) {
			bad_rounds++;
			bad_bytes += bytes;
		}
	}

	/* Succeeded or not: the verdict's status. */
	status = reuse_verdict(probe, "read", bad_rounds, bad_bytes);
	return status;
}

/*
 * Each round: a picture is written and freed without a flush, then memory of
 * the coherent type and the same size is written and must stay as written
 * after other data has pushed the CPU's caches.
 */
static int
reuse_write(
	struct probe *probe)
{
	uint8_t *scratch;
	uint8_t *bytes;
	VkDeviceMemory memory;
	void *mapped;
	uint64_t bad_bytes;
	uint64_t bad;
	uint64_t index;
	uint64_t size;
	uint32_t bad_rounds;
	uint32_t round;
	VkResult result;
	int error;
	int status;

	error = make_producer(probe);
	if (error != 0)
		return 1;
	destroy_picture(probe);
	scratch = malloc(PROBE_EVICT_BYTES);
	if (scratch == NULL) {
		printf("NV12CACHED FAIL no memory to push the caches with\n");
		return 1;
	}
	size = probe->picture_bytes;
	bad_rounds = 0;
	bad_bytes = 0;
	for (round = 0; round < probe->rounds; round++) {
		/* The cached picture, left dirty and freed. */
		error = create_picture(probe);
		if (error != 0)
			return 1;
		write_picture(probe, round);
		destroy_picture(probe);

		/* The coherent memory of its size, written through its own mapping. */
		error = memory_for(probe->producer, probe->coherent_type, size, &memory);
		if (error != 0)
			return 1;
		mapped = NULL;
		result = vkMapMemory(probe->producer, memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
		status = check("vkMapMemory (coherent)", result);
		if (status != 0)
			return 1;
		bytes = mapped;
		for (index = 0; index < size; index++)
			bytes[index] = (uint8_t)(index * 5U + round);

		/* Other lines through the caches, and a moment for any writeback. */
		memset(scratch, (int)round, PROBE_EVICT_BYTES);
		usleep(PROBE_SETTLE_US);
		bad = 0;
		for (index = 0; index < size; index++) {
			if (bytes[index] != (uint8_t)(index * 5U + round))
				bad++;
		}
		if (bad != 0) {
			if (bad_rounds < PROBE_REPORTS)
				printf("NV12CACHED round=%u changed=%llu\n", round, (unsigned long long)bad);
			bad_rounds++;
			bad_bytes += bad;
		}
		vkUnmapMemory(probe->producer, memory);
		vkFreeMemory(probe->producer, memory, NULL);
	}

	/* The last byte of the scratch is read so the writes to it stay. */
	printf("NV12CACHED evicted with %u\n", scratch[PROBE_EVICT_BYTES - 1U]);
	free(scratch);

	/* Succeeded or not: the verdict's status. */
	status = reuse_verdict(probe, "write", bad_rounds, bad_bytes);
	return status;
}

/* Prints a reuse mode's verdict and gives its exit status. */
static int
reuse_verdict(
	const struct probe *probe,
	const char *name,
	uint32_t bad_rounds,
	uint64_t bad_bytes)
{
	printf("NV12CACHED reuse=%s %s size=%ux%u type=%u rounds=%u bad_rounds=%u bad_bytes=%llu reused_pages=unknown\n",
	       name, bad_rounds == 0 ? "PASS" : "FAIL", probe->width, probe->height, probe->picture_type,
	       probe->rounds, bad_rounds, (unsigned long long)bad_bytes);
	if (bad_rounds != 0)
		return 1;

	/* Succeeded: no stale byte showed. */
	return 0;
}

/* Reports a Vulkan call that failed. */
static int
check(
	const char *what,
	VkResult result)
{
	if (result == VK_SUCCESS)
		return 0;

	/* The call and its result. */
	printf("NV12CACHED FAIL %s %d\n", what, (int)result);
	return 1;
}
