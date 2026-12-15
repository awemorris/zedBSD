/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The video part of the Vulkan executor: H.264 and H.265 decode and H.264
 * encode on the media GT's first video engine (VCS0), offered only on a
 * device whose executor has `video` set (vk-internal.h).
 *
 * The commands are zedBSD's own (uapi/gpu-op.h, GPU_OP_OWN_FIRST onward).
 * The dispatcher routes the physical-device queries, the sessions and the
 * parameters objects here; the command buffer part records the five video
 * coding commands into operations that hold a record made here; and a
 * submission on the video queue family (family 1, decode and encode) runs
 * here.
 *
 * What is shared and what is not:
 *
 *  - A video session (VkVideoSessionKHR) and a parameters object
 *    (VkVideoSessionParametersKHR, struct xe_video_parameters of
 *    vk-video-wire.h) are published in the object table under the kinds
 *    XE_VK_OBJ_VIDEO_SESSION and XE_VK_OBJ_VIDEO_SESSION_PARAMETERS from
 *    their create to their destroy, or to the close of the node session
 *    (drv_xe_video_objects_release()).  This part allocates and frees
 *    both; nothing else holds a pointer to them.
 *  - A recorded command (struct xe_video_command) is private to
 *    vk-video.c.  It names the objects it uses by their wire identities
 *    (the session, the parameters, the bitstream buffer, the image views
 *    of its pictures), never by pointer, and a submission looks every one
 *    of them up again; an object destroyed after the recording is a use
 *    against the API's rules that refuses the submission.  So the command
 *    buffer's forget walk has nothing of a video record to forget.
 *  - The node session's command stream runs one command at a time, so the
 *    video sessions, parameters and records need no lock of their own.
 *    The object table has its own lock (vk-object.c).
 *
 * Errors follow the executor's convention: a malformed stream marks
 * reader->error and the call returns EINVAL (the stream fails); a
 * well-formed call the API refuses replies its VkResult and returns 0.
 *
 * The limits the device reports (vk-video-wire.h): coded extents up to
 * 4096 x 4096, 17 DPB slots and 16 active references, levels 5.1, picture
 * access granularity of one macroblock (H.264) or one 64-sample CTB
 * (H.265), NV12 pictures in Tile4.  The encoder takes constant QP, one
 * slice and at most one L0 reference a frame (vk-video-vdenc.h).
 */

#ifndef DRIVERS_GPU_XE_VK_VK_VIDEO_H
#define DRIVERS_GPU_XE_VK_VK_VIDEO_H

#include "vk-internal.h"

#include <uapi/gpu-op.h>
#include <stdint.h>

struct xe_gfx_op;

/* The last opcode of the video range: the commands of the video part run up to it. */
#define XE_VK_VIDEO_OP_LAST		GPU_OP_CMD_ENCODE_VIDEO

/*
 * The last opcode the dispatcher routes to drv_xe_video_dispatch(): from
 * GPU_OP_OWN_FIRST to here, and the two encode queries after it
 * (GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES and
 * GPU_OP_GET_ENCODED_VIDEO_SESSION_PARAMETERS).  The opcodes from
 * GPU_OP_CMD_BEGIN_VIDEO_CODING to GPU_OP_CMD_DECODE_VIDEO, and
 * GPU_OP_CMD_ENCODE_VIDEO, are recordings.
 */
#define XE_VK_VIDEO_OP_LAST_ROUTED	GPU_OP_DESTROY_VIDEO_SESSION_PARAMETERS

/* One recorded video command; what it holds is private to vk-video.c. */
struct xe_video_command;

/*
 * Runs one routed video command and writes its reply.
 *
 * The commands and their replies (the wire is libvulkan's,
 * userland/desktop/libvulkan/video.c; the results are VkResult values,
 * chosen as the Vulkan specification names them where it does):
 *
 *  - GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES: a profile the decoder
 *    takes (drv_xe_video_read_profile() returns 0) replies VK_SUCCESS and
 *    the capabilities record with the records the caller's shape chains,
 *    each record nested before the fields of the one it chains to.  The
 *    general record: flags SEPARATE_REFERENCE_IMAGES, bitstream buffer
 *    offset alignment 32 and size alignment 1, picture access
 *    granularity XE_VIDEO_MB (H.264) or XE_VIDEO_H265_GRANULARITY (H.265)
 *    both ways, least coded extent XE_VIDEO_MB both ways, largest
 *    XE_VIDEO_MAX_EXTENT, XE_VIDEO_MAX_DPB_SLOTS slots,
 *    XE_VIDEO_MAX_REFERENCES active references, the codec's std header
 *    name (padded to VK_MAX_EXTENSION_NAME_SIZE) and version.  The decode
 *    record: DPB_AND_OUTPUT_COINCIDE.  The H.264 record: level 5.1 and no
 *    field offset granularity; the H.265 record: level 5.1.  Any other
 *    profile replies only the reason drv_xe_video_read_profile() gave.  A
 *    shape whose first record is not a capabilities record, deeper than
 *    XE_VIDEO_MAX_CHAIN, or naming a record the decoder does not answer
 *    (an encode record for a decode profile, a decode record for an
 *    encode profile) is malformed: the whole shape is checked before any
 *    of the reply is written.  For the H.264 encode profile the general
 *    record is the decode one's with the encode std header name and
 *    version (XE_VIDEO_ENCODE_STD_NAME, _VERSION); the encode record
 *    (VkVideoEncodeCapabilitiesKHR): flags 0, rate control modes
 *    DISABLED (XE_VIDEO_ENCODE_RATE_DISABLED; the default mode, which
 *    is not a bit, is constant QP too), 1 rate control layer, largest
 *    bit rate 100000000, XE_VIDEO_ENCODE_QUALITY_LEVELS quality levels,
 *    encode input picture granularity XE_VIDEO_MB both ways, supported
 *    feedback flags XE_VIDEO_FEEDBACK_OFFSET | XE_VIDEO_FEEDBACK_BYTES;
 *    the H.264 encode record (VkVideoEncodeH264CapabilitiesKHR), in its
 *    field order: flags 0, level 5.1, 1 slice, XE_VIDEO_ENCODE_MAX_L0 P
 *    picture L0 reference, 0 B picture L0 references, 0 L1 references,
 *    1 temporal layer, no dyadic pattern expected, QP 0 to 51, GOP
 *    remaining frames neither preferred nor required, and the std syntax
 *    flags 0x001fffba (every VkVideoEncodeH264StdFlagBitsKHR but
 *    SEPARATE_COLOR_PLANE 0x1, SCALING_MATRIX_PRESENT 0x4 and
 *    WEIGHTED_PRED_FLAG_SET 0x40, which drv_xe_video_vdenc_check_sets()
 *    refuses).
 *  - GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_FORMAT_PROPERTIES: with a profile
 *    list (chained to the format info) whose every profile the decoder
 *    takes, and a usage within DECODE_DST | DECODE_DPB | TRANSFER_SRC |
 *    TRANSFER_DST | SAMPLED, replies one property: NV12, identity swizzle,
 *    create flags MUTABLE_FORMAT | EXTENDED_USAGE, 2D, optimal tiling,
 *    image usage DECODE_DST | DECODE_DPB | TRANSFER_SRC | TRANSFER_DST |
 *    SAMPLED (an image may be sampled through its plane views; the
 *    format's own features carry no SAMPLED_IMAGE).  With a profile list
 *    of the H.264 encode profile and a usage within ENCODE_SRC |
 *    ENCODE_DPB | TRANSFER_SRC | TRANSFER_DST | SAMPLED, likewise one NV12
 *    property whose image usage is ENCODE_SRC | ENCODE_DPB | TRANSFER_SRC
 *    | TRANSFER_DST | SAMPLED.  A list that mixes decode and encode
 *    profiles is answered for the usages both take.  No profile list
 *    replies VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, a profile
 *    the device does not take its reason, any other usage bit (ENCODE_DST,
 *    or an encode usage for a decode list and the other way round)
 *    VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR.
 *  - GPU_OP_GET_PHYSICAL_DEVICE_QUEUE_FAMILY_VIDEO_PROPERTIES: the count
 *    must be the device's two families (else malformed); one word a
 *    family, 0 for family 0 and
 *    VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR |
 *    VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR |
 *    VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR for family 1 (one
 *    engine runs both; the queue family has VIDEO_DECODE and VIDEO_ENCODE,
 *    vk-instance.c).
 *  - GPU_OP_CREATE_VIDEO_SESSION: checks, in this order, the profile (its
 *    reason), the queue family (1, else VK_ERROR_INITIALIZATION_FAILED),
 *    the flags (0, else VK_ERROR_FEATURE_NOT_PRESENT), the picture and
 *    reference formats (NV12, else
 *    VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR), the maximum coded
 *    extent (1 to 4096 each way), the DPB slots (at most 17) and active
 *    references (at most 16), else VK_ERROR_INITIALIZATION_FAILED, and the
 *    std header (pStdHeaderVersion, read with drv_xe_video_read_extension()
 *    into the call's own buffer: the name must be the codec's own and the
 *    version at most the codec's own, else
 *    VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR; an absent one has an
 *    empty name).  An H.264 encode session takes the same checks with
 *    the encode std header, a reference picture format of NV12 or none
 *    when it has no DPB slot, at most XE_VIDEO_ENCODE_MAX_L0 active
 *    references, and its chained H.264 encode session record (a level
 *    bound past 5.1 is VK_ERROR_INITIALIZATION_FAILED).  A session that
 *    passes is published with every slot inactive and nothing bound, and
 *    replies VK_SUCCESS and its identity.
 *    It makes no hardware context: the video context of the node session
 *    is made at its first run (drv_xe_gfx_batch_run_on()).
 *  - GPU_OP_GET_VIDEO_SESSION_MEMORY_REQUIREMENTS: the session's bindings
 *    in index order, each 4 KiB aligned, of memory type bit 0 only, in
 *    whole 4 KiB pages.  An H.264 session has 4 row stores (intra,
 *    deblocking, BSD/MPC, MPR: 64, 256, 128 and 128 bytes a macroblock of
 *    the widest row) then one motion vector buffer for each DPB slot and a
 *    spare one, each 128 bytes a macroblock of the largest picture.  An
 *    H.265 session has the 9 line buffers of drv_xe_video_hcp_line_bytes()
 *    then a motion vector buffer of drv_xe_video_hcp_motion_bytes() for each
 *    slot and a spare one.  An H.264 encode session has the H.264 decode
 *    session's bindings, but its last one (the spare) is the encode
 *    scratch: at least drv_xe_video_vdenc_scratch_layout().bytes for the
 *    session's largest picture and slots.  The library asks with the capacity of its
 *    own array (32, enough for the 27 of the largest session); a capacity
 *    smaller than the count, or an unknown session, replies
 *    VK_ERROR_INITIALIZATION_FAILED.
 *  - GPU_OP_BIND_VIDEO_SESSION_MEMORY: binds every binding of the call or
 *    none.  A binding index past the session's, an unknown memory, an
 *    offset not 4 KiB aligned, a range past the memory or smaller than the
 *    binding's size, more bindings in the call than the session has, or
 *    one index named twice in the call refuses the call with
 *    VK_ERROR_INITIALIZATION_FAILED (the rest of the call is still read).
 *    The memory is kept by its identity and looked up again at each
 *    submission.  Binding an index again in a later call replaces it.
 *  - GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS: in this order, the session
 *    must exist, its codec's create record be chained, and a template, if
 *    named, exist and belong to the same session, else
 *    VK_ERROR_INITIALIZATION_FAILED; a chain whose add is marked
 *    (add_error) replies VK_ERROR_OUT_OF_HOST_MEMORY for ENOMEM and
 *    VK_ERROR_INITIALIZATION_FAILED for any other.  The template's sets
 *    are copied (drv_xe_video_parameters_copy()), the chain's taken with
 *    replace (drv_xe_video_parameters_take()) and the object published;
 *    ENOMEM from any of them replies VK_ERROR_OUT_OF_HOST_MEMORY, any
 *    other error VK_ERROR_INITIALIZATION_FAILED, and nothing is kept.  The
 *    update sequence starts at 0.  A session that cannot be published
 *    likewise replies VK_ERROR_OUT_OF_HOST_MEMORY.
 *  - GPU_OP_UPDATE_VIDEO_SESSION_PARAMETERS: the object must exist, the
 *    update's sequence count be the object's plus one and the chain's add
 *    be well formed; the sets are taken without replace.  A refused update
 *    changes nothing (not even the sequence count) and replies
 *    VK_ERROR_INITIALIZATION_FAILED (VK_ERROR_OUT_OF_HOST_MEMORY for
 *    ENOMEM).
 *  - GPU_OP_DESTROY_VIDEO_SESSION and
 *    GPU_OP_DESTROY_VIDEO_SESSION_PARAMETERS: no reply body; a null or
 *    unknown identity is nothing.  A destroyed session's bound memory
 *    stays the application's; its batch object is destroyed.
 *  - GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES: the
 *    quality level info (its profile and level) and the caller's shape of
 *    the properties record; a profile the encoder takes and level 0
 *    reply VK_SUCCESS, the properties record (preferred rate control
 *    mode DISABLED, 1 layer) and the H.264 one, in its field order (flags
 *    0, GOP frame count 60, IDR period 60, consecutive B frames 0, 1
 *    temporal layer, constant QP 24 for I, 26 for P and 28 for B, 1 L0
 *    reference, 0 L1 references, entropy coding mode flag 1 for Main and
 *    High and 0 for Baseline, which has no CABAC); another profile its reason, another
 *    level VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR.  A shape
 *    not led by the properties record is malformed.
 *  - GPU_OP_GET_ENCODED_VIDEO_SESSION_PARAMETERS: the get info (its
 *    parameters object and the chained H.264 get record), the caller's
 *    shape of the feedback record, the buffer's capacity and whether it
 *    has one.  An unknown object, an object of another codec or no H.264
 *    get record replies VK_ERROR_INITIALIZATION_FAILED.  The bytes are
 *    the Annex-B SPS (drv_xe_video_vdenc_pack_sps()) when asked, then the
 *    PPS (drv_xe_video_vdenc_pack_pps()), of the ids asked; a set the
 *    object does not hold, or one the packer refuses, adds nothing.  The
 *    reply: VK_SUCCESS, or VK_INCOMPLETE when the buffer is smaller than
 *    the bytes; the feedback records (has overrides 0); the size of the
 *    bytes (0 with VK_INCOMPLETE: none are cut to fit); and, with a buffer
 *    that holds them, the bytes padded with zeros to a whole word.
 *
 * Input: `session` is the node session's executor side (not NULL);
 * `opcode` one of the routed opcodes; `reader` stands at the command's
 * first argument; `reply` receives the reply body.
 *
 * Output: 0 when the command was decoded, whatever VkResult its reply
 * carries.  On a device without video decode (session->vk->video 0) every
 * opcode marks reader->error and returns ENOTSUP, as does an opcode that
 * is not routed here.  A malformed or truncated command marks
 * reader->error and returns EINVAL, with any parameter sets its chain had
 * read freed; nothing is published.
 *
 * Preconditions: the node session is open and its command stream calls
 * this one command at a time.
 *
 * Errors: ENOTSUP, EINVAL as above.  A failed allocation is a reply
 * (VK_ERROR_OUT_OF_HOST_MEMORY), not an error.
 *
 * References: Vulkan 1.3 specification, chapter Video Coding, with
 * VK_KHR_video_queue, VK_KHR_video_decode_queue, VK_KHR_video_decode_h264,
 * VK_KHR_video_decode_h265, VK_KHR_video_encode_queue and
 * VK_KHR_video_encode_h264.
 *
 * Untrusted input: the stream is the program's.  Every count and length is
 * checked against the bytes left (the readers of vk-video-wire.h), every
 * index against its array, and the call ends after a bounded walk of the
 * stream.
 */
int drv_xe_video_dispatch(struct xe_vk_session *session, uint32_t opcode, struct i915_wire_reader *reader, struct i915_wire_writer *reply);

/*
 * Decodes one recorded video coding command into a new record.
 *
 * GPU_OP_CMD_BEGIN_VIDEO_CODING: [flags][session][parameters][count]
 * [array]{slot}; GPU_OP_CMD_END_VIDEO_CODING and
 * GPU_OP_CMD_CONTROL_VIDEO_CODING: [flags]; GPU_OP_CMD_DECODE_VIDEO:
 * [flags][buffer][offset][range][resource][present]{setup slot}[count]
 * [array]{reference slot}, with the codec's picture record (H.264 or
 * H.265) chained to it; GPU_OP_CMD_ENCODE_VIDEO: [flags][buffer][offset]
 * [range][resource: source][present]{setup slot}[count][array]{reference
 * slot}[preceding bytes], with the H.264 encode picture record chained to
 * it (and, if any, the quality level and rate control records, which a
 * control may also carry).  The command's structure starts with its presence
 * word, its type and its chain, then its fields.  A begin keeps at most
 * XE_VIDEO_MAX_BEGIN_SLOTS slots and a decode XE_VIDEO_MAX_REFERENCES
 * references; one past them is read and dropped and marks the record
 * oversize, which refuses its submission (drv_xe_video_record_slots()).
 * Parameter sets a chain carries here are not the command's and are
 * freed.
 *
 * Input: `session` not NULL; `opcode` one of the four recordings;
 * `reader` stands after the command buffer's identity; `result` not NULL.
 *
 * Output: 0 and the record in `*result`, which the caller keeps in an
 * operation and frees with drv_xe_video_command_free().  On any error
 * `*result` is NULL.  The command is always decoded to its end, so the
 * stream stays in step even when the record cannot be made.
 *
 * Preconditions: as drv_xe_video_dispatch().
 *
 * Errors: ENOTSUP on a device without video, or for any other opcode
 * (reader->error marked);
 * EINVAL for a malformed or truncated command, or a structure of the
 * wrong type; ENOMEM when the record cannot be allocated.
 *
 * References: Vulkan 1.3 specification, Video Coding Scope, Video Decode
 * Operations and Video Encode Operations.
 *
 * Untrusted input: as drv_xe_video_dispatch(); slice offsets past
 * XE_VIDEO_MAX_SLICES are read and dropped.
 */
int drv_xe_video_record(struct xe_vk_session *session, uint32_t opcode, struct i915_wire_reader *reader, struct xe_video_command **result);

/*
 * Frees one recorded video command.
 *
 * Input: `command` is a record drv_xe_video_record() made, or NULL
 * (nothing is done).  The record names objects only by identity, so the
 * free touches nothing else.
 */
void drv_xe_video_command_free(struct xe_video_command *command);

/*
 * Runs the command buffers of a submission on the video queue family.
 *
 * `lists[i]` points to the array of `counts[i]` operations of one command
 * buffer, in submission order.  Only the video coding commands and the
 * queries run on the video family: a query reset outside a coding scope
 * and within its pool (drv_xe_gfx_query_in_range() returns 0; the reset
 * runs at once through drv_xe_gfx_query_execute(), a result status pool's
 * or an encode feedback pool's on the CPU), one result status query
 * (drv_xe_gfx_query_pool_is_status()) begun and ended within a scope,
 * around at most one decode, and one encode feedback query
 * (drv_xe_gfx_query_pool_is_feedback()) begun and ended within a scope,
 * around at most one encode.
 *
 * First the whole submission is checked and its slot transitions
 * simulated on a copy of the sessions' state.  Each of these refuses the
 * submission with VK_ERROR_DEVICE_LOST before anything runs: any other
 * operation; a query out of the rules above; an oversize record; a coding
 * scope not begun and ended within one command buffer; more than
 * XE_VIDEO_SUBMIT_SESSIONS (4) sessions named; a decode outside a scope or
 * before the session's first reset; a session or parameters object that
 * is unknown, a parameters object of another session or codec; a session
 * marked lost; a session not fully bound -- every binding's memory is
 * looked up again and must have its storage, with the bound range inside
 * both the memory's size and its storage; a slot index past the session's
 * DPB slots; a reference to an inactive slot or to a picture that is not
 * the slot's; a picture view (output or reference) that is unknown or
 * whose image was destroyed; a bitstream buffer that is unknown, unbound
 * or whose range runs past it; a decode in an encode session or an
 * encode in a decode session.
 *
 * Then the operations run in order.  A control with the reset flag
 * deactivates every slot.  Each decode is checked against what the decoder
 * takes and skipped, with a log line, when it does not: the sets
 * (drv_xe_video_mfx_check_sets(), drv_xe_video_h265_check()), the slices
 * found in the bitstream range (read on the CPU after
 * drv_xe_gfx_memory_flush() of the range, as the memory may be uncached),
 * and the pictures: each output and reference image must be an NV12
 * picture in Tile4 (planar, not linear) with a decode usage, large enough
 * for the coded extent.  A decode's setup slot, skipped or not, becomes
 * active with its picture when the picture is a reference and inactive
 * when it is not.  A decode that passes is resolved, built
 * (drv_xe_video_mfx_build() or drv_xe_video_hcp_build()) into the
 * session's own batch object and run on XE_SESSION_VIDEO, waiting for it
 * to end.
 *
 * Each encode is checked likewise and skipped, with a log line, when the
 * encoder does not take it: the sets of its picture
 * (drv_xe_video_vdenc_check_sets()); its picture record (one slice entry
 * with a header, slice type I, or P with one reference whose slot is
 * active and whose list 0 names it; no reference list or marking
 * operation; a P picture that is not IDR); its constant QP 0 to 51; the
 * source, setup and reference pictures, each an NV12 Tile4 image with an
 * encode usage (ENCODE_SRC for the source, ENCODE_DPB for the others)
 * large enough for the coded extent; a setup slot (the encoder always
 * writes the reconstruction).  The setup slot becomes active with its
 * picture when the picture is a reference and inactive when it is not,
 * whether the encode ran or not.  An encode that passes is resolved
 * (struct xe_video_vdenc_encode; the scratch regions from
 * drv_xe_video_vdenc_scratch_layout() of the session's extent and slots,
 * so a slot's down-scaled surface stays where an earlier encode put it;
 * the byte count into a feedback dword of the session's own), built
 * (drv_xe_video_vdenc_build()) into the session's batch and run on
 * XE_SESSION_VIDEO, waiting for it to end; the byte count is then read on
 * the CPU and the feedback query around the encode is ended with
 * drv_xe_gfx_query_feedback_end() (offset 0, the bytes, overrides 0).  A
 * skipped encode ends its feedback query with 0 bytes; its result status,
 * if the pool asks for one, is VK_QUERY_RESULT_STATUS_ERROR_KHR.  A run that fails (any error, EIO and ETIMEDOUT included) marks
 * the session lost: the GPU may still read its batch object, which is
 * never written again, and every later submission naming the session is
 * refused.  The result status query around a decode is ended with
 * drv_xe_gfx_query_status_end(): VK_QUERY_RESULT_STATUS_COMPLETE_KHR for a
 * decode that ran, VK_QUERY_RESULT_STATUS_ERROR_KHR for one that was
 * skipped.

 * Input: `session` not NULL; `lists` and `counts` hold `list_count`
 * entries (both may be NULL when it is 0); every operation was recorded by
 * the command buffer part.
 *
 * Output: the VkResult of the submission as an unsigned word: 0
 * (VK_SUCCESS) once every operation ran or was skipped,
 * VK_ERROR_DEVICE_LOST for a refused submission or a failed run,
 * VK_ERROR_OUT_OF_DEVICE_MEMORY when the batch object cannot be made
 * (ENOSPC), VK_ERROR_OUT_OF_HOST_MEMORY for ENOMEM.  A refused submission
 * changes no slot; a run's failure stops the submission after the slots
 * the operations before it moved.
 *
 * Preconditions: as drv_xe_video_dispatch(); the caller routed here only
 * a submission on a queue of family 1 (drv_xe_vk_queue_family()).  Sleeps.
 *
 * Errors: carried in the VkResult as above.
 *
 * References: Vulkan 1.3 specification, the valid usage of
 * vkCmdBeginVideoCodingKHR, vkCmdControlVideoCodingKHR,
 * vkCmdDecodeVideoKHR and vkCmdEncodeVideoKHR, and ITU-T H.264 and H.265
 * for what the decoder and the encoder take.
 *
 * Untrusted input: the records and the bitstream are the program's; every
 * identity is looked up, every slot index and offset checked against its
 * bound, and the bitstream read only inside the bound range of its buffer.
 */
uint32_t drv_xe_video_submit(struct xe_vk_session *session, const struct xe_gfx_op *const *lists, const uint32_t *counts, uint32_t list_count);

/*
 * Frees every video session and parameters object a closing node session
 * left: the parameters objects with their sets first, then the sessions
 * with their batch objects (and an encode session's feedback object).
 *
 * Input: `session` not NULL.
 *
 * Preconditions: called from drv_xe_gfx_objects_release(), after the
 * command pools (whose operations hold records naming these objects) and
 * before the allocations; the node session's address space is still
 * there.  A session's batch object is destroyed with
 * drv_xe_gfx_object_destroy(), which keeps the pages of an object whose
 * translations could not be proven gone, so the batch of a lost session
 * (one whose run timed out and may still be read) is never reused.
 */
void drv_xe_video_objects_release(struct xe_vk_session *session);

#endif
