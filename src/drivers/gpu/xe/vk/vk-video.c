/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The video decode part of the Vulkan executor (see vk-video.h).
 *
 * The wire is libvulkan's (userland/desktop/libvulkan/video.c), read with
 * the readers of vk-video-wire.h.  What the application gives is checked
 * in two ways.  A use that breaks the API's rules (a session not bound, a
 * slot not active, a command on the wrong queue family) refuses the whole
 * submission with VK_ERROR_DEVICE_LOST, decided before anything runs.  A
 * bitstream value the decoder cannot take (a parameter set out of range, a
 * slice past the buffer) only skips the picture, with a log line: an
 * application may hand an untrusted stream to the decoder.  Skipped
 * pictures still move the DPB slots, so the next good picture finds its
 * references.
 *
 * A decode that passes every check is resolved -- its sets, its picture,
 * the GPU addresses of its output, references, bitstream and session
 * memory -- and the MFX (H.264, vk-video-mfx.c) or HCP (H.265,
 * vk-video-hcp.c) commands of the picture are written into the session's
 * own batch object, which runs to its end on the node session's video
 * context before the next operation.
 */

#include "vk-video.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-batch.h"
#include "vk-gfx.h"
#include "vk-internal.h"
#include "vk-object.h"
#include "vk-query.h"
#include "vk-session.h"
#include "vk-video-h265.h"
#include "vk-video-mfx.h"
#include "vk-video-wire.h"

#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <libc/vulkan/vulkan_core.h>
#include <uapi/errno.h>

#include <stddef.h>
#include <stdint.h>

/* The most video sessions one submission may name. */
#define XE_VIDEO_SUBMIT_SESSIONS	4U

/*
 * The most bindings of a session: an H.265 session's nine line buffers
 * (XE_VIDEO_HCP_LINE_BUFFERS, more than H.264's four row stores), a motion
 * vector buffer for each DPB slot and a spare one.  bound_mask holds one
 * bit for each, so it stays under 32.
 */
#define XE_VIDEO_MAX_BINDS		(9U + XE_VIDEO_MAX_DPB_SLOTS + 1U)

/* The alignment and the granule of every binding, and the memory types it may be bound to (type 0, cached). */
#define XE_VIDEO_ALIGN			4096U
#define XE_VIDEO_MEMORY_TYPES		1U

/* The size of an H.264 session's batch object: one picture's MFX commands at most, in whole pages. */
#define XE_VIDEO_BATCH_BYTES		32768U

/* One DPB slot of a session: whether it holds a reference picture, and which view and layer. */
struct xe_video_slot {
	int active;
	uint64_t view;
	uint32_t layer;
};

/* One binding of a session's memory, by the memory's identity (looked up again at each submission). */
struct xe_video_bind {
	uint64_t memory;
	uint64_t offset;
	uint64_t size;
};

/*
 * One VkVideoSessionKHR.
 *
 * It is published from its creation to its destruction or its node
 * session's close, which free it with its batch object.  Its DPB slots
 * move only when a submission runs (the checks run on a copy).  The batch
 * object is made on the first decode that writes commands.  The slice
 * bounds and the H.265 scratch belong to the decode being written
 * (the node session runs one submission at a time).
 */
struct xe_video_session {
	/*
	 * The codec (XE_VIDEO_CODEC_*), its profile, the largest picture in
	 * macroblocks and in samples, and the slot and reference limits the
	 * session was created with.
	 */
	uint32_t codec;
	uint32_t profile_idc;
	uint32_t width_mbs;
	uint32_t height_mbs;
	uint32_t width;
	uint32_t height;
	uint32_t max_dpb_slots;
	uint32_t max_references;

	/* The row stores (H.264, 4) or line buffers (H.265, 9) that come before the motion vector buffers. */
	uint32_t row_stores;

	/* How many bindings the session has (row_stores + max_dpb_slots + 1), what is bound to each and which are bound. */
	uint32_t bind_count;
	struct xe_video_bind binds[XE_VIDEO_MAX_BINDS];
	uint32_t bound_mask;

	/* The DPB slots, and whether a reset ran since the creation. */
	struct xe_video_slot slots[XE_VIDEO_MAX_DPB_SLOTS];
	int reset_done;

	/*
	 * Nonzero once a run of the session failed: the GPU may still read
	 * its batch object, so the object is never written again and every
	 * later submission naming the session is refused.  Never cleared.
	 */
	int lost;

	/* The batch object the session's decodes are written into, NULL until the first one, and its cursor. */
	struct xe_user_object *batch;
	struct xe_gfx_batch cursor;

	/* Where each slice of the decode being written begins (after its start code) and ends, from the range's start. */
	uint32_t slice_starts[XE_VIDEO_MAX_SLICES];
	uint32_t slice_ends[XE_VIDEO_MAX_SLICES];

	/* An H.265 session's scratch, made with it: the slice segments read and the decode resolved (too large for the stack). */
	struct xe_video_h265_slice *h265_slices;
	struct xe_video_hcp_decode *hcp;
};

/*
 * One recorded video command: a begin, a control, a decode or an end.
 *
 * It is made when the command is recorded and freed with the operation
 * that holds it (a command buffer's begin, reset or free).  It names
 * every object by its identity and holds no pointer, so a submission looks
 * them up again and the command buffer's forget walk has nothing of it to
 * forget.  `oversize` marks a command that carried more slots or
 * references than a record holds, which refuses its submission.
 */
struct xe_video_command {
	uint32_t opcode;
	int oversize;

	/* A begin: the session, the parameters and the bound slots; a control or an end: the flags. */
	uint64_t session;
	uint64_t parameters;
	uint32_t flags;
	uint32_t slot_count;
	struct xe_video_slot_info slots[XE_VIDEO_MAX_BEGIN_SLOTS];

	/* A decode: the bitstream buffer and range, the output, the setup slot and the references. */
	uint64_t buffer;
	uint64_t offset;
	uint64_t range;
	struct xe_video_resource destination;
	int has_setup;
	struct xe_video_slot_info setup;
	uint32_t reference_count;
	struct xe_video_slot_info references[XE_VIDEO_MAX_REFERENCES];

	/* A decode's H.264 picture: its flags, parameter set ids, numbers and slice offsets. */
	int has_picture;
	uint32_t picture_flags;
	uint32_t sps_id;
	uint32_t pps_id;
	uint32_t frame_num;
	uint32_t idr_pic_id;
	int32_t poc[2];
	uint32_t slice_count;
	uint32_t slices[XE_VIDEO_MAX_SLICES];

	/* A decode's H.265 picture (its slice segment offsets are slices[] above). */
	int has_h265_picture;
	struct xe_video_h265_picture h265_picture;
};

/*
 * The state of one session while a submission is checked: a copy of its
 * slots and reset, so a refused submission leaves the session as it was.
 */
struct xe_video_simulation {
	uint64_t identity;
	struct xe_video_session *session;
	struct xe_video_slot slots[XE_VIDEO_MAX_DPB_SLOTS];
	int reset_done;
};

/* The queries and the commands of the video part (the static functions below). */
static int xe_video_capabilities(struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_video_reply_capabilities(struct i915_wire_writer *reply, const uint32_t *types, uint32_t count, uint32_t codec);
static int xe_video_format_properties(struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_video_family_properties(struct i915_wire_reader *reader, struct i915_wire_writer *reply);

/*
 * Runs one of the video commands the dispatcher routes here.
 */
int
drv_xe_video_dispatch(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	int error;

	/* Refuses video commands on a device without video decode. */
	if (!session->vk->video) {
		reader->error = 1;
		return ENOTSUP;
	}

	/* Runs the command the opcode names. */
	switch (opcode) {
	case GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES:
		error = xe_video_capabilities(reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_FORMAT_PROPERTIES:
		error = xe_video_format_properties(reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_QUEUE_FAMILY_VIDEO_PROPERTIES:
		error = xe_video_family_properties(reader, reply);
		break;
	default:
		/*
		 * XXX unimplemented: the sessions and the parameters objects are
		 * refused as on a device without video.  The two encode queries
		 * and the recording opcodes stay refused for good: the device
		 * offers no encode, and a recording is the command buffer part's.
		 */
		reader->error = 1;
		error = ENOTSUP;
		break;
	}

	/* Reports why the command was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the command ran and replied. */
	return 0;
}

/*
 * Decodes one recorded video coding command into a new record.
 */
int
drv_xe_video_record(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct xe_video_command **result)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(opcode);

	/* XXX unimplemented: nothing is recorded yet. */
	*result = NULL;
	reader->error = 1;
	return ENOTSUP;
}

/*
 * Frees one recorded video command.
 *
 * XXX unimplemented: no record is made yet, so there is none to free.
 */
void
drv_xe_video_command_free(
	struct xe_video_command *command)
{
	UNUSED_PARAMETER(command);
}

/*
 * Runs the command buffers of a submission on the video decode queue family.
 */
uint32_t
drv_xe_video_submit(
	struct xe_vk_session *session,
	const struct xe_gfx_op *const *lists,
	const uint32_t *counts,
	uint32_t list_count)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(lists);
	UNUSED_PARAMETER(counts);
	UNUSED_PARAMETER(list_count);

	/* XXX unimplemented: a video submission is not run yet. */
	return (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT;
}

/*
 * Frees every video session and parameters object a closing node session left.
 *
 * XXX unimplemented: no video object is published yet.
 */
void
drv_xe_video_objects_release(
	struct xe_vk_session *session)
{
	UNUSED_PARAMETER(session);
}

/*
 * vkGetPhysicalDeviceVideoCapabilitiesKHR: [physical][present]{profile}
 * [present][shape: type, link...] -> [result][present]{capabilities, chain
 * nested in the shape's order}.
 */
static int
xe_video_capabilities(
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	uint32_t types[XE_VIDEO_MAX_CHAIN];
	uint32_t count;
	uint32_t index;
	uint32_t idc;
	uint32_t codec;
	uint64_t present;
	int32_t result;

	/* Skips the physical device and reads the profile, which decides the result. */
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	result = XE_VIDEO_ERROR_OPERATION;
	codec = XE_VIDEO_CODEC_H264;
	if (present != 0U)
		result = drv_xe_video_read_profile(reader, &idc, &codec);

	/* Reads the shape of the output: the capabilities record and what is chained to it. */
	count = 0U;
	present = drv_i915_wire_read_u64(reader);
	while (present != 0U && reader->error == 0) {
		/* Keeps each type, the first being the capabilities record's own. */
		if (count >= XE_VIDEO_MAX_CHAIN) {
			reader->error = 1;
			break;
		}
		types[count] = drv_i915_wire_read_u32(reader);
		count++;
		present = drv_i915_wire_read_u64(reader);
	}
	if (reader->error != 0)
		return EINVAL;

	/* The output must be a capabilities record. */
	if (count == 0U || types[0] != XE_VIDEO_TYPE_CAPABILITIES) {
		reader->error = 1;
		return EINVAL;
	}

	/* Every record chained to it must be one the decoder answers; an encode record is not. */
	for (index = 1U; index < count; index++) {
		if (types[index] != XE_VIDEO_TYPE_DECODE_CAPABILITIES &&
		    types[index] != XE_VIDEO_TYPE_H264_CAPABILITIES &&
		    types[index] != XE_VIDEO_TYPE_H265_CAPABILITIES) {
			reader->error = 1;
			return EINVAL;
		}
	}

	/* A profile the decoder does not take replies its reason only. */
	if (result != 0) {
		drv_i915_wire_reply_u32(reply, (uint32_t)result);
		return 0;
	}

	/* Replies the result and the records in the shape's order. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	xe_video_reply_capabilities(reply, types, count, codec);

	/* Succeeded: the capabilities are reported. */
	return 0;
}

/* Replies one output record of the capabilities' shape and, nested before its fields, the rest. */
static void
xe_video_reply_capabilities(
	struct i915_wire_writer *reply,
	const uint32_t *types,
	uint32_t count,
	uint32_t codec)
{
	char name[VK_MAX_EXTENSION_NAME_SIZE];
	uint32_t granularity;

	/* The record's type, then the link to the rest of the shape. */
	drv_i915_wire_reply_u32(reply, types[0]);
	if (count > 1U) {
		drv_i915_wire_reply_u64(reply, 1U);
		xe_video_reply_capabilities(reply, types + 1, count - 1U, codec);
	} else {
		drv_i915_wire_reply_u64(reply, 0U);
	}

	/* The record's fields. */
	switch (types[0]) {
	case XE_VIDEO_TYPE_CAPABILITIES:
		/* The general limits: whole macroblocks of H.264, whole CTBs of H.265. */
		granularity = XE_VIDEO_MB;
		if (codec == XE_VIDEO_CODEC_H265)
			granularity = XE_VIDEO_H265_GRANULARITY;
		drv_i915_wire_reply_u32(reply, XE_VIDEO_SEPARATE_REFERENCE_IMAGES);
		drv_i915_wire_reply_u64(reply, 32U);
		drv_i915_wire_reply_u64(reply, 1U);
		drv_i915_wire_reply_u32(reply, granularity);
		drv_i915_wire_reply_u32(reply, granularity);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MB);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MB);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MAX_EXTENT);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MAX_EXTENT);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MAX_DPB_SLOTS);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MAX_REFERENCES);

		/* The codec's header name, padded to its array, and version. */
		kern_memset(name, 0, sizeof(name));
		if (codec == XE_VIDEO_CODEC_H265) {
			kern_memcpy(name, XE_VIDEO_H265_STD_NAME, sizeof(XE_VIDEO_H265_STD_NAME));
		} else {
			kern_memcpy(name, XE_VIDEO_STD_NAME, sizeof(XE_VIDEO_STD_NAME));
		}
		drv_i915_wire_reply_u64(reply, VK_MAX_EXTENSION_NAME_SIZE);
		drv_i915_wire_reply_bytes(reply, name, sizeof(name));
		if (codec == XE_VIDEO_CODEC_H265) {
			drv_i915_wire_reply_u32(reply, XE_VIDEO_H265_STD_VERSION);
		} else {
			drv_i915_wire_reply_u32(reply, XE_VIDEO_STD_VERSION);
		}
		break;
	case XE_VIDEO_TYPE_DECODE_CAPABILITIES:
		/* The output picture is the reference picture. */
		drv_i915_wire_reply_u32(reply, XE_VIDEO_DPB_AND_OUTPUT_COINCIDE);
		break;
	case XE_VIDEO_TYPE_H264_CAPABILITIES:
		/* Level 5.1 and no field offset (progressive only). */
		drv_i915_wire_reply_u32(reply, XE_VIDEO_LEVEL_5_1);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 0U);
		break;
	case XE_VIDEO_TYPE_H265_CAPABILITIES:
		/* Level 5.1. */
		drv_i915_wire_reply_u32(reply, XE_VIDEO_H265_LEVEL_5_1);
		break;
	default:
		/* The shape was checked, so no other record gets here; none is answered. */
		reply->error = 1;
		break;
	}
}

/*
 * vkGetPhysicalDeviceVideoFormatPropertiesKHR: [physical][present]{format
 * info and its profile list}[present][capacity][array] -> [result][present]
 * [count][array]{format}.
 */
static int
xe_video_format_properties(
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_chain chain;
	uint64_t present;
	uint32_t type;
	uint32_t usage;
	uint32_t video_usage;
	int32_t result;

	/* Reads the format info: its type, its chain (the profile list) and the usage. */
	kern_memset(&chain, 0, sizeof(chain));
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	if (present != 1U || type != XE_VIDEO_TYPE_FORMAT_INFO)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	usage = drv_i915_wire_read_u32(reader);

	/* Reads the capacity, which the one format always fits. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	drv_xe_video_chain_free(&chain);
	if (reader->error != 0)
		return EINVAL;

	/* The profiles must all be ones the codec takes; the usages are decode, readback and sampling. */
	result = 0;
	video_usage = XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB |
		      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	if (!chain.has_profile_list || chain.profile_count == 0U) {
		result = XE_VIDEO_ERROR_OPERATION;
	} else if (!chain.profiles_supported) {
		result = chain.profile_error;
	} else if ((usage & ~video_usage) != 0U) {
		result = XE_VIDEO_ERROR_IMAGE_USAGE;
	}

	/* An unsupported query replies its reason only. */
	if (result != 0) {
		drv_i915_wire_reply_u32(reply, (uint32_t)result);
		return 0;
	}

	/*
	 * Replies the one format: NV12, identity swizzle, planes viewable in
	 * their own formats, 2D, optimal (Tile4), decode output, reference,
	 * readback and sampling.
	 */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, 1U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, XE_VIDEO_TYPE_FORMAT_PROPERTIES);
	drv_i915_wire_reply_u64(reply, 0U);
	drv_i915_wire_reply_u32(reply, XE_VIDEO_FORMAT_NV12);
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u32(reply, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
	drv_i915_wire_reply_u32(reply, VK_IMAGE_TYPE_2D);
	drv_i915_wire_reply_u32(reply, VK_IMAGE_TILING_OPTIMAL);
	drv_i915_wire_reply_u32(reply, video_usage);

	/* Succeeded: the format is reported. */
	return 0;
}

/*
 * The codec operations of each queue family: [physical][count] ->
 * [present][count]{operations}.  Family 1 decodes H.264 and H.265.
 */
static int
xe_video_family_properties(
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	uint32_t count;
	uint32_t index;

	/* Skips the physical device and reads the family count, which is the two families. */
	(void)drv_i915_wire_read_u64(reader);
	count = drv_i915_wire_read_u32(reader);
	if (reader->error != 0 || count != 2U)
		return EINVAL;

	/* Replies one word for each family: none for graphics, H.264 and H.265 decode for the video family. */
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, count);
	for (index = 0U; index < count; index++) {
		/* Only the video family decodes. */
		if (index == 1U)
			drv_i915_wire_reply_u32(reply, XE_VIDEO_OP_DECODE_H264 | XE_VIDEO_OP_DECODE_H265);
		else
			drv_i915_wire_reply_u32(reply, 0U);
	}

	/* Succeeded: the families' codec operations are reported. */
	return 0;
}
