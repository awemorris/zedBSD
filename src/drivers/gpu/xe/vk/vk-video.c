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
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(opcode);
	UNUSED_PARAMETER(reply);

	/* XXX unimplemented: every video command is refused as on a device without video. */
	reader->error = 1;
	return ENOTSUP;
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
