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
#include "vk-genxml.h"
#include "vk-internal.h"
#include "vk-object.h"
#include "vk-query.h"
#include "vk-session.h"
#include "vk-video-h265.h"
#include "vk-video-hcp.h"
#include "vk-video-mfx.h"
#include "vk-video-vdenc.h"
#include "vk-video-wire.h"
#include "../session.h"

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

/*
 * The H.264 encode standard syntax flags the device reports
 * (VkVideoEncodeH264StdFlagBitsKHR): every flag but separate colour
 * planes (0x1), scaling matrices (0x4) and weighted prediction (0x40),
 * which drv_xe_video_vdenc_check_sets() refuses.
 */
#define XE_VIDEO_ENCODE_STD_FLAGS	0x001fffbaU

/* The bit rate the encode capabilities report as the largest (the constant QP encoder has no bit rate). */
#define XE_VIDEO_ENCODE_MAX_BITRATE	100000000ULL

/* The bytes of an encoded parameters reply: one SPS and one PPS at most. */
#define XE_VIDEO_ENCODED_MAX_BYTES	(2U * XE_VIDEO_VDENC_PS_MAX_BYTES)

/* The size of an H.264 session's batch object: one picture's MFX commands at most, in whole pages. */
#define XE_VIDEO_BATCH_BYTES		32768U

/* The size of an encode session's feedback object: one page, of which the frame's byte count takes the first dword. */
#define XE_VIDEO_FEEDBACK_OBJECT_BYTES	4096U

/* The bits of an H.264 encode picture's flags (as libvulkan packs StdVideoEncodeH264PictureInfoFlags). */
#define XE_VIDEO_ENCODE_PICTURE_IDR	(1U << 0)
#define XE_VIDEO_ENCODE_PICTURE_REF	(1U << 1)

/* The size of an H.265 session's batch object: one picture's HCP commands at most plus the batch's end, in whole pages. */
#define XE_VIDEO_H265_BATCH_BYTES	(((XE_VIDEO_HCP_MAX_DWORDS + 2U) * 4U + 4095U) & ~4095U)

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

	/*
	 * An encode session's feedback object, made at its first encode that
	 * runs: the engine stores the frame's byte count in its first dword.
	 * NULL until then, and for any other session.
	 */
	struct xe_user_object *feedback;

	/* Where each slice of the decode being written begins (after its start code) and ends, from the range's start. */
	uint32_t slice_starts[XE_VIDEO_MAX_SLICES];
	uint32_t slice_ends[XE_VIDEO_MAX_SLICES];

	/* An H.265 session's scratch, made with it: the slice segments read and the decode resolved (too large for the stack). */
	struct xe_video_h265_slice *h265_slices;
	struct xe_video_hcp_decode *hcp;
};

/*
 * One recorded video command: a begin, a control, a decode, an encode or an end.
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

	/*
	 * An encode: the destination buffer, range and offset are the decode's
	 * bitstream fields above, the source picture its `destination`, and
	 * the setup slot and the references as the decode's.  The bytes the
	 * application encoded before this picture (a rate control figure the
	 * constant QP encoder does not use) and the H.264 encode picture the
	 * chain carried.
	 */
	uint32_t preceding_bytes;
	int has_encode_picture;
	struct xe_video_encode_picture encode_picture;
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
static int xe_video_quality_level(struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_video_reply_quality(struct i915_wire_writer *reply, const uint32_t *types, uint32_t count, uint32_t idc);
static int xe_video_encoded_parameters(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_video_reply_feedback(struct i915_wire_writer *reply, const uint32_t *types, uint32_t count);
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
static struct xe_video_simulation *xe_video_simulated(struct xe_video_simulation *table, uint32_t *count, struct xe_vk_session *session, uint64_t identity);
static int xe_video_simulate(struct xe_vk_session *session, const struct xe_gfx_op *const *lists, const uint32_t *counts, uint32_t list_count, int apply);
static int xe_video_simulate_begin(struct xe_vk_session *session, const struct xe_video_command *command, struct xe_video_simulation *state);
static int xe_video_simulate_decode(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, struct xe_video_simulation *state);
static int xe_video_bound(struct xe_vk_session *session, const struct xe_video_session *video);
static const struct xe_video_slot_info *xe_video_begin_slot(const struct xe_video_command *begin, int32_t index);
static int xe_video_begin_picture(const struct xe_video_command *begin, const struct xe_video_resource *picture);
static int xe_video_same_picture(const struct xe_video_resource *first, const struct xe_video_resource *second);
static const char *xe_video_check(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, struct xe_video_session *video, struct xe_video_mfx_decode *decode);
static const char *xe_video_check_slices(struct xe_vk_session *session, const struct xe_video_command *command, struct xe_video_session *video, struct xe_video_mfx_decode *decode);
static const char *xe_video_check_picture(struct xe_vk_session *session, const struct xe_video_resource *picture, uint32_t width_mbs, uint32_t height_mbs, const struct xe_gfx_image *reference, uint32_t usage);
static const char *xe_video_check_binds(struct xe_vk_session *session, const struct xe_video_session *video);
static const struct xe_gfx_image *xe_video_view_image(struct xe_vk_session *session, uint64_t view);
static int xe_video_is_reference(const struct xe_video_command *command);
static void xe_video_skip(const char *reason);
static uint64_t xe_video_bind_address(struct xe_vk_session *session, const struct xe_video_session *video, uint32_t index);
static uint64_t xe_video_picture_address(struct xe_vk_session *session, uint64_t view);
static const char *xe_video_h265_prepare(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, struct xe_video_session *video);
static void xe_video_resolve(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, const struct xe_video_session *video, struct xe_video_mfx_decode *decode);
static int xe_video_batch_make(struct xe_vk_session *session, struct xe_video_session *video, uint32_t bytes);
static int xe_video_batch_finish(struct xe_video_session *video);
static int xe_video_write(struct xe_vk_session *session, struct xe_video_session *video, const struct xe_video_mfx_decode *decode);
static int xe_video_h265_write(struct xe_vk_session *session, struct xe_video_session *video);
static int xe_video_run(struct xe_vk_session *session, struct xe_video_session *video);
static int xe_video_simulate_encode(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, struct xe_video_simulation *state);
static const char *xe_video_encode_check(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, struct xe_video_session *video, const struct xe_video_sps **sps, const struct xe_video_pps **pps);
static int xe_video_encode_write(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, struct xe_video_session *video, const char **reason);
static const char *xe_video_encode_resolve(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_command *begin, const struct xe_video_session *video, const struct xe_video_sps *sps, const struct xe_video_pps *pps, struct xe_video_vdenc_encode *enc);
static uint64_t xe_video_encode_bytes(struct xe_vk_session *session, const struct xe_video_command *command, const struct xe_video_session *video);
static void xe_video_skip_encode(const char *reason);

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
	case GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES:
		error = xe_video_quality_level(reader, reply);
		break;
	case GPU_OP_GET_ENCODED_VIDEO_SESSION_PARAMETERS:
		error = xe_video_encoded_parameters(session, reader, reply);
		break;
	default:
		/* A recording opcode is the command buffer part's. */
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
 * Decodes one recorded video coding command (a begin, a control, a decode,
 * an encode or an end) into a new record.
 *
 * The reader stands after the command buffer's identity.  The record is the
 * caller's to keep in an operation or to free.  Returns ENOMEM when the
 * record cannot be made (the command is still decoded to its end), EINVAL
 * for a malformed command, and ENOTSUP on a device without video or for an
 * opcode that is not a video coding recording.
 */
int
drv_xe_video_record(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct xe_video_command **result)
{
	struct xe_video_command scratch;
	struct xe_video_command *command;
	struct xe_video_chain chain;
	uint64_t present;
	uint32_t type;
	uint32_t index;

	/* Nothing is handed out on failure. */
	*result = NULL;

	/* Refuses video commands on a device without video decode, and the recordings it does not take. */
	if (!session->vk->video) {
		reader->error = 1;
		return ENOTSUP;
	}
	if (opcode != GPU_OP_CMD_BEGIN_VIDEO_CODING &&
	    opcode != GPU_OP_CMD_END_VIDEO_CODING &&
	    opcode != GPU_OP_CMD_CONTROL_VIDEO_CODING &&
	    opcode != GPU_OP_CMD_DECODE_VIDEO &&
	    opcode != GPU_OP_CMD_ENCODE_VIDEO) {
		reader->error = 1;
		return ENOTSUP;
	}

	/* Makes the record; without one the command is decoded into scratch and dropped. */
	command = kern_calloc(1U, sizeof(*command));
	if (command == NULL) {
		kern_memset(&scratch, 0, sizeof(scratch));
		command = &scratch;
	}
	command->opcode = opcode;

	/* Reads the structure's presence, its type and its chain. */
	kern_memset(&chain, 0, sizeof(chain));
	present = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	if (present != 1U)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);

	/* Reads the fields of the command's structure. */
	switch (opcode) {
	case GPU_OP_CMD_BEGIN_VIDEO_CODING:
		/* [flags][session][parameters][count][array]{slot}. */
		if (type != XE_VIDEO_TYPE_BEGIN)
			reader->error = 1;
		command->flags = drv_i915_wire_read_u32(reader);
		command->session = drv_i915_wire_read_u64(reader);
		command->parameters = drv_i915_wire_read_u64(reader);
		drv_xe_video_record_slots(reader, command->slots, XE_VIDEO_MAX_BEGIN_SLOTS, &command->slot_count, &command->oversize);
		break;
	case GPU_OP_CMD_END_VIDEO_CODING:
		/* [flags]. */
		if (type != XE_VIDEO_TYPE_END)
			reader->error = 1;
		command->flags = drv_i915_wire_read_u32(reader);
		break;
	case GPU_OP_CMD_CONTROL_VIDEO_CODING:
		/* [flags]. */
		if (type != XE_VIDEO_TYPE_CONTROL)
			reader->error = 1;
		command->flags = drv_i915_wire_read_u32(reader);
		break;
	case GPU_OP_CMD_ENCODE_VIDEO:
		/* vkCmdEncodeVideoKHR: [flags][buffer][offset][range][resource: source][present]{setup}[count][array]{slot}[preceding bytes]. */
		if (type != XE_VIDEO_TYPE_ENCODE)
			reader->error = 1;
		command->flags = drv_i915_wire_read_u32(reader);
		command->buffer = drv_i915_wire_read_u64(reader);
		command->offset = drv_i915_wire_read_u64(reader);
		command->range = drv_i915_wire_read_u64(reader);
		drv_xe_video_read_resource(reader, &command->destination);
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			command->has_setup = 1;
			drv_xe_video_read_slot(reader, &command->setup);
		}
		drv_xe_video_record_slots(reader, command->references, XE_VIDEO_MAX_REFERENCES, &command->reference_count, &command->oversize);
		command->preceding_bytes = drv_i915_wire_read_u32(reader);

		/* Keeps the H.264 encode picture the chain carried. */
		command->has_encode_picture = chain.has_encode_picture;
		command->encode_picture = chain.encode_picture;
		break;
	default:
		/* vkCmdDecodeVideoKHR: [flags][buffer][offset][range][resource][present]{setup}[count][array]{slot}. */
		if (type != XE_VIDEO_TYPE_DECODE)
			reader->error = 1;
		command->flags = drv_i915_wire_read_u32(reader);
		command->buffer = drv_i915_wire_read_u64(reader);
		command->offset = drv_i915_wire_read_u64(reader);
		command->range = drv_i915_wire_read_u64(reader);
		drv_xe_video_read_resource(reader, &command->destination);
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U) {
			command->has_setup = 1;
			drv_xe_video_read_slot(reader, &command->setup);
		}
		drv_xe_video_record_slots(reader, command->references, XE_VIDEO_MAX_REFERENCES, &command->reference_count, &command->oversize);

		/* Keeps the H.264 picture the chain carried. */
		command->has_picture = chain.has_picture;
		command->picture_flags = chain.picture_flags;
		command->sps_id = chain.sps_id;
		command->pps_id = chain.pps_id;
		command->frame_num = chain.picture_frame_num;
		command->idr_pic_id = chain.idr_pic_id;
		command->poc[0] = chain.picture_poc[0];
		command->poc[1] = chain.picture_poc[1];
		command->slice_count = chain.slice_count;
		for (index = 0U; index < chain.slice_count && index < XE_VIDEO_MAX_SLICES; index++)
			command->slices[index] = chain.slices[index];

		/* Or the H.265 picture: its flags carry IsReference as their own bit. */
		command->has_h265_picture = chain.has_h265_picture;
		command->h265_picture = chain.h265_picture;
		break;
	}

	/* A chain that carried parameter sets here is not this command's. */
	drv_xe_video_chain_free(&chain);

	/* Refuses a malformed command. */
	if (reader->error != 0) {
		if (command != &scratch)
			kern_free(command);
		return EINVAL;
	}

	/* Without a record the command was decoded but cannot be kept. */
	if (command == &scratch)
		return ENOMEM;

	/* Succeeded: the caller holds the record. */
	*result = command;
	return 0;
}

/*
 * Frees one recorded video command.
 */
void
drv_xe_video_command_free(
	struct xe_video_command *command)
{
	/* The record is one allocation. */
	kern_free(command);
}

/*
 * Runs the command buffers of a submission on the video decode queue family.
 *
 * Every operation of every command buffer is checked first, and the slot
 * transitions simulated on a copy of the sessions' state; a use against the
 * API's rules refuses the submission before anything runs.  Then the
 * operations run in order: the slots move, and each decode is checked
 * against what the decoder takes and skipped when it does not.  Returns the
 * VkResult of the submission.
 */
uint32_t
drv_xe_video_submit(
	struct xe_vk_session *session,
	const struct xe_gfx_op *const *lists,
	const uint32_t *counts,
	uint32_t list_count)
{
	int error;

	/* Checks and simulates the whole submission before anything runs. */
	error = xe_video_simulate(session, lists, counts, list_count, 0);
	if (error != 0)
		return (uint32_t)VK_ERROR_DEVICE_LOST;

	/* Runs it: the slots move, and every decode is checked and skipped or run. */
	error = xe_video_simulate(session, lists, counts, list_count, 1);
	if (error == ENOSPC)
		return (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY;
	if (error == ENOMEM)
		return (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY;
	if (error != 0)
		return (uint32_t)VK_ERROR_DEVICE_LOST;

	/* Succeeded: every operation ran or was skipped. */
	return 0U;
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
	int known;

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

	/*
	 * Every record chained to it must be one the codec's profile answers:
	 * a decode profile the decode records and an encode profile the encode
	 * records, never the other kind.
	 */
	for (index = 1U; index < count; index++) {
		if (codec == XE_VIDEO_CODEC_H264_ENCODE) {
			known = types[index] == XE_VIDEO_TYPE_ENCODE_CAPABILITIES ||
				types[index] == XE_VIDEO_TYPE_H264_ENCODE_CAPABILITIES;
		} else {
			known = types[index] == XE_VIDEO_TYPE_DECODE_CAPABILITIES ||
				types[index] == XE_VIDEO_TYPE_H264_CAPABILITIES ||
				types[index] == XE_VIDEO_TYPE_H265_CAPABILITIES;
		}
		if (!known) {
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
		} else if (codec == XE_VIDEO_CODEC_H264_ENCODE) {
			kern_memcpy(name, XE_VIDEO_ENCODE_STD_NAME, sizeof(XE_VIDEO_ENCODE_STD_NAME));
		} else {
			kern_memcpy(name, XE_VIDEO_STD_NAME, sizeof(XE_VIDEO_STD_NAME));
		}
		drv_i915_wire_reply_u64(reply, VK_MAX_EXTENSION_NAME_SIZE);
		drv_i915_wire_reply_bytes(reply, name, sizeof(name));
		if (codec == XE_VIDEO_CODEC_H265) {
			drv_i915_wire_reply_u32(reply, XE_VIDEO_H265_STD_VERSION);
		} else if (codec == XE_VIDEO_CODEC_H264_ENCODE) {
			drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_STD_VERSION);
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
	case XE_VIDEO_TYPE_ENCODE_CAPABILITIES:
		/*
		 * No flags, constant QP as the one rate control mode, one layer, a
		 * bit rate no encode reaches, the quality levels, whole macroblocks
		 * of input and the offset and bytes written as the feedback.
		 */
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_RATE_DISABLED);
		drv_i915_wire_reply_u32(reply, 1U);
		drv_i915_wire_reply_u64(reply, XE_VIDEO_ENCODE_MAX_BITRATE);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_QUALITY_LEVELS);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MB);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_MB);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_FEEDBACK_OFFSET | XE_VIDEO_FEEDBACK_BYTES);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_CAPABILITIES:
		/*
		 * No flags, level 5.1, one slice, one P picture L0 reference and no
		 * B or L1 reference, one temporal layer, QP 0 to 51, no GOP
		 * remaining frames, and the syntax the encoder writes.
		 */
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_LEVEL_5_1);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_MAX_SLICES);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_MAX_L0);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 1U);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 51U);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_STD_FLAGS);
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
	uint32_t decode_ops;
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

	/*
	 * The profiles must all be ones the codec takes.  The usages are readback
	 * and sampling for every list, the decode usages when every profile
	 * decodes and the encode usages when every profile encodes (a list that
	 * mixes them takes neither).
	 */
	result = 0;
	video_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	decode_ops = XE_VIDEO_OP_DECODE_H264 | XE_VIDEO_OP_DECODE_H265;
	if (chain.profile_ops != 0U && (chain.profile_ops & ~decode_ops) == 0U)
		video_usage |= XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB;
	else if (chain.profile_ops == XE_VIDEO_OP_ENCODE_H264)
		video_usage |= XE_VIDEO_USAGE_ENCODE_SRC | XE_VIDEO_USAGE_ENCODE_DPB;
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
	 * their own formats, 2D, optimal (Tile4), the list's video usages,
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
 * [present][count]{operations}.  Family 1 decodes H.264 and H.265 and
 * encodes H.264.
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

	/* Replies one word for each family: none for graphics, H.264 and H.265 decode and H.264 encode for the video family. */
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, count);
	for (index = 0U; index < count; index++) {
		/* Only the video family decodes and encodes. */
		if (index == 1U)
			drv_i915_wire_reply_u32(reply, XE_VIDEO_OP_DECODE_H264 | XE_VIDEO_OP_DECODE_H265 | XE_VIDEO_OP_ENCODE_H264);
		else
			drv_i915_wire_reply_u32(reply, 0U);
	}

	/* Succeeded: the families' codec operations are reported. */
	return 0;
}

/*
 * vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR: [physical]
 * [present]{quality level info: type, chain, [present]{profile}, level}
 * [present][shape: type, link...] -> [result][present]{properties, chain
 * nested in the shape's order}.
 *
 * Procedure referenced: Vulkan 1.3 specification,
 * VkVideoEncodeQualityLevelPropertiesKHR and
 * VkVideoEncodeH264QualityLevelPropertiesKHR.
 */
static int
xe_video_quality_level(
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_chain chain;
	uint32_t types[XE_VIDEO_MAX_CHAIN];
	uint32_t count;
	uint32_t index;
	uint32_t idc;
	uint32_t codec;
	uint32_t type;
	uint32_t level;
	uint64_t present;
	int32_t result;
	int known;

	/* Skips the physical device and reads the info: its type, its chain, the profile and the level. */
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	result = XE_VIDEO_ERROR_OPERATION;
	codec = XE_VIDEO_CODEC_H264;
	idc = 0U;
	level = 0U;
	if (present != 1U) {
		reader->error = 1;
	} else {
		type = drv_i915_wire_read_u32(reader);
		if (type != XE_VIDEO_TYPE_ENCODE_QUALITY_INFO)
			reader->error = 1;
		kern_memset(&chain, 0, sizeof(chain));
		drv_xe_video_read_chain(reader, &chain, 0U);
		drv_xe_video_chain_free(&chain);
		present = drv_i915_wire_read_u64(reader);
		if (present != 0U)
			result = drv_xe_video_read_profile(reader, &idc, &codec);
		level = drv_i915_wire_read_u32(reader);
	}

	/* Reads the shape of the output: the properties record and what is chained to it. */
	count = 0U;
	present = drv_i915_wire_read_u64(reader);
	while (present != 0U && reader->error == 0) {
		/* Keeps each type, the first being the properties record's own. */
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

	/* The output must be a quality level properties record with the H.264 one, if any, chained to it. */
	if (count == 0U || types[0] != XE_VIDEO_TYPE_ENCODE_QUALITY_PROPS) {
		reader->error = 1;
		return EINVAL;
	}
	for (index = 1U; index < count; index++) {
		known = types[index] == XE_VIDEO_TYPE_H264_ENCODE_QUALITY_PROPS;
		if (!known) {
			reader->error = 1;
			return EINVAL;
		}
	}

	/* A profile that is not an H.264 encode profile the device takes replies its reason only. */
	if (result == 0 && codec != XE_VIDEO_CODEC_H264_ENCODE)
		result = XE_VIDEO_ERROR_OPERATION;
	if (result == 0 && level >= XE_VIDEO_ENCODE_QUALITY_LEVELS)
		result = XE_VIDEO_ERROR_OPERATION;
	if (result != 0) {
		drv_i915_wire_reply_u32(reply, (uint32_t)result);
		return 0;
	}

	/* Replies the result and the records in the shape's order. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	xe_video_reply_quality(reply, types, count, idc);

	/* Succeeded: the quality level's properties are reported. */
	return 0;
}

/* Replies one output record of the quality level's shape and, nested before its fields, the rest. */
static void
xe_video_reply_quality(
	struct i915_wire_writer *reply,
	const uint32_t *types,
	uint32_t count,
	uint32_t idc)
{
	/* The record's type, then the link to the rest of the shape. */
	drv_i915_wire_reply_u32(reply, types[0]);
	if (count > 1U) {
		drv_i915_wire_reply_u64(reply, 1U);
		xe_video_reply_quality(reply, types + 1, count - 1U, idc);
	} else {
		drv_i915_wire_reply_u64(reply, 0U);
	}

	/* The record's fields. */
	switch (types[0]) {
	case XE_VIDEO_TYPE_ENCODE_QUALITY_PROPS:
		/* Constant QP, one layer. */
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_RATE_DISABLED);
		drv_i915_wire_reply_u32(reply, 1U);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_QUALITY_PROPS:
		/*
		 * No flags, a 60 frame GOP and IDR period, no B frames, one temporal
		 * layer, constant QPs of 24, 26 and 28, one L0 and no L1 reference,
		 * and CABAC for the profiles that have it (Main and High).
		 */
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 60U);
		drv_i915_wire_reply_u32(reply, 60U);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 1U);
		drv_i915_wire_reply_u32(reply, 24U);
		drv_i915_wire_reply_u32(reply, 26U);
		drv_i915_wire_reply_u32(reply, 28U);
		drv_i915_wire_reply_u32(reply, XE_VIDEO_ENCODE_MAX_L0);
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, idc != XE_VIDEO_PROFILE_BASELINE ? 1U : 0U);
		break;
	default:
		/* The shape was checked, so no other record gets here; none is answered. */
		reply->error = 1;
		break;
	}
}

/*
 * vkGetEncodedVideoSessionParametersKHR: [device][present]{get info: type,
 * chain (the H.264 get record), parameters}[present][shape: type, link...]
 * [capacity][has buffer] -> [result][present]{feedback records}[size]
 * [bytes].
 *
 * The bytes are the Annex-B SPS then PPS asked for.  The size is that of the
 * bytes; with a buffer too small for them it is 0 and the result
 * VK_INCOMPLETE, and no byte is replied.  With a buffer that holds them the
 * bytes follow, padded with zeros to a whole word.
 *
 * Procedure referenced: Vulkan 1.3 specification,
 * vkGetEncodedVideoSessionParametersKHR.
 */
static int
xe_video_encoded_parameters(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_video_parameters *parameters;
	struct xe_video_chain chain;
	uint8_t bytes[XE_VIDEO_ENCODED_MAX_BYTES];
	uint32_t types[XE_VIDEO_MAX_CHAIN];
	uint32_t count;
	uint32_t index;
	uint32_t has_buffer;
	uint32_t type;
	uint64_t present;
	uint64_t identity;
	uint64_t capacity;
	size_t total;
	size_t part;
	size_t emit;
	int known;

	/* Skips the device and reads the get info: its type, its chain and the parameters object. */
	kern_memset(&chain, 0, sizeof(chain));
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	if (present != 1U || type != XE_VIDEO_TYPE_ENCODE_PARAMETERS_GET)
		reader->error = 1;
	drv_xe_video_read_chain(reader, &chain, 0U);
	identity = drv_i915_wire_read_u64(reader);

	/* Reads the shape of the feedback, if the caller asked for one: its first record and what is chained to it. */
	count = 0U;
	present = drv_i915_wire_read_u64(reader);
	while (present != 0U && reader->error == 0) {
		/* Keeps each type, the first being the feedback record's own. */
		if (count >= XE_VIDEO_MAX_CHAIN) {
			reader->error = 1;
			break;
		}
		types[count] = drv_i915_wire_read_u32(reader);
		count++;
		present = drv_i915_wire_read_u64(reader);
	}
	capacity = drv_i915_wire_read_u64(reader);
	has_buffer = drv_i915_wire_read_u32(reader);
	drv_xe_video_chain_free(&chain);
	if (reader->error != 0)
		return EINVAL;

	/* A feedback shape is the feedback record with the H.264 one, if any, chained to it. */
	if (count != 0U && types[0] != XE_VIDEO_TYPE_ENCODE_PARAMETERS_FB) {
		reader->error = 1;
		return EINVAL;
	}
	for (index = 1U; index < count; index++) {
		known = types[index] == XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_FB;
		if (!known) {
			reader->error = 1;
			return EINVAL;
		}
	}

	/* An unknown object, one of another codec and a call without the H.264 get record are refused. */
	parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, identity);
	if (parameters == NULL || parameters->codec != XE_VIDEO_CODEC_H264_ENCODE || !chain.has_h264_encode_get) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
		return 0;
	}

	/* The SPS then the PPS asked for; a set the object does not hold, or one the packer refuses, adds nothing. */
	total = 0U;
	if (chain.write_std_sps != 0U && chain.get_sps_id < XE_VIDEO_SPS_IDS &&
	    parameters->sps[chain.get_sps_id] != NULL) {
		part = 0U;
		if (drv_xe_video_vdenc_pack_sps(parameters->sps[chain.get_sps_id], bytes, sizeof(bytes), &part) == 0)
			total += part;
	}
	if (chain.write_std_pps != 0U && chain.get_pps_id < XE_VIDEO_PPS_IDS &&
	    parameters->pps[chain.get_pps_id] != NULL) {
		part = 0U;
		if (drv_xe_video_vdenc_pack_pps(parameters->pps[chain.get_pps_id], bytes + total, sizeof(bytes) - total, &part) == 0)
			total += part;
	}

	/* A buffer too small for the bytes gets none of them: VK_INCOMPLETE and a size of 0. */
	emit = total;
	if (has_buffer != 0U && capacity < total)
		emit = 0U;

	/* Replies the result, the feedback (the encoder overrides nothing), the size and the bytes. */
	if (has_buffer != 0U && capacity < total)
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_INCOMPLETE);
	else
		drv_i915_wire_reply_u32(reply, 0U);
	if (count != 0U) {
		drv_i915_wire_reply_u64(reply, 1U);
		xe_video_reply_feedback(reply, types, count);
	}
	drv_i915_wire_reply_u64(reply, (uint64_t)emit);

	/* The library reads a byte run padded to whole words. */
	if (has_buffer != 0U && emit != 0U)
		i915_vkc_reply_bytes(reply, bytes, emit);

	/* Succeeded: the encoded parameters are reported. */
	return 0;
}

/* Replies one record of the feedback's shape and, nested before its fields, the rest. */
static void
xe_video_reply_feedback(
	struct i915_wire_writer *reply,
	const uint32_t *types,
	uint32_t count)
{
	/* The record's type, then the link to the rest of the shape. */
	drv_i915_wire_reply_u32(reply, types[0]);
	if (count > 1U) {
		drv_i915_wire_reply_u64(reply, 1U);
		xe_video_reply_feedback(reply, types + 1, count - 1U);
	} else {
		drv_i915_wire_reply_u64(reply, 0U);
	}

	/* The record's fields: no overrides. */
	switch (types[0]) {
	case XE_VIDEO_TYPE_ENCODE_PARAMETERS_FB:
		drv_i915_wire_reply_u32(reply, 0U);
		break;
	case XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_FB:
		drv_i915_wire_reply_u32(reply, 0U);
		drv_i915_wire_reply_u32(reply, 0U);
		break;
	default:
		/* The shape was checked, so no other record gets here; none is answered. */
		reply->error = 1;
		break;
	}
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
	int none;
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
	} else if (codec == XE_VIDEO_CODEC_H264_ENCODE) {
		different = kern_strcmp(name, XE_VIDEO_ENCODE_STD_NAME);
		newest = XE_VIDEO_ENCODE_STD_VERSION;
	} else {
		different = kern_strcmp(name, XE_VIDEO_STD_NAME);
		newest = XE_VIDEO_STD_VERSION;
	}

	/*
	 * Checks the session against what the codec takes; the first reason is
	 * the result.  An encode session without a DPB slot may name no
	 * reference picture format.
	 */
	none = codec == XE_VIDEO_CODEC_H264_ENCODE && slots == 0U && reference_format == 0U;
	result = profile;
	if (result != 0) {
		/* The profile's own reason. */
	} else if (family != 1U) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (flags != 0U) {
		/* Protected content and inline queries are not offered. */
		result = VK_ERROR_FEATURE_NOT_PRESENT;
	} else if (picture_format != XE_VIDEO_FORMAT_NV12 || (reference_format != XE_VIDEO_FORMAT_NV12 && !none)) {
		result = XE_VIDEO_ERROR_FORMAT;
	} else if (width == 0U || height == 0U || width > XE_VIDEO_MAX_EXTENT || height > XE_VIDEO_MAX_EXTENT) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (slots > XE_VIDEO_MAX_DPB_SLOTS || references > XE_VIDEO_MAX_REFERENCES) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (codec == XE_VIDEO_CODEC_H264_ENCODE && references > XE_VIDEO_ENCODE_MAX_L0) {
		/* The encoder predicts from one reference picture. */
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (codec == XE_VIDEO_CODEC_H264_ENCODE && chain.has_h264_encode_session &&
		   chain.encode_use_max_level != 0U && chain.encode_max_level > XE_VIDEO_LEVEL_5_1) {
		/* A level bound past the device's. */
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
 * (vk-video-hcp.c), each rounded up to 4 KiB.  An H.264 encode session's
 * are the H.264 decode session's, but the spare one is the encoder's
 * scratch (drv_xe_video_vdenc_scratch_layout()).
 */
static void
xe_video_session_sizes(
	const struct xe_video_session *video,
	uint32_t index,
	uint64_t *size)
{
	struct xe_video_vdenc_scratch layout;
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
	} else if (video->codec == XE_VIDEO_CODEC_H264_ENCODE && index + 1U == video->bind_count) {
		/* An encode session's spare binding is its scratch: the encoder's buffers and a down-scaled picture for each slot. */
		drv_xe_video_vdenc_scratch_layout(video->width, video->height, video->max_dpb_slots, &layout);
		bytes = layout.bytes;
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

	/*
	 * The session must exist and its codec's create record be given (an encode
	 * object's quality level, if named, one the device offers); a template must
	 * be of the same session.
	 */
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
	} else if (video->codec == XE_VIDEO_CODEC_H264_ENCODE && !chain.has_h264_encode_create) {
		result = VK_ERROR_INITIALIZATION_FAILED;
	} else if (video->codec == XE_VIDEO_CODEC_H264_ENCODE && chain.has_quality_level &&
		   chain.quality_level >= XE_VIDEO_ENCODE_QUALITY_LEVELS) {
		/* An encode object's quality level is one the device offers. */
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

	/* An encode session's feedback object, which the destroy treats the same way. */
	if (video->feedback != NULL)
		drv_xe_gfx_object_destroy(session, video->feedback);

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

/* Finds the simulated state of a session in a submission's table, adding it the first time. */
static struct xe_video_simulation *
xe_video_simulated(
	struct xe_video_simulation *table,
	uint32_t *count,
	struct xe_vk_session *session,
	uint64_t identity)
{
	struct xe_video_session *video;
	uint32_t index;

	/* A session met before in the submission. */
	for (index = 0U; index < *count; index++) {
		if (table[index].identity == identity)
			return &table[index];
	}

	/* An unknown session, a lost one, or one past the table's room, is refused. */
	video = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION, identity);
	if (video == NULL || video->lost != 0 || *count >= XE_VIDEO_SUBMIT_SESSIONS)
		return NULL;

	/* Starts from the session's own state. */
	table[*count].identity = identity;
	table[*count].session = video;
	kern_memcpy(table[*count].slots, video->slots, sizeof(video->slots));
	table[*count].reset_done = video->reset_done;
	*count = *count + 1U;

	/* Succeeded: reports the session's simulated state. */
	return &table[*count - 1U];
}

/*
 * Walks the operations of a video submission.
 *
 * Without `apply` it is the simulation: every rule of the API is checked
 * and the slots move on copies; the first broken rule returns EBADMSG.  With
 * `apply` it runs: the same walk on the sessions themselves, where every
 * decode is checked against what the decoder takes and skipped.  A result
 * status query is begun and ended within a coding scope, one at a time; its
 * end writes COMPLETE, or ERROR when a decode within it was skipped.
 *
 * A decode that passes every check is resolved, written into the
 * session's own batch object and run on the video context; a run that
 * fails marks the session lost and ends the walk.
 */
static int
xe_video_simulate(
	struct xe_vk_session *session,
	const struct xe_gfx_op *const *lists,
	const uint32_t *counts,
	uint32_t list_count,
	int apply)
{
	struct xe_video_simulation table[XE_VIDEO_SUBMIT_SESSIONS];
	struct xe_video_mfx_decode decode;
	struct xe_video_simulation *state;
	const struct xe_video_command *begin;
	const struct xe_video_command *command;
	const struct xe_gfx_op *op;
	struct xe_gfx_query_pool *query_pool;
	const char *reason;
	uint32_t simulated;
	uint32_t list;
	uint32_t index;
	uint32_t slot;
	uint32_t query_index;
	uint32_t query_decodes;
	int32_t query_status;
	int query_active;
	int query_is_feedback;
	uint64_t query_bytes;
	int error;

	/* Starts with no session met. */
	simulated = 0U;
	kern_memset(table, 0, sizeof(table));

	/* Walks every command buffer; a coding scope starts and ends within one. */
	for (list = 0U; list < list_count; list++) {
		begin = NULL;
		state = NULL;
		query_pool = NULL;
		query_index = 0U;
		query_status = XE_VIDEO_STATUS_COMPLETE;
		query_decodes = 0U;
		query_active = 0;
		query_is_feedback = 0;
		query_bytes = 0U;
		for (index = 0U; index < counts[list]; index++) {
			op = &lists[list][index];

			/* Only video commands and the queries run on the video family. */
			if (op->kind == XE_GFX_OP_QUERY_RESET) {
				/* A reset belongs outside a coding scope, and within its pool. */
				if (begin != NULL) {
					kern_logf("xe: video: submission refused: a query reset within a coding scope\n");
					return EBADMSG;
				}
				if (drv_xe_gfx_query_in_range(op->u.query.pool, op->u.query.first, op->u.query.count) != 0) {
					kern_logf("xe: video: submission refused: a query reset past its pool\n");
					return EBADMSG;
				}

				/* A result status or an encode feedback pool's reset runs on the CPU now. */
				if (apply) {
					error = drv_xe_gfx_query_execute(session, op);
					if (error != 0)
						return error;
				}
				continue;
			}
			if (op->kind == XE_GFX_OP_QUERY_BEGIN) {
				/* A result status or an encode feedback query, begun in a scope, while no other is. */
				if (begin == NULL ||
				    (!drv_xe_gfx_query_pool_is_status(op->u.query.pool) &&
				     !drv_xe_gfx_query_pool_is_feedback(op->u.query.pool)) ||
				    query_active) {
					kern_logf("xe: video: submission refused: a query begun outside a coding scope, of another type, or within another\n");
					return EBADMSG;
				}

				/* The query takes what the decode or the encode within it does. */
				query_pool = op->u.query.pool;
				query_index = op->u.query.first;
				query_status = XE_VIDEO_STATUS_COMPLETE;
				query_decodes = 0U;
				query_active = 1;
				query_is_feedback = drv_xe_gfx_query_pool_is_feedback(op->u.query.pool);
				query_bytes = 0U;
				continue;
			}
			if (op->kind == XE_GFX_OP_QUERY_END) {
				/* The end of the query begun in this scope. */
				if (begin == NULL ||
				    !query_active ||
				    op->u.query.pool != query_pool ||
				    op->u.query.first != query_index) {
					kern_logf("xe: video: submission refused: a query ended that was not begun in the coding scope\n");
					return EBADMSG;
				}
				if (apply && query_is_feedback)
					drv_xe_gfx_query_feedback_end(query_pool, query_index, 0U, query_bytes, 0U);
				else if (apply)
					drv_xe_gfx_query_status_end(query_pool, query_index, query_status);

				/* No query is active in the scope from here. */
				query_active = 0;
				query_is_feedback = 0;
				continue;
			}
			if (op->kind != XE_GFX_OP_VIDEO_BEGIN &&
			    op->kind != XE_GFX_OP_VIDEO_CONTROL &&
			    op->kind != XE_GFX_OP_VIDEO_DECODE &&
			    op->kind != XE_GFX_OP_VIDEO_ENCODE &&
			    op->kind != XE_GFX_OP_VIDEO_END) {
				kern_logf("xe: video: submission refused: operation kind %u on the video family\n", (unsigned)op->kind);
				return EBADMSG;
			}

			/* A command that carried more than it could hold breaks the API's limits. */
			command = op->u.video;
			if (command == NULL || command->oversize) {
				kern_logf("xe: video: submission refused: too many slots or references\n");
				return EBADMSG;
			}

			/* Moves the scope and the slots by the command. */
			switch (op->kind) {
			case XE_GFX_OP_VIDEO_BEGIN:
				/* A begin inside a scope breaks the rules; a new scope starts. */
				if (begin != NULL)
					return EBADMSG;
				state = xe_video_simulated(table, &simulated, session, command->session);
				if (state == NULL) {
					kern_logf("xe: video: submission refused: unknown, lost or too many video sessions\n");
					return EBADMSG;
				}
				error = xe_video_simulate_begin(session, command, state);
				if (error != 0)
					return error;
				begin = command;

				/* Running, the session's slots are the simulated ones. */
				if (apply)
					kern_memcpy(state->session->slots, state->slots, sizeof(state->slots));
				break;
			case XE_GFX_OP_VIDEO_CONTROL:
				/* A control outside a scope breaks the rules; a reset makes every slot inactive. */
				if (begin == NULL)
					return EBADMSG;
				if ((command->flags & XE_VIDEO_CONTROL_RESET) != 0U) {
					for (slot = 0U; slot < XE_VIDEO_MAX_DPB_SLOTS; slot++)
						state->slots[slot].active = 0;
					state->reset_done = 1;
				}

				/* Running, the session takes the reset. */
				if (apply) {
					kern_memcpy(state->session->slots, state->slots, sizeof(state->slots));
					state->session->reset_done = state->reset_done;
				}
				break;
			case XE_GFX_OP_VIDEO_DECODE:
				/* A decode outside a scope, a second one within a query, or one breaking the slot rules, refuses the submission. */
				if (begin == NULL)
					return EBADMSG;
				if (query_active && query_decodes != 0U) {
					kern_logf("xe: video: submission refused: a second decode within one query\n");
					return EBADMSG;
				}
				if (query_active)
					query_decodes++;
				if (state->session->codec == XE_VIDEO_CODEC_H264_ENCODE) {
					kern_logf("xe: video: submission refused: a decode in an encode session\n");
					return EBADMSG;
				}
				error = xe_video_simulate_decode(session, command, begin, state);
				if (error != 0)
					return error;

				/*
				 * Running, the decode is checked against what the decoder takes
				 * and written when it passes; a skipped decode still moves the
				 * slots.
				 */
				if (apply) {
					kern_memset(&decode, 0, sizeof(decode));
					if (state->session->codec == XE_VIDEO_CODEC_H265)
						reason = xe_video_h265_prepare(session, command, begin, state->session);
					else
						reason = xe_video_check(session, command, begin, state->session, &decode);
					if (reason != NULL) {
						xe_video_skip(reason);
						query_status = XE_VIDEO_STATUS_ERROR;
					} else if (state->session->codec == XE_VIDEO_CODEC_H265) {
						error = xe_video_h265_write(session, state->session);
						if (error != 0)
							return error;
					} else {
						xe_video_resolve(session, command, begin, state->session, &decode);
						error = xe_video_write(session, state->session, &decode);
						if (error != 0)
							return error;
					}
					kern_memcpy(state->session->slots, state->slots, sizeof(state->slots));

					/* Runs what the decode wrote; a failed run loses the session and the submission. */
					error = xe_video_run(session, state->session);
					if (error != 0)
						return error;
				}
				break;
			case XE_GFX_OP_VIDEO_ENCODE:
				/* An encode outside a scope, a second one within a query, or one breaking the slot rules, refuses the submission. */
				if (begin == NULL)
					return EBADMSG;
				if (query_active && query_decodes != 0U) {
					kern_logf("xe: video: submission refused: a second encode within one query\n");
					return EBADMSG;
				}
				if (query_active)
					query_decodes++;
				if (state->session->codec != XE_VIDEO_CODEC_H264_ENCODE) {
					kern_logf("xe: video: submission refused: an encode in a decode session\n");
					return EBADMSG;
				}
				error = xe_video_simulate_encode(session, command, begin, state);
				if (error != 0)
					return error;

				/*
				 * Running, the encode is checked against what the encoder
				 * takes and written when it passes; a skipped encode still
				 * moves the slots.
				 */
				if (apply) {
					reason = NULL;
					error = xe_video_encode_write(session, command, begin, state->session, &reason);
					if (error != 0)
						return error;
					if (reason != NULL) {
						xe_video_skip_encode(reason);
						query_status = XE_VIDEO_STATUS_ERROR;
					}
					kern_memcpy(state->session->slots, state->slots, sizeof(state->slots));

					/* Runs what the encode wrote; a failed run loses the session and the submission. */
					error = xe_video_run(session, state->session);
					if (error != 0)
						return error;

					/* The frame's bytes, once the run ended; none for a skipped encode. */
					if (reason == NULL)
						query_bytes = xe_video_encode_bytes(session, command, state->session);
					if (query_bytes == 0U)
						query_status = XE_VIDEO_STATUS_ERROR;
				}
				break;
			default:
				/* An end closes the scope, and the queries begun in it must have ended. */
				if (begin == NULL)
					return EBADMSG;
				if (query_active) {
					kern_logf("xe: video: submission refused: a query not ended in its coding scope\n");
					return EBADMSG;
				}
				begin = NULL;
				state = NULL;
				break;
			}
		}

		/* A scope left open at the end of a command buffer breaks the rules. */
		if (begin != NULL) {
			kern_logf("xe: video: submission refused: a coding scope is not ended\n");
			return EBADMSG;
		}
	}

	/* Succeeded: the submission follows the rules, or has run. */
	return 0;
}

/*
 * Simulates a begin: the session must be bound and its parameters its own
 * (of its codec); the slots it binds must be in range and given once, and a
 * slot that holds a picture must be bound to that picture; a slot without a
 * picture is deactivated.
 */
static int
xe_video_simulate_begin(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	struct xe_video_simulation *state)
{
	const struct xe_video_parameters *parameters;
	const struct xe_video_slot_info *slot;
	uint32_t index;
	uint32_t other;

	/* Every binding of the session must hold memory that still has storage. */
	if (!xe_video_bound(session, state->session)) {
		kern_logf("xe: video: submission refused: the video session's memory is not bound\n");
		return EBADMSG;
	}

	/* Parameters, when given, must be of the session and of its codec. */
	if (command->parameters != 0U) {
		parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, command->parameters);
		if (parameters == NULL ||
		    parameters->session != command->session ||
		    parameters->codec != state->session->codec) {
			kern_logf("xe: video: submission refused: parameters not of the video session\n");
			return EBADMSG;
		}
	}

	/* Checks and applies every slot the begin names. */
	for (index = 0U; index < command->slot_count; index++) {
		slot = &command->slots[index];

		/* A slot index past the session's, or below the no-slot -1, breaks the rules. */
		if (slot->index < -1 || slot->index >= (int32_t)state->session->max_dpb_slots)
			return EBADMSG;

		/* A picture without a slot is a setup picture; it moves no slot. */
		if (slot->index < 0) {
			if (!slot->has_picture)
				return EBADMSG;
			continue;
		}

		/* A slot index given twice breaks the rules. */
		for (other = 0U; other < index; other++) {
			if (command->slots[other].index == slot->index)
				return EBADMSG;
		}

		/* A slot without a picture is deactivated. */
		if (!slot->has_picture) {
			state->slots[slot->index].active = 0;
			continue;
		}

		/* An active slot must be bound to the picture it holds. */
		if (state->slots[slot->index].active &&
		    (state->slots[slot->index].view != slot->picture.view ||
		     state->slots[slot->index].layer != slot->picture.layer)) {
			kern_logf("xe: video: submission refused: slot %d bound to a picture it does not hold\n", (int)slot->index);
			return EBADMSG;
		}
	}

	/* Succeeded: the begin follows the rules. */
	return 0;
}

/*
 * Simulates a decode: the session must have been reset; the bitstream's
 * buffer must exist, be bound and hold the range; the output's and every
 * reference's picture view must exist with its image; every reference must
 * be an active slot the begin bound, given once; a setup slot must be a slot
 * the begin bound to the decode's output.  After the decode the setup slot
 * holds the output when the picture is a reference, and is inactive
 * otherwise.
 */
static int
xe_video_simulate_decode(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	struct xe_video_simulation *state)
{
	const struct xe_video_slot_info *reference;
	const struct xe_video_slot_info *bound;
	const struct xe_gfx_buffer *buffer;
	uint32_t index;
	uint32_t other;
	int found;

	/* A decode before the session's first reset breaks the rules. */
	if (!state->reset_done) {
		kern_logf("xe: video: submission refused: decode before the video session was reset\n");
		return EBADMSG;
	}

	/* The bitstream's buffer must exist, be bound and hold the range. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	if (buffer == NULL || buffer->memory == NULL) {
		kern_logf("xe: video: submission refused: the bitstream buffer is unknown or not bound\n");
		return EBADMSG;
	}
	if (command->offset > buffer->size || command->range > buffer->size - command->offset) {
		kern_logf("xe: video: submission refused: the bitstream range runs past its buffer\n");
		return EBADMSG;
	}

	/* The output's picture view must exist, with its image. */
	if (xe_video_view_image(session, command->destination.view) == NULL) {
		kern_logf("xe: video: submission refused: the output's image view is unknown or its image destroyed\n");
		return EBADMSG;
	}

	/* The references must not be more than the session takes. */
	if (command->reference_count > state->session->max_references)
		return EBADMSG;

	/* Every reference is an active slot bound in the begin, given once, whose picture view still has its image. */
	for (index = 0U; index < command->reference_count; index++) {
		reference = &command->references[index];
		if (reference->index < 0 || reference->index >= (int32_t)state->session->max_dpb_slots)
			return EBADMSG;
		if (!state->slots[reference->index].active)
			return EBADMSG;
		bound = xe_video_begin_slot(begin, reference->index);
		if (bound == NULL || !bound->has_picture)
			return EBADMSG;
		if (xe_video_view_image(session, bound->picture.view) == NULL) {
			kern_logf("xe: video: submission refused: a reference's image view is unknown or its image destroyed\n");
			return EBADMSG;
		}
		for (other = 0U; other < index; other++) {
			if (command->references[other].index == reference->index)
				return EBADMSG;
		}
	}

	/* A decode without a setup slot moves no slot. */
	if (!command->has_setup)
		return 0;

	/* The setup slot is a slot of the session whose picture was bound in the begin. */
	if (command->setup.index < 0 || command->setup.index >= (int32_t)state->session->max_dpb_slots)
		return EBADMSG;
	if (!command->setup.has_picture)
		return EBADMSG;
	if (!xe_video_same_picture(&command->setup.picture, &command->destination))
		return EBADMSG;
	found = xe_video_begin_picture(begin, &command->setup.picture);
	if (!found)
		return EBADMSG;

	/* A reference picture fills the setup slot; any other leaves it inactive. */
	state->slots[command->setup.index].active = 0;
	if (xe_video_is_reference(command)) {
		state->slots[command->setup.index].active = 1;
		state->slots[command->setup.index].view = command->setup.picture.view;
		state->slots[command->setup.index].layer = command->setup.picture.layer;
	}

	/* Succeeded: the decode follows the rules. */
	return 0;
}

/*
 * Reports whether every binding of a session holds memory that still has
 * storage: each memory is looked up again, and the bound range must lie
 * inside both the memory's size and its storage.
 */
static int
xe_video_bound(
	struct xe_vk_session *session,
	const struct xe_video_session *video)
{
	const struct xe_gfx_memory *memory;
	const struct xe_video_bind *bind;
	uint32_t index;

	/* Every binding was bound. */
	if (video->bound_mask != (1U << video->bind_count) - 1U)
		return 0;

	/* Each one's memory still exists, has its storage and holds the range. */
	for (index = 0U; index < video->bind_count; index++) {
		bind = &video->binds[index];
		memory = drv_xe_vk_object_lookup(session, XE_VK_OBJ_MEMORY, bind->memory);
		if (memory == NULL || memory->object == NULL)
			return 0;
		if (bind->offset > memory->size || bind->size > memory->size - bind->offset)
			return 0;
		if (bind->offset > memory->object->bytes || bind->size > memory->object->bytes - bind->offset)
			return 0;
	}

	/* Succeeded: the session is bound. */
	return 1;
}

/* Finds the slot of an index a begin bound, or NULL. */
static const struct xe_video_slot_info *
xe_video_begin_slot(
	const struct xe_video_command *begin,
	int32_t index)
{
	uint32_t item;

	/* The begin's slots. */
	for (item = 0U; item < begin->slot_count; item++) {
		if (begin->slots[item].index == index)
			return &begin->slots[item];
	}

	/* The begin did not bind the slot. */
	return NULL;
}

/* Reports whether a begin bound a picture, with or without a slot. */
static int
xe_video_begin_picture(
	const struct xe_video_command *begin,
	const struct xe_video_resource *picture)
{
	uint32_t item;

	/* The begin's slots that carry a picture. */
	for (item = 0U; item < begin->slot_count; item++) {
		if (begin->slots[item].has_picture && xe_video_same_picture(&begin->slots[item].picture, picture))
			return 1;
	}

	/* The begin did not bind the picture. */
	return 0;
}

/* Reports whether two picture resources name the same view and layer. */
static int
xe_video_same_picture(
	const struct xe_video_resource *first,
	const struct xe_video_resource *second)
{
	/* The view and the layer decide. */
	if (first->view != second->view || first->layer != second->layer)
		return 0;

	/* Succeeded: the same picture. */
	return 1;
}

/*
 * Checks an H.264 decode against what the decoder takes: returns NULL when
 * it can be decoded, or why it is skipped.  A decode that passes has its
 * sets, its slices and its bitstream's addresses in `decode`.
 */
static const char *
xe_video_check(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	struct xe_video_session *video,
	struct xe_video_mfx_decode *decode)
{
	const struct xe_video_parameters *parameters;
	const struct xe_video_sps *sps;
	const struct xe_video_pps *pps;
	const struct xe_gfx_image *destination;
	const struct xe_gfx_image *reference;
	const struct xe_video_slot_info *bound;
	const char *reason;
	uint32_t index;

	/* The picture's sets must be in the scope's parameters. */
	parameters = NULL;
	if (begin->parameters != 0U)
		parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, begin->parameters);
	if (parameters == NULL || !command->has_picture)
		return "no parameters or picture information";
	pps = drv_xe_video_find_pps(parameters, command->sps_id, command->pps_id);
	if (pps == NULL)
		return "picture parameter set not found";
	if (pps->sps_id >= XE_VIDEO_SPS_IDS || parameters->sps[pps->sps_id] == NULL)
		return "sequence parameter set not found";
	sps = parameters->sps[pps->sps_id];

	/* The sets' values must be ones the decoder takes. */
	reason = drv_xe_video_mfx_check_sets(sps, pps);
	if (reason != NULL)
		return reason;

	/* The picture must fit the session. */
	if (sps->pic_width_in_mbs_minus1 + 1U > video->width_mbs ||
	    sps->pic_height_in_map_units_minus1 + 1U > video->height_mbs)
		return "picture larger than the video session";

	/* The slices must lie in the bitstream range, each with its start code. */
	reason = xe_video_check_slices(session, command, video, decode);
	if (reason != NULL)
		return reason;

	/* The output must hold the picture; every reference must be laid out as it. */
	destination = xe_video_view_image(session, command->destination.view);
	reason = xe_video_check_picture(session, &command->destination, sps->pic_width_in_mbs_minus1 + 1U, sps->pic_height_in_map_units_minus1 + 1U, NULL, XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB);
	if (reason != NULL)
		return reason;
	for (index = 0U; index < command->reference_count; index++) {
		bound = xe_video_begin_slot(begin, command->references[index].index);
		if (bound == NULL)
			return "reference not bound";
		reference = xe_video_view_image(session, bound->picture.view);
		if (reference == NULL || destination == NULL)
			return "reference picture without an image";
		reason = xe_video_check_picture(session, &bound->picture, sps->pic_width_in_mbs_minus1 + 1U, sps->pic_height_in_map_units_minus1 + 1U, destination, XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB);
		if (reason != NULL)
			return reason;
	}

	/* The session's bindings must be page-aligned addresses. */
	reason = xe_video_check_binds(session, video);
	if (reason != NULL)
		return reason;

	/* Keeps the sets the picture decodes with. */
	decode->sps = sps;
	decode->pps = pps;

	/* Succeeded: the decoder takes the picture. */
	return NULL;
}

/*
 * Checks a decode's slices: one to 256 of them, strictly increasing
 * offsets at least four bytes apart, inside the range (which is inside the
 * bitstream buffer), each starting with a start code (three or four bytes)
 * in its first four bytes.  Each slice's bounds go into the session's
 * scratch, and the bitstream's addresses into `decode`: the page the range
 * starts in, the bytes into that page, and the end of the buffer rounded up
 * to its page (the MFX's and HCP's upper bound is a 4 KiB-aligned address;
 * the memory is bound in whole pages, so the rest of that page is the
 * buffer's memory).  The range is read on the CPU after its cache lines
 * were flushed, as the memory may be uncached.
 */
static const char *
xe_video_check_slices(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	struct xe_video_session *video,
	struct xe_video_mfx_decode *decode)
{
	const struct xe_gfx_buffer *buffer;
	const uint8_t *bytes;
	uint64_t end;
	uint64_t start;
	uint64_t buffer_va;
	uint32_t index;
	uint32_t next;
	uint32_t at;
	int found;

	/* One to 256 slices. */
	if (command->slice_count == 0U)
		return "no slice";
	if (command->slice_count > XE_VIDEO_MAX_SLICES)
		return "more than 256 slices";

	/* The range must lie in a bound buffer. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	if (buffer == NULL || buffer->memory == NULL)
		return "bitstream buffer not bound";
	if (command->offset > buffer->size || command->range > buffer->size - command->offset)
		return "bitstream range past the buffer";
	if ((command->offset % 32U) != 0U)
		return "bitstream offset not a multiple of 32";

	/* The CPU view of the range, to find the start codes. */
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + command->offset, command->range);
	if (bytes == NULL)
		return "bitstream buffer has no storage";
	drv_xe_gfx_memory_flush(buffer->memory, bytes, command->range);

	/* Each slice: increasing offsets at least 4 bytes apart, in the range, with a start code. */
	for (index = 0U; index < command->slice_count; index++) {
		/* Where the next slice starts, or the range's end for the last one. */
		end = command->range;
		if (index + 1U < command->slice_count)
			end = command->slices[index + 1U];
		if (end > command->range || (uint64_t)command->slices[index] + 4U > end)
			return "slice shorter than 4 bytes, out of order or past the range";

		/* A start code, 00 00 01, in the slice's first four bytes; the slice begins after it. */
		found = 0;
		for (at = 0U; at + 2U < 4U && !found; at++) {
			next = command->slices[index] + at;
			if (bytes[next] == 0U && bytes[next + 1U] == 0U && bytes[next + 2U] == 1U) {
				found = 1;
				video->slice_starts[index] = next + 3U;
				video->slice_ends[index] = (uint32_t)end;
			}
		}
		if (!found)
			return "slice without a start code";
	}

	/* The GPU addresses of the range and of the buffer's end. */
	buffer_va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset);
	if (buffer_va == 0U)
		return "bitstream buffer without an address";
	start = buffer_va + command->offset;
	decode->bitstream_base = start & ~(uint64_t)(XE_VIDEO_ALIGN - 1U);
	decode->skew = (uint32_t)(start - decode->bitstream_base);
	decode->bitstream_end = (buffer_va + buffer->size + XE_VIDEO_ALIGN - 1U) & ~(uint64_t)(XE_VIDEO_ALIGN - 1U);

	/* The slices, from the session's scratch. */
	decode->slice_count = command->slice_count;
	decode->slice_starts = video->slice_starts;
	decode->slice_ends = video->slice_ends;

	/* Succeeded: the slices lie in the bitstream. */
	return NULL;
}

/*
 * Checks one picture of a decode or an encode: its view's image must be an
 * NV12 picture in Tile4 with one of the usage bits given (the decode's, the
 * encode's source or the encode's DPB), large enough for the sequence, at a
 * coded offset and layer of zero, page-aligned, and, for a reference, laid
 * out as the output (or the source) is.
 */
static const char *
xe_video_check_picture(
	struct xe_vk_session *session,
	const struct xe_video_resource *picture,
	uint32_t width_mbs,
	uint32_t height_mbs,
	const struct xe_gfx_image *reference,
	uint32_t usage)
{
	const struct xe_gfx_image *image;
	uint64_t va;

	/* The picture's image must exist, be an NV12 picture of the decoder and bound. */
	image = xe_video_view_image(session, picture->view);
	if (image == NULL || image->memory == NULL)
		return "picture without a bound image";
	if (image->format != XE_VIDEO_FORMAT_NV12 || image->planar == 0U)
		return "picture not NV12";
	if (image->linear != 0U)
		return "picture not in Tile4";
	if ((image->usage & usage) == 0U) {
		if ((usage & (XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB)) != 0U)
			return "picture image without a decode usage";
		return "picture image without an encode usage";
	}

	/* The whole picture from the image's origin. */
	if (picture->x != 0 || picture->y != 0 || picture->layer != 0U)
		return "coded offset or layer not zero";
	if (width_mbs > xe_video_mbs(image->width) || height_mbs > xe_video_mbs(image->height))
		return "picture larger than its image";

	/* A reference must be laid out as the output: same format, pitch and CbCr plane row. */
	if (reference != NULL &&
	    (image->format != reference->format ||
	     image->pitch != reference->pitch ||
	     image->chroma_rows != reference->chroma_rows))
		return "reference laid out unlike the output";

	/* The image's address must be page-aligned. */
	va = drv_xe_gfx_memory_va(image->memory, image->offset);
	if (va == 0U || (va % XE_VIDEO_ALIGN) != 0U)
		return "picture address not page-aligned";

	/* Succeeded: the decoder takes the picture. */
	return NULL;
}

/* Checks that every binding of a session has a page-aligned GPU address. */
static const char *
xe_video_check_binds(
	struct xe_vk_session *session,
	const struct xe_video_session *video)
{
	uint64_t va;
	uint32_t index;

	/* Each binding's address. */
	for (index = 0U; index < video->bind_count; index++) {
		va = xe_video_bind_address(session, video, index);
		if (va == 0U || (va % XE_VIDEO_ALIGN) != 0U)
			return "session memory address not page-aligned";
	}

	/* Succeeded: every binding is addressable. */
	return NULL;
}

/* Finds the image of a view identity, or NULL (the view is unknown or its image was destroyed). */
static const struct xe_gfx_image *
xe_video_view_image(
	struct xe_vk_session *session,
	uint64_t view)
{
	const struct xe_gfx_view *found;

	/* The view, then its image. */
	found = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE_VIEW, view);
	if (found == NULL)
		return NULL;

	/* Succeeded: reports the view's image. */
	return found->image;
}

/* Reports whether a decode's or an encode's picture is a reference picture (H.264's or H.265's flag). */
static int
xe_video_is_reference(
	const struct xe_video_command *command)
{
	/* The H.265 picture's IsReference, else the H.264 picture's is_reference, else the H.264 encode picture's. */
	if (command->has_h265_picture)
		return (command->h265_picture.flags & XE_VIDEO_H265_PICTURE_REFERENCE) != 0U;
	if (command->has_encode_picture)
		return (command->encode_picture.flags & XE_VIDEO_ENCODE_PICTURE_REF) != 0U;
	if (command->has_picture)
		return (command->picture_flags & XE_VIDEO_PICTURE_IS_REFERENCE) != 0U;

	/* No picture information: not a reference. */
	return 0;
}

/* Logs a skipped decode, the first 32 of them. */
static void
xe_video_skip(
	const char *reason)
{
	static unsigned said;

	/* Only the first ones. */
	if (said >= 32U)
		return;
	said++;
	kern_logf("xe: video: skip decode: %s\n", reason);
}

/* Reports the GPU address of one binding of a session's memory; 0 when its memory has none. */
static uint64_t
xe_video_bind_address(
	struct xe_vk_session *session,
	const struct xe_video_session *video,
	uint32_t index)
{
	struct xe_gfx_memory *memory;

	/* The binding's memory, looked up by its identity, then the address at the binding's offset. */
	memory = drv_xe_vk_object_lookup(session, XE_VK_OBJ_MEMORY, video->binds[index].memory);
	return drv_xe_gfx_memory_va(memory, video->binds[index].offset);
}

/* Reports the GPU address of the picture of a view (its image's start, the Y plane); 0 without one. */
static uint64_t
xe_video_picture_address(
	struct xe_vk_session *session,
	uint64_t view)
{
	const struct xe_gfx_image *image;

	/* The view's image. */
	image = xe_video_view_image(session, view);
	if (image == NULL)
		return 0U;

	/* The image's address in its memory. */
	return drv_xe_gfx_memory_va(image->memory, image->offset);
}

/*
 * Checks an H.265 decode against what the decoder takes and resolves it into
 * the session's HCP decode: returns NULL when it can be decoded, or why it
 * is skipped.
 *
 * The picture's sets must be in the scope's parameters and taken by the
 * decoder, the picture must fit the session, the slice segments must lie in
 * the bitstream range each with its start code, the output and the
 * references must be NV12 pictures laid out alike, and the session's
 * bindings addressable (as an H.264 decode's).  Then each slice segment's
 * header is read from the bitstream with the picture's reference sets: the
 * first starts the picture, every segment's address follows the last's, and
 * the current references are at most the decoder's eight.
 */
static const char *
xe_video_h265_prepare(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	struct xe_video_session *video)
{
	struct xe_video_mfx_decode bitstream;
	struct xe_video_h265_geometry geometry;
	struct xe_video_hcp_decode *hcp;
	const struct xe_video_parameters *parameters;
	const struct xe_video_h265_picture *picture;
	const struct xe_video_h265_sps *sps;
	const struct xe_video_h265_pps *pps;
	const struct xe_video_h265_slice *independent;
	const struct xe_video_slot_info *slot;
	const struct xe_video_slot_info *bound;
	const struct xe_gfx_image *destination;
	const struct xe_gfx_image *reference;
	const struct xe_gfx_buffer *buffer;
	const uint8_t *bytes;
	const uint8_t *sets[3];
	const char *reason;
	uint32_t width_mbs;
	uint32_t height_mbs;
	uint32_t index;
	uint32_t set;
	uint32_t entry;
	uint32_t start;
	uint32_t end;
	uint32_t motion;
	uint8_t chosen;

	hcp = video->hcp;
	kern_memset(hcp, 0, sizeof(*hcp));
	picture = &command->h265_picture;

	/* The picture's sets must be in the scope's parameters, and the decoder take them. */
	parameters = NULL;
	if (begin->parameters != 0U)
		parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, begin->parameters);
	if (parameters == NULL || parameters->codec != XE_VIDEO_CODEC_H265 || !command->has_h265_picture)
		return "no parameters or picture information";
	pps = drv_xe_video_h265_find_pps(parameters, picture->vps_id, picture->sps_id, picture->pps_id);
	if (pps == NULL)
		return "picture parameter set not found";
	sps = drv_xe_video_h265_find_sps(parameters, picture->vps_id, picture->sps_id);
	if (sps == NULL)
		return "sequence parameter set not found";
	reason = drv_xe_video_h265_check(sps, pps);
	if (reason != NULL)
		return reason;

	/* The picture must fit the session. */
	if (sps->width > video->width || sps->height > video->height)
		return "picture larger than the video session";

	/* The slice segments must lie in the bitstream range, each with its start code. */
	kern_memset(&bitstream, 0, sizeof(bitstream));
	reason = xe_video_check_slices(session, command, video, &bitstream);
	if (reason != NULL)
		return reason;

	/* The output must hold the picture; every reference must be laid out as it. */
	width_mbs = xe_video_mbs(sps->width);
	height_mbs = xe_video_mbs(sps->height);
	destination = xe_video_view_image(session, command->destination.view);
	reason = xe_video_check_picture(session, &command->destination, width_mbs, height_mbs, NULL, XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB);
	if (reason != NULL)
		return reason;
	for (index = 0U; index < command->reference_count; index++) {
		bound = xe_video_begin_slot(begin, command->references[index].index);
		if (bound == NULL)
			return "reference not bound";
		reference = xe_video_view_image(session, bound->picture.view);
		if (reference == NULL || destination == NULL)
			return "reference picture without an image";
		reason = xe_video_check_picture(session, &bound->picture, width_mbs, height_mbs, destination, XE_VIDEO_USAGE_DECODE_DST | XE_VIDEO_USAGE_DECODE_DPB);
		if (reason != NULL)
			return reason;
	}

	/* The session's bindings must be page-aligned addresses. */
	reason = xe_video_check_binds(session, video);
	if (reason != NULL)
		return reason;

	/* The references the decode names: each slot's order count and long-term mark. */
	for (index = 0U; index < XE_VIDEO_H265_SLOTS; index++)
		hcp->place[index] = XE_VIDEO_H265_NO_SLOT;
	for (index = 0U; index < command->reference_count; index++) {
		slot = &command->references[index];
		if (slot->index < 0 || slot->index >= (int32_t)XE_VIDEO_H265_SLOTS || !slot->has_reference)
			continue;
		hcp->slots[slot->index].present = true;
		hcp->slots[slot->index].poc = slot->poc[0];
		hcp->slots[slot->index].long_term = (slot->reference_flags & XE_VIDEO_H265_REFERENCE_LONG_TERM) != 0U;
	}

	/* The decoder's places: each slot of the three current sets the decode has, in their order, at most eight. */
	sets[0] = picture->before;
	sets[1] = picture->after;
	sets[2] = picture->long_term;
	for (set = 0U; set < 3U; set++) {
		for (entry = 0U; entry < XE_VIDEO_H265_SET_ENTRIES; entry++) {
			chosen = sets[set][entry];
			if (chosen >= XE_VIDEO_H265_SLOTS || !hcp->slots[chosen].present || hcp->place[chosen] != XE_VIDEO_H265_NO_SLOT)
				continue;
			if (hcp->reference_count >= XE_VIDEO_HCP_REFERENCES)
				return "more than eight current reference pictures";
			bound = xe_video_begin_slot(begin, (int32_t)chosen);
			if (bound == NULL)
				return "current reference not bound";
			hcp->place[chosen] = (uint8_t)hcp->reference_count;
			hcp->references[hcp->reference_count].picture = xe_video_picture_address(session, bound->picture.view);
			hcp->references[hcp->reference_count].motion = xe_video_bind_address(session, video, video->row_stores + chosen);
			hcp->reference_count++;
		}
	}

	/* Each slice segment's header, read from the bitstream. */
	drv_xe_video_h265_geometry(sps, pps, &geometry);
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + command->offset, command->range);
	if (bytes == NULL)
		return "bitstream buffer has no storage";
	independent = NULL;
	for (index = 0U; index < command->slice_count; index++) {
		start = command->slices[index];
		end = (uint32_t)command->range;
		if (index + 1U < command->slice_count)
			end = command->slices[index + 1U];
		reason = drv_xe_video_h265_slice_read(bytes + start, end - start, sps, pps, picture, hcp->slots, independent, &video->h265_slices[index]);
		if (reason != NULL)
			return reason;

		/* The first segment starts the picture, every later one follows the last in the tile scan. */
		if ((index == 0U) != video->h265_slices[index].first_in_picture)
			return "slice segments do not start the picture once";
		if (index != 0U &&
		    drv_xe_video_h265_tile_scan(&geometry, video->h265_slices[index].address) <=
		    drv_xe_video_h265_tile_scan(&geometry, video->h265_slices[index - 1U].address))
			return "slice segment addresses not increasing in the tile scan";
		if (!video->h265_slices[index].dependent)
			independent = &video->h265_slices[index];
	}

	/* The picture, its sets and its scaling matrices. */
	hcp->sps = sps;
	hcp->pps = pps;
	hcp->poc = picture->poc;
	drv_xe_video_h265_matrices(sps, pps, &hcp->matrices);

	/* The output: its address, pitch and the row its CbCr plane starts at. */
	hcp->destination = xe_video_picture_address(session, command->destination.view);
	hcp->pitch = destination->pitch;
	hcp->chroma_rows = destination->chroma_rows;

	/* The line buffers, and the motion vectors the picture writes: its setup slot's for a reference picture, else the spare buffer. */
	for (index = 0U; index < XE_VIDEO_HCP_LINE_BUFFERS; index++)
		hcp->line_buffers[index] = xe_video_bind_address(session, video, index);
	motion = video->row_stores + video->max_dpb_slots;
	if (command->has_setup && xe_video_is_reference(command))
		motion = video->row_stores + (uint32_t)command->setup.index;
	hcp->motion_write = xe_video_bind_address(session, video, motion);

	/* The bitstream and the segments. */
	hcp->bitstream_base = bitstream.bitstream_base;
	hcp->bitstream_end = bitstream.bitstream_end;
	hcp->skew = bitstream.skew;
	hcp->slice_count = command->slice_count;
	hcp->slices = video->h265_slices;
	hcp->slice_starts = video->slice_starts;
	hcp->slice_ends = video->slice_ends;

	/* Every buffer is cached, as the executor's other surfaces are. */
	hcp->mocs = XE2_MOCS_CACHED;

	/* Succeeded: the decoder takes the picture. */
	return NULL;
}

/*
 * Resolves a checked H.264 decode into what the MFX commands are built from:
 * its picture information, the output's address and layout, the session's
 * row stores, the references' pictures and motion vector buffers, and the
 * motion vector buffer the picture writes (its setup slot's when the
 * picture is a reference, the spare one otherwise).  Every address was
 * found to exist by the checks before.
 */
static void
xe_video_resolve(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	const struct xe_video_session *video,
	struct xe_video_mfx_decode *decode)
{
	const struct xe_gfx_image *destination;
	const struct xe_video_slot_info *slot;
	const struct xe_video_slot_info *bound;
	struct xe_video_mfx_reference *reference;
	uint32_t motion;
	uint32_t index;

	/* The picture information. */
	decode->picture_flags = command->picture_flags;
	decode->frame_num = command->frame_num;
	decode->poc[0] = command->poc[0];
	decode->poc[1] = command->poc[1];

	/* The output: its address, extent, pitch and the row its CbCr plane starts at. */
	destination = xe_video_view_image(session, command->destination.view);
	decode->destination = xe_video_picture_address(session, command->destination.view);
	decode->width = destination->width;
	decode->height = destination->height;
	decode->pitch = destination->pitch;
	decode->chroma_rows = destination->chroma_rows;

	/* The four row stores, the session's first bindings. */
	for (index = 0U; index < XE_VIDEO_MFX_ROW_STORES; index++)
		decode->row_stores[index] = xe_video_bind_address(session, video, index);

	/* The motion vectors the picture writes: its setup slot's for a reference picture, else the spare buffer. */
	motion = XE_VIDEO_ROW_STORES + video->max_dpb_slots;
	if (command->has_setup && xe_video_is_reference(command))
		motion = XE_VIDEO_ROW_STORES + (uint32_t)command->setup.index;
	decode->motion_write = xe_video_bind_address(session, video, motion);

	/* The references in the decode's order: their information, their pictures as the begin bound them, their slots' motion vectors. */
	decode->reference_count = command->reference_count;
	for (index = 0U; index < command->reference_count; index++) {
		slot = &command->references[index];
		bound = xe_video_begin_slot(begin, slot->index);
		reference = &decode->references[index];
		reference->slot_index = slot->index;
		reference->flags = slot->reference_flags;
		reference->frame_num = slot->frame_num;
		reference->poc[0] = slot->poc[0];
		reference->poc[1] = slot->poc[1];
		reference->picture = xe_video_picture_address(session, bound->picture.view);
		reference->motion = xe_video_bind_address(session, video, XE_VIDEO_ROW_STORES + (uint32_t)slot->index);
	}

	/* Every buffer is cached, as the executor's other surfaces are. */
	decode->mocs = XE2_MOCS_CACHED;
}

/*
 * Makes the session's batch object on its first decode and starts the
 * decode's commands at its beginning (each decode runs before the next is
 * written).  Returns ENOSPC when the GPU's memory has no room for the
 * batch, ENOMEM when it cannot be made otherwise.
 */
static int
xe_video_batch_make(
	struct xe_vk_session *session,
	struct xe_video_session *video,
	uint32_t bytes)
{
	int error;

	/* Makes the batch on the session's first decode. */
	if (video->batch == NULL) {
		error = drv_xe_gfx_object_create(session, bytes, &video->batch);
		if (error != 0) {
			video->batch = NULL;
			kern_logf("xe: video: no batch for a video session: error %d\n", error);
			return error == ENOSPC ? ENOSPC : ENOMEM;
		}
		video->cursor.cmds = video->batch->address;
		video->cursor.capacity = bytes / 4U;

		/* Writes the commands for the device's generation. */
		video->cursor.gen = session->vk->gen;
	}

	/* The decode's commands go from the batch's start. */
	video->cursor.count = 0U;
	video->cursor.overflow = 0;

	/* Succeeded: the batch is empty. */
	return 0;
}

/*
 * Ends the commands just built: returns E2BIG, and leaves the batch empty,
 * when the decode with the batch's end after it did not fit (never with the
 * limits the checks hold decodes to).
 */
static int
xe_video_batch_finish(
	struct xe_video_session *video)
{
	/* A decode that did not fit, with the batch's end after it, is not run. */
	if (video->cursor.overflow != 0 || video->cursor.count + 2U > video->cursor.capacity) {
		kern_logf("xe: video: decode of %u dwords does not fit the batch\n", video->cursor.count);
		video->cursor.count = 0U;
		video->cursor.overflow = 0;
		return E2BIG;
	}

	/* The end of the batch, padded to a whole quadword. */
	drv_xe_batch_end(&video->cursor);

	/* Succeeded: the batch holds the decode. */
	return 0;
}

/*
 * Writes the MFX commands of one resolved decode into the session's batch.
 * Returns ENOSPC or ENOMEM when the batch cannot be made, E2BIG when the
 * decode does not fit it.
 */
static int
xe_video_write(
	struct xe_vk_session *session,
	struct xe_video_session *video,
	const struct xe_video_mfx_decode *decode)
{
	int error;

	/* An empty batch of the session's. */
	error = xe_video_batch_make(session, video, XE_VIDEO_BATCH_BYTES);
	if (error != 0)
		return error;

	/* The decode's commands, then the batch's end. */
	drv_xe_video_mfx_build(&video->cursor, decode);
	return xe_video_batch_finish(video);
}

/*
 * Writes the HCP commands of the session's resolved H.265 decode into its
 * batch, as xe_video_write() does for an H.264 one.
 */
static int
xe_video_h265_write(
	struct xe_vk_session *session,
	struct xe_video_session *video)
{
	int error;

	/* An empty batch of the session's. */
	error = xe_video_batch_make(session, video, XE_VIDEO_H265_BATCH_BYTES);
	if (error != 0)
		return error;

	/* The decode's commands, then the batch's end. */
	drv_xe_video_hcp_build(&video->cursor, video->hcp);
	return xe_video_batch_finish(video);
}

/*
 * Runs what a video session's batch holds on the video context, waiting for
 * it to end.  A run that fails, for any reason, loses the session: the GPU
 * may still read its batch object, which is never written again, and every
 * later submission naming the session is refused.  Returns EIO for a failed
 * run.
 */
static int
xe_video_run(
	struct xe_vk_session *session,
	struct xe_video_session *video)
{
	int error;

	/* An empty batch has nothing to run. */
	if (video->batch == NULL || video->cursor.count == 0U)
		return 0;

	/* Runs the batch to its end, then empties it. */
	error = drv_xe_gfx_batch_run_on(session, XE_SESSION_VIDEO, video->batch->gpu_address);
	video->cursor.count = 0U;
	video->cursor.overflow = 0;

	/* A failed run loses the session. */
	if (error != 0) {
		video->lost = 1;
		kern_logf("xe: video: a run failed on the video engine (error %d): the video session is lost\n", error);
		return EIO;
	}

	/* Succeeded: the decode ran. */
	return 0;
}

/* Logs a skipped encode, the first 32 of them. */
static void
xe_video_skip_encode(
	const char *reason)
{
	static unsigned said;

	/* Only the first ones. */
	if (said >= 32U)
		return;
	said++;
	kern_logf("xe: video: skip encode: %s\n", reason);
}

/*
 * Simulates an encode: the session must have been reset; the destination
 * buffer must exist, be bound and hold the range; the source's and the
 * setup picture's views must exist with their images; every reference must
 * be an active slot the begin bound, given once; a setup slot must be a
 * slot of the session whose picture the begin bound.  After the encode the
 * setup slot holds the setup picture when the picture is a reference, and
 * is inactive otherwise, whether the encode runs or is skipped.
 *
 * Unlike a decode's, the number of references and the source being the
 * picture of the setup slot are not the API's rules here but what the
 * encoder takes (xe_video_encode_check()), so they skip and do not refuse.
 */
static int
xe_video_simulate_encode(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	struct xe_video_simulation *state)
{
	const struct xe_video_slot_info *reference;
	const struct xe_video_slot_info *bound;
	const struct xe_gfx_buffer *buffer;
	uint32_t index;
	uint32_t other;

	/* An encode before the session's first reset breaks the rules. */
	if (!state->reset_done) {
		kern_logf("xe: video: submission refused: encode before the video session was reset\n");
		return EBADMSG;
	}

	/* The destination buffer must exist, be bound and hold the range. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	if (buffer == NULL || buffer->memory == NULL) {
		kern_logf("xe: video: submission refused: the destination buffer is unknown or not bound\n");
		return EBADMSG;
	}
	if (command->offset > buffer->size || command->range > buffer->size - command->offset) {
		kern_logf("xe: video: submission refused: the destination range runs past its buffer\n");
		return EBADMSG;
	}

	/* The source picture's view must exist, with its image. */
	if (xe_video_view_image(session, command->destination.view) == NULL) {
		kern_logf("xe: video: submission refused: the source's image view is unknown or its image destroyed\n");
		return EBADMSG;
	}

	/* Every reference is an active slot bound in the begin, given once, whose picture view still has its image. */
	for (index = 0U; index < command->reference_count; index++) {
		reference = &command->references[index];
		if (reference->index < 0 || reference->index >= (int32_t)state->session->max_dpb_slots)
			return EBADMSG;
		if (!state->slots[reference->index].active)
			return EBADMSG;
		bound = xe_video_begin_slot(begin, reference->index);
		if (bound == NULL || !bound->has_picture)
			return EBADMSG;
		if (xe_video_view_image(session, bound->picture.view) == NULL) {
			kern_logf("xe: video: submission refused: a reference's image view is unknown or its image destroyed\n");
			return EBADMSG;
		}
		for (other = 0U; other < index; other++) {
			if (command->references[other].index == reference->index)
				return EBADMSG;
		}
	}

	/* An encode without a setup slot moves no slot (and is skipped when it runs). */
	if (!command->has_setup)
		return 0;

	/* The setup slot is a slot of the session whose picture was bound in the begin, with its image. */
	if (command->setup.index < 0 || command->setup.index >= (int32_t)state->session->max_dpb_slots)
		return EBADMSG;
	if (!command->setup.has_picture)
		return EBADMSG;
	if (!xe_video_begin_picture(begin, &command->setup.picture))
		return EBADMSG;
	if (xe_video_view_image(session, command->setup.picture.view) == NULL) {
		kern_logf("xe: video: submission refused: the setup picture's image view is unknown or its image destroyed\n");
		return EBADMSG;
	}

	/* A reference picture fills the setup slot; any other leaves it inactive. */
	state->slots[command->setup.index].active = 0;
	if (xe_video_is_reference(command)) {
		state->slots[command->setup.index].active = 1;
		state->slots[command->setup.index].view = command->setup.picture.view;
		state->slots[command->setup.index].layer = command->setup.picture.layer;
	}

	/* Succeeded: the encode follows the rules. */
	return 0;
}

/*
 * Checks an H.264 encode against what the encoder takes: returns NULL when
 * it can be encoded, or why it is skipped.  An encode that passes has its
 * sets in `*sps` and `*pps`.
 *
 * Procedure referenced: Vulkan 1.3 specification, vkCmdEncodeVideoKHR and
 * VkVideoEncodeH264PictureInfoKHR (a P slice is predicted from the one
 * picture its list 0 names).
 */
static const char *
xe_video_encode_check(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	struct xe_video_session *video,
	const struct xe_video_sps **sps,
	const struct xe_video_pps **pps)
{
	const struct xe_video_parameters *parameters;
	const struct xe_video_encode_picture *picture;
	const struct xe_video_slot_info *bound;
	const struct xe_gfx_image *source;
	const struct xe_gfx_image *setup;
	const struct xe_gfx_image *reference;
	const struct xe_gfx_buffer *buffer;
	const char *reason;
	uint32_t slice_type;
	uint32_t width_mbs;
	uint32_t height_mbs;
	uint64_t address;
	int predicted;

	/* The picture information: one slice entry, with its header. */
	picture = &command->encode_picture;
	if (!command->has_encode_picture || !picture->has_std)
		return "no picture information";
	if (picture->slice_count != 1U || !picture->slice.has_header)
		return "not one slice with a header";

	/* The picture's sets must be in the scope's parameters, and the encoder take them. */
	parameters = NULL;
	if (begin->parameters != 0U)
		parameters = drv_xe_vk_object_lookup(session, XE_VK_OBJ_VIDEO_SESSION_PARAMETERS, begin->parameters);
	if (parameters == NULL)
		return "no parameters";
	*pps = drv_xe_video_find_pps(parameters, picture->sps_id, picture->pps_id);
	if (*pps == NULL)
		return "picture parameter set not found";
	if ((*pps)->sps_id >= XE_VIDEO_SPS_IDS || parameters->sps[(*pps)->sps_id] == NULL)
		return "sequence parameter set not found";
	*sps = parameters->sps[(*pps)->sps_id];
	reason = drv_xe_video_vdenc_check_sets(*sps, *pps);
	if (reason != NULL)
		return reason;

	/* The picture must fit the session. */
	width_mbs = (*sps)->pic_width_in_mbs_minus1 + 1U;
	height_mbs = (*sps)->pic_height_in_map_units_minus1 + 1U;
	if (width_mbs > video->width_mbs || height_mbs > video->height_mbs)
		return "picture larger than the video session";

	/* No reference list modification, no marking operation and no prefix NAL unit. */
	if (picture->has_lists &&
	    (picture->lists_flags != 0U || picture->list0_operations != 0U ||
	     picture->list1_operations != 0U || picture->marking_operations != 0U))
		return "reference list or marking operations";
	if (picture->prefix_nalu != 0U)
		return "prefix NAL unit";

	/* The slice: type I, or P with the one reference; constant QP 0 to 51; no P slice in an IDR picture. */
	slice_type = picture->slice.slice_type;
	if (slice_type != XE_VIDEO_SLICE_I && slice_type != XE_VIDEO_SLICE_P)
		return "slice type not I or P";
	predicted = slice_type == XE_VIDEO_SLICE_P;
	if (predicted && (picture->flags & XE_VIDEO_ENCODE_PICTURE_IDR) != 0U)
		return "P slice in an IDR picture";
	if (picture->slice.constant_qp < 0 || picture->slice.constant_qp > 51)
		return "constant QP past 51";
	if (picture->slice.first_mb_in_slice != 0U)
		return "slice not at the first macroblock";
	if (predicted) {
		if (command->reference_count != 1U)
			return "P picture without exactly one reference";
		if (!picture->has_lists || picture->num_ref_idx_l0_active_minus1 != 0U ||
		    picture->list0[0] != command->references[0].index)
			return "list 0 does not name the reference";
	}

	/* The setup slot: the encoder always writes the reconstruction. */
	if (!command->has_setup || !command->setup.has_picture)
		return "no setup slot";

	/* The destination range must be in a bound buffer, non-empty, at a page-aligned address (the PAK takes its base page-aligned). */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	if (buffer == NULL || buffer->memory == NULL)
		return "destination buffer not bound";
	if (command->range == 0U)
		return "empty destination range";
	if (command->offset > buffer->size || command->range > buffer->size - command->offset)
		return "destination range past the buffer";
	if (drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + command->offset, command->range) == NULL)
		return "destination buffer has no storage";
	address = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + command->offset);
	if (address == 0U || (address % XE_VIDEO_ALIGN) != 0U)
		return "destination address not page-aligned";

	/* The source must hold the picture, the setup picture and the reference must be laid out as it, and none is another's image. */
	source = xe_video_view_image(session, command->destination.view);
	reason = xe_video_check_picture(session, &command->destination, width_mbs, height_mbs, NULL, XE_VIDEO_USAGE_ENCODE_SRC);
	if (reason != NULL)
		return reason;
	setup = xe_video_view_image(session, command->setup.picture.view);
	if (source == NULL || setup == NULL)
		return "picture without an image";
	reason = xe_video_check_picture(session, &command->setup.picture, width_mbs, height_mbs, source, XE_VIDEO_USAGE_ENCODE_DPB);
	if (reason != NULL)
		return reason;
	if (setup == source)
		return "source is the reconstruction";
	if (predicted) {
		bound = xe_video_begin_slot(begin, command->references[0].index);
		if (bound == NULL || !bound->has_picture)
			return "reference not bound";
		reference = xe_video_view_image(session, bound->picture.view);
		if (reference == NULL)
			return "reference picture without an image";
		reason = xe_video_check_picture(session, &bound->picture, width_mbs, height_mbs, source, XE_VIDEO_USAGE_ENCODE_DPB);
		if (reason != NULL)
			return reason;
		if (reference == setup)
			return "reference is the reconstruction";
		if (reference == source)
			return "reference is the source";
	}

	/* The session's bindings must be page-aligned addresses. */
	reason = xe_video_check_binds(session, video);
	if (reason != NULL)
		return reason;

	/* Succeeded: the encoder takes the picture. */
	return NULL;
}

/*
 * Resolves a checked H.264 encode into what the commands are built from:
 * the sets, the picture and slice values, the source's and the
 * reconstruction's addresses and layout, the session's row stores and the
 * regions of its scratch binding (the setup slot's and the reference's
 * down-scaled surfaces are their slots' own, so a reference's stays where
 * the encode that wrote it put it), the motion vectors the picture writes,
 * the destination range and the feedback dword.  Returns NULL, or why the
 * encode is skipped (a scratch binding the layout does not fit).
 */
static const char *
xe_video_encode_resolve(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	const struct xe_video_session *video,
	const struct xe_video_sps *sps,
	const struct xe_video_pps *pps,
	struct xe_video_vdenc_encode *enc)
{
	const struct xe_video_encode_picture *picture;
	const struct xe_video_slot_info *bound;
	const struct xe_gfx_image *source;
	const struct xe_gfx_buffer *buffer;
	struct xe_video_vdenc_scratch layout;
	uint64_t scratch;
	uint32_t scratch_index;
	uint32_t index;

	kern_memset(enc, 0, sizeof(*enc));
	picture = &command->encode_picture;

	/* The sets, and the picture's numbers and flags. */
	enc->sps = sps;
	enc->pps = pps;
	enc->is_idr = (picture->flags & XE_VIDEO_ENCODE_PICTURE_IDR) != 0U;
	enc->is_reference = (picture->flags & XE_VIDEO_ENCODE_PICTURE_REF) != 0U;
	enc->frame_num = picture->frame_num;
	enc->idr_pic_id = picture->idr_pic_id;
	enc->poc = picture->poc;

	/* The coded picture's extent is the sequence's; the images' pitch and chroma rows are the source's. */
	source = xe_video_view_image(session, command->destination.view);
	enc->width = (sps->pic_width_in_mbs_minus1 + 1U) * XE_VIDEO_MB;
	enc->height = (sps->pic_height_in_map_units_minus1 + 1U) * XE_VIDEO_MB;
	enc->pitch = source->pitch;
	enc->chroma_rows = source->chroma_rows;
	enc->source = xe_video_picture_address(session, command->destination.view);
	enc->reconstructed = xe_video_picture_address(session, command->setup.picture.view);

	/* The four row stores, the session's first bindings. */
	for (index = 0U; index < XE_VIDEO_MFX_ROW_STORES; index++)
		enc->row_stores[index] = xe_video_bind_address(session, video, index);

	/* The scratch binding is the session's last one; its regions are where the layout of the session's largest picture puts them. */
	scratch_index = video->bind_count - 1U;
	drv_xe_video_vdenc_scratch_layout(video->width, video->height, video->max_dpb_slots, &layout);
	if (layout.bytes > video->binds[scratch_index].size)
		return "scratch binding smaller than the encoder's layout";
	scratch = xe_video_bind_address(session, video, scratch_index);
	enc->streamout_buffer = scratch + layout.streamout_offset;
	enc->mb_status_buffer = scratch + layout.mb_status_offset;
	enc->vdenc_row_store = scratch + layout.row_store_offset;
	enc->vdenc_stats_buffer = scratch + layout.stats_offset;
	enc->ds_recon_buffer = scratch + layout.ds_offset + (uint64_t)command->setup.index * layout.ds_slice_bytes;

	/* The slice: its header's values, the constant QP and the one L0 reference of a P slice. */
	enc->slice.slice_type = picture->slice.slice_type;
	enc->slice.first_mb_in_slice = picture->slice.first_mb_in_slice;
	enc->slice.qp = picture->slice.constant_qp;
	enc->slice.cabac_init_idc = picture->slice.cabac_init_idc;
	enc->slice.disable_deblocking_filter_idc = picture->slice.disable_deblocking_filter_idc;
	enc->slice.slice_alpha_c0_offset_div2 = picture->slice.slice_alpha_c0_offset_div2;
	enc->slice.slice_beta_offset_div2 = picture->slice.slice_beta_offset_div2;
	if (picture->slice.slice_type == XE_VIDEO_SLICE_P) {
		bound = xe_video_begin_slot(begin, command->references[0].index);
		enc->reference_count = 1U;
		enc->references[0].slot_index = command->references[0].index;
		enc->references[0].frame_num = command->references[0].frame_num;
		enc->references[0].poc = command->references[0].poc[0];
		enc->references[0].picture = xe_video_picture_address(session, bound->picture.view);
		enc->references[0].ds_picture = scratch + layout.ds_offset +
		    (uint64_t)command->references[0].index * layout.ds_slice_bytes;
		enc->slice.num_ref_idx_l0_active_minus1 = picture->num_ref_idx_l0_active_minus1;
		enc->slice.l0_slot = (uint32_t)command->references[0].index;
		enc->slice.l0_frame_num = command->references[0].frame_num;
		enc->slice.l0_poc = command->references[0].poc[0];

		/* A predicted picture that is a reference writes the motion vectors of its setup slot. */
		if (enc->is_reference)
			enc->motion_write = xe_video_bind_address(session, video, video->row_stores + (uint32_t)command->setup.index);
	}

	/* The destination range the PAK writes, and the dword its byte count goes to. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	enc->bitstream_base = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + command->offset);
	enc->bitstream_end = enc->bitstream_base + command->range;
	enc->feedback_addr = video->feedback->gpu_address;

	/* Every buffer is cached, as the executor's other surfaces are. */
	enc->mocs = XE2_MOCS_CACHED;

	/* Succeeded: the encode is resolved. */
	return NULL;
}

/*
 * Writes the commands of one H.264 encode into the session's batch, making
 * the batch and the feedback object on the session's first encode that
 * passes.  `*reason` is NULL when the batch holds the encode and the
 * caller runs it, else why the encode is skipped (the batch then holds
 * nothing to run).  Returns ENOSPC or ENOMEM when an object cannot be made.
 */
static int
xe_video_encode_write(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_command *begin,
	struct xe_video_session *video,
	const char **reason)
{
	struct xe_video_vdenc_encode enc;
	const struct xe_video_sps *sps;
	const struct xe_video_pps *pps;
	const struct xe_gfx_buffer *buffer;
	uint8_t *bytes;
	int error;

	/* What the encoder takes. */
	*reason = xe_video_encode_check(session, command, begin, video, &sps, &pps);
	if (*reason != NULL)
		return 0;

	/* The session's feedback object, made on its first encode, and an empty batch. */
	if (video->feedback == NULL) {
		error = drv_xe_gfx_object_create(session, XE_VIDEO_FEEDBACK_OBJECT_BYTES, &video->feedback);
		if (error != 0) {
			video->feedback = NULL;
			kern_logf("xe: video: no feedback object for an encode session: error %d\n", error);
			return error == ENOSPC ? ENOSPC : ENOMEM;
		}
	}
	error = xe_video_batch_make(session, video, XE_VIDEO_BATCH_BYTES);
	if (error != 0)
		return error;

	/* The addresses and values the commands are built from. */
	*reason = xe_video_encode_resolve(session, command, begin, video, sps, pps, &enc);
	if (*reason != NULL)
		return 0;

	/*
	 * The byte count starts at 0, so an encode that stores none reads as an
	 * empty one; the destination range's cached lines in the executor's
	 * view are written back and dropped, so none is written over what the
	 * engine writes.
	 */
	kern_memset(video->feedback->address, 0, sizeof(uint32_t));
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + command->offset, command->range);
	drv_xe_gfx_memory_flush(buffer->memory, bytes, command->range);

	/* The commands of the frame and the batch's end; a frame the builder refuses, or that does not fit, is not run. */
	error = drv_xe_video_vdenc_build(&video->cursor, &enc);
	if (error != 0) {
		video->cursor.count = 0U;
		video->cursor.overflow = 0;
		*reason = error == ENOBUFS ? "the frame's commands do not fit the batch" : "the encoder cannot build the frame";
		return 0;
	}

	/* Succeeded: the batch holds the encode. */
	return 0;
}

/*
 * Reports the bytes an encode that ran wrote: the destination range's
 * cached lines are dropped first (the memory may be uncached), then the
 * byte count the engine stored in the feedback object is read.  A count
 * past the range is no valid frame and reads as 0, which the feedback
 * query ends as an error.
 */
static uint64_t
xe_video_encode_bytes(
	struct xe_vk_session *session,
	const struct xe_video_command *command,
	const struct xe_video_session *video)
{
	const struct xe_gfx_buffer *buffer;
	uint8_t *bytes;
	uint64_t count;

	/* The engine wrote the range, so what the executor's view caches of it is stale. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, command->buffer);
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + command->offset, command->range);
	drv_xe_gfx_memory_flush(buffer->memory, bytes, command->range);

	/* The count the engine stored. */
	count = *(const volatile uint32_t *)video->feedback->address;
	if (count > command->range) {
		kern_logf("xe: video: an encode reported %llu bytes for a range of %llu\n",
			  (unsigned long long)count, (unsigned long long)command->range);
		return 0U;
	}

	/* Succeeded: the frame's bytes. */
	return count;
}
