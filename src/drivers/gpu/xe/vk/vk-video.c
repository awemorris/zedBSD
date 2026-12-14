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
#include "vk-video-hcp.h"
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
 * (more than H.264's four row stores), a motion vector buffer for each DPB
 * slot and a spare one.  bound_mask holds one bit for each, so it stays
 * under 32.
 */
#define XE_VIDEO_MAX_BINDS		(XE_VIDEO_HCP_LINE_BUFFERS + XE_VIDEO_MAX_DPB_SLOTS + 1U)

/* The row stores an H.264 session has before its motion vector buffers (intra, deblocking, BSD/MPC and MPR). */
#define XE_VIDEO_ROW_STORES		4U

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
static int xe_video_session_create(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_video_session_destroy(struct xe_vk_session *session, struct i915_wire_reader *reader);
static int xe_video_requirements(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_video_session_sizes(const struct xe_video_session *video, uint32_t index, uint64_t *size);
static int xe_video_bind(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_video_parameters_create(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_video_parameters_update(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_video_parameters_destroy(struct xe_vk_session *session, struct i915_wire_reader *reader);
static void xe_video_session_free(struct xe_vk_session *session, struct xe_video_session *video);
static uint32_t xe_video_mbs(uint32_t pixels);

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
	case GPU_OP_CREATE_VIDEO_SESSION:
		error = xe_video_session_create(session, reader, reply);
		break;
	case GPU_OP_DESTROY_VIDEO_SESSION:
		error = xe_video_session_destroy(session, reader);
		break;
	case GPU_OP_GET_VIDEO_SESSION_MEMORY_REQUIREMENTS:
		error = xe_video_requirements(session, reader, reply);
		break;
	case GPU_OP_BIND_VIDEO_SESSION_MEMORY:
		error = xe_video_bind(session, reader, reply);
		break;
	case GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS:
		error = xe_video_parameters_create(session, reader, reply);
		break;
	case GPU_OP_UPDATE_VIDEO_SESSION_PARAMETERS:
		error = xe_video_parameters_update(session, reader, reply);
		break;
	case GPU_OP_DESTROY_VIDEO_SESSION_PARAMETERS:
		error = xe_video_parameters_destroy(session, reader);
		break;
	default:
		/*
		 * The two encode queries are refused for good (the device offers
		 * no encode), and a recording opcode is the command buffer part's.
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
 */
void
drv_xe_video_objects_release(
	struct xe_vk_session *session)
{
	struct xe_video_session *video;
	struct xe_video_parameters *parameters;

	/* The parameters objects, with their sets. */
	for (;;) {
		parameters = drv_xe_vk_object_take(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, NULL, NULL);
		if (parameters == NULL)
			break;

		/* Frees the one taken. */
		drv_xe_video_parameters_free(parameters);
	}

	/* The sessions, with their batch objects. */
	for (;;) {
		video = drv_xe_vk_object_take(session, XE_VK_OBJ_VIDEO_SESSION, NULL, NULL);
		if (video == NULL)
			break;

		/* Frees the one taken. */
		xe_video_session_free(session, video);
	}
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

/*
 * vkCreateVideoSessionKHR: [device][present]{create info}[allocator][present]
 * [identity] -> [result][present][identity].
 *
 * The session makes no hardware context: the node session's video context
 * is made by its first run.
 */
static int
xe_video_session_create(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_session *video;
	struct xe_video_chain chain;
	char name[VK_MAX_EXTENSION_NAME_SIZE];
	uint64_t present;
	uint64_t identity;
	uint32_t type;
	uint32_t family;
	uint32_t flags;
	uint32_t picture_format;
	uint32_t reference_format;
	uint32_t width;
	uint32_t height;
	uint32_t slots;
	uint32_t references;
	uint32_t version;
	uint32_t newest;
	uint32_t profile_idc;
	uint32_t codec;
	int32_t profile;
	int32_t result;
	int different;
	int error;

	/* Reads the create info: [type][chain][family][flags]. */
	kern_memset(&chain, 0, sizeof(chain));
	kern_memset(name, 0, sizeof(name));
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	if (present != 1U || type != XE_VIDEO_TYPE_SESSION_CREATE)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	family = drv_i915_wire_read_u32(reader);
	flags = drv_i915_wire_read_u32(reader);

	/* Reads the profile, the formats, the limits and the header's name and version. */
	profile = XE_VIDEO_ERROR_OPERATION;
	profile_idc = 0U;
	codec = XE_VIDEO_CODEC_H264;
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		profile = drv_xe_video_read_profile(reader, &profile_idc, &codec);
	picture_format = drv_i915_wire_read_u32(reader);
	width = drv_i915_wire_read_u32(reader);
	height = drv_i915_wire_read_u32(reader);
	reference_format = drv_i915_wire_read_u32(reader);
	slots = drv_i915_wire_read_u32(reader);
	references = drv_i915_wire_read_u32(reader);
	version = 0U;
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		drv_xe_video_read_extension(reader, name, &version);

	/* Skips pAllocator and the output's present word, and reads the identity. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	drv_xe_video_chain_free(&chain);
	if (reader->error != 0)
		return EINVAL;

	/* The header the session was written for is its codec's own, at its newest version or an older one. */
	if (codec == XE_VIDEO_CODEC_H265) {
		different = kern_strcmp(name, XE_VIDEO_H265_STD_NAME);
		newest = XE_VIDEO_H265_STD_VERSION;
	} else {
		different = kern_strcmp(name, XE_VIDEO_STD_NAME);
		newest = XE_VIDEO_STD_VERSION;
	}

	/* Checks the session against what the codec takes; the first reason is the result. */
	result = profile;
	if (result != 0) {
		/* The profile's own reason. */
	} else if (family != 1U) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (flags != 0U) {
		/* Protected content and inline queries are not offered. */
		result = VK_ERROR_FEATURE_NOT_PRESENT;
	} else if (picture_format != XE_VIDEO_FORMAT_NV12 || reference_format != XE_VIDEO_FORMAT_NV12) {
		result = XE_VIDEO_ERROR_FORMAT;
	} else if (width == 0U || height == 0U || width > XE_VIDEO_MAX_EXTENT || height > XE_VIDEO_MAX_EXTENT) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (slots > XE_VIDEO_MAX_DPB_SLOTS || references > XE_VIDEO_MAX_REFERENCES) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (different != 0 || version > newest) {
		result = XE_VIDEO_ERROR_STD_VERSION;
	}

	/* A refused session replies its reason only. */
	if (result != 0) {
		drv_i915_wire_reply_u32(reply, (uint32_t)result);
		return 0;
	}

	/* Allocates the session with its limits, every slot inactive and nothing bound. */
	video = kern_calloc(1U, sizeof(*video));
	if (video == NULL) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
		return 0;
	}
	video->codec = codec;
	video->profile_idc = profile_idc;
	video->width_mbs = xe_video_mbs(width);
	video->height_mbs = xe_video_mbs(height);
	video->width = width;
	video->height = height;
	video->max_dpb_slots = slots;
	video->max_references = references;
	video->row_stores = XE_VIDEO_ROW_STORES;
	if (codec == XE_VIDEO_CODEC_H265)
		video->row_stores = XE_VIDEO_HCP_LINE_BUFFERS;
	video->bind_count = video->row_stores + slots + 1U;

	/* An H.265 session's scratch: the slice segments and the resolved decode. */
	if (codec == XE_VIDEO_CODEC_H265) {
		video->h265_slices = kern_calloc(XE_VIDEO_MAX_SLICES, sizeof(*video->h265_slices));
		video->hcp = kern_calloc(1U, sizeof(*video->hcp));
		if (video->h265_slices == NULL || video->hcp == NULL) {
			kern_free(video->h265_slices);
			kern_free(video->hcp);
			kern_free(video);
			drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
			return 0;
		}
	}

	/* Publishes the session under its identity. */
	error = drv_xe_vk_object_insert(session, XE_VK_OBJ_VIDEO_SESSION, identity, video);
	if (error != 0) {
		kern_free(video->h265_slices);
		kern_free(video->hcp);
		kern_free(video);
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
		return 0;
	}

	/* Replies VK_SUCCESS and the identity. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, identity);

	/* Succeeded: the session exists. */
	return 0;
}

/* vkDestroyVideoSessionKHR: [device][session][allocator], no reply body; bound memory stays the application's. */
static int
xe_video_session_destroy(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	struct xe_video_session *video;
	uint64_t identity;

	/* Skips the device, reads the session and skips pAllocator. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Forgets and frees the session; a null or unknown one is nothing. */
	video = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION, identity);
	if (video == NULL)
		return 0;
	drv_xe_vk_object_remove(session, XE_VK_OBJ_VIDEO_SESSION, identity);
	xe_video_session_free(session, video);

	/* Succeeded: the session is gone. */
	return 0;
}

/*
 * vkGetVideoSessionMemoryRequirementsKHR: [device][session][present][capacity]
 * [array] -> [result][present][count][array]{binding}.
 */
static int
xe_video_requirements(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_session *video;
	uint64_t identity;
	uint64_t size;
	uint32_t capacity;
	uint32_t index;

	/* Skips the device, reads the session and the capacity. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	capacity = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* An unknown session, or one whose bindings do not fit, is refused. */
	video = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION, identity);
	if (video == NULL || video->bind_count > capacity) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
		return 0;
	}

	/* Replies every binding with its size, the 4 KiB alignment and the one memory type. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, video->bind_count);
	drv_i915_wire_reply_u64(reply, video->bind_count);
	for (index = 0U; index < video->bind_count; index++) {
		/* One binding: its type, no chain, its index, its size, alignment and memory types. */
		xe_video_session_sizes(video, index, &size);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_TYPE_MEMORY_REQUIREMENTS);
		drv_i915_wire_reply_u64(reply, 0U);
		drv_i915_wire_reply_u32(reply, index);
		drv_i915_wire_reply_u64(reply, size);
		drv_i915_wire_reply_u64(reply, XE_VIDEO_ALIGN);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MEMORY_TYPES);
	}

	/* Succeeded: the bindings are reported. */
	return 0;
}

/*
 * The size of one binding of a session.  An H.264 session's: the four row
 * stores of 64, 256, 128 and 128 bytes for each macroblock of the widest
 * row, then a motion vector buffer of 128 bytes a macroblock of the
 * largest picture for each slot and for a picture without one, each
 * rounded up to 4 KiB.  An H.265 session's: the decoder's nine line
 * buffers, then a motion vector buffer for each slot and the spare one
 * (vk-video-hcp.c), each rounded up to 4 KiB.
 */
static void
xe_video_session_sizes(
	const struct xe_video_session *video,
	uint32_t index,
	uint64_t *size)
{
	uint64_t bytes;

	/*
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/anv_video.c
	 * (the H.264 row store sizes of the video session memory and the
	 * motion vector size of an image).
	 */
	if (video->codec == XE_VIDEO_CODEC_H265) {
		/* An H.265 session: the nine line buffers, then a motion vector buffer for each slot and the spare one. */
		if (index < XE_VIDEO_HCP_LINE_BUFFERS)
			bytes = drv_xe_video_hcp_line_bytes(index, video->width, video->height);
		else
			bytes = drv_xe_video_hcp_motion_bytes(video->width, video->height);
	} else if (index == 0U) {
		/* The intra row store. */
		bytes = (uint64_t)video->width_mbs * 64U;
	} else if (index == 1U) {
		/* The deblocking filter row store. */
		bytes = (uint64_t)video->width_mbs * 256U;
	} else if (index == 2U || index == 3U) {
		/* The BSD/MPC and the MPR row stores. */
		bytes = (uint64_t)video->width_mbs * 128U;
	} else {
		/* A direct motion vector buffer, of each slot and the spare one. */
		bytes = (uint64_t)video->width_mbs * video->height_mbs * 128U;
	}

	/* Every binding is whole 4 KiB pages. */
	*size = (bytes + XE_VIDEO_ALIGN - 1U) & ~(uint64_t)(XE_VIDEO_ALIGN - 1U);
}

/*
 * vkBindVideoSessionMemoryKHR: [device][session][count][array]{bind} -> [result].
 *
 * The memory is kept by its identity and looked up again at each submit.
 */
static int
xe_video_bind(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_session *video;
	struct xe_video_bind incoming;
	struct xe_video_bind kept[XE_VIDEO_MAX_BINDS];
	uint32_t indexes[XE_VIDEO_MAX_BINDS];
	struct xe_gfx_memory *memory;
	struct xe_video_chain chain;
	uint64_t identity;
	uint64_t count;
	uint64_t item;
	uint64_t size;
	uint32_t type;
	uint32_t index;
	uint32_t taken;
	uint32_t seen;
	int32_t result;

	/* Skips the device, reads the session and the binding count. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Reads every binding: [type][chain][index][memory][offset][size]; the first wrong one decides. */
	video = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION, identity);
	result = 0;
	if (video == NULL)
		result = VK_ERROR_INITIALIZATION_FAILED;
	taken = 0U;
	seen = 0U;
	for (item = 0U; item < count && reader->error == 0; item++) {
		/* One binding. */
		kern_memset(&chain, 0, sizeof(chain));
		type = drv_i915_wire_read_u32(reader);
		if (type != XE_VIDEO_TYPE_BIND_MEMORY)
			reader->error = 1;
		drv_xe_video_read_chain(reader, &chain, 0U);
		drv_xe_video_chain_free(&chain);
		index = drv_i915_wire_read_u32(reader);
		incoming.memory = drv_i915_wire_read_u64(reader);
		incoming.offset = drv_i915_wire_read_u64(reader);
		incoming.size = drv_i915_wire_read_u64(reader);

		/* After a refusal the rest is only read. */
		if (result != 0)
			continue;

		/* A binding past the session's, or more of them than it has, is refused. */
		if (index >= video->bind_count || item >= video->bind_count) {
			result = VK_ERROR_INITIALIZATION_FAILED;
			continue;
		}

		/* An index named twice in one call is refused. */
		if ((seen & (1U << index)) != 0U) {
			result = VK_ERROR_INITIALIZATION_FAILED;
			continue;
		}
		seen |= 1U << index;

		/* The memory must exist, and the range be in it, page-aligned and large enough. */
		memory = drv_xe_vk_object_lookup(session, XE_VK_OBJ_MEMORY, incoming.memory);
		xe_video_session_sizes(video, index, &size);
		if (memory == NULL ||
		    (incoming.offset % XE_VIDEO_ALIGN) != 0U ||
		    incoming.offset > memory->size ||
		    incoming.size > memory->size - incoming.offset ||
		    incoming.size < size) {
			result = VK_ERROR_INITIALIZATION_FAILED;
			continue;
		}

		/* Keeps the binding until every one is read. */
		kept[taken] = incoming;
		indexes[taken] = index;
		taken++;
	}
	if (reader->error != 0)
		return EINVAL;

	/* Binds them all, or none when one was refused. */
	if (result == 0) {
		for (index = 0U; index < taken; index++) {
			video->binds[indexes[index]] = kept[index];
			video->bound_mask |= 1U << indexes[index];
		}
	}

	/* Replies the result. */
	drv_i915_wire_reply_u32(reply, (uint32_t)result);

	/* Succeeded: the command was decoded; the reply carries its result. */
	return 0;
}

/*
 * vkCreateVideoSessionParametersKHR: [device][present]{create info: chain
 * (the codec's create and add), flags, template, session}[allocator]
 * [present][identity] -> [result][present][identity].
 */
static int
xe_video_parameters_create(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_parameters *parameters;
	struct xe_video_parameters *source;
	struct xe_video_session *video;
	struct xe_video_chain chain;
	uint64_t present;
	uint64_t identity;
	uint64_t template_identity;
	uint64_t session_identity;
	uint32_t type;
	int32_t result;
	int error;

	/* Reads the create info: [type][chain][flags][template][session], then the identity. */
	kern_memset(&chain, 0, sizeof(chain));
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	if (present != 1U || type != XE_VIDEO_TYPE_PARAMETERS_CREATE)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	(void)drv_i915_wire_read_u32(reader);
	template_identity = drv_i915_wire_read_u64(reader);
	session_identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0) {
		drv_xe_video_chain_free(&chain);
		return EINVAL;
	}

	/* The session must exist and its codec's create record be given; a template must be of the same session. */
	result = 0;
	source = NULL;
	if (template_identity != 0U)
		source = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, template_identity);
	video = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION, session_identity);
	if (video == NULL) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (video->codec == XE_VIDEO_CODEC_H264 && !chain.has_h264_create) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (video->codec == XE_VIDEO_CODEC_H265 && !chain.has_h265_create) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (template_identity != 0U && (source == NULL || source->session != session_identity)) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	}

	/* A refused object replies its reason only. */
	if (result != 0) {
		drv_xe_video_chain_free(&chain);
		drv_i915_wire_reply_u32(reply, (uint32_t)result);
		return 0;
	}

	/* Allocates the object. */
	parameters = kern_calloc(1U, sizeof(*parameters));
	if (parameters == NULL) {
		drv_xe_video_chain_free(&chain);
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
		return 0;
	}
	parameters->session = session_identity;
	parameters->codec = video->codec;
	parameters->max_vps = chain.max_vps;
	parameters->max_sps = chain.max_sps;
	parameters->max_pps = chain.max_pps;

	/* Copies the template's sets, then takes the new ones, which replace sets of the same key. */
	error = 0;
	if (source != NULL)
		error = drv_xe_video_parameters_copy(parameters, source);
	if (error == 0)
		error = drv_xe_video_parameters_take(parameters, &chain, 1);
	drv_xe_video_chain_free(&chain);

	/* Publishes the object under its identity. */
	if (error == 0)
		error = drv_xe_vk_object_insert(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, identity, parameters);
	if (error != 0) {
		drv_xe_video_parameters_free(parameters);
		result = VK_ERROR_INITIALIZATION_FAILED;
		if (error == ENOMEM)
			result = VK_ERROR_OUT_OF_HOST_MEMORY;
		drv_i915_wire_reply_u32(reply, (uint32_t)result);
		return 0;
	}

	/* Replies VK_SUCCESS and the identity. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, identity);

	/* Succeeded: the object exists. */
	return 0;
}

/*
 * vkUpdateVideoSessionParametersKHR: [device][parameters][present]{update
 * info: chain (add), sequence count} -> [result].
 *
 * The update adds its sets whole or not at all.
 */
static int
xe_video_parameters_update(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_parameters *parameters;
	struct xe_video_chain chain;
	uint64_t identity;
	uint64_t present;
	uint32_t type;
	uint32_t sequence;
	int32_t result;
	int error;

	/* Reads the object and the update info: [type][chain][sequence count]. */
	kern_memset(&chain, 0, sizeof(chain));
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	if (present != 1U || type != XE_VIDEO_TYPE_PARAMETERS_UPDATE)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	sequence = drv_i915_wire_read_u32(reader);
	if (reader->error != 0) {
		drv_xe_video_chain_free(&chain);
		return EINVAL;
	}

	/* The object must exist and the update be the next one. */
	result = 0;
	parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, identity);
	if (parameters == NULL || sequence != parameters->update_sequence + 1U)
		result = VK_ERROR_INITIALIZATION_FAILED;

	/* Adds the sets; a malformed add or a key already held refuses the whole update. */
	if (result == 0) {
		error = drv_xe_video_parameters_take(parameters, &chain, 0);
		if (error == ENOMEM)
			result = VK_ERROR_OUT_OF_HOST_MEMORY;
		else if (error != 0)
			result = VK_ERROR_INITIALIZATION_FAILED;
	}
	drv_xe_video_chain_free(&chain);

	/* The update counts only when it was taken. */
	if (result == 0)
		parameters->update_sequence = sequence;

	/* Replies the result. */
	drv_i915_wire_reply_u32(reply, (uint32_t)result);

	/* Succeeded: the command was decoded; the reply carries its result. */
	return 0;
}

/* vkDestroyVideoSessionParametersKHR: [device][parameters][allocator], no reply body. */
static int
xe_video_parameters_destroy(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	struct xe_video_parameters *parameters;
	uint64_t identity;

	/* Skips the device, reads the object and skips pAllocator. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Forgets and frees the object with its sets; a null or unknown one is nothing. */
	parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, identity);
	if (parameters == NULL)
		return 0;
	drv_xe_vk_object_remove(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, identity);
	drv_xe_video_parameters_free(parameters);

	/* Succeeded: the object is gone. */
	return 0;
}

/*
 * Frees a video session: its batch object, when it has one (a lost
 * session's, which the GPU may still read, is kept by the object's destroy
 * as every object whose translations could not be proven gone), its
 * scratch and itself.
 */
static void
xe_video_session_free(
	struct xe_vk_session *session,
	struct xe_video_session *video)
{
	/* The batch object, which the destroy unmaps and frees (or keeps when it cannot prove the GPU is done). */
	if (video->batch != NULL)
		drv_xe_gfx_object_destroy(session, video->batch);

	/* The scratch and the session. */
	kern_free(video->h265_slices);
	kern_free(video->hcp);
	kern_free(video);
}

/* The macroblocks that cover a number of pixels. */
static uint32_t
xe_video_mbs(
	uint32_t pixels)
{
	/* Rounds up to whole macroblocks. */
	return (pixels + XE_VIDEO_MB - 1U) / XE_VIDEO_MB;
}
