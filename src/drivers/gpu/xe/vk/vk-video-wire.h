/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wire readers of the executor's video decode and encode: what
 * libvulkan's video encoders (userland/desktop/libvulkan/video.c) write for
 * a profile, a picture resource, a reference slot, a parameters create or
 * update and the chained records that carry the codec's own fields, read
 * back into the records the executor works with, and the parameters object
 * that holds the H.264 and H.265 sets those calls add.
 *
 * Nothing here touches hardware or the session: a reader marks the
 * stream failed (reader->error) on a malformed or truncated record and the
 * caller refuses the call.  Every length a stream names is checked against
 * the bytes it has left before it is used, and the chain's depth is
 * bounded.  Memory is taken from kern_malloc() and kern_calloc().
 */

#ifndef DRIVERS_GPU_XE_VK_VK_VIDEO_WIRE_H
#define DRIVERS_GPU_XE_VK_VK_VIDEO_WIRE_H

#include "vk-video-h264.h"
#include "vk-video-h265.h"

#include <stdint.h>

struct i915_wire_reader;

/* The H.264 decode limits the executor reports and holds sessions to. */
#define XE_VIDEO_MAX_DPB_SLOTS		17U
#define XE_VIDEO_MAX_REFERENCES		16U
#define XE_VIDEO_MAX_EXTENT		4096U
#define XE_VIDEO_MB			16U

/* The most slices of a picture the decoder takes, and of slots one begin binds. */
#define XE_VIDEO_MAX_SLICES		256U
#define XE_VIDEO_MAX_BEGIN_SLOTS	32U

/* The H.264 parameter set id ranges (seq_parameter_set_id 0..31, pic_parameter_set_id 0..255). */
#define XE_VIDEO_SPS_IDS		32U
#define XE_VIDEO_PPS_IDS		256U

/* The deepest chain a structure may carry. */
#define XE_VIDEO_MAX_CHAIN		8U

/* The H.264 header the decoder was written against: VK_STD_vulkan_video_codec_h264_decode 1.0.0. */
#define XE_VIDEO_STD_NAME		"VK_STD_vulkan_video_codec_h264_decode"
#define XE_VIDEO_STD_VERSION		((1U << 22) | (0U << 12) | 0U)

/* The H.264 profiles the decoder takes: Baseline, Main and High. */
#define XE_VIDEO_PROFILE_BASELINE	66U
#define XE_VIDEO_PROFILE_MAIN		77U
#define XE_VIDEO_PROFILE_HIGH		100U

/* The level the decoder reports: STD_VIDEO_H264_LEVEL_IDC_5_1. */
#define XE_VIDEO_LEVEL_5_1		14U

/* The H.265 header the decoder was written against: VK_STD_vulkan_video_codec_h265_decode 1.0.0. */
#define XE_VIDEO_H265_STD_NAME		"VK_STD_vulkan_video_codec_h265_decode"
#define XE_VIDEO_H265_STD_VERSION	((1U << 22) | (0U << 12) | 0U)

/* The H.265 profile the decoder takes (STD_VIDEO_H265_PROFILE_IDC_MAIN) and the level it reports (STD_VIDEO_H265_LEVEL_IDC_5_1). */
#define XE_VIDEO_H265_PROFILE_MAIN	1U
#define XE_VIDEO_H265_LEVEL_5_1		8U

/*
 * The H.265 picture access granularity and least extent: whole 64-sample
 * CTBs, so a picture's image holds every CTB the decoder writes.
 */
#define XE_VIDEO_H265_GRANULARITY	64U

/* The codec of a profile, a session or a parameters object: H.264 decode, H.265 decode and H.264 encode. */
#define XE_VIDEO_CODEC_H264		1U
#define XE_VIDEO_CODEC_H265		2U
#define XE_VIDEO_CODEC_H264_ENCODE	3U

/* The H.264 encode std header name and version the library names: VK_STD_vulkan_video_codec_h264_encode 1.0.0. */
#define XE_VIDEO_ENCODE_STD_NAME	"VK_STD_vulkan_video_codec_h264_encode"
#define XE_VIDEO_ENCODE_STD_VERSION	((1U << 22) | (0U << 12) | 0U)

/* The structure types the video wire carries (the registry's values). */
#define XE_VIDEO_TYPE_PROFILE			1000023000U
#define XE_VIDEO_TYPE_CAPABILITIES		1000023001U
#define XE_VIDEO_TYPE_PICTURE_RESOURCE		1000023002U
#define XE_VIDEO_TYPE_MEMORY_REQUIREMENTS	1000023003U
#define XE_VIDEO_TYPE_BIND_MEMORY		1000023004U
#define XE_VIDEO_TYPE_SESSION_CREATE		1000023005U
#define XE_VIDEO_TYPE_PARAMETERS_CREATE		1000023006U
#define XE_VIDEO_TYPE_PARAMETERS_UPDATE		1000023007U
#define XE_VIDEO_TYPE_BEGIN			1000023008U
#define XE_VIDEO_TYPE_END			1000023009U
#define XE_VIDEO_TYPE_CONTROL			1000023010U
#define XE_VIDEO_TYPE_REFERENCE_SLOT		1000023011U
#define XE_VIDEO_TYPE_PROFILE_LIST		1000023013U
#define XE_VIDEO_TYPE_FORMAT_INFO		1000023014U
#define XE_VIDEO_TYPE_FORMAT_PROPERTIES		1000023015U
#define XE_VIDEO_TYPE_DECODE			1000024000U
#define XE_VIDEO_TYPE_DECODE_CAPABILITIES	1000024001U
#define XE_VIDEO_TYPE_DECODE_USAGE		1000024002U
#define XE_VIDEO_TYPE_H264_CAPABILITIES		1000040000U
#define XE_VIDEO_TYPE_H264_PICTURE		1000040001U
#define XE_VIDEO_TYPE_H264_PROFILE		1000040003U
#define XE_VIDEO_TYPE_H264_PARAMETERS_CREATE	1000040004U
#define XE_VIDEO_TYPE_H264_PARAMETERS_ADD	1000040005U
#define XE_VIDEO_TYPE_H264_DPB_SLOT		1000040006U
#define XE_VIDEO_TYPE_H265_CAPABILITIES		1000187000U
#define XE_VIDEO_TYPE_H265_PARAMETERS_CREATE	1000187001U
#define XE_VIDEO_TYPE_H265_PARAMETERS_ADD	1000187002U
#define XE_VIDEO_TYPE_H265_PROFILE		1000187003U
#define XE_VIDEO_TYPE_H265_PICTURE		1000187004U
#define XE_VIDEO_TYPE_H265_DPB_SLOT		1000187005U

/*
 * The H.264 encode structure types: the records of an encode profile,
 * session, parameters object, query, rate control and picture.
 */
#define XE_VIDEO_TYPE_H264_ENCODE_CAPABILITIES		1000038000U
#define XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_CREATE	1000038001U
#define XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_ADD	1000038002U
#define XE_VIDEO_TYPE_H264_ENCODE_PICTURE		1000038003U
#define XE_VIDEO_TYPE_H264_ENCODE_DPB_SLOT		1000038004U
#define XE_VIDEO_TYPE_H264_ENCODE_NALU_SLICE		1000038005U
#define XE_VIDEO_TYPE_H264_ENCODE_GOP_REMAINING		1000038006U
#define XE_VIDEO_TYPE_H264_ENCODE_PROFILE		1000038007U
#define XE_VIDEO_TYPE_H264_ENCODE_RATE_CONTROL		1000038008U
#define XE_VIDEO_TYPE_H264_ENCODE_RATE_LAYER		1000038009U
#define XE_VIDEO_TYPE_H264_ENCODE_SESSION_CREATE	1000038010U
#define XE_VIDEO_TYPE_H264_ENCODE_QUALITY_PROPS		1000038011U
#define XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_GET	1000038012U
#define XE_VIDEO_TYPE_H264_ENCODE_PARAMETERS_FB		1000038013U
#define XE_VIDEO_TYPE_ENCODE				1000299000U
#define XE_VIDEO_TYPE_ENCODE_RATE_CONTROL		1000299001U
#define XE_VIDEO_TYPE_ENCODE_RATE_LAYER			1000299002U
#define XE_VIDEO_TYPE_ENCODE_CAPABILITIES		1000299003U
#define XE_VIDEO_TYPE_ENCODE_USAGE			1000299004U
#define XE_VIDEO_TYPE_ENCODE_QUALITY_INFO		1000299006U
#define XE_VIDEO_TYPE_ENCODE_QUALITY_PROPS		1000299007U
#define XE_VIDEO_TYPE_ENCODE_QUALITY_LEVEL		1000299008U
#define XE_VIDEO_TYPE_ENCODE_PARAMETERS_GET		1000299009U
#define XE_VIDEO_TYPE_ENCODE_PARAMETERS_FB		1000299010U

/* The flag and enumerant values of the video API the executor answers with or checks. */
#define XE_VIDEO_OP_DECODE_H264			0x1U
#define XE_VIDEO_OP_DECODE_H265			0x2U
#define XE_VIDEO_OP_ENCODE_H264			0x10000U
#define XE_VIDEO_CHROMA_420			0x2U
#define XE_VIDEO_DEPTH_8			0x1U
#define XE_VIDEO_LAYOUT_PROGRESSIVE		0U
#define XE_VIDEO_SEPARATE_REFERENCE_IMAGES	0x2U
#define XE_VIDEO_DPB_AND_OUTPUT_COINCIDE	0x1U
#define XE_VIDEO_USAGE_DECODE_DST		0x400U
#define XE_VIDEO_USAGE_DECODE_DPB		0x1000U
#define XE_VIDEO_USAGE_ENCODE_DST		0x2000U
#define XE_VIDEO_USAGE_ENCODE_SRC		0x4000U
#define XE_VIDEO_USAGE_ENCODE_DPB		0x8000U
#define XE_VIDEO_CONTROL_RESET			0x1U

/*
 * The encode limits: one slice a frame (the first entry of a picture
 * record is kept, the count is kept to refuse the others), one L0
 * reference, and the quality levels and rate control modes the device
 * offers (one level; VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR 0 and
 * _DISABLED_BIT_KHR 1, both constant QP).
 */
#define XE_VIDEO_ENCODE_MAX_SLICES		1U
#define XE_VIDEO_ENCODE_MAX_L0			1U
#define XE_VIDEO_ENCODE_QUALITY_LEVELS		1U
#define XE_VIDEO_ENCODE_RATE_DEFAULT		0U
#define XE_VIDEO_ENCODE_RATE_DISABLED		1U

/* The length of an H.264 reference list of the encode picture's lists (STD_VIDEO_H264_MAX_NUM_LIST_REF). */
#define XE_VIDEO_ENCODE_LIST_ENTRIES		32U

/*
 * VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR and the feedback a pool of it
 * may ask for (VkVideoEncodeFeedbackFlagBitsKHR): the bitstream's offset,
 * the bytes written and whether the encoder overrode a parameter.  The
 * structure that names them (VkQueryPoolVideoEncodeFeedbackCreateInfoKHR)
 * is chained to a pool's create.
 */
#define XE_VIDEO_QUERY_ENCODE_FEEDBACK		1000299000U
#define XE_VIDEO_TYPE_ENCODE_FEEDBACK_POOL	1000299005U
#define XE_VIDEO_FEEDBACK_OFFSET		0x1U
#define XE_VIDEO_FEEDBACK_BYTES			0x2U
#define XE_VIDEO_FEEDBACK_OVERRIDES		0x4U

/* VkQueryResultStatusKHR: a decode that ran, and one that was skipped. */
#define XE_VIDEO_STATUS_COMPLETE		1
#define XE_VIDEO_STATUS_ERROR			(-1)
#define XE_VIDEO_FORMAT_NV12			1000156003U

/* The video results the executor replies (the pinned header's values). */
#define XE_VIDEO_ERROR_IMAGE_USAGE		(-1000023000)
#define XE_VIDEO_ERROR_LAYOUT			(-1000023001)
#define XE_VIDEO_ERROR_OPERATION		(-1000023002)
#define XE_VIDEO_ERROR_FORMAT			(-1000023003)
#define XE_VIDEO_ERROR_CODEC			(-1000023004)
#define XE_VIDEO_ERROR_STD_VERSION		(-1000023005)

/*
 * One picture resource of a decode or a slot, as recorded: the coded
 * area, the layer and the identity of the image view that holds it.
 */
struct xe_video_resource {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t layer;
	uint64_t view;
};

/*
 * One reference slot of a begin or a decode, as recorded: its index, the
 * picture it names (a slot of a begin without one deactivates the slot)
 * and the H.264 reference information the slot's chain carried.
 */
struct xe_video_slot_info {
	int32_t index;
	int has_picture;
	struct xe_video_resource picture;
	int has_reference;
	uint32_t reference_flags;
	uint32_t frame_num;
	int32_t poc[2];
};

/*
 * The first slice entry of an H.264 encode picture record
 * (VkVideoEncodeH264NaluSliceInfoKHR): its constant QP and, when the entry
 * names one, its StdVideoEncodeH264SliceHeader.  The values are as the
 * stream carried them; the encode checks them (vk-video-vdenc.h).
 */
struct xe_video_encode_slice {
	int32_t constant_qp;
	int has_header;
	uint32_t flags;
	uint32_t first_mb_in_slice;
	uint32_t slice_type;
	int32_t slice_alpha_c0_offset_div2;
	int32_t slice_beta_offset_div2;
	int32_t slice_qp_delta;
	uint32_t cabac_init_idc;
	uint32_t disable_deblocking_filter_idc;
};

/*
 * An H.264 encode picture record (VkVideoEncodeH264PictureInfoKHR), as
 * read: how many slice entries it named and the first one, its
 * StdVideoEncodeH264PictureInfo when present (flags bit 0 IdrPicFlag, bit
 * 1 is_reference, as libvulkan packs them), and, when the picture names
 * them, its reference lists: the active counts, RefPicList0 (DPB slot
 * indexes, 0xff for none) and the number of each kind of operation, whose
 * operations the encoder does not take.
 */
struct xe_video_encode_picture {
	uint32_t slice_count;
	struct xe_video_encode_slice slice;
	int has_std;
	uint32_t flags;
	uint32_t sps_id;
	uint32_t pps_id;
	uint32_t idr_pic_id;
	uint32_t primary_pic_type;
	uint32_t frame_num;
	int32_t poc;
	uint32_t temporal_id;
	int has_lists;
	uint32_t lists_flags;
	uint32_t num_ref_idx_l0_active_minus1;
	uint32_t num_ref_idx_l1_active_minus1;
	uint8_t list0[XE_VIDEO_ENCODE_LIST_ENTRIES];
	uint32_t list0_operations;
	uint32_t list1_operations;
	uint32_t marking_operations;
	uint32_t prefix_nalu;
};

/* One H.265 sequence set of a parameters object or of an add record; the sets are a list. */
struct xe_video_h265_sps_node {
	struct xe_video_h265_sps_node *next;
	struct xe_video_h265_sps sps;
};

/* One H.265 picture set of a parameters object or of an add record. */
struct xe_video_h265_pps_node {
	struct xe_video_h265_pps_node *next;
	struct xe_video_h265_pps pps;
};

/*
 * What the chained records of one structure carried, for the chain reader.
 *
 * It lives on the stack of one command's decoding.  The sets of an add
 * record are the parameters object's to take: a create or update links
 * them into the object (drv_xe_video_parameters_take()) or the caller
 * frees them (drv_xe_video_chain_free()).  The H.264 encode records keep
 * the fields the executor answers or checks; the others (rate control
 * layers, GOP remaining frames) are read to their end and dropped.
 */
struct xe_video_chain {
	/* An H.264 profile record, or an H.265 one (profile_idc is that of the record read last). */
	int has_h264_profile;
	uint32_t profile_idc;
	uint32_t picture_layout;
	int has_h265_profile;

	/* A decode usage record: the hints the application gave. */
	int has_usage;
	uint32_t usage_hints;

	/*
	 * A profile list: how many profiles, whether every one of them is a profile the executor takes, and the
	 * codec operations (XE_VIDEO_OP_*) of the ones it takes.
	 */
	int has_profile_list;
	uint32_t profile_count;
	int profiles_supported;
	int profile_error;
	uint32_t profile_ops;

	/* A create record's capacity of each kind of set (the video set count is the H.265 one's). */
	int has_h264_create;
	int has_h265_create;
	uint32_t max_vps;
	uint32_t max_sps;
	uint32_t max_pps;

	/*
	 * An add record's sets, newest first, not yet linked anywhere: the
	 * H.264 sequence sets (an array indexed in the order read), the
	 * H.264 picture sets (a list), the H.265 video sets (a mask of
	 * their ids) and the H.265 sequence and picture sets (lists).  A set
	 * the executor cannot keep, or a record that carries more sets than
	 * there are keys, marks add_error with the error that refuses it.
	 */
	int has_add;
	struct xe_video_sps *new_sps[XE_VIDEO_SPS_IDS];
	uint32_t new_sps_count;
	struct xe_video_pps *new_pps;
	uint32_t new_pps_count;
	uint32_t new_vps;
	struct xe_video_h265_sps_node *new_h265_sps;
	uint32_t new_h265_sps_count;
	struct xe_video_h265_pps_node *new_h265_pps;
	uint32_t new_h265_pps_count;
	int add_error;

	/*
	 * A DPB slot record: the reference information (H.264's frame
	 * number and two order counts, H.265's one order count in poc[0]).
	 * An H.264 encode DPB slot record fills them too: its flags, FrameNum
	 * and PicOrderCnt in poc[0], with poc[1] 0.
	 */
	int has_reference;
	uint32_t reference_flags;
	uint32_t frame_num;
	int32_t poc[2];

	/* An H.264 picture record, with the slice offsets that fit (slice_count is the number the record named). */
	int has_picture;
	uint32_t picture_flags;
	uint32_t sps_id;
	uint32_t pps_id;
	uint32_t picture_frame_num;
	uint32_t idr_pic_id;
	int32_t picture_poc[2];
	uint32_t slice_count;
	uint32_t slices[XE_VIDEO_MAX_SLICES];

	/* An H.265 picture record (its slice segment offsets are slices[] and slice_count above). */
	int has_h265_picture;
	struct xe_video_h265_picture h265_picture;

	/* An H.264 encode profile record (its idc is profile_idc above). */
	int has_h264_encode_profile;

	/* An encode usage record: the usage hints, the content hints and the tuning mode. */
	int has_encode_usage;
	uint32_t encode_usage_hints;
	uint32_t encode_content_hints;
	uint32_t encode_tuning_mode;

	/* An H.264 encode session create record: whether it bounds the level, and the level. */
	int has_h264_encode_session;
	uint32_t encode_use_max_level;
	uint32_t encode_max_level;

	/*
	 * An H.264 encode parameters create record: its capacity goes to
	 * max_sps and max_pps above and the sets of its add record (and of
	 * an H.264 encode add record) to the add fields above, as the decode
	 * records' do.
	 */
	int has_h264_encode_create;

	/* An H.264 encode parameters get record: which sets to write, and their ids. */
	int has_h264_encode_get;
	uint32_t write_std_sps;
	uint32_t write_std_pps;
	uint32_t get_sps_id;
	uint32_t get_pps_id;

	/* An encode quality level record. */
	int has_quality_level;
	uint32_t quality_level;

	/* An encode rate control record: its flags, its mode and how many layers it named. */
	int has_rate_control;
	uint32_t rate_control_flags;
	uint32_t rate_control_mode;
	uint32_t rate_layer_count;

	/* An H.264 encode picture record. */
	int has_encode_picture;
	struct xe_video_encode_picture encode_picture;
};

/*
 * One VkVideoSessionParametersKHR: the H.264 or H.265 parameter sets of one
 * session.
 *
 * It is published from its creation to its destruction or the session's
 * close, which free every set it holds.  Only its codec's sets are used:
 * the H.264 sequence sets by id and picture sets by id (a list of the
 * sequence ids that name it), or the H.265 video sets by id and the
 * sequence and picture sets as lists.  Its capacity bounds what it holds.
 */
struct xe_video_parameters {
	/* The video session the object was created for, and the sequence number of its last update. */
	uint64_t session;
	uint32_t update_sequence;

	/* The codec of the object (XE_VIDEO_CODEC_*) and how many sets it may hold. */
	uint32_t codec;
	uint32_t max_vps;
	uint32_t max_sps;
	uint32_t max_pps;

	/* The H.264 sets, by sequence set id and by picture set id. */
	struct xe_video_sps *sps[XE_VIDEO_SPS_IDS];
	struct xe_video_pps *pps[XE_VIDEO_PPS_IDS];

	/* The H.265 sets: the ids of the video sets it holds, and its sequence and picture sets. */
	uint32_t h265_vps;
	struct xe_video_h265_sps_node *h265_sps;
	struct xe_video_h265_pps_node *h265_pps;
};

/*
 * Reads a chain: an absent link ends it; a present one carries a structure
 * whose own chain comes before its fields.  The records it knows fill
 * `chain` (a record of a kind already in it replaces that kind's fields);
 * a record the library does not write there, a chain deeper than
 * XE_VIDEO_MAX_CHAIN and a stream that ends early mark reader->error.
 * `depth` is how deep the chain is (0 for the first link of a structure).
 */
void drv_xe_video_read_chain(struct i915_wire_reader *reader, struct xe_video_chain *chain, uint32_t depth);

/*
 * Reads a profile structure: its type, its chain and its four fields.
 * Returns 0 for a profile the executor takes (H.264 decode Baseline, Main
 * or High, progressive; H.265 decode Main; H.264 encode Baseline, Main or
 * High; all 8-bit 4:2:0), or the Vulkan result that says why it is not;
 * the profile's idc goes to `profile_idc` and its codec (XE_VIDEO_CODEC_*)
 * to `codec`.
 */
int32_t drv_xe_video_read_profile(struct i915_wire_reader *reader, uint32_t *profile_idc, uint32_t *codec);

/*
 * Decides whether a profile is one the executor takes, or why not, in the
 * standard's order: operation (H.264 or H.265 decode, H.264 encode), then
 * format, then the codec's record (for H.264 decode also its layout; for
 * H.264 encode the encode profile record, whose idc must be 66, 77 or
 * 100).  Returns 0 or the Vulkan result.
 */
int32_t drv_xe_video_profile_result(uint32_t operation, uint32_t chroma, uint32_t luma, uint32_t chroma_depth, const struct xe_video_chain *chain);

/* Reads a picture resource structure: [type][chain][x][y][width][height][layer][view]. */
void drv_xe_video_read_resource(struct i915_wire_reader *reader, struct xe_video_resource *resource);

/* Reads a reference slot structure: [type][chain: DPB slot][index][present]{resource}. */
void drv_xe_video_read_slot(struct i915_wire_reader *reader, struct xe_video_slot_info *slot);

/*
 * Reads an array of slots ([count][array]) into `slots`, at most `limit`
 * of them, and reports how many it kept in `count`.  A slot past the limit
 * is read and dropped and sets `*oversize` to 1 (a flag the call never
 * clears, so one flag can cover a command's arrays); a count the stream
 * has no bytes for is malformed.
 */
void drv_xe_video_record_slots(struct i915_wire_reader *reader, struct xe_video_slot_info *slots, uint32_t limit, uint32_t *count, int *oversize);

/*
 * Reads an H.264 add record's fields into the chain: [count][array]{SPS}
 * [count][array]{PPS}.  Each set is a new allocation kept on the chain.
 * An H.264 encode add record has the same form and is read with it.
 */
void drv_xe_video_read_add(struct i915_wire_reader *reader, struct xe_video_chain *chain);

/*
 * Reads an H.265 add record's fields into the chain: [count][array]{VPS}
 * [count][array]{SPS}[count][array]{PPS}.  The video sets are kept as their
 * ids, the others as new allocations on the chain.
 */
void drv_xe_video_read_h265_add(struct i915_wire_reader *reader, struct xe_video_chain *chain);

/* Reads H.264 scaling lists: [present mask][default mask][96]{4x4}[384]{8x8}. */
void drv_xe_video_read_scaling(struct i915_wire_reader *reader, struct xe_video_scaling *scaling);

/*
 * Reads an extension name and version ([256][name bytes][version]) into
 * `name` (VK_MAX_EXTENSION_NAME_SIZE bytes, always terminated) and
 * `version`.
 */
void drv_xe_video_read_extension(struct i915_wire_reader *reader, char *name, uint32_t *version);

/* Frees the parameter sets a chain read and nobody took, and leaves the chain without any. */
void drv_xe_video_chain_free(struct xe_video_chain *chain);

/*
 * Moves the sets a chain read into a parameters object, by the object's
 * codec (an H.264 encode object holds H.264 sets as a decode one does).
 * With `replace` (a create) a set replaces a set of its key, and
 * of two sets of one key in the chain the later one is kept; without it
 * (an update) a key the object holds, or one the chain carries twice,
 * refuses the whole move with EINVAL.  What the object would hold after
 * the move must fit its capacity (ENOSPC).  A chain whose add is marked
 * malformed returns its add_error, and one that carries the other codec's
 * sets EINVAL.  Either way nothing moves and the chain keeps its sets;
 * on success the chain holds none.
 */
int drv_xe_video_parameters_take(struct xe_video_parameters *parameters, struct xe_video_chain *chain, int replace);

/*
 * Copies every set of a template into a new parameters object (a create
 * from a template).  The capacity is not copied.  ENOMEM leaves the sets
 * copied so far in the object, which the caller frees.
 */
int drv_xe_video_parameters_copy(struct xe_video_parameters *destination, const struct xe_video_parameters *source);

/* Frees every set a parameters object holds and then the object, which kern_calloc() made. */
void drv_xe_video_parameters_free(struct xe_video_parameters *parameters);

/* Finds the H.264 picture set of a key in a parameters object, or NULL. */
const struct xe_video_pps *drv_xe_video_find_pps(const struct xe_video_parameters *parameters, uint32_t sps_id, uint32_t pps_id);

/* Finds the H.265 sequence set of a key in a parameters object, or NULL. */
const struct xe_video_h265_sps *drv_xe_video_h265_find_sps(const struct xe_video_parameters *parameters, uint32_t vps_id, uint32_t sps_id);

/* Finds the H.265 picture set of a key in a parameters object, or NULL. */
const struct xe_video_h265_pps *drv_xe_video_h265_find_pps(const struct xe_video_parameters *parameters, uint32_t vps_id, uint32_t sps_id, uint32_t pps_id);

#endif
