/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for what libmedia's Vulkan Video runtime gives Vulkan: the
 * records of one H.264, one H.265 and one VP9 picture's decode, the
 * bitstream bytes it copies, the session and capability admission,
 * references of which one picture uses fewer than are kept, references of
 * sizes of their own, the VP9 jobs it refuses and the devices it does not
 * take for VP9.
 *
 * The runtime's source is included, the context is made by hand, and the
 * dispatch table holds functions of this file that copy what they were
 * given.  No Vulkan library is loaded: the runtime's two calls of the
 * loader are renamed to functions of this file, which hand out the fakes by
 * name where the VP9 limits are asked.
 */

/* The loader of the test in the place of the system's. */
#define media_os_vulkan_open test_vulkan_open
#define media_os_library_symbol test_library_symbol

#include "userland/desktop/libmedia/video/vkvideo-runtime.c"

#include <stdio.h>

/* A handle of a number: the runtime only hands handles back. */
#define TEST_HANDLE(type, number) ((type)(uintptr_t)(number))

/* The slots of the sessions the tests make. */
#define TEST_SLOTS		5U

/* The device's alignment of a bitstream range. */
#define TEST_ALIGNMENT		64U

/* The most slot records one call is expected to carry. */
#define TEST_RECORDS		8U

/* One picture resource as a call gave it. */
struct test_resource {
	int present;
	VkStructureType type;
	const void *next;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t layer;
	VkImageView view;
};

/* One reference slot as a call gave it: the codec record chained to it, and its picture. */
struct test_slot {
	VkStructureType type;
	int chained;
	VkStructureType next_type;
	const void *std_info;
	int32_t index;
	struct test_resource resource;
};

/* What the fake dispatch saw since the last setup. */
struct test_seen {
	unsigned begins;
	VkVideoSessionKHR begin_session;
	VkVideoSessionParametersKHR begin_parameters;
	uint32_t begin_count;
	struct test_slot begin_slots[TEST_RECORDS];
	unsigned controls;
	VkVideoCodingControlFlagsKHR control_flags;
	unsigned decodes;
	VkStructureType decode_type;
	VkStructureType picture_type;
	const void *std_picture;
	uint32_t slice_count;
	uint32_t slice_offsets[TEST_RECORDS];
	VkBuffer source;
	VkDeviceSize source_offset;
	VkDeviceSize source_range;
	struct test_resource destination;
	struct test_slot setup;
	uint32_t reference_count;
	struct test_slot references[TEST_RECORDS];
	unsigned ends;
	unsigned submits;
	VkQueue submit_queue[2];
	VkFence submit_fence[2];
	unsigned sessions;
	VkVideoSessionCreateInfoKHR session;
	VkExtensionProperties session_header;
	int32_t names[VK_MAX_VIDEO_VP9_REFERENCES_PER_FRAME_KHR];
	uint32_t uncompressed_offset;
	uint32_t compressed_offset;
	uint32_t tiles_offset;
	VkStructureType capability_types[2];
	unsigned queried_vp9;
	unsigned devices;
	VkStructureType device_chain[2];
	uint32_t device_extensions;
	int device_has_vp9_extension;
	unsigned instances;
	unsigned instances_destroyed;
	unsigned devices_destroyed;
	unsigned unexpected;
};

/* What the device answers the queries with. */
struct test_device {
	uint32_t max_slots;
	uint32_t max_references;
	StdVideoVP9Level max_vp9_level;
	const char *decode_extension;
	VkBool32 vp9_feature;
	int makes_device;
};

static void check(int passed, const char *what);
static void setup_runtime(struct vkvideo_runtime *video, unsigned codec);
static void copy_resource(struct test_resource *seen, const VkVideoPictureResourceInfoKHR *resource);
static void copy_slot(struct test_slot *seen, const VkVideoReferenceSlotInfoKHR *slot);
static void check_resource(const struct test_resource *seen, uint32_t slot, uint32_t width, uint32_t height, const char *what);
static void check_decode(unsigned codec);
static void check_oversize(void);
static void check_session(unsigned codec);
static void check_capabilities(unsigned codec);
static void check_active_references(void);
static void check_extents(void);
static void check_no_start_code(void);
static void fill_h264_job(struct vkvideo_job *job);
static void fill_vp9_job(struct vkvideo_job *job, const StdVideoDecodeVP9PictureInfo *picture);
static void check_vp9_context(void);
static void check_vp9_decode(void);
static void check_vp9_refused(void);
static void check_refusal(const struct vkvideo_job *job, const char *what);
static void check_devices(void);
static void check_limits(void);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fake_instance_proc(VkInstance instance, const char *name);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fake_device_proc(VkDevice device, const char *name);
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_instance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator, VkInstance *instance);
static VKAPI_ATTR void VKAPI_CALL fake_destroy_instance(VkInstance instance, const VkAllocationCallbacks *allocator);
static VKAPI_ATTR void VKAPI_CALL fake_destroy_device(VkDevice device, const VkAllocationCallbacks *allocator);
static VKAPI_ATTR VkResult VKAPI_CALL fake_wait_idle(VkDevice device);
static VKAPI_ATTR void VKAPI_CALL fake_get_queue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue);
static VKAPI_ATTR void VKAPI_CALL fake_memory_properties(VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties *memory);
static VKAPI_ATTR void VKAPI_CALL fake_unexpected(void);
static int probe_device(unsigned codec, const char *decode_extension, VkBool32 vp9_feature);
static VKAPI_ATTR VkResult VKAPI_CALL fake_devices(VkInstance instance, uint32_t *count, VkPhysicalDevice *devices);
static VKAPI_ATTR void VKAPI_CALL fake_properties(VkPhysicalDevice physical, VkPhysicalDeviceProperties *properties);
static VKAPI_ATTR void VKAPI_CALL fake_families(VkPhysicalDevice physical, uint32_t *count, VkQueueFamilyProperties2 *families);
static VKAPI_ATTR VkResult VKAPI_CALL fake_extensions(VkPhysicalDevice physical, const char *layer, uint32_t *count, VkExtensionProperties *properties);
static VKAPI_ATTR void VKAPI_CALL fake_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures2 *features);
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *allocator, VkDevice *device);
static VKAPI_ATTR VkResult VKAPI_CALL fake_begin_command(VkCommandBuffer command, const VkCommandBufferBeginInfo *info);
static VKAPI_ATTR VkResult VKAPI_CALL fake_end_command(VkCommandBuffer command);
static VKAPI_ATTR void VKAPI_CALL fake_barrier(VkCommandBuffer command, const VkDependencyInfo *dependency);
static VKAPI_ATTR void VKAPI_CALL fake_begin_coding(VkCommandBuffer command, const VkVideoBeginCodingInfoKHR *info);
static VKAPI_ATTR void VKAPI_CALL fake_control(VkCommandBuffer command, const VkVideoCodingControlInfoKHR *info);
static VKAPI_ATTR void VKAPI_CALL fake_decode(VkCommandBuffer command, const VkVideoDecodeInfoKHR *info);
static VKAPI_ATTR void VKAPI_CALL fake_end_coding(VkCommandBuffer command, const VkVideoEndCodingInfoKHR *info);
static VKAPI_ATTR void VKAPI_CALL fake_copy(VkCommandBuffer command, VkImage image, VkImageLayout layout, VkBuffer buffer, uint32_t count, const VkBufferImageCopy *copies);
static VKAPI_ATTR VkResult VKAPI_CALL fake_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_session(VkDevice device, const VkVideoSessionCreateInfoKHR *info, const VkAllocationCallbacks *allocator, VkVideoSessionKHR *session);
static VKAPI_ATTR VkResult VKAPI_CALL fake_requirements(VkDevice device, VkVideoSessionKHR session, uint32_t *count, VkVideoSessionMemoryRequirementsKHR *requirements);
static VKAPI_ATTR VkResult VKAPI_CALL fake_bind_session(VkDevice device, VkVideoSessionKHR session, uint32_t count, const VkBindVideoSessionMemoryInfoKHR *binds);
static VKAPI_ATTR VkResult VKAPI_CALL fake_video_capabilities(VkPhysicalDevice physical, const VkVideoProfileInfoKHR *profile, VkVideoCapabilitiesKHR *capabilities);
static VKAPI_ATTR VkResult VKAPI_CALL fake_formats(VkPhysicalDevice physical, const VkPhysicalDeviceVideoFormatInfoKHR *info, uint32_t *count, VkVideoFormatPropertiesKHR *formats);

/* The number of checks that failed so far; main reports it. */
static int failures;

/* What the fake dispatch saw; setup_runtime empties it. */
static struct test_seen seen;

/* The device's limits for the capability query, set before each one. */
static struct test_device device_limits;

/* The mapped source buffer of the runtime's one submission. */
static uint8_t source_map[4096];

/* The sample access unit the jobs take their slices from. */
static uint8_t stream_data[64];

/* Runs every check and reports whether all passed. */
int
main(void)
{
	unsigned index;

	/* Bytes that differ from each other, so that a misplaced copy shows. */
	for (index = 0U; index < sizeof(stream_data); index++)
		stream_data[index] = (uint8_t)(0x40U + index);

	/* The decode records and the bytes. */
	check_decode(VKVIDEO_H264);
	check_decode(VKVIDEO_H265);
	check_oversize();

	/* The session and the capability admission. */
	check_session(VKVIDEO_H264);
	check_session(VKVIDEO_H265);
	check_capabilities(VKVIDEO_H264);
	check_capabilities(VKVIDEO_H265);

	/* References of one picture apart from those kept, sizes of their own, and no start code. */
	check_active_references();
	check_extents();
	check_no_start_code();

	/* VP9: its context, its decode, the jobs refused and the devices taken. */
	check_vp9_context();
	check_vp9_decode();
	check_vp9_refused();
	check_devices();
	check_limits();

	/* Reports what failed. */
	if (failures != 0) {
		printf("media-vkvideo-runtime: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("media-vkvideo-runtime: every check passed\n");
	return 0;
}

/* Counts and prints a check that failed. */
static void
check(
	int passed,
	const char *what)
{
	/* A passed check says nothing. */
	if (passed)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Makes a context of TEST_SLOTS slots and one submission, as an opened one stands, over the fake dispatch. */
static void
setup_runtime(
	struct vkvideo_runtime *video,
	unsigned codec)
{
	uint32_t slot;

	/* Nothing seen yet, and a context with nothing. */
	memset(&seen, 0, sizeof(seen));
	memset(video, 0, sizeof(*video));
	video->unseen_before_us = INT64_MIN;

	/* The fake entry points. */
	video->fn.vkBeginCommandBuffer = fake_begin_command;
	video->fn.vkEndCommandBuffer = fake_end_command;
	video->fn.vkCmdPipelineBarrier2KHR = fake_barrier;
	video->fn.vkCmdBeginVideoCodingKHR = fake_begin_coding;
	video->fn.vkCmdControlVideoCodingKHR = fake_control;
	video->fn.vkCmdDecodeVideoKHR = fake_decode;
	video->fn.vkCmdEndVideoCodingKHR = fake_end_coding;
	video->fn.vkCmdCopyImageToBuffer = fake_copy;
	video->fn.vkQueueSubmit = fake_submit;
	video->fn.vkCreateVideoSessionKHR = fake_create_session;
	video->fn.vkGetVideoSessionMemoryRequirementsKHR = fake_requirements;
	video->fn.vkBindVideoSessionMemoryKHR = fake_bind_session;
	video->fn.vkGetPhysicalDeviceVideoCapabilitiesKHR = fake_video_capabilities;
	video->fn.vkGetPhysicalDeviceVideoFormatPropertiesKHR = fake_formats;
	video->fn.vkEnumeratePhysicalDevices = fake_devices;
	video->fn.vkGetPhysicalDeviceProperties = fake_properties;
	video->fn.vkGetPhysicalDeviceQueueFamilyProperties2KHR = fake_families;
	video->fn.vkEnumerateDeviceExtensionProperties = fake_extensions;
	video->fn.vkGetPhysicalDeviceFeatures2KHR = fake_features;
	video->fn.vkCreateDevice = fake_create_device;

	/* The device, its queues and the session's objects. */
	video->device = TEST_HANDLE(VkDevice, 0x11U);
	video->queue = TEST_HANDLE(VkQueue, 0x12U);
	video->transfer_queue = TEST_HANDLE(VkQueue, 0x13U);
	video->session = TEST_HANDLE(VkVideoSessionKHR, 0x14U);
	video->parameters = TEST_HANDLE(VkVideoSessionParametersKHR, 0x15U);
	video->codec = codec;
	video->extent.width = 128U;
	video->extent.height = 96U;
	video->capabilities.minBitstreamBufferSizeAlignment = TEST_ALIGNMENT;

	/* Four references and the written picture, one submission read back at once. */
	video->max_references = TEST_SLOTS - 1U;
	video->slots = TEST_SLOTS;
	video->flights = 1U;
	video->initialized = 1;
#ifdef TEST_ACTIVE_REFERENCES
	video->active_references = video->max_references;
#endif

	/* The slots' images. */
	for (slot = 0U; slot < video->slots; slot++) {
		video->image[slot] = TEST_HANDLE(VkImage, 0x100U + slot);
		video->view[slot] = TEST_HANDLE(VkImageView, 0x200U + slot);
	}

	/* The submission's buffers. */
	video->flight[0].buffer = TEST_HANDLE(VkBuffer, 0x300U);
	video->flight[0].buffer_map = source_map;
	video->flight[0].buffer_size = sizeof(source_map);
	video->flight[0].buffer_coherent = 1;
	video->flight[0].readback = TEST_HANDLE(VkBuffer, 0x301U);
	video->flight[0].command = TEST_HANDLE(VkCommandBuffer, 0x302U);
	video->flight[0].transfer_command = TEST_HANDLE(VkCommandBuffer, 0x303U);
	video->flight[0].decoded = TEST_HANDLE(VkSemaphore, 0x304U);
	video->flight[0].fence = TEST_HANDLE(VkFence, 0x305U);
}

/* Copies a picture resource (NULL is kept as absent). */
static void
copy_resource(
	struct test_resource *kept,
	const VkVideoPictureResourceInfoKHR *resource)
{
	/* No picture. */
	memset(kept, 0, sizeof(*kept));
	if (resource == NULL)
		return;

	/* Every field of the record. */
	kept->present = 1;
	kept->type = resource->sType;
	kept->next = resource->pNext;
	kept->x = resource->codedOffset.x;
	kept->y = resource->codedOffset.y;
	kept->width = resource->codedExtent.width;
	kept->height = resource->codedExtent.height;
	kept->layer = resource->baseArrayLayer;
	kept->view = resource->imageViewBinding;
}

/* Copies a reference slot with the codec record chained to it. */
static void
copy_slot(
	struct test_slot *kept,
	const VkVideoReferenceSlotInfoKHR *slot)
{
	const VkVideoDecodeH264DpbSlotInfoKHR *h264;
	const VkVideoDecodeH265DpbSlotInfoKHR *h265;
	const VkBaseInStructure *next;

	/* The slot and its picture. */
	memset(kept, 0, sizeof(*kept));
	kept->type = slot->sType;
	kept->index = slot->slotIndex;
	copy_resource(&kept->resource, slot->pPictureResource);

	/* The chained record, if any. */
	next = slot->pNext;
	if (next == NULL)
		return;
	kept->chained = 1;
	kept->next_type = next->sType;
	if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR) {
		h264 = slot->pNext;
		kept->std_info = h264->pStdReferenceInfo;
	} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR) {
		h265 = slot->pNext;
		kept->std_info = h265->pStdReferenceInfo;
	}
}

/* Checks that a kept picture is slot's image at a coded size. */
static void
check_resource(
	const struct test_resource *kept,
	uint32_t slot,
	uint32_t width,
	uint32_t height,
	const char *what)
{
	/* The whole record. */
	check(kept->present == 1, what);
	check(kept->type == VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, what);
	check(kept->next == NULL, what);
	check(kept->x == 0 && kept->y == 0, what);
	check(kept->width == width && kept->height == height, what);
	check(kept->layer == 0U, what);
	check(kept->view == TEST_HANDLE(VkImageView, 0x200U + slot), what);
}

/*
 * Checks one picture of two slices, two references and one deactivated
 * slot: the bytes copied to the source buffer and every record given to
 * the coding scope and the decode.
 */
static void
check_decode(
	unsigned codec)
{
	static const size_t slice_offsets[2] = { 4U, 20U };
	static const size_t slice_sizes[2] = { 5U, 7U };
	static const int32_t references[2] = { 0, 1 };
	static const int32_t deactivate[1] = { 3 };
	StdVideoDecodeH264ReferenceInfo h264_references[2];
	StdVideoDecodeH265ReferenceInfo h265_references[2];
	StdVideoDecodeH264ReferenceInfo h264_setup;
	StdVideoDecodeH265ReferenceInfo h265_setup;
	StdVideoDecodeH264PictureInfo h264_picture;
	StdVideoDecodeH265PictureInfo h265_picture;
	struct vkvideo_runtime video;
	struct vkvideo_job job;
	struct media_picture output;
	uint8_t expected[TEST_ALIGNMENT];
	VkStructureType slot_type;
	VkStructureType picture_type;
	const void *first_info;
	const void *second_info;
	const void *setup_info;
	const void *picture_info;
	uint32_t ticket;
	int error;

	/* The codec's records and record types. */
	memset(&h264_references, 0, sizeof(h264_references));
	memset(&h265_references, 0, sizeof(h265_references));
	memset(&h264_setup, 0, sizeof(h264_setup));
	memset(&h265_setup, 0, sizeof(h265_setup));
	memset(&h264_picture, 0, sizeof(h264_picture));
	memset(&h265_picture, 0, sizeof(h265_picture));
	setup_runtime(&video, codec);
	memset(&job, 0, sizeof(job));
	if (codec == VKVIDEO_H265) {
		slot_type = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR;
		picture_type = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR;
		job.reference_info = h265_references;
		first_info = &h265_references[0];
		second_info = &h265_references[1];
		setup_info = &h265_setup;
		picture_info = &h265_picture;
		job.reset = 1;
	} else {
		slot_type = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR;
		picture_type = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR;
		job.reference_info = h264_references;
		first_info = &h264_references[0];
		second_info = &h264_references[1];
		setup_info = &h264_setup;
		picture_info = &h264_picture;
	}

	/* The job: two slices into slot 2, referencing slots 0 and 1, dropping slot 3. */
	job.data = stream_data;
	job.slice_count = 2U;
	job.slice_offsets = slice_offsets;
	job.slice_sizes = slice_sizes;
	job.setup = 2;
	job.reference_count = 2U;
	job.references = references;
	job.deactivate_count = 1U;
	job.deactivate = deactivate;
	job.setup_info = setup_info;
	job.picture_info = picture_info;
	job.width = 112U;
	job.height = 80U;
	memset(source_map, 0xaa, sizeof(source_map));
	memset(&output, 0, sizeof(output));

	/* The picture is submitted as the first one. */
	error = vkvideo_submit(&video, &job, &output, &ticket);
	check(error == 0, "submit succeeds");
	check(ticket == 1U, "the ticket is 1");

	/*
	 * Each slice is a start code of three bytes and its bytes; 8 + 10 = 18
	 * bytes are padded with zeros to the alignment of 64.
	 */
	memset(expected, 0, sizeof(expected));
	expected[2] = 1U;
	memcpy(expected + 3, stream_data + 4, 5U);
	expected[10] = 1U;
	memcpy(expected + 11, stream_data + 20, 7U);
	check(memcmp(source_map, expected, sizeof(expected)) == 0, "the source bytes");
	check(source_map[TEST_ALIGNMENT] == 0xaaU, "nothing past the aligned range");

	/* The scope: the references, the dropped slot with no picture, the written picture with no slot. */
	check(seen.begins == 1U, "one scope begins");
	check(seen.begin_session == video.session, "the scope's session");
	check(seen.begin_parameters == video.parameters, "the scope's parameters");
	check(seen.begin_count == 4U, "the scope's slot count");
	check(seen.begin_slots[0].index == 0, "scope slot 0");
	check_resource(&seen.begin_slots[0].resource, 0U, 112U, 80U, "scope picture 0");
	check(seen.begin_slots[1].index == 1, "scope slot 1");
	check_resource(&seen.begin_slots[1].resource, 1U, 112U, 80U, "scope picture 1");
	check(seen.begin_slots[2].index == 3, "scope dropped slot");
	check(seen.begin_slots[2].resource.present == 0, "the dropped slot has no picture");
	check(seen.begin_slots[3].index == -1, "scope written picture");
	check_resource(&seen.begin_slots[3].resource, 2U, 112U, 80U, "scope written picture's resource");
	check(seen.begin_slots[0].type == VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, "scope slot type");
	check(seen.begin_slots[0].chained == 0, "a scope slot has no record");

	/* The reset is recorded only when the job asks for it. */
	check(seen.controls == (codec == VKVIDEO_H265 ? 1U : 0U), "the reset");
	if (codec == VKVIDEO_H265)
		check(seen.control_flags == VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR, "the reset's flags");

	/* The decode and the codec's picture record. */
	check(seen.decodes == 1U, "one decode");
	check(seen.decode_type == VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR, "the decode's type");
	check(seen.picture_type == picture_type, "the picture record's type");
	check(seen.std_picture == picture_info, "the picture record");
	check(seen.slice_count == 2U, "the slice count");
	check(seen.slice_offsets[0] == 0U && seen.slice_offsets[1] == 8U, "the slice offsets");
	check(seen.source == video.flight[0].buffer, "the source buffer");
	check(seen.source_offset == 0U, "the source offset");
	check(seen.source_range == 64U, "the source range");
	check_resource(&seen.destination, 2U, 112U, 80U, "the destination");

	/* The written slot. */
	check(seen.setup.type == VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, "setup type");
	check(seen.setup.index == 2, "setup slot");
	check(seen.setup.chained == 1 && seen.setup.next_type == slot_type, "setup record type");
	check(seen.setup.std_info == setup_info, "setup record");
	check_resource(&seen.setup.resource, 2U, 112U, 80U, "setup picture");

	/* The references. */
	check(seen.reference_count == 2U, "the reference count");
	check(seen.references[0].index == 0, "reference 0 slot");
	check(seen.references[1].index == 1, "reference 1 slot");
	check(seen.references[0].chained == 1 && seen.references[0].next_type == slot_type, "reference 0 record type");
	check(seen.references[1].chained == 1 && seen.references[1].next_type == slot_type, "reference 1 record type");
	check(seen.references[0].std_info == first_info, "reference 0 record");
	check(seen.references[1].std_info == second_info, "reference 1 record");
	check_resource(&seen.references[0].resource, 0U, 112U, 80U, "reference 0 picture");
	check_resource(&seen.references[1].resource, 1U, 112U, 80U, "reference 1 picture");

	/* The scope ends, and the decode and then its readback are submitted. */
	check(seen.ends == 1U, "one scope ends");
	check(seen.submits == 2U, "two submissions");
	check(seen.submit_queue[0] == video.queue && seen.submit_fence[0] == VK_NULL_HANDLE, "the decode's queue");
	check(seen.submit_queue[1] == video.transfer_queue && seen.submit_fence[1] == video.flight[0].fence, "the readback's queue and fence");
}

/* Checks that an access unit past the most bytes is refused before anything is written. */
static void
check_oversize(void)
{
	static const size_t offsets[2] = { 0U, 0U };
	size_t sizes[2];
	struct vkvideo_runtime video;
	struct vkvideo_job job;
	struct media_picture output;
	uint32_t ticket;
	int error;

	/* One slice whose start code and bytes pass the most bytes. */
	setup_runtime(&video, VKVIDEO_H264);
	memset(&job, 0, sizeof(job));
	sizes[0] = VKVIDEO_SOURCE_MAX - 2U;
	job.data = stream_data;
	job.slice_count = 1U;
	job.slice_offsets = offsets;
	job.slice_sizes = sizes;
	job.setup = 0;
	memset(source_map, 0xaa, sizeof(source_map));
	error = vkvideo_submit(&video, &job, &output, &ticket);
	check(error == EINVAL, "a slice past the most bytes");

	/* A first slice that fills the most bytes, then a second one. */
	setup_runtime(&video, VKVIDEO_H264);
	sizes[0] = VKVIDEO_SOURCE_MAX - 3U;
	sizes[1] = 1U;
	job.slice_count = 2U;
	error = vkvideo_submit(&video, &job, &output, &ticket);
	check(error == EINVAL, "two slices past the most bytes");
	check(source_map[0] == 0xaaU, "nothing is written");
	check(seen.decodes == 0U && seen.submits == 0U, "nothing is submitted");
}

/* Checks what the session is made with. */
static void
check_session(
	unsigned codec)
{
	struct vkvideo_runtime video;
	const char *name;
	uint32_t version;
	int error;

	/* The codec's header. */
	name = VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_EXTENSION_NAME;
	version = VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_SPEC_VERSION;
	if (codec == VKVIDEO_H265) {
		name = VK_STD_VULKAN_VIDEO_CODEC_H265_DECODE_EXTENSION_NAME;
		version = VK_STD_VULKAN_VIDEO_CODEC_H265_DECODE_SPEC_VERSION;
	}

	/* The session of five slots, four of them used by one picture at most. */
	setup_runtime(&video, codec);
	video.family = 1U;
	error = vkvideo_session(&video);
	check(error == 0, "the session");
	check(seen.sessions == 1U, "one session");
	check(seen.session.queueFamilyIndex == 1U, "the session's family");
	check(seen.session.pVideoProfile == &video.profile, "the session's profile");
	check(seen.session.pictureFormat == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, "the picture format");
	check(seen.session.referencePictureFormat == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, "the reference format");
	check(seen.session.maxCodedExtent.width == 128U && seen.session.maxCodedExtent.height == 96U, "the coded extent");
	check(seen.session.maxDpbSlots == 5U, "the slots");
	check(seen.session.maxActiveReferencePictures == 4U, "the references of one picture");
	check(strcmp(seen.session_header.extensionName, name) == 0, "the header's name");
	check(seen.session_header.specVersion == version, "the header's version");
}

/* Checks that the device's limits on references and slots are applied. */
static void
check_capabilities(
	unsigned codec)
{
	struct vkvideo_runtime video;
	int error;

	/* Four references are more than three. */
	setup_runtime(&video, codec);
	video.level = 1U;
	device_limits.max_slots = 17U;
	device_limits.max_references = 3U;
	error = vkvideo_capabilities(&video);
	check(error == ENOTSUP, "too many references for the device");

	/* Four are not more than four; five slots. */
	setup_runtime(&video, codec);
	video.level = 1U;
	device_limits.max_references = 4U;
	error = vkvideo_capabilities(&video);
	check(error == 0, "the references the device takes");
	check(video.slots == 5U, "the references and the written picture");

	/* Five slots are more than four. */
	setup_runtime(&video, codec);
	video.level = 1U;
	device_limits.max_slots = 4U;
	error = vkvideo_capabilities(&video);
	check(error == ENOTSUP, "too many slots for the device");
}

/* Checks a shape whose one picture uses fewer references than the context keeps. */
static void
check_active_references(void)
{
	struct vkvideo_runtime video;
	struct vkvideo_shape shape;
	int error;

	/* Eight references kept, three used by one picture. */
	memset(&shape, 0, sizeof(shape));
	shape.codec = VKVIDEO_H264;
	shape.level = 1U;
	shape.width = 128U;
	shape.height = 96U;
	shape.references = 8U;
	shape.active = 3U;
	setup_runtime(&video, VKVIDEO_H264);
	vkvideo_sizes(&video, &shape);
	check(video.max_references == 8U, "the references kept");
	check(video.active_references == 3U, "the references of one picture");
	check(video.slots == 9U, "the slots are the kept ones and the written one");

	/* A device that takes three references a picture takes it. */
	device_limits.max_slots = 17U;
	device_limits.max_references = 3U;
	error = vkvideo_capabilities(&video);
	check(error == 0, "three references a picture are admitted");
	check(video.slots == 9U, "the slots after admission");

	/* The session has nine slots and three references a picture. */
	error = vkvideo_session(&video);
	check(error == 0, "the session of fewer active references");
	check(seen.session.maxDpbSlots == 9U, "the session's slots");
	check(seen.session.maxActiveReferencePictures == 3U, "the session's references of one picture");

	/* A device that takes two does not. */
	setup_runtime(&video, VKVIDEO_H264);
	vkvideo_sizes(&video, &shape);
	device_limits.max_references = 2U;
	error = vkvideo_capabilities(&video);
	check(error == ENOTSUP, "fewer references a picture than the shape uses");

	/* A shape that names none uses every reference kept. */
	shape.active = 0U;
	setup_runtime(&video, VKVIDEO_H264);
	vkvideo_sizes(&video, &shape);
	check(video.active_references == 8U, "no number named: every reference kept");
}

/* Makes the H.264 job of check_decode without records: two references, one dropped slot, slot 2 written. */
static void
fill_h264_job(
	struct vkvideo_job *job)
{
	static const size_t slice_offsets[2] = { 4U, 20U };
	static const size_t slice_sizes[2] = { 5U, 7U };
	static const int32_t references[2] = { 0, 1 };
	static const int32_t deactivate[1] = { 3 };
	static const StdVideoDecodeH264ReferenceInfo records[2];
	static const StdVideoDecodeH264ReferenceInfo setup_record;
	static const StdVideoDecodeH264PictureInfo picture_record;

	/* The fields every check of a job shares. */
	memset(job, 0, sizeof(*job));
	job->data = stream_data;
	job->slice_count = 2U;
	job->slice_offsets = slice_offsets;
	job->slice_sizes = slice_sizes;
	job->setup = 2;
	job->reference_count = 2U;
	job->references = references;
	job->reference_info = records;
	job->deactivate_count = 1U;
	job->deactivate = deactivate;
	job->setup_info = &setup_record;
	job->picture_info = &picture_record;
	job->width = 112U;
	job->height = 80U;
}

/* Checks that references of sizes of their own are bound at them, and that the written picture is not. */
static void
check_extents(void)
{
	struct vkvideo_extent extents[TEST_SLOTS];
	struct vkvideo_extent bad[4];
	struct vkvideo_runtime video;
	struct vkvideo_job job;
	struct media_picture output;
	uint32_t ticket;
	unsigned index;
	int error;

	/* Slot 0 and 1 are referenced; slot 2 is written and its entry is not used; the others are not looked at. */
	memset(extents, 0, sizeof(extents));
	extents[0].width = 64U;
	extents[0].height = 48U;
	extents[1].width = 128U;
	extents[1].height = 96U;
	extents[2].width = 32U;
	extents[2].height = 32U;
	setup_runtime(&video, VKVIDEO_H264);
	fill_h264_job(&job);
	job.extents = extents;
	memset(&output, 0, sizeof(output));
	error = vkvideo_submit(&video, &job, &output, &ticket);
	check(error == 0, "submit with sizes of their own");
	check_resource(&seen.begin_slots[0].resource, 0U, 64U, 48U, "scope reference 0 at its size");
	check_resource(&seen.begin_slots[1].resource, 1U, 128U, 96U, "scope reference 1 at its size");
	check_resource(&seen.begin_slots[3].resource, 2U, 112U, 80U, "scope written picture at the job's size");
	check_resource(&seen.references[0].resource, 0U, 64U, 48U, "decode reference 0 at its size");
	check_resource(&seen.references[1].resource, 1U, 128U, 96U, "decode reference 1 at its size");
	check_resource(&seen.setup.resource, 2U, 112U, 80U, "setup at the job's size");
	check_resource(&seen.destination, 2U, 112U, 80U, "destination at the job's size");

	/* A referenced slot of no size, or larger than the session's, is refused. */
	bad[0].width = 0U;
	bad[0].height = 48U;
	bad[1].width = 64U;
	bad[1].height = 0U;
	bad[2].width = 129U;
	bad[2].height = 48U;
	bad[3].width = 64U;
	bad[3].height = 97U;
	for (index = 0U; index < 4U; index++) {
		extents[1] = bad[index];
		setup_runtime(&video, VKVIDEO_H264);
		fill_h264_job(&job);
		job.extents = extents;
		error = vkvideo_submit(&video, &job, &output, &ticket);
		check(error == EINVAL, "a reference's size outside the session's");
		check(seen.begins == 0U && seen.submits == 0U, "nothing is recorded or submitted");
	}
}

/* Checks that a VP9 frame's bytes are copied without a start code. */
static void
check_no_start_code(void)
{
	struct vkvideo_runtime video;
	struct vkvideo_job job;
	struct media_picture output;
	uint8_t expected[TEST_ALIGNMENT];
	size_t offset[1];
	size_t size[1];
	uint32_t ticket;
	int error;

	/* One frame of five bytes, padded with zeros to the alignment. */
	setup_runtime(&video, VKVIDEO_VP9);
	fill_h264_job(&job);
	offset[0] = 4U;
	size[0] = 5U;
	job.slice_count = 1U;
	job.slice_offsets = offset;
	job.slice_sizes = size;
	memset(source_map, 0xaa, sizeof(source_map));
	memset(&output, 0, sizeof(output));
	error = vkvideo_submit(&video, &job, &output, &ticket);
	check(error == 0, "submit of a frame without a start code");
	memset(expected, 0, sizeof(expected));
	memcpy(expected, stream_data + 4, 5U);
	check(memcmp(source_map, expected, sizeof(expected)) == 0, "the frame's bytes as they are");
	check(seen.source_range == TEST_ALIGNMENT, "the frame's range");
}

/* Makes a VP9 job: one frame of 40 bytes, references in slots 0 and 1, slot 2 written. */
static void
fill_vp9_job(
	struct vkvideo_job *job,
	const StdVideoDecodeVP9PictureInfo *picture)
{
	static const size_t offset[1] = { 4U };
	static const size_t size[1] = { 40U };
	static const int32_t references[2] = { 0, 1 };

	/* Last and golden are slots 1 and 0, altref is unused. */
	memset(job, 0, sizeof(*job));
	job->data = stream_data;
	job->slice_count = 1U;
	job->slice_offsets = offset;
	job->slice_sizes = size;
	job->setup = 2;
	job->reference_count = 2U;
	job->references = references;
	job->picture_info = picture;
	job->names[0] = 1;
	job->names[1] = 0;
	job->names[2] = -1;
	job->compressed_offset = 10U;
	job->tiles_offset = 20U;
	job->width = 112U;
	job->height = 80U;
}

/* Checks the VP9 profile and capability chains, the level and the session. */
static void
check_vp9_context(void)
{
	struct vkvideo_runtime video;
	int error;

	/* The profile: VP9's record, 8-bit 4:2:0, and the list of it. */
	setup_runtime(&video, VKVIDEO_VP9);
	vkvideo_profile(&video, STD_VIDEO_VP9_PROFILE_0);
	check(video.profile.sType == VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, "the profile's type");
	check(video.profile.pNext == &video.vp9_profile, "the profile chains VP9's record");
	check(video.vp9_profile.sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR, "VP9's record type");
	check(video.vp9_profile.stdProfile == STD_VIDEO_VP9_PROFILE_0, "profile 0");
	check(video.profile.videoCodecOperation == VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, "the VP9 decode operation");
	check(video.profile.lumaBitDepth == VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, "8 bits");
	check(video.profile_list.profileCount == 1U && video.profile_list.pProfiles == &video.profile, "the profile list");

	/* The H.264 and H.265 profiles keep their records. */
	setup_runtime(&video, VKVIDEO_H264);
	vkvideo_profile(&video, STD_VIDEO_H264_PROFILE_IDC_HIGH);
	check(video.profile.pNext == &video.h264_profile, "H.264 chains its record");
	check(video.h264_profile.pictureLayout == VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR, "H.264 is progressive");
	check(video.profile.videoCodecOperation == VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, "the H.264 operation");
	setup_runtime(&video, VKVIDEO_H265);
	vkvideo_profile(&video, STD_VIDEO_H265_PROFILE_IDC_MAIN);
	check(video.profile.pNext == &video.h265_profile, "H.265 chains its record");
	check(video.profile.videoCodecOperation == VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, "the H.265 operation");

	/* The capability chain, and a level of 1.0 (also an unknown one) is within the device's 5.1. */
	setup_runtime(&video, VKVIDEO_VP9);
	device_limits.max_slots = 17U;
	device_limits.max_references = 4U;
	device_limits.max_vp9_level = STD_VIDEO_VP9_LEVEL_5_1;
	video.level = STD_VIDEO_VP9_LEVEL_1_0;
	error = vkvideo_capabilities(&video);
	check(error == 0, "the VP9 profile is admitted");
	check(seen.capability_types[0] == VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR, "the decode capabilities");
	check(seen.capability_types[1] == VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR, "VP9's capabilities");

	/* A level above the device's is refused. */
	setup_runtime(&video, VKVIDEO_VP9);
	video.level = STD_VIDEO_VP9_LEVEL_5_2;
	error = vkvideo_capabilities(&video);
	check(error == ENOTSUP, "a VP9 level above the device's");

	/* The session names VP9's header. */
	setup_runtime(&video, VKVIDEO_VP9);
	error = vkvideo_session(&video);
	check(error == 0, "the VP9 session");
	check(strcmp(seen.session_header.extensionName, VK_STD_VULKAN_VIDEO_CODEC_VP9_DECODE_EXTENSION_NAME) == 0, "VP9's header name");
	check(seen.session_header.specVersion == VK_STD_VULKAN_VIDEO_CODEC_VP9_DECODE_SPEC_VERSION, "VP9's header version");
}

/* Checks one VP9 frame: its bytes without a start code, no parameters, no slot records and every field of its picture record. */
static void
check_vp9_decode(void)
{
	StdVideoDecodeVP9PictureInfo picture;
	struct vkvideo_extent extents[TEST_SLOTS];
	struct vkvideo_runtime video;
	struct vkvideo_job job;
	struct media_picture output;
	uint8_t expected[TEST_ALIGNMENT];
	uint32_t ticket;
	int error;

	/* The references have sizes of their own. */
	memset(&picture, 0, sizeof(picture));
	memset(extents, 0, sizeof(extents));
	extents[0].width = 64U;
	extents[0].height = 48U;
	extents[1].width = 96U;
	extents[1].height = 64U;

	/* A VP9 context has no parameters object. */
	setup_runtime(&video, VKVIDEO_VP9);
	video.parameters = VK_NULL_HANDLE;
	fill_vp9_job(&job, &picture);
	job.extents = extents;
	memset(source_map, 0xaa, sizeof(source_map));
	memset(&output, 0, sizeof(output));
	error = media_vkvideo_runtime_submit_vp9(&video, &job, &output, &ticket);
	check(error == 0, "a VP9 frame is submitted");
	check(ticket == 1U, "the VP9 ticket");

	/* The frame's 40 bytes, then zeros to the alignment. */
	memset(expected, 0, sizeof(expected));
	memcpy(expected, stream_data + 4, 40U);
	check(memcmp(source_map, expected, sizeof(expected)) == 0, "the VP9 source bytes");
	check(source_map[TEST_ALIGNMENT] == 0xaaU, "nothing past the VP9 range");
	check(seen.source_range == TEST_ALIGNMENT, "the VP9 range");

	/* The scope has no parameters. */
	check(seen.begins == 1U, "one VP9 scope");
	check(seen.begin_parameters == VK_NULL_HANDLE, "no parameters object");
	check(seen.begin_count == 3U, "the VP9 scope's slot count");

	/* The picture record: the names' slots and where the parts start. */
	check(seen.picture_type == VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR, "VP9's picture record type");
	check(seen.std_picture == &picture, "VP9's picture record");
	check(seen.names[0] == 1 && seen.names[1] == 0 && seen.names[2] == -1, "the reference names");
	check(seen.uncompressed_offset == 0U, "the uncompressed header starts the frame");
	check(seen.compressed_offset == 10U, "the compressed header's offset");
	check(seen.tiles_offset == 20U, "the tiles' offset");

	/* No slot records, the references at their own sizes, the written one at the job's. */
	check(seen.reference_count == 2U, "the VP9 reference count");
	check(seen.references[0].chained == 0 && seen.references[1].chained == 0, "a VP9 reference has no record");
	check(seen.references[0].index == 0 && seen.references[1].index == 1, "the VP9 reference slots");
	check_resource(&seen.references[0].resource, 0U, 64U, 48U, "VP9 reference 0");
	check_resource(&seen.references[1].resource, 1U, 96U, 64U, "VP9 reference 1");
	check(seen.setup.chained == 0, "the VP9 setup slot has no record");
	check(seen.setup.index == 2, "the VP9 setup slot");
	check_resource(&seen.destination, 2U, 112U, 80U, "the VP9 destination");

	/* A key frame has no references and names none. */
	setup_runtime(&video, VKVIDEO_VP9);
	fill_vp9_job(&job, &picture);
	job.reference_count = 0U;
	job.names[0] = -1;
	job.names[1] = -1;
	error = media_vkvideo_runtime_submit_vp9(&video, &job, &output, &ticket);
	check(error == 0, "a frame without references");
	check(seen.names[0] == -1 && seen.names[1] == -1 && seen.names[2] == -1, "no reference names");
}

/* Checks that a refused job is neither recorded nor submitted. */
static void
check_refusal(
	const struct vkvideo_job *job,
	const char *what)
{
	struct vkvideo_runtime video;
	struct media_picture output;
	uint32_t ticket;
	int error;

	/* A fresh VP9 context for each job. */
	setup_runtime(&video, VKVIDEO_VP9);
	memset(&output, 0, sizeof(output));
	error = media_vkvideo_runtime_submit_vp9(&video, job, &output, &ticket);
	check(error == EINVAL, what);
	check(seen.begins == 0U && seen.submits == 0U, what);
}

/* Checks every VP9 job the runtime refuses, one fault at a time. */
static void
check_vp9_refused(void)
{
	static const int32_t twice[2] = { 0, 0 };
	static const int32_t with_setup[2] = { 0, 2 };
	static const size_t offsets[2] = { 0U, 0U };
	static const size_t sizes[2] = { 40U, 40U };
	StdVideoDecodeVP9PictureInfo picture;
	struct vkvideo_runtime video;
	struct vkvideo_job job;
	struct media_picture output;
	uint32_t ticket;
	int error;

	/* Another codec's context. */
	memset(&picture, 0, sizeof(picture));
	setup_runtime(&video, VKVIDEO_H264);
	fill_vp9_job(&job, &picture);
	error = media_vkvideo_runtime_submit_vp9(&video, &job, &output, &ticket);
	check(error == EINVAL, "a VP9 job on an H.264 context");

	/* Not one frame, or no picture record. */
	fill_vp9_job(&job, &picture);
	job.slice_count = 0U;
	check_refusal(&job, "no frame");
	fill_vp9_job(&job, &picture);
	job.slice_count = 2U;
	job.slice_offsets = offsets;
	job.slice_sizes = sizes;
	check_refusal(&job, "two frames");
	fill_vp9_job(&job, NULL);
	check_refusal(&job, "no picture record");

	/* References that do not fit the names or each other. */
	fill_vp9_job(&job, &picture);
	job.names[2] = 3;
	check_refusal(&job, "a name of a slot that is no reference");
	fill_vp9_job(&job, &picture);
	job.names[0] = 2;
	check_refusal(&job, "a name of the written slot");
	fill_vp9_job(&job, &picture);
	job.references = twice;
	job.names[0] = 0;
	check_refusal(&job, "a slot referenced twice");
	fill_vp9_job(&job, &picture);
	job.references = with_setup;
	job.names[0] = 0;
	check_refusal(&job, "the written slot referenced");
	fill_vp9_job(&job, &picture);
	job.reference_count = VKVIDEO_SLOTS + 1U;
	check_refusal(&job, "more references than slots");

	/* Parts that do not follow each other within the frame. */
	fill_vp9_job(&job, &picture);
	job.compressed_offset = 0U;
	check_refusal(&job, "a compressed header at the frame's start");
	fill_vp9_job(&job, &picture);
	job.compressed_offset = 20U;
	check_refusal(&job, "an empty compressed header");
	fill_vp9_job(&job, &picture);
	job.compressed_offset = 21U;
	check_refusal(&job, "tiles before the compressed header");
	fill_vp9_job(&job, &picture);
	job.tiles_offset = 40U;
	check_refusal(&job, "no tiles in the frame");
	fill_vp9_job(&job, &picture);
	job.tiles_offset = 41U;
	check_refusal(&job, "tiles past the frame");
}

/* Probes one device that offers a codec's decode extension and a VP9 feature; reports the probe's result. */
static int
probe_device(
	unsigned codec,
	const char *decode_extension,
	VkBool32 vp9_feature)
{
	struct vkvideo_runtime video;
	int error;

	/* A device whose capabilities take the sizes of setup_runtime. */
	setup_runtime(&video, codec);
	video.device = VK_NULL_HANDLE;
	device_limits.max_slots = 17U;
	device_limits.max_references = 4U;
	device_limits.max_vp9_level = STD_VIDEO_VP9_LEVEL_5_1;
	device_limits.decode_extension = decode_extension;
	device_limits.vp9_feature = vp9_feature;
	error = vkvideo_device(&video);

	/* Succeeded: the probe's own answer. */
	return error;
}

/* Checks which devices are asked to be made: VP9 needs its extension and its feature; H.264 asks for no VP9 feature. */
static void
check_devices(void)
{
	int error;

	/* No feature: the device is not made. */
	error = probe_device(VKVIDEO_VP9, VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME, VK_FALSE);
	check(error == ENODEV, "a device without the VP9 feature");
	check(seen.devices == 0U, "no device without the VP9 feature");

	/* No extension: the device is not made. */
	error = probe_device(VKVIDEO_VP9, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME, VK_TRUE);
	check(error == ENODEV, "a device without the VP9 extension");
	check(seen.devices == 0U, "no device without the VP9 extension");

	/* Both: the device is asked for, with the VP9 feature behind synchronization2 (the fake then refuses). */
	error = probe_device(VKVIDEO_VP9, VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME, VK_TRUE);
	check(error == ENODEV, "the only device refuses to be made");
	check(seen.devices == 1U, "a VP9 device is asked for");
	check(seen.queried_vp9 == 1U, "the VP9 feature is queried");
	check(seen.device_chain[0] == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, "synchronization2 is enabled");
	check(seen.device_chain[1] == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR, "the VP9 feature is enabled");
	check(seen.device_extensions == 4U, "the four video extensions");
	check(seen.device_has_vp9_extension == 1, "the VP9 extension is enabled");

	/* H.264 asks for no VP9 feature. */
	error = probe_device(VKVIDEO_H264, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME, VK_TRUE);
	check(seen.devices == 1U, "an H.264 device is asked for");
	check(seen.queried_vp9 == 0U, "no VP9 feature is queried for H.264");
	check(seen.device_chain[1] == (VkStructureType)0, "only synchronization2 is chained for H.264");
}

/* Checks what the limits' question answers for each codec and that it makes no device or session and keeps nothing. */
static void
check_limits(void)
{
	struct media_codec_support codecs[4];

	/* A device that takes VP9 and would refuse to be made: its largest coded size, with no device asked and the instance closed. */
	memset(&seen, 0, sizeof(seen));
	device_limits.max_slots = 17U;
	device_limits.max_references = 4U;
	device_limits.max_vp9_level = STD_VIDEO_VP9_LEVEL_5_1;
	device_limits.decode_extension = VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME;
	device_limits.vp9_feature = VK_TRUE;
	device_limits.makes_device = 0;
	memset(codecs, 0x5a, sizeof(codecs));
	codecs[0].codec = MEDIA_CODEC_VP9;
	media_vkvideo_limits(codecs, 1U);
	check(codecs[0].problem == 0, "the VP9 limits of a device that decodes VP9");
	check(codecs[0].width == 4096U && codecs[0].height == 4096U, "the VP9 limits are the device's largest coded size");
	check(seen.sessions == 0U, "the limits make no video session");
	check(seen.devices == 0U, "the limits make no logical device");
	check(seen.instances == 1U && seen.instances_destroyed == 1U, "the limits close the instance");
	check(seen.unexpected == 0U, "the limits call nothing else");

	/* H.264, H.265 and VP9 of a device of H.264 alone, in one instance; a sound codec's row is left as it is. */
	memset(&seen, 0, sizeof(seen));
	device_limits.decode_extension = VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME;
	memset(codecs, 0x5a, sizeof(codecs));
	codecs[0].codec = MEDIA_CODEC_VP9;
	codecs[1].codec = MEDIA_CODEC_H264;
	codecs[2].codec = MEDIA_CODEC_HEVC;
	codecs[3].codec = MEDIA_CODEC_AAC;
	codecs[3].problem = ENOTSUP;
	media_vkvideo_limits(codecs, 4U);
	check(codecs[0].problem == MEDIA_PROBLEM_DEVICE, "no VP9 on a device of H.264");
	check(codecs[0].width == 0U && codecs[0].height == 0U, "no VP9 size on a device of H.264");
	check(codecs[1].problem == 0, "H.264 on a device of H.264");
	check(codecs[1].width == 4096U && codecs[1].height == 4096U, "the H.264 size is the device's");
	check(codecs[2].problem == MEDIA_PROBLEM_DEVICE, "no H.265 on a device of H.264");
	check(codecs[2].width == 0U && codecs[2].height == 0U, "no H.265 size on a device of H.264");
	check(codecs[3].problem == ENOTSUP, "a sound codec's row is not asked about");
	check(seen.instances == 1U && seen.instances_destroyed == 1U, "one instance answers every codec");
	check(seen.devices == 0U && seen.sessions == 0U, "no device and no session for any codec");

	/* A device without the VP9 feature: no VP9. */
	memset(&seen, 0, sizeof(seen));
	device_limits.decode_extension = VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME;
	device_limits.vp9_feature = VK_FALSE;
	codecs[0].codec = MEDIA_CODEC_VP9;
	media_vkvideo_limits(codecs, 1U);
	check(codecs[0].problem == MEDIA_PROBLEM_DEVICE, "no VP9 without the feature");
	check(codecs[0].width == 0U && codecs[0].height == 0U, "no VP9 size without the feature");
	check(seen.instances_destroyed == 1U, "a refused device leaves nothing");
}

/* The loader of the test: there is one, and it is never looked into. */
int
test_vulkan_open(
	struct media_os_library **library)
{
	/* A handle that only test_library_symbol sees. */
	*library = (struct media_os_library *)(uintptr_t)0x51U;

	/* Succeeded: a loader. */
	return 0;
}

/* The one symbol asked of the loader: the fake instance dispatch (NULL for any other). */
media_os_function
test_library_symbol(
	struct media_os_library *library,
	const char *name)
{
	int comparison;

	(void)library;

	/* Only the entry of the dispatch. */
	comparison = strcmp(name, "vkGetInstanceProcAddr");
	if (comparison != 0)
		return NULL;

	/* Succeeded: the fake dispatch. */
	return (media_os_function)fake_instance_proc;
}

/* The fake instance dispatch: the fakes of the probe by name, and a function that counts itself for the rest. */
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
fake_instance_proc(
	VkInstance instance,
	const char *name)
{
	static const struct {
		const char *name;
		PFN_vkVoidFunction function;
	} functions[] = {
		{"vkGetInstanceProcAddr", (PFN_vkVoidFunction)fake_instance_proc},
		{"vkCreateInstance", (PFN_vkVoidFunction)fake_create_instance},
		{"vkDestroyInstance", (PFN_vkVoidFunction)fake_destroy_instance},
		{"vkEnumeratePhysicalDevices", (PFN_vkVoidFunction)fake_devices},
		{"vkGetPhysicalDeviceProperties", (PFN_vkVoidFunction)fake_properties},
		{"vkGetPhysicalDeviceQueueFamilyProperties2KHR", (PFN_vkVoidFunction)fake_families},
		{"vkEnumerateDeviceExtensionProperties", (PFN_vkVoidFunction)fake_extensions},
		{"vkGetPhysicalDeviceFeatures2KHR", (PFN_vkVoidFunction)fake_features},
		{"vkGetPhysicalDeviceVideoCapabilitiesKHR", (PFN_vkVoidFunction)fake_video_capabilities},
		{"vkGetPhysicalDeviceVideoFormatPropertiesKHR", (PFN_vkVoidFunction)fake_formats},
		{"vkGetPhysicalDeviceMemoryProperties", (PFN_vkVoidFunction)fake_memory_properties},
		{"vkCreateDevice", (PFN_vkVoidFunction)fake_create_device},
		{"vkGetDeviceProcAddr", (PFN_vkVoidFunction)fake_device_proc}
	};
	unsigned index;
	int comparison;

	(void)instance;

	/* The fake of the name. */
	for (index = 0U; index < sizeof(functions) / sizeof(functions[0]); index++) {
		comparison = strcmp(name, functions[index].name);
		if (comparison == 0)
			return functions[index].function;
	}

	/* Succeeded: a function no probe calls. */
	return (PFN_vkVoidFunction)fake_unexpected;
}

/* The fake device dispatch: the calls a probe's close makes, and the session's creation, which none should. */
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
fake_device_proc(
	VkDevice device,
	const char *name)
{
	static const struct {
		const char *name;
		PFN_vkVoidFunction function;
	} functions[] = {
		{"vkCreateVideoSessionKHR", (PFN_vkVoidFunction)fake_create_session},
		{"vkDeviceWaitIdle", (PFN_vkVoidFunction)fake_wait_idle},
		{"vkDestroyDevice", (PFN_vkVoidFunction)fake_destroy_device},
		{"vkGetDeviceQueue", (PFN_vkVoidFunction)fake_get_queue}
	};
	unsigned index;
	int comparison;

	(void)device;

	/* The fake of the name. */
	for (index = 0U; index < sizeof(functions) / sizeof(functions[0]); index++) {
		comparison = strcmp(name, functions[index].name);
		if (comparison == 0)
			return functions[index].function;
	}

	/* Succeeded: a function no probe calls. */
	return (PFN_vkVoidFunction)fake_unexpected;
}

/* The fake instance creation. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_create_instance(
	const VkInstanceCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkInstance *instance)
{
	(void)info;
	(void)allocator;

	seen.instances++;
	*instance = TEST_HANDLE(VkInstance, 0x31U);

	/* Succeeded: an instance. */
	return VK_SUCCESS;
}

/* The fake instance destruction, counted. */
static VKAPI_ATTR void VKAPI_CALL
fake_destroy_instance(
	VkInstance instance,
	const VkAllocationCallbacks *allocator)
{
	(void)instance;
	(void)allocator;

	seen.instances_destroyed++;
}

/* The fake device destruction, counted. */
static VKAPI_ATTR void VKAPI_CALL
fake_destroy_device(
	VkDevice device,
	const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)allocator;

	seen.devices_destroyed++;
}

/* The fake idle wait: nothing is in flight. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_wait_idle(
	VkDevice device)
{
	(void)device;

	/* Succeeded: the device is idle. */
	return VK_SUCCESS;
}

/* The fake queue of a family. */
static VKAPI_ATTR void VKAPI_CALL
fake_get_queue(
	VkDevice device,
	uint32_t family,
	uint32_t index,
	VkQueue *queue)
{
	(void)device;
	(void)family;
	(void)index;

	*queue = TEST_HANDLE(VkQueue, 0x32U);
}

/* The fake memory properties: none are needed by a probe. */
static VKAPI_ATTR void VKAPI_CALL
fake_memory_properties(
	VkPhysicalDevice physical,
	VkPhysicalDeviceMemoryProperties *memory)
{
	(void)physical;

	memset(memory, 0, sizeof(*memory));
}

/* Counts a call no probe should make. */
static VKAPI_ATTR void VKAPI_CALL
fake_unexpected(void)
{
	seen.unexpected++;
}

/* The fake device enumeration: one device. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_devices(
	VkInstance instance,
	uint32_t *count,
	VkPhysicalDevice *devices)
{
	(void)instance;

	/* The count, then the device. */
	*count = 1U;
	if (devices != NULL)
		devices[0] = TEST_HANDLE(VkPhysicalDevice, 0x21U);

	/* Succeeded: one device. */
	return VK_SUCCESS;
}

/* The fake device properties: a device of no special vendor. */
static VKAPI_ATTR void VKAPI_CALL
fake_properties(
	VkPhysicalDevice physical,
	VkPhysicalDeviceProperties *properties)
{
	(void)physical;

	/* Any vendor but the firmware decoder's. */
	properties->vendorID = 0x8086U;
}

/* The fake queue families: one that decodes every codec and transfers. */
static VKAPI_ATTR void VKAPI_CALL
fake_families(
	VkPhysicalDevice physical,
	uint32_t *count,
	VkQueueFamilyProperties2 *families)
{
	VkQueueFamilyVideoPropertiesKHR *video;

	(void)physical;

	/* One family. */
	*count = 1U;
	if (families == NULL)
		return;
	families[0].queueFamilyProperties.queueFlags = VK_QUEUE_VIDEO_DECODE_BIT_KHR | VK_QUEUE_TRANSFER_BIT;
	video = families[0].pNext;
	video->videoCodecOperations = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR | VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR | VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
}

/* The fake device extensions: the two video ones, synchronization2 and one codec's decode. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_extensions(
	VkPhysicalDevice physical,
	const char *layer,
	uint32_t *count,
	VkExtensionProperties *properties)
{
	const char *names[4];
	uint32_t index;

	(void)physical;
	(void)layer;

	/* The four the codec's device needs. */
	names[0] = VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME;
	names[1] = VK_KHR_VIDEO_QUEUE_EXTENSION_NAME;
	names[2] = VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME;
	names[3] = device_limits.decode_extension;
	*count = 4U;
	if (properties == NULL)
		return VK_SUCCESS;
	for (index = 0U; index < 4U; index++)
		snprintf(properties[index].extensionName, sizeof(properties[index].extensionName), "%s", names[index]);

	/* Succeeded: the names. */
	return VK_SUCCESS;
}

/* The fake features: synchronization2 always, VP9 as device_limits says where it is asked. */
static VKAPI_ATTR void VKAPI_CALL
fake_features(
	VkPhysicalDevice physical,
	VkPhysicalDeviceFeatures2 *features)
{
	VkPhysicalDeviceSynchronization2Features *synchronization;
	VkPhysicalDeviceVideoDecodeVP9FeaturesKHR *vp9;

	(void)physical;

	/* The first record of the chain, then VP9's behind it. */
	synchronization = features->pNext;
	synchronization->synchronization2 = VK_TRUE;
	vp9 = synchronization->pNext;
	if (vp9 == NULL)
		return;
	seen.queried_vp9++;
	vp9->videoDecodeVP9 = device_limits.vp9_feature;
}

/* The fake device creation: keeps what is asked and refuses. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_create_device(
	VkPhysicalDevice physical,
	const VkDeviceCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDevice *device)
{
	const VkBaseInStructure *next;
	uint32_t index;
	unsigned position;

	(void)physical;
	(void)allocator;
	(void)device;

	/* The chain's types and the extensions. */
	seen.devices++;
	position = 0U;
	for (next = info->pNext; next != NULL; next = next->pNext) {
		if (position < 2U)
			seen.device_chain[position] = next->sType;
		position++;
	}
	seen.device_extensions = info->enabledExtensionCount;
	for (index = 0U; index < info->enabledExtensionCount; index++) {
		if (strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME) == 0)
			seen.device_has_vp9_extension = 1;
	}

	/* The limits' probe is given its device. */
	if (device_limits.makes_device) {
		*device = TEST_HANDLE(VkDevice, 0x41U);
		return VK_SUCCESS;
	}

	/* Refused: the test needs no device. */
	return VK_ERROR_INITIALIZATION_FAILED;
}

/* The fake command buffer begin. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_begin_command(
	VkCommandBuffer command,
	const VkCommandBufferBeginInfo *info)
{
	(void)command;
	(void)info;

	/* Succeeded: nothing is recorded. */
	return VK_SUCCESS;
}

/* The fake command buffer end. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_end_command(
	VkCommandBuffer command)
{
	(void)command;

	/* Succeeded: nothing is recorded. */
	return VK_SUCCESS;
}

/* The fake barrier. */
static VKAPI_ATTR void VKAPI_CALL
fake_barrier(
	VkCommandBuffer command,
	const VkDependencyInfo *dependency)
{
	(void)command;
	(void)dependency;
}

/* The fake scope begin: keeps every slot. */
static VKAPI_ATTR void VKAPI_CALL
fake_begin_coding(
	VkCommandBuffer command,
	const VkVideoBeginCodingInfoKHR *info)
{
	uint32_t index;

	(void)command;

	/* The scope's session, parameters and slots. */
	seen.begins++;
	seen.begin_session = info->videoSession;
	seen.begin_parameters = info->videoSessionParameters;
	seen.begin_count = info->referenceSlotCount;
	for (index = 0U; index < info->referenceSlotCount; index++) {
		if (index < TEST_RECORDS)
			copy_slot(&seen.begin_slots[index], &info->pReferenceSlots[index]);
	}
}

/* The fake coding control. */
static VKAPI_ATTR void VKAPI_CALL
fake_control(
	VkCommandBuffer command,
	const VkVideoCodingControlInfoKHR *info)
{
	(void)command;

	/* The control asked. */
	seen.controls++;
	seen.control_flags = info->flags;
}

/* The fake decode: keeps every record. */
static VKAPI_ATTR void VKAPI_CALL
fake_decode(
	VkCommandBuffer command,
	const VkVideoDecodeInfoKHR *info)
{
	const VkVideoDecodeH264PictureInfoKHR *h264;
	const VkVideoDecodeH265PictureInfoKHR *h265;
	const VkVideoDecodeVP9PictureInfoKHR *vp9;
	const VkBaseInStructure *next;
	const uint32_t *offsets;
	uint32_t index;

	(void)command;

	/* The decode's own fields. */
	seen.decodes++;
	seen.decode_type = info->sType;
	seen.source = info->srcBuffer;
	seen.source_offset = info->srcBufferOffset;
	seen.source_range = info->srcBufferRange;
	copy_resource(&seen.destination, &info->dstPictureResource);
	copy_slot(&seen.setup, info->pSetupReferenceSlot);
	seen.reference_count = info->referenceSlotCount;
	for (index = 0U; index < info->referenceSlotCount; index++) {
		if (index < TEST_RECORDS)
			copy_slot(&seen.references[index], &info->pReferenceSlots[index]);
	}

	/* The codec's picture record and its slice offsets. */
	next = info->pNext;
	if (next == NULL)
		return;
	seen.picture_type = next->sType;
	offsets = NULL;
	if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR) {
		h264 = info->pNext;
		seen.std_picture = h264->pStdPictureInfo;
		seen.slice_count = h264->sliceCount;
		offsets = h264->pSliceOffsets;
	} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR) {
		h265 = info->pNext;
		seen.std_picture = h265->pStdPictureInfo;
		seen.slice_count = h265->sliceSegmentCount;
		offsets = h265->pSliceSegmentOffsets;
	} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR) {
		vp9 = info->pNext;
		seen.std_picture = vp9->pStdPictureInfo;
		for (index = 0U; index < VK_MAX_VIDEO_VP9_REFERENCES_PER_FRAME_KHR; index++)
			seen.names[index] = vp9->referenceNameSlotIndices[index];
		seen.uncompressed_offset = vp9->uncompressedHeaderOffset;
		seen.compressed_offset = vp9->compressedHeaderOffset;
		seen.tiles_offset = vp9->tilesOffset;
	}

	/* The offsets, copied while the caller's memory stands. */
	for (index = 0U; offsets != NULL && index < seen.slice_count && index < TEST_RECORDS; index++)
		seen.slice_offsets[index] = offsets[index];
}

/* The fake scope end. */
static VKAPI_ATTR void VKAPI_CALL
fake_end_coding(
	VkCommandBuffer command,
	const VkVideoEndCodingInfoKHR *info)
{
	(void)command;
	(void)info;

	/* One more scope closed. */
	seen.ends++;
}

/* The fake copy of an image to a buffer. */
static VKAPI_ATTR void VKAPI_CALL
fake_copy(
	VkCommandBuffer command,
	VkImage image,
	VkImageLayout layout,
	VkBuffer buffer,
	uint32_t count,
	const VkBufferImageCopy *copies)
{
	(void)command;
	(void)image;
	(void)layout;
	(void)buffer;
	(void)count;
	(void)copies;
}

/* The fake queue submission: keeps the queue and fence of the first two. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_submit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	(void)count;
	(void)submits;

	/* The order of the submissions. */
	if (seen.submits < 2U) {
		seen.submit_queue[seen.submits] = queue;
		seen.submit_fence[seen.submits] = fence;
	}
	seen.submits++;

	/* Succeeded: nothing runs. */
	return VK_SUCCESS;
}

/* The fake session creation: keeps the create record and its header. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_create_session(
	VkDevice device,
	const VkVideoSessionCreateInfoKHR *info,
	const VkAllocationCallbacks *allocator,
	VkVideoSessionKHR *session)
{
	(void)device;
	(void)allocator;

	/* The record, with the header record copied. */
	seen.sessions++;
	seen.session = *info;
	seen.session_header = *info->pStdHeaderVersion;
	*session = TEST_HANDLE(VkVideoSessionKHR, 0x14U);

	/* Succeeded: the session is made. */
	return VK_SUCCESS;
}

/* The fake session memory requirements: none. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_requirements(
	VkDevice device,
	VkVideoSessionKHR session,
	uint32_t *count,
	VkVideoSessionMemoryRequirementsKHR *requirements)
{
	(void)device;
	(void)session;
	(void)requirements;

	/* Succeeded: no binding is asked for. */
	*count = 0U;
	return VK_SUCCESS;
}

/* The fake session memory binding. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_bind_session(
	VkDevice device,
	VkVideoSessionKHR session,
	uint32_t count,
	const VkBindVideoSessionMemoryInfoKHR *binds)
{
	(void)device;
	(void)session;
	(void)count;
	(void)binds;

	/* Succeeded: nothing to bind. */
	return VK_SUCCESS;
}

/* The fake capability query: a device of device_limits that decodes into its references. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_video_capabilities(
	VkPhysicalDevice physical,
	const VkVideoProfileInfoKHR *profile,
	VkVideoCapabilitiesKHR *capabilities)
{
	VkBaseOutStructure *next;
	VkVideoDecodeCapabilitiesKHR *decode;
	VkVideoDecodeH264CapabilitiesKHR *h264;
	VkVideoDecodeH265CapabilitiesKHR *h265;
	VkVideoDecodeVP9CapabilitiesKHR *vp9;
	unsigned position;

	(void)physical;
	(void)profile;

	/* The limits of every codec. */
	capabilities->maxDpbSlots = device_limits.max_slots;
	capabilities->maxActiveReferencePictures = device_limits.max_references;
	capabilities->minCodedExtent.width = 16U;
	capabilities->minCodedExtent.height = 16U;
	capabilities->maxCodedExtent.width = 4096U;
	capabilities->maxCodedExtent.height = 4096U;
	capabilities->minBitstreamBufferSizeAlignment = TEST_ALIGNMENT;
	capabilities->pictureAccessGranularity.width = 16U;
	capabilities->pictureAccessGranularity.height = 16U;

	/* The decode capabilities and the codec's level. */
	position = 0U;
	for (next = capabilities->pNext; next != NULL; next = next->pNext) {
		if (position < 2U)
			seen.capability_types[position] = next->sType;
		position++;
		if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR) {
			decode = (VkVideoDecodeCapabilitiesKHR *)next;
			decode->flags = VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR;
		} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR) {
			h264 = (VkVideoDecodeH264CapabilitiesKHR *)next;
			h264->maxLevelIdc = STD_VIDEO_H264_LEVEL_IDC_5_1;
		} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR) {
			h265 = (VkVideoDecodeH265CapabilitiesKHR *)next;
			h265->maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_5_1;
		} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR) {
			vp9 = (VkVideoDecodeVP9CapabilitiesKHR *)next;
			vp9->maxLevel = device_limits.max_vp9_level;
		}
	}

	/* Succeeded: the capabilities are filled in. */
	return VK_SUCCESS;
}

/* The fake format query: one optimal NV12 image of every usage. */
static VKAPI_ATTR VkResult VKAPI_CALL
fake_formats(
	VkPhysicalDevice physical,
	const VkPhysicalDeviceVideoFormatInfoKHR *info,
	uint32_t *count,
	VkVideoFormatPropertiesKHR *formats)
{
	(void)physical;

	/* The count, then the one format. */
	if (formats == NULL) {
		*count = 1U;
		return VK_SUCCESS;
	}
	formats[0].format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	formats[0].imageType = VK_IMAGE_TYPE_2D;
	formats[0].imageTiling = VK_IMAGE_TILING_OPTIMAL;
	formats[0].imageUsageFlags = info->imageUsage;

	/* Succeeded: the format. */
	return VK_SUCCESS;
}
