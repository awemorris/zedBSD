/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what libvulkan offers of VP9 decode (userland/desktop/
 * libvulkan/instance.c, device.c and external-properties.c): the extension
 * and the feature are there only when the renderer's native word promises
 * VP9 and a video decode family performs it; a device asking the feature or
 * the extension without them is refused; the extension needs the decode
 * queue.  The renderer is stood in for.
 *
 * Build and run:
 *   sh tests/vulkan-video-vp9-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/libvulkan/instance.c"
#include "userland/desktop/libvulkan/device.c"
#include "userland/desktop/libvulkan/external-properties.c"

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		failure_count++; \
	} \
} while (0)

static unsigned check_count;
static unsigned failure_count;

/* The families the renderer answers for: its codec operation words. */
static uint32_t family_operations[2];
static struct vulkan_context context;
static struct VkInstance_T instance;
static struct VkPhysicalDevice_T physical;
static VkQueueFamilyProperties families[2];

VkResult
vulkan_context_execute(
	struct vulkan_context *target,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reader)
{
	uint32_t words[6];
	unsigned char *reply;

	(void)target;
	(void)reply_capacity;
	CHECK(writer->opcode == GPU_OP_GET_PHYSICAL_DEVICE_QUEUE_FAMILY_VIDEO_PROPERTIES);
	words[0] = writer->opcode;
	words[1] = 1;				/* the words follow */
	words[2] = 0;
	words[3] = 2;				/* two families */
	words[4] = family_operations[0];
	words[5] = family_operations[1];
	reply = malloc(sizeof(words));
	CHECK(reply != NULL);
	memcpy(reply, words, sizeof(words));
	vulkan_reader_init(reader, reply, sizeof(words));
	return VK_SUCCESS;
}

/* The kernel completes accepted work, as a device creation requires. */
VkBool32
vulkan_context_jobs_usable(
	const struct vulkan_context *target)
{
	(void)target;
	return VK_TRUE;
}

/* The device is one of Vulkan 1.0, whose extensions ask for everything they depend on. */
uint32_t
vulkan_physical_version(
	struct VkPhysicalDevice_T *target)
{
	(void)target;
	return VK_API_VERSION_1_0;
}

/* The Vulkan 1.1 and 1.2 feature records are not asked of this renderer. */
void
vulkan_core11_features(
	struct VkPhysicalDevice_T *target,
	VkBaseOutStructure *chain)
{
	(void)target;
	(void)chain;
}

void
vulkan_core12_features(
	struct VkPhysicalDevice_T *target,
	VkBaseOutStructure *chain)
{
	(void)target;
	(void)chain;
}

/* A device whose two families report the given words; only the first has the decode flag. */
static void
physical_reset(
	VkBool32 h264,
	VkBool32 vp9,
	uint32_t first,
	uint32_t second)
{
	memset(&context, 0, sizeof(context));
	memset(&instance, 0, sizeof(instance));
	memset(&physical, 0, sizeof(physical));
	memset(families, 0, sizeof(families));
	context.native = VK_TRUE;
	context.video_h264 = h264;
	context.video_vp9 = vp9;
	instance.enabled_extensions = VULKAN_INSTANCE_PROPERTIES2;
	physical.object.context = &context;
	physical.instance = &instance;
	families[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_VIDEO_DECODE_BIT_KHR;
	families[0].queueCount = 1;
	families[1].queueFlags = VK_QUEUE_GRAPHICS_BIT;
	families[1].queueCount = 1;
	physical.queue_families = families;
	physical.queue_family_count = 2;
	family_operations[0] = first;
	family_operations[1] = second;
}

/* Tells whether the extension list names VP9 decode. */
static VkBool32
names_vp9(void)
{
	VkExtensionProperties list[VULKAN_DEVICE_EXTENSION_COUNT];
	uint32_t count;
	uint32_t index;
	VkResult status;

	count = VULKAN_DEVICE_EXTENSION_COUNT;
	status = vkEnumerateDeviceExtensionProperties((VkPhysicalDevice)&physical, NULL, &count, list);
	CHECK(status == VK_SUCCESS);
	for (index = 0; index < count; index++) {
		if (strcmp(list[index].extensionName, "VK_KHR_video_decode_vp9") == 0) {
			CHECK(list[index].specVersion == 1);
			return VK_TRUE;
		}
	}
	return VK_FALSE;
}

/* The VP9 decode feature as a query reports it. */
static VkBool32
feature_vp9(void)
{
	VkPhysicalDeviceVideoDecodeVP9FeaturesKHR vp9;
	VkPhysicalDeviceFeatures2 features;

	memset(&vp9, 0, sizeof(vp9));
	vp9.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR;
	vp9.videoDecodeVP9 = 77;
	memset(&features, 0, sizeof(features));
	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features.pNext = &vp9;
	vkGetPhysicalDeviceFeatures2KHR((VkPhysicalDevice)&physical, &features);
	CHECK(vp9.videoDecodeVP9 == VK_TRUE || vp9.videoDecodeVP9 == VK_FALSE);
	return vp9.videoDecodeVP9;
}

/* Creates a device with the named extensions, asking the VP9 feature as given, or not at all. */
static VkResult
validate(
	const char *const *names,
	uint32_t count,
	const VkBool32 *ask)
{
	VkPhysicalDeviceVideoDecodeVP9FeaturesKHR vp9;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	float priority;
	uint64_t extensions;
	uint32_t queues;

	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueCount = 1;
	queue.pQueuePriorities = &priority;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = count;
	info.ppEnabledExtensionNames = names;
	if (ask != NULL) {
		memset(&vp9, 0, sizeof(vp9));
		vp9.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR;
		vp9.videoDecodeVP9 = *ask;
		info.pNext = &vp9;
	}
	extensions = 0;
	queues = 0;
	return device_validate(&physical, &info, &extensions, &queues);
}

/* What the renderer promises and the families perform decides what is offered. */
static void
test_offer(void)
{
	VkResult status;

	/* A promised VP9 on a decode family; the family without the decode flag keeps nothing. */
	physical_reset(VK_FALSE, VK_TRUE, 0x8U, 0x8U);
	CHECK(physical_video_promised(&physical) == VK_TRUE);
	status = physical_load_video(&physical);
	CHECK(status == VK_SUCCESS);
	CHECK(physical.queue_video_operations[0] == 0x8U && physical.queue_video_operations[1] == 0U);
	CHECK(physical.supported_extensions == (VULKAN_DEVICE_SYNCHRONIZATION2 | VULKAN_DEVICE_VIDEO_QUEUE |
						VULKAN_DEVICE_VIDEO_DECODE_QUEUE | VULKAN_DEVICE_VIDEO_DECODE_VP9));
	CHECK(names_vp9() == VK_TRUE);
	CHECK(feature_vp9() == VK_TRUE);

	/* Not promised: a family's VP9 word is dropped and H.264 alone is offered. */
	physical_reset(VK_TRUE, VK_FALSE, 0x9U, 0U);
	status = physical_load_video(&physical);
	CHECK(status == VK_SUCCESS);
	CHECK(physical.queue_video_operations[0] == 0x1U);
	CHECK((physical.supported_extensions & VULKAN_DEVICE_VIDEO_DECODE_VP9) == 0);
	CHECK(names_vp9() == VK_FALSE);
	CHECK(feature_vp9() == VK_FALSE);

	/* Promised but no family performs it: no video coding at all. */
	physical_reset(VK_FALSE, VK_TRUE, 0U, 0x8U);
	status = physical_load_video(&physical);
	CHECK(status == VK_SUCCESS);
	CHECK(physical.supported_extensions == 0);
	CHECK((families[0].queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) == 0);
	CHECK(names_vp9() == VK_FALSE);
}

/* A device is refused what the physical device does not offer, and the extension needs the decode queue. */
static void
test_device(void)
{
	static const char *const all[] = {
		"VK_KHR_synchronization2", "VK_KHR_video_queue", "VK_KHR_video_decode_queue", "VK_KHR_video_decode_vp9"
	};
	static const char *const no_queue[] = {
		"VK_KHR_synchronization2", "VK_KHR_video_queue", "VK_KHR_video_decode_vp9"
	};
	VkBool32 yes;
	VkBool32 no;

	yes = VK_TRUE;
	no = VK_FALSE;
	physical_reset(VK_FALSE, VK_TRUE, 0x8U, 0U);
	CHECK(physical_load_video(&physical) == VK_SUCCESS);
	CHECK(validate(all, 4, NULL) == VK_SUCCESS);
	CHECK(validate(all, 4, &yes) == VK_SUCCESS);
	CHECK(validate(NULL, 0, &yes) == VK_SUCCESS);
	CHECK(validate(no_queue, 3, NULL) == VK_ERROR_EXTENSION_NOT_PRESENT);

	physical_reset(VK_TRUE, VK_FALSE, 0x1U, 0U);
	CHECK(physical_load_video(&physical) == VK_SUCCESS);
	CHECK(validate(all, 4, NULL) == VK_ERROR_EXTENSION_NOT_PRESENT);
	CHECK(validate(NULL, 0, &yes) == VK_ERROR_FEATURE_NOT_PRESENT);
	CHECK(validate(NULL, 0, &no) == VK_SUCCESS);
}

int
main(void)
{
	test_offer();
	test_device();

	printf("vulkan-video-vp9-host-device: %u checks, %u failures: %s\n", check_count, failure_count,
	       failure_count == 0 ? "PASS" : "FAIL");
	return failure_count == 0 ? 0 : 1;
}
