/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for what libmedia's Vulkan Video runtime gives Vulkan: the
 * records of one H.264 and one H.265 picture's decode, the bitstream bytes
 * it copies, the session and capability admission, references of which one
 * picture uses fewer than are kept, references of sizes of their own, and
 * the bytes of a codec without start codes.
 *
 * The runtime's source is included, the context is made by hand, and the
 * dispatch table holds functions of this file that copy what they were
 * given.  No Vulkan library is loaded.
 */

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
};

/* What the device answers the capability query with. */
struct test_device {
	uint32_t max_slots;
	uint32_t max_references;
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
	for (next = capabilities->pNext; next != NULL; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR) {
			decode = (VkVideoDecodeCapabilitiesKHR *)next;
			decode->flags = VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR;
		} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR) {
			h264 = (VkVideoDecodeH264CapabilitiesKHR *)next;
			h264->maxLevelIdc = STD_VIDEO_H264_LEVEL_IDC_5_1;
		} else if (next->sType == VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR) {
			h265 = (VkVideoDecodeH265CapabilitiesKHR *)next;
			h265->maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_5_1;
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
