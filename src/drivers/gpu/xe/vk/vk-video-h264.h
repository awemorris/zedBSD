/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The H.264 parameter sets of the executor's video decode, as the executor
 * holds them: the fields of StdVideoH264SequenceParameterSet and
 * StdVideoH264PictureParameterSet the decoder uses, with the flags packed
 * by name from bit 0 in the order the header declares them (the wire's
 * form), and the scaling matrices a picture is decoded with.
 *
 * The wire readers (vk-video-wire.h) fill these from a parameters create
 * or update; the parameters object owns every set and frees it when it is
 * destroyed.  The MFX command builder (vk-video-mfx.h) reads them.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_VIDEO_H264_H
#define DRIVERS_GPU_XE_VK_VK_VIDEO_H264_H

#include <stdint.h>

/* StdVideoH264SpsFlags, by their bit in the packed word. */
#define XE_VIDEO_SPS_DIRECT_8X8_INFERENCE	(1U << 6)
#define XE_VIDEO_SPS_MB_ADAPTIVE		(1U << 7)
#define XE_VIDEO_SPS_FRAME_MBS_ONLY		(1U << 8)
#define XE_VIDEO_SPS_DELTA_ALWAYS_ZERO	(1U << 9)
#define XE_VIDEO_SPS_SCALING_MATRIX		(1U << 14)

/* The largest picture the decoder takes: 256 macroblocks a side (4096 pixels), 36864 in all (level 5.1, the 16-bit Frame Size field). */
#define XE_VIDEO_MFX_MAX_SIDE_MBS		256U
#define XE_VIDEO_MFX_MAX_FRAME_MBS		36864U

/* StdVideoH264PpsFlags, by their bit in the packed word. */
#define XE_VIDEO_PPS_TRANSFORM_8X8		(1U << 0)
#define XE_VIDEO_PPS_REDUNDANT_PIC_COUNT	(1U << 1)
#define XE_VIDEO_PPS_CONSTRAINED_INTRA	(1U << 2)
#define XE_VIDEO_PPS_DEBLOCKING_CONTROL	(1U << 3)
#define XE_VIDEO_PPS_WEIGHTED_PRED		(1U << 4)
#define XE_VIDEO_PPS_BOTTOM_FIELD_POC		(1U << 5)
#define XE_VIDEO_PPS_CABAC			(1U << 6)
#define XE_VIDEO_PPS_SCALING_MATRIX		(1U << 7)

/* StdVideoDecodeH264PictureInfoFlags, by their bit in the packed word. */
#define XE_VIDEO_PICTURE_IS_REFERENCE		(1U << 4)

/* StdVideoDecodeH264ReferenceInfoFlags, by their bit in the packed word. */
#define XE_VIDEO_REFERENCE_TOP_FIELD		(1U << 0)
#define XE_VIDEO_REFERENCE_BOTTOM_FIELD	(1U << 1)
#define XE_VIDEO_REFERENCE_LONG_TERM		(1U << 2)
#define XE_VIDEO_REFERENCE_NON_EXISTING	(1U << 3)

/*
 * H.264 scaling lists as the wire carries them: which lists are present and
 * which of them use the default, then the six 4x4 and the six 8x8 lists in
 * their zig-zag scan order.
 */
struct xe_video_scaling {
	uint32_t present_mask;
	uint32_t default_mask;
	uint8_t list4[96];
	uint8_t list8[384];
};

/*
 * One H.264 sequence parameter set a parameters object holds.  It is one
 * allocation, made when the set is added and freed with the object or
 * when a later set of the same key replaces it.
 */
struct xe_video_sps {
	uint32_t flags;
	uint32_t profile_idc;
	uint32_t level_idc;
	uint32_t chroma_format_idc;
	uint32_t id;
	uint32_t bit_depth_luma_minus8;
	uint32_t bit_depth_chroma_minus8;
	uint32_t log2_max_frame_num_minus4;
	uint32_t pic_order_cnt_type;
	int32_t offset_for_non_ref_pic;
	int32_t offset_for_top_to_bottom_field;
	uint32_t log2_max_pic_order_cnt_lsb_minus4;
	uint32_t num_ref_frames_in_pic_order_cnt_cycle;
	uint32_t max_num_ref_frames;
	uint32_t pic_width_in_mbs_minus1;
	uint32_t pic_height_in_map_units_minus1;
	uint32_t crop[4];
	uint32_t offset_count;
	int32_t offsets[255];
	int has_scaling;
	struct xe_video_scaling scaling;
};

/*
 * One H.264 picture parameter set a parameters object holds, keyed by its
 * sequence and picture set ids; the sets of one picture set id are a list.
 */
struct xe_video_pps {
	struct xe_video_pps *next;
	uint32_t flags;
	uint32_t sps_id;
	uint32_t pps_id;
	uint32_t num_ref_idx_l0_default_active_minus1;
	uint32_t num_ref_idx_l1_default_active_minus1;
	uint32_t weighted_bipred_idc;
	int32_t pic_init_qp_minus26;
	int32_t pic_init_qs_minus26;
	int32_t chroma_qp_index_offset;
	int32_t second_chroma_qp_index_offset;
	int has_scaling;
	struct xe_video_scaling scaling;
};

/*
 * The scaling matrices a picture decodes with, derived from its sets: the
 * six 4x4 lists (intra Y, Cb, Cr, then inter Y, Cb, Cr) and the two 8x8
 * lists of 4:2:0 (intra Y, inter Y), each in zig-zag scan order.
 */
struct xe_video_matrices {
	uint8_t list4[6][16];
	uint8_t list8[2][64];
};

#endif
