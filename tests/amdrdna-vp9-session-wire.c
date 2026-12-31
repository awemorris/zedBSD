/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The libvulkan side of tests/amdrdna-vp9-session-host-test.c: libvulkan's
 * own video encoders (userland/desktop/libvulkan/video.c, included so its
 * static encoders can be called) write the structures of the executor's
 * commands into byte runs.  The context calls the encoders do not reach
 * are stubs; the object calls are the test's.
 */

#include "userland/desktop/libvulkan/video.c"

#include <stdlib.h>
#include <string.h>

#include "tests/amdrdna-vp9-session-wire.h"

static size_t wire_take(struct vulkan_writer *writer, uint8_t *out, size_t capacity);
static void wire_profile(VkVideoProfileInfoKHR *profile, VkVideoDecodeVP9ProfileInfoKHR *vp9, uint32_t number, uint32_t depth);

/* Drops the error the encoders report, which this test never reaches. */
void
vulkan_context_error_at(
	struct vulkan_context *context,
	VkResult error,
	const char *file,
	int line)
{
	(void)context;
	(void)error;
	(void)file;
	(void)line;
}

/* Stops the run if an encoder tries to talk to a real executor. */
VkResult
vulkan_context_execute(
	struct vulkan_context *context,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reader)
{
	(void)context;
	(void)writer;
	(void)reply_capacity;
	(void)reader;
	abort();
}

/* The capability query's [present][profile][present][output chain]: the capabilities, the decode's and VP9's. */
size_t
wire_capabilities(
	uint32_t profile,
	uint32_t depth,
	uint8_t *out,
	size_t capacity)
{
	VkVideoProfileInfoKHR info;
	VkVideoDecodeVP9ProfileInfoKHR vp9;
	VkVideoCapabilitiesKHR capabilities;
	VkVideoDecodeCapabilitiesKHR decode;
	VkVideoDecodeVP9CapabilitiesKHR vp9_capabilities;
	struct vulkan_writer writer;

	/* The profile asked about and the records the answer goes into. */
	wire_profile(&info, &vp9, profile, depth);
	memset(&vp9_capabilities, 0, sizeof(vp9_capabilities));
	vp9_capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR;
	memset(&decode, 0, sizeof(decode));
	decode.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR;
	decode.pNext = &vp9_capabilities;
	memset(&capabilities, 0, sizeof(capabilities));
	capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
	capabilities.pNext = &decode;

	/* The profile's presence and fields, then the output's. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&info);
	vulkan_write_u64(&writer, 1);
	video_encode_output_request(&writer, (VkBaseOutStructure *)&capabilities);
	return wire_take(&writer, out, capacity);
}

/* The format query's [present][format info with a list of one VP9 profile][present][capacity][array]. */
size_t
wire_format_query(
	uint32_t profile,
	uint32_t depth,
	uint8_t *out,
	size_t capacity)
{
	VkVideoProfileInfoKHR info;
	VkVideoDecodeVP9ProfileInfoKHR vp9;
	VkVideoProfileListInfoKHR list;
	VkPhysicalDeviceVideoFormatInfoKHR format;
	struct vulkan_writer writer;

	/* The list of the one profile. */
	wire_profile(&info, &vp9, profile, depth);
	memset(&list, 0, sizeof(list));
	list.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
	list.profileCount = 1U;
	list.pProfiles = &info;
	memset(&format, 0, sizeof(format));
	format.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR;
	format.pNext = &list;
	format.imageUsage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;

	/* The info, then the room for the answer's eight formats. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&format);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u32(&writer, 8U);
	vulkan_write_u64(&writer, 8U);
	return wire_take(&writer, out, capacity);
}

/* [present][VkVideoSessionCreateInfoKHR] of a VP9 session on the universal family. */
size_t
wire_session(
	const struct wire_vp9_session *wanted,
	uint8_t *out,
	size_t capacity)
{
	VkVideoProfileInfoKHR info;
	VkVideoDecodeVP9ProfileInfoKHR vp9;
	VkExtensionProperties header;
	VkVideoSessionCreateInfoKHR create;
	struct vulkan_writer writer;

	/* The header the application was built with. */
	wire_profile(&info, &vp9, wanted->profile, wanted->depth);
	memset(&header, 0, sizeof(header));
	strncpy(header.extensionName, wanted->name, sizeof(header.extensionName) - 1U);
	header.specVersion = wanted->version;

	/* The session's formats and limits. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
	create.pVideoProfile = &info;
	create.pictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	create.maxCodedExtent.width = wanted->width;
	create.maxCodedExtent.height = wanted->height;
	create.referencePictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	create.maxDpbSlots = wanted->slots;
	create.maxActiveReferencePictures = wanted->references;
	create.pStdHeaderVersion = &header;

	/* The present flag and the encoded create. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&create);
	return wire_take(&writer, out, capacity);
}

/*
 * [present][VkVideoSessionParametersCreateInfoKHR] with an H.264 create
 * record, so the only thing that refuses it is the session's codec.
 */
size_t
wire_parameters(
	uint64_t session,
	uint8_t *out,
	size_t capacity)
{
	VkVideoDecodeH264SessionParametersCreateInfoKHR h264;
	VkVideoSessionParametersCreateInfoKHR create;
	struct vulkan_writer writer;

	/* An H.264 record of no sets, then the create. */
	memset(&h264, 0, sizeof(h264));
	h264.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR;
	h264.maxStdSPSCount = 1U;
	h264.maxStdPPSCount = 1U;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
	create.pNext = &h264;
	create.videoSession = (VkVideoSessionKHR)(uintptr_t)session;

	/* The present flag and the encoded create. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&create);
	return wire_take(&writer, out, capacity);
}

/* [type][VkBindVideoSessionMemoryInfoKHR] of binding 0, as one entry of the bind command's array. */
size_t
wire_bind(
	uint64_t memory,
	uint64_t offset,
	uint64_t size,
	uint8_t *out,
	size_t capacity)
{
	VkBindVideoSessionMemoryInfoKHR bind;
	struct vulkan_writer writer;

	/* The one binding. */
	memset(&bind, 0, sizeof(bind));
	bind.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR;
	bind.memory = (VkDeviceMemory)(uintptr_t)memory;
	bind.memoryOffset = offset;
	bind.memorySize = size;

	/* The encoded binding. */
	vulkan_writer_init(&writer);
	video_encode_struct(&writer, (const VkBaseInStructure *)&bind);
	return wire_take(&writer, out, capacity);
}

/* [present][VkVideoBeginCodingInfoKHR] of the session, with no parameters and no bound slot. */
size_t
wire_begin(
	uint64_t session,
	uint8_t *out,
	size_t capacity)
{
	VkVideoBeginCodingInfoKHR begin;
	struct vulkan_writer writer;

	/* The session alone. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR;
	begin.videoSession = (VkVideoSessionKHR)(uintptr_t)session;

	/* The present flag and the encoded begin. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&begin);
	return wire_take(&writer, out, capacity);
}

/* [present][VkVideoCodingControlInfoKHR]. */
size_t
wire_control(
	uint32_t flags,
	uint8_t *out,
	size_t capacity)
{
	VkVideoCodingControlInfoKHR control;
	struct vulkan_writer writer;

	/* The flags alone. */
	memset(&control, 0, sizeof(control));
	control.sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR;
	control.flags = flags;

	/* The present flag and the encoded control. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&control);
	return wire_take(&writer, out, capacity);
}

/* [present][VkVideoEndCodingInfoKHR]. */
size_t
wire_end(
	uint8_t *out,
	size_t capacity)
{
	VkVideoEndCodingInfoKHR end;
	struct vulkan_writer writer;

	/* Nothing but its type. */
	memset(&end, 0, sizeof(end));
	end.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR;

	/* The present flag and the encoded end. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&end);
	return wire_take(&writer, out, capacity);
}

/* [present][VkVideoDecodeInfoKHR and its chain] as vkCmdDecodeVideoKHR records it. */
size_t
wire_decode(
	const struct wire_vp9_decode *wanted,
	uint8_t *out,
	size_t capacity)
{
	StdVideoDecodeVP9PictureInfo std;
	VkVideoDecodeVP9PictureInfoKHR picture;
	VkVideoPictureResourceInfoKHR resources[WIRE_SLOTS];
	VkVideoPictureResourceInfoKHR destination;
	VkVideoReferenceSlotInfoKHR slots[WIRE_SLOTS];
	VkVideoReferenceSlotInfoKHR setup;
	VkVideoDecodeInfoKHR decode;
	struct vulkan_writer writer;
	uint32_t index;

	/* The picture information, its three records where the test keeps them. */
	std = wanted->std;
	std.pColorConfig = &wanted->color;
	std.pLoopFilter = &wanted->filter;
	std.pSegmentation = &wanted->segmentation;
	memset(&picture, 0, sizeof(picture));
	picture.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR;
	picture.pStdPictureInfo = &std;
	for (index = 0U; index < 3U; index++)
		picture.referenceNameSlotIndices[index] = wanted->names[index];
	picture.uncompressedHeaderOffset = wanted->header_offset;
	picture.compressedHeaderOffset = wanted->compressed_offset;
	picture.tilesOffset = wanted->tiles_offset;

	/* The output's resource. */
	memset(&destination, 0, sizeof(destination));
	destination.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR;
	destination.codedExtent.width = wanted->width;
	destination.codedExtent.height = wanted->height;
	destination.imageViewBinding = (VkImageView)(uintptr_t)wanted->view;

	/* The reference slots the decode lists, each of its own extent. */
	for (index = 0U; index < wanted->slot_count; index++) {
		resources[index] = destination;
		resources[index].codedExtent.width = wanted->slot_width[index];
		resources[index].codedExtent.height = wanted->slot_height[index];
		memset(&slots[index], 0, sizeof(slots[index]));
		slots[index].sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR;
		slots[index].slotIndex = wanted->slots[index];
		slots[index].pPictureResource = &resources[index];
	}

	/* The setup slot, which the decoded picture becomes. */
	memset(&setup, 0, sizeof(setup));
	setup.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR;
	setup.slotIndex = wanted->setup;
	setup.pPictureResource = &destination;

	/* The decode: the stream range, the output, the setup slot and the references. */
	memset(&decode, 0, sizeof(decode));
	decode.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR;
	decode.pNext = &picture;
	decode.srcBuffer = (VkBuffer)(uintptr_t)wanted->buffer;
	decode.srcBufferOffset = wanted->offset;
	decode.srcBufferRange = wanted->range;
	decode.dstPictureResource = destination;
	if (wanted->setup >= 0)
		decode.pSetupReferenceSlot = &setup;
	decode.referenceSlotCount = wanted->slot_count;
	decode.pReferenceSlots = slots;

	/* The present flag and the encoded decode. */
	vulkan_writer_init(&writer);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)&decode);
	return wire_take(&writer, out, capacity);
}

/* Copies what the writer holds into out, and finishes the writer; reports the length, or 0. */
static size_t
wire_take(
	struct vulkan_writer *writer,
	uint8_t *out,
	size_t capacity)
{
	size_t length;

	/* A writer that failed, or more than out holds, gives nothing. */
	length = 0U;
	if (writer->error == VK_SUCCESS && writer->bytes <= capacity) {
		memcpy(out, writer->data, writer->bytes);
		length = writer->bytes;
	}
	vulkan_writer_finish(writer);

	/* Reports the bytes copied. */
	return length;
}

/* A VP9 decode profile of 4:2:0, of the given profile number and bit depth. */
static void
wire_profile(
	VkVideoProfileInfoKHR *profile,
	VkVideoDecodeVP9ProfileInfoKHR *vp9,
	uint32_t number,
	uint32_t depth)
{
	/* The codec's record. */
	memset(vp9, 0, sizeof(*vp9));
	vp9->sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
	vp9->stdProfile = (StdVideoVP9Profile)number;

	/* The profile. */
	memset(profile, 0, sizeof(*profile));
	profile->sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
	profile->pNext = vp9;
	profile->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
	profile->chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
	profile->lumaBitDepth = depth;
	profile->chromaBitDepth = depth;
}
