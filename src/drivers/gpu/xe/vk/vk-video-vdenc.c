/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The H.264 encoder of the media GT: the Xe2 VDEnc + MFX command builder,
 * the scratch layout and the H.264 header packers (vk-video-vdenc.h).
 */

#include "vk-video-vdenc.h"
#include "vk-batch.h"

#include <uapi/errno.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The bits of StdVideoH264SpsFlags the packer reads that vk-video-h264.h has
 * no name for, by their bit in the packed word (the declaration order of
 * the flags, bit 0 first).  The constraint_set flags are bits 0 to 5.
 *
 * Values referenced: Vulkan Video 1.3 vulkan_video_codec_h264std.h
 * (StdVideoH264SpsFlags), as libvulkan packs them in video_sps_flags().
 */
#define XE_VDENC_SPS_SEPARATE_COLOUR	(1U << 10)
#define XE_VDENC_SPS_GAPS_IN_FRAME_NUM	(1U << 11)
#define XE_VDENC_SPS_QPPRIME_BYPASS	(1U << 12)
#define XE_VDENC_SPS_FRAME_CROPPING	(1U << 13)

/* The number of StdVideoH264LevelIdc values (0 for level 1.0 to 18 for level 6.2). */
#define XE_VDENC_LEVEL_COUNT		19U

/* The largest log2_max_frame_num_minus4 and log2_max_pic_order_cnt_lsb_minus4 (H.264 7.4.2.1.1: 12). */
#define XE_VDENC_LOG2_MAX_MINUS4	12U

/* The most reference frames an SPS names (H.264 7.4.2.1.1: MaxDpbFrames, at most 16). */
#define XE_VDENC_MAX_REF_FRAMES	16U

/* The largest num_ref_idx_lX_default_active_minus1 (H.264 7.4.2.2: 31). */
#define XE_VDENC_MAX_REF_IDX_MINUS1	31U

/*
 * The room for the RBSP of an SPS and of a PPS before emulation
 * prevention.  An SPS whose every field takes its longest Exp-Golomb code
 * is 771 bits (97 bytes); a PPS with the offsets the packer takes, 240
 * bits (30 bytes).
 */
#define XE_VDENC_SPS_RBSP_BYTES		128U
#define XE_VDENC_PPS_RBSP_BYTES		64U

/*
 * The writer of H.264 bit fields, most significant bit first, into a
 * buffer of a given size.
 *
 * One instance lives on the stack of a packer.  A bit that does not fit
 * sets `overflow` and is dropped, so a packer writes all of its fields and
 * reports ENOBUFS once at the end; nothing is written past `cap`.
 */
struct xe_vdenc_bw {
	uint8_t *data;
	size_t cap;
	size_t byte_pos;
	unsigned int bit_pos;
	uint8_t cur;
	int overflow;
};

/*
 * The level_idc of H.264 Table A-1 for each StdVideoH264LevelIdc value, in
 * the order of the enumeration (1.0, 1.1, 1.2, 1.3, 2.0, 2.1, 2.2, 3.0,
 * 3.1, 3.2, 4.0, 4.1, 4.2, 5.0, 5.1, 5.2, 6.0, 6.1, 6.2); level_idc is
 * ten times the level number.  Constant; filled at build time.
 *
 * Values referenced: ITU-T H.264 (08/2021) Table A-1; Vulkan Video 1.3
 * vulkan_video_codec_h264std.h (StdVideoH264LevelIdc).
 */
static const uint8_t vdenc_level_idc[XE_VDENC_LEVEL_COUNT] = {
	10U, 11U, 12U, 13U, 20U, 21U, 22U, 30U, 31U, 32U,
	40U, 41U, 42U, 50U, 51U, 52U, 60U, 61U, 62U
};

static void vdenc_bw_init(struct xe_vdenc_bw *bw, uint8_t *data, size_t cap);
static void vdenc_bw_put_bit(struct xe_vdenc_bw *bw, unsigned int bit);
static void vdenc_bw_put_bits(struct xe_vdenc_bw *bw, uint64_t value, unsigned int count);
static void vdenc_bw_put_ue(struct xe_vdenc_bw *bw, uint64_t value);
static void vdenc_bw_put_se(struct xe_vdenc_bw *bw, int64_t value);
static void vdenc_bw_trailing(struct xe_vdenc_bw *bw);
static size_t vdenc_bw_finish(struct xe_vdenc_bw *bw);
static int vdenc_rbsp_to_annexb(const uint8_t *rbsp, size_t rbsp_len, uint8_t nal_header, uint8_t *out, size_t cap, size_t *out_len);

/*
 * Works out the 4x down-scaled surface of a picture.
 */
void
drv_xe_video_vdenc_ds_layout(
	uint32_t width,
	uint32_t height,
	struct xe_video_vdenc_ds_layout *ds)
{
	/* Not implemented yet: the layout is all zeros. */
	(void)width;
	(void)height;
	ds->width = 0U;
	ds->height = 0U;
	ds->pitch = 0U;
	ds->bytes = 0U;
}

/*
 * Lays out the scratch binding of an encode session.
 */
void
drv_xe_video_vdenc_scratch_layout(
	uint32_t width,
	uint32_t height,
	uint32_t slots,
	struct xe_video_vdenc_scratch *layout)
{
	/* Not implemented yet: the layout is all zeros. */
	(void)width;
	(void)height;
	(void)slots;
	layout->streamout_offset = 0U;
	layout->mb_status_offset = 0U;
	layout->row_store_offset = 0U;
	layout->row_store_bytes = 0U;
	layout->stats_offset = 0U;
	layout->ds_offset = 0U;
	layout->ds_slice_bytes = 0U;
	layout->ds_slots = 0U;
	layout->bytes = 0U;
}

/*
 * Checks a frame's sets against what the encoder takes.
 */
const char *
drv_xe_video_vdenc_check_sets(
	const struct xe_video_sps *sps,
	const struct xe_video_pps *pps)
{
	uint64_t width_mbs;
	uint64_t height_mbs;
	uint64_t width;
	uint64_t height;
	uint64_t crop_x;
	uint64_t crop_y;

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.4.2.1.1, A.2.1 to
	 * A.2.4 and Table A-1: the SPS conditions, in the order of the
	 * header's list.
	 */

	/* Takes the Baseline, Main and High profiles only (profile_idc 66, 77, 100). */
	if (sps->profile_idc != 66U &&
	    sps->profile_idc != 77U &&
	    sps->profile_idc != 100U)
		return "profile is not Baseline, Main or High";

	/* Takes the levels of Table A-1 (StdVideoH264LevelIdc 0 to 18). */
	if (sps->level_idc >= XE_VDENC_LEVEL_COUNT)
		return "level_idc is not a level of Table A-1";

	/* Takes 4:2:0 only. */
	if (sps->chroma_format_idc != 1U)
		return "chroma format is not 4:2:0";

	/* Takes 8-bit samples only. */
	if (sps->bit_depth_luma_minus8 != 0U ||
	    sps->bit_depth_chroma_minus8 != 0U)
		return "bit depth is not 8";

	/* Takes progressive frames only (frame_mbs_only_flag). */
	if ((sps->flags & XE_VIDEO_SPS_FRAME_MBS_ONLY) == 0U)
		return "interlaced coding is not supported";

	/* Takes the picture order count types 0 and 2. */
	if (sps->pic_order_cnt_type != 0U &&
	    sps->pic_order_cnt_type != 2U)
		return "pic_order_cnt_type is not 0 or 2";

	/* Bounds the frame_num width (H.264 7.4.2.1.1: at most 16 bits). */
	if (sps->log2_max_frame_num_minus4 > XE_VDENC_LOG2_MAX_MINUS4)
		return "log2_max_frame_num_minus4 is past 12";

	/* Bounds the pic_order_cnt_lsb width (H.264 7.4.2.1.1: at most 16 bits). */
	if (sps->log2_max_pic_order_cnt_lsb_minus4 > XE_VDENC_LOG2_MAX_MINUS4)
		return "log2_max_pic_order_cnt_lsb_minus4 is past 12";

	/* Bounds the reference frames (MaxDpbFrames is at most 16). */
	if (sps->max_num_ref_frames > XE_VDENC_MAX_REF_FRAMES)
		return "max_num_ref_frames is past 16";

	/* The packers write no scaling matrix in the SPS. */
	if ((sps->flags & XE_VIDEO_SPS_SCALING_MATRIX) != 0U ||
	    sps->has_scaling != 0)
		return "a sequence scaling matrix is not supported";

	/* The packers write no scaling matrix in the PPS. */
	if ((pps->flags & XE_VIDEO_PPS_SCALING_MATRIX) != 0U ||
	    pps->has_scaling != 0)
		return "a picture scaling matrix is not supported";

	/* Bounds the picture to what the media engine takes: 256 macroblocks a side, 36864 in all. */
	width_mbs = (uint64_t)sps->pic_width_in_mbs_minus1 + 1U;
	height_mbs = (uint64_t)sps->pic_height_in_map_units_minus1 + 1U;
	if (width_mbs > XE_VIDEO_MFX_MAX_SIDE_MBS ||
	    height_mbs > XE_VIDEO_MFX_MAX_SIDE_MBS)
		return "picture side is past 4096 samples";

	/* Bounds the macroblocks of the whole picture. */
	if (width_mbs * height_mbs > XE_VIDEO_MFX_MAX_FRAME_MBS)
		return "picture is past 36864 macroblocks";

	/*
	 * Keeps at least one sample each way after cropping (H.264 7.4.2.1.1:
	 * the crop units of 4:2:0 progressive frames are 2 samples each way).
	 */
	if ((sps->flags & XE_VDENC_SPS_FRAME_CROPPING) != 0U) {
		width = width_mbs * 16U;
		height = height_mbs * 16U;
		crop_x = 2U * ((uint64_t)sps->crop[0] + (uint64_t)sps->crop[1]);
		crop_y = 2U * ((uint64_t)sps->crop[2] + (uint64_t)sps->crop[3]);

		/* Refuses a cropping that takes every column. */
		if (crop_x >= width)
			return "cropping leaves no column";

		/* Refuses a cropping that takes every row. */
		if (crop_y >= height)
			return "cropping leaves no row";
	}

	/* Bounds the initial quantizers (H.264 7.4.2.2: -26 to 25 for 8 bits). */
	if (pps->pic_init_qp_minus26 < -26 ||
	    pps->pic_init_qp_minus26 > 25)
		return "pic_init_qp_minus26 is outside -26..25";

	/* Bounds the initial switching quantizer the same way. */
	if (pps->pic_init_qs_minus26 < -26 ||
	    pps->pic_init_qs_minus26 > 25)
		return "pic_init_qs_minus26 is outside -26..25";

	/* Bounds the chroma quantizer offsets (H.264 7.4.2.2: -12 to 12). */
	if (pps->chroma_qp_index_offset < -12 ||
	    pps->chroma_qp_index_offset > 12)
		return "chroma_qp_index_offset is outside -12..12";
	if (pps->second_chroma_qp_index_offset < -12 ||
	    pps->second_chroma_qp_index_offset > 12)
		return "second_chroma_qp_index_offset is outside -12..12";

	/* Bounds the default reference index counts (H.264 7.4.2.2: 0 to 31). */
	if (pps->num_ref_idx_l0_default_active_minus1 > XE_VDENC_MAX_REF_IDX_MINUS1)
		return "num_ref_idx_l0_default_active_minus1 is past 31";
	if (pps->num_ref_idx_l1_default_active_minus1 > XE_VDENC_MAX_REF_IDX_MINUS1)
		return "num_ref_idx_l1_default_active_minus1 is past 31";

	/* The encoder writes no weight table, so weighted prediction is out. */
	if ((pps->flags & XE_VIDEO_PPS_WEIGHTED_PRED) != 0U)
		return "weighted prediction is not supported";
	if (pps->weighted_bipred_idc > 2U)
		return "weighted_bipred_idc is past 2";

	/* The slice header has no redundant_pic_cnt. */
	if ((pps->flags & XE_VIDEO_PPS_REDUNDANT_PIC_COUNT) != 0U)
		return "redundant pictures are not supported";

	/* CABAC is a Main and High tool (A.2.1). */
	if (sps->profile_idc == 66U &&
	    (pps->flags & XE_VIDEO_PPS_CABAC) != 0U)
		return "Baseline has no CABAC";

	/* The 8x8 transform and a second chroma offset are High tools (A.2.2, A.2.3). */
	if (sps->profile_idc != 100U) {
		if ((pps->flags & XE_VIDEO_PPS_TRANSFORM_8X8) != 0U)
			return "the 8x8 transform needs the High profile";
		if (pps->second_chroma_qp_index_offset != pps->chroma_qp_index_offset)
			return "a second chroma offset needs the High profile";
	}

	/* Succeeded: the encoder takes the sets. */
	return NULL;
}

/*
 * Packs an SPS into one Annex-B NAL unit.
 */
int
drv_xe_video_vdenc_pack_sps(
	const struct xe_video_sps *sps,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	uint8_t rbsp[XE_VDENC_SPS_RBSP_BYTES];
	struct xe_vdenc_bw bw;
	size_t rbsp_len;
	unsigned int bit;
	int error;

	/* Reports no bytes until the unit is complete. */
	*out_len = 0U;

	/* Refuses a profile the packer's syntax does not cover (High is the one with the extra fields). */
	if (sps->profile_idc != 66U &&
	    sps->profile_idc != 77U &&
	    sps->profile_idc != 100U)
		return EINVAL;

	/* Refuses a level_idc that is no StdVideoH264LevelIdc. */
	if (sps->level_idc >= XE_VDENC_LEVEL_COUNT)
		return EINVAL;

	/* Refuses a frame_num or picture order count width past 16 bits. */
	if (sps->log2_max_frame_num_minus4 > XE_VDENC_LOG2_MAX_MINUS4)
		return EINVAL;
	if (sps->log2_max_pic_order_cnt_lsb_minus4 > XE_VDENC_LOG2_MAX_MINUS4)
		return EINVAL;

	/*
	 * Refuses the picture order count types the syntax here does not
	 * write: type 1 carries a cycle of offsets after it, and type 3 does
	 * not exist.
	 */
	if (sps->pic_order_cnt_type != 0U &&
	    sps->pic_order_cnt_type != 2U)
		return EINVAL;

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.2.1.1: the first
	 * bytes of seq_parameter_set_data(), profile_idc, constraint_set0_flag
	 * to constraint_set5_flag, reserved_zero_2bits and level_idc.
	 */
	vdenc_bw_init(&bw, rbsp, sizeof(rbsp));
	vdenc_bw_put_bits(&bw, sps->profile_idc, 8U);
	for (bit = 0U;
	     bit < 6U;
	     bit++)
		vdenc_bw_put_bit(&bw, (sps->flags >> bit) & 1U);
	vdenc_bw_put_bits(&bw, 0U, 2U);
	vdenc_bw_put_bits(&bw, vdenc_level_idc[sps->level_idc], 8U);

	/* Writes the SPS id. */
	vdenc_bw_put_ue(&bw, sps->id);

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.2.1.1: the fields
	 * only the High profile (100) has: the chroma format (with
	 * separate_colour_plane_flag for 4:4:4), the two bit depths, the
	 * lossless bypass flag (bit 12 of the flags; bit 13 is the cropping
	 * flag) and an absent scaling matrix.
	 */
	if (sps->profile_idc == 100U) {
		vdenc_bw_put_ue(&bw, sps->chroma_format_idc);
		if (sps->chroma_format_idc == 3U)
			vdenc_bw_put_bit(&bw, (sps->flags & XE_VDENC_SPS_SEPARATE_COLOUR) != 0U ? 1U : 0U);
		vdenc_bw_put_ue(&bw, sps->bit_depth_luma_minus8);
		vdenc_bw_put_ue(&bw, sps->bit_depth_chroma_minus8);
		vdenc_bw_put_bit(&bw, (sps->flags & XE_VDENC_SPS_QPPRIME_BYPASS) != 0U ? 1U : 0U);
		vdenc_bw_put_bit(&bw, 0U);
	}

	/* Writes the frame_num width and the picture order count type (with the lsb width for type 0). */
	vdenc_bw_put_ue(&bw, sps->log2_max_frame_num_minus4);
	vdenc_bw_put_ue(&bw, sps->pic_order_cnt_type);
	if (sps->pic_order_cnt_type == 0U)
		vdenc_bw_put_ue(&bw, sps->log2_max_pic_order_cnt_lsb_minus4);

	/* Writes the reference frame count and the frame_num gap flag. */
	vdenc_bw_put_ue(&bw, sps->max_num_ref_frames);
	vdenc_bw_put_bit(&bw, (sps->flags & XE_VDENC_SPS_GAPS_IN_FRAME_NUM) != 0U ? 1U : 0U);

	/* Writes the picture size in macroblocks and frame_mbs_only_flag 1 (progressive: no field flags follow). */
	vdenc_bw_put_ue(&bw, sps->pic_width_in_mbs_minus1);
	vdenc_bw_put_ue(&bw, sps->pic_height_in_map_units_minus1);
	vdenc_bw_put_bit(&bw, 1U);
	vdenc_bw_put_bit(&bw, (sps->flags & XE_VIDEO_SPS_DIRECT_8X8_INFERENCE) != 0U ? 1U : 0U);

	/* Writes frame_cropping_flag and, when set, the left, right, top and bottom offsets. */
	if ((sps->flags & XE_VDENC_SPS_FRAME_CROPPING) != 0U) {
		vdenc_bw_put_bit(&bw, 1U);
		vdenc_bw_put_ue(&bw, sps->crop[0]);
		vdenc_bw_put_ue(&bw, sps->crop[1]);
		vdenc_bw_put_ue(&bw, sps->crop[2]);
		vdenc_bw_put_ue(&bw, sps->crop[3]);
	} else {
		vdenc_bw_put_bit(&bw, 0U);
	}

	/* Writes vui_parameters_present_flag 0 and ends the RBSP. */
	vdenc_bw_put_bit(&bw, 0U);
	vdenc_bw_trailing(&bw);

	/* Reports an RBSP that overran its buffer as too large for any unit. */
	if (bw.overflow != 0)
		return ENOBUFS;

	/* Wraps the RBSP in a NAL unit: nal_ref_idc 3, nal_unit_type 7. */
	rbsp_len = bw.byte_pos;
	error = vdenc_rbsp_to_annexb(rbsp, rbsp_len, 0x67U, out, cap, out_len);
	if (error != 0)
		return error;

	/* Succeeded: the unit is in out[0 .. *out_len). */
	return 0;
}

/*
 * Packs a PPS into one Annex-B NAL unit.
 */
int
drv_xe_video_vdenc_pack_pps(
	const struct xe_video_pps *pps,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	uint8_t rbsp[XE_VDENC_PPS_RBSP_BYTES];
	struct xe_vdenc_bw bw;
	size_t rbsp_len;
	int extension;
	int error;

	/* Reports no bytes until the unit is complete. */
	*out_len = 0U;

	/* Refuses a weighted_bipred_idc that does not fit its 2 bits. */
	if (pps->weighted_bipred_idc > 3U)
		return EINVAL;

	/* Refuses a quantizer offset outside the range the packer takes (-128 to 127). */
	if (pps->pic_init_qp_minus26 < -128 ||
	    pps->pic_init_qp_minus26 > 127)
		return EINVAL;
	if (pps->pic_init_qs_minus26 < -128 ||
	    pps->pic_init_qs_minus26 > 127)
		return EINVAL;
	if (pps->chroma_qp_index_offset < -128 ||
	    pps->chroma_qp_index_offset > 127)
		return EINVAL;
	if (pps->second_chroma_qp_index_offset < -128 ||
	    pps->second_chroma_qp_index_offset > 127)
		return EINVAL;

	/* Refuses a default reference index count past 31. */
	if (pps->num_ref_idx_l0_default_active_minus1 > XE_VDENC_MAX_REF_IDX_MINUS1)
		return EINVAL;
	if (pps->num_ref_idx_l1_default_active_minus1 > XE_VDENC_MAX_REF_IDX_MINUS1)
		return EINVAL;

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.2.2: the fields of
	 * pic_parameter_set_rbsp() up to redundant_pic_cnt_present_flag, one
	 * slice group, no scaling matrix.
	 */
	vdenc_bw_init(&bw, rbsp, sizeof(rbsp));
	vdenc_bw_put_ue(&bw, pps->pps_id);
	vdenc_bw_put_ue(&bw, pps->sps_id);
	vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_CABAC) != 0U ? 1U : 0U);
	vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_BOTTOM_FIELD_POC) != 0U ? 1U : 0U);
	vdenc_bw_put_ue(&bw, 0U);
	vdenc_bw_put_ue(&bw, pps->num_ref_idx_l0_default_active_minus1);
	vdenc_bw_put_ue(&bw, pps->num_ref_idx_l1_default_active_minus1);
	vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_WEIGHTED_PRED) != 0U ? 1U : 0U);
	vdenc_bw_put_bits(&bw, pps->weighted_bipred_idc, 2U);
	vdenc_bw_put_se(&bw, pps->pic_init_qp_minus26);
	vdenc_bw_put_se(&bw, pps->pic_init_qs_minus26);
	vdenc_bw_put_se(&bw, pps->chroma_qp_index_offset);
	vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U ? 1U : 0U);
	vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_CONSTRAINED_INTRA) != 0U ? 1U : 0U);
	vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_REDUNDANT_PIC_COUNT) != 0U ? 1U : 0U);

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.2.2: the High
	 * profile's extension (transform_8x8_mode_flag, no picture scaling
	 * matrix, second_chroma_qp_index_offset), written when it says
	 * something the base syntax does not: 8x8 transform on, or a second
	 * chroma offset that differs from the first.
	 */
	extension = 0;
	if ((pps->flags & XE_VIDEO_PPS_TRANSFORM_8X8) != 0U)
		extension = 1;
	if (pps->second_chroma_qp_index_offset != pps->chroma_qp_index_offset)
		extension = 1;
	if (extension != 0) {
		vdenc_bw_put_bit(&bw, (pps->flags & XE_VIDEO_PPS_TRANSFORM_8X8) != 0U ? 1U : 0U);
		vdenc_bw_put_bit(&bw, 0U);
		vdenc_bw_put_se(&bw, pps->second_chroma_qp_index_offset);
	}

	/* Ends the RBSP. */
	vdenc_bw_trailing(&bw);

	/* Reports an RBSP that overran its buffer as too large for any unit. */
	if (bw.overflow != 0)
		return ENOBUFS;

	/* Wraps the RBSP in a NAL unit: nal_ref_idc 3, nal_unit_type 8. */
	rbsp_len = bw.byte_pos;
	error = vdenc_rbsp_to_annexb(rbsp, rbsp_len, 0x68U, out, cap, out_len);
	if (error != 0)
		return error;

	/* Succeeded: the unit is in out[0 .. *out_len). */
	return 0;
}

/*
 * Packs the slice header the PAK inserts.
 */
int
drv_xe_video_vdenc_pack_slice_header(
	const struct xe_video_vdenc_encode *enc,
	uint8_t *out,
	size_t cap,
	size_t *out_bits)
{
	const struct xe_video_sps *sps;
	const struct xe_video_pps *pps;
	struct xe_vdenc_bw bw;
	uint8_t nal_header;
	unsigned int frame_num_bits;
	unsigned int poc_lsb_bits;
	uint32_t frame_num;
	uint32_t poc_lsb;
	int64_t qp_delta;
	size_t bits;

	/* Reports no bits until the header is complete. */
	*out_bits = 0U;

	/* Refuses an encode without its sets. */
	sps = enc->sps;
	pps = enc->pps;
	if (sps == NULL || pps == NULL)
		return EINVAL;

	/* Refuses the widths and the picture order count types the syntax here does not write. */
	if (sps->log2_max_frame_num_minus4 > XE_VDENC_LOG2_MAX_MINUS4)
		return EINVAL;
	if (sps->log2_max_pic_order_cnt_lsb_minus4 > XE_VDENC_LOG2_MAX_MINUS4)
		return EINVAL;
	if (sps->pic_order_cnt_type != 0U &&
	    sps->pic_order_cnt_type != 2U)
		return EINVAL;

	/* Refuses a slice type the encoder does not write. */
	if (enc->slice.slice_type != XE_VIDEO_SLICE_I &&
	    enc->slice.slice_type != XE_VIDEO_SLICE_P)
		return EINVAL;

	/* Refuses a slice that is not the first and only one of the frame. */
	if (enc->slice.first_mb_in_slice != 0U)
		return EINVAL;

	/* Refuses a quantizer outside SliceQPY for 8 bits (H.264 7.4.3). */
	if (enc->slice.qp < 0 ||
	    enc->slice.qp > 51)
		return EINVAL;

	/* Refuses a CABAC table index or a deblocking mode past 2 (H.264 7.4.3). */
	if (enc->slice.cabac_init_idc > 2U)
		return EINVAL;
	if (enc->slice.disable_deblocking_filter_idc > 2U)
		return EINVAL;

	/* Refuses deblocking offsets outside -6..6 (H.264 7.4.3). */
	if (enc->slice.slice_alpha_c0_offset_div2 < -6 ||
	    enc->slice.slice_alpha_c0_offset_div2 > 6)
		return EINVAL;
	if (enc->slice.slice_beta_offset_div2 < -6 ||
	    enc->slice.slice_beta_offset_div2 > 6)
		return EINVAL;

	/* Refuses a P slice with other than the one L0 reference. */
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P &&
	    enc->slice.num_ref_idx_l0_active_minus1 != 0U)
		return EINVAL;

	/* Refuses an IDR picture that is not intra coded, and an idr_pic_id past 65535 (H.264 7.4.3). */
	if (enc->is_idr != 0) {
		if (enc->slice.slice_type != XE_VIDEO_SLICE_I)
			return EINVAL;
		if (enc->idr_pic_id > 65535U)
			return EINVAL;
	}

	/* Reports a buffer that cannot hold the start code and the NAL header. */
	if (cap < 5U)
		return ENOBUFS;

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.1 and 7.4.1.2: the
	 * start code, then the NAL header with nal_ref_idc 3 and
	 * nal_unit_type 5 for an IDR picture, nal_ref_idc 2 and type 1 for
	 * another reference picture, nal_ref_idc 0 and type 1 for a picture
	 * that is no reference.
	 */
	out[0] = 0x00U;
	out[1] = 0x00U;
	out[2] = 0x00U;
	out[3] = 0x01U;
	if (enc->is_idr != 0)
		nal_header = 0x65U;
	else if (enc->is_reference != 0)
		nal_header = 0x41U;
	else
		nal_header = 0x01U;
	out[4] = nal_header;

	/*
	 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.3: the fields of
	 * slice_header() in the order of the syntax: first_mb_in_slice,
	 * slice_type, pic_parameter_set_id and frame_num (masked to its
	 * width).
	 */
	vdenc_bw_init(&bw, out + 5U, cap - 5U);
	frame_num_bits = sps->log2_max_frame_num_minus4 + 4U;
	frame_num = enc->frame_num & ((1U << frame_num_bits) - 1U);
	vdenc_bw_put_ue(&bw, enc->slice.first_mb_in_slice);
	vdenc_bw_put_ue(&bw, enc->slice.slice_type);
	vdenc_bw_put_ue(&bw, pps->pps_id);
	vdenc_bw_put_bits(&bw, frame_num, frame_num_bits);

	/* Writes idr_pic_id for an IDR picture. */
	if (enc->is_idr != 0)
		vdenc_bw_put_ue(&bw, enc->idr_pic_id);

	/*
	 * Writes the picture order count for type 0: pic_order_cnt_lsb
	 * (PicOrderCnt modulo MaxPicOrderCntLsb, a power of two, so the low
	 * bits of the two's complement value, a negative count included) and,
	 * when the PPS says so, delta_pic_order_cnt_bottom 0 (a frame has no
	 * field_pic_flag, so the syntax has it).
	 */
	if (sps->pic_order_cnt_type == 0U) {
		poc_lsb_bits = sps->log2_max_pic_order_cnt_lsb_minus4 + 4U;
		poc_lsb = (uint32_t)enc->poc & ((1U << poc_lsb_bits) - 1U);
		vdenc_bw_put_bits(&bw, poc_lsb, poc_lsb_bits);
		if ((pps->flags & XE_VIDEO_PPS_BOTTOM_FIELD_POC) != 0U)
			vdenc_bw_put_se(&bw, 0);
	}

	/* Writes the reference count override of a P slice (one L0 reference) and no list modification. */
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P) {
		vdenc_bw_put_bit(&bw, 1U);
		vdenc_bw_put_ue(&bw, enc->slice.num_ref_idx_l0_active_minus1);
		vdenc_bw_put_bit(&bw, 0U);
	}

	/*
	 * Writes dec_ref_pic_marking() of a reference picture: an IDR picture
	 * keeps no earlier picture for output and is a short-term reference;
	 * another picture slides the window.
	 */
	if (enc->is_idr != 0) {
		vdenc_bw_put_bit(&bw, 0U);
		vdenc_bw_put_bit(&bw, 0U);
	} else if (enc->is_reference != 0) {
		vdenc_bw_put_bit(&bw, 0U);
	}

	/* Writes cabac_init_idc of a P slice with CABAC. */
	if ((pps->flags & XE_VIDEO_PPS_CABAC) != 0U &&
	    enc->slice.slice_type == XE_VIDEO_SLICE_P)
		vdenc_bw_put_ue(&bw, enc->slice.cabac_init_idc);

	/* Writes slice_qp_delta, the slice's QP from the PPS's initial QP. */
	qp_delta = (int64_t)enc->slice.qp - (26 + (int64_t)pps->pic_init_qp_minus26);
	vdenc_bw_put_se(&bw, qp_delta);

	/* Writes the deblocking filter control (its two offsets only when the filter is on). */
	if ((pps->flags & XE_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U) {
		vdenc_bw_put_ue(&bw, enc->slice.disable_deblocking_filter_idc);
		if (enc->slice.disable_deblocking_filter_idc != 1U) {
			vdenc_bw_put_se(&bw, enc->slice.slice_alpha_c0_offset_div2);
			vdenc_bw_put_se(&bw, enc->slice.slice_beta_offset_div2);
		}
	}

	/* Counts the bits and flushes the last partial byte, its low bits zero. */
	bits = vdenc_bw_finish(&bw);

	/* Reports a header that did not fit the buffer. */
	if (bw.overflow != 0)
		return ENOBUFS;

	/* Succeeded: the bits count from the start code's first bit. */
	*out_bits = 40U + bits;
	return 0;
}

/*
 * Writes the commands that encode one frame into a batch.
 */
int
drv_xe_video_vdenc_build(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	/* Not implemented yet: nothing is written. */
	(void)batch;
	(void)enc;
	return ENOSYS;
}

/*
 * Starts a bit writer over a buffer.
 */
static void
vdenc_bw_init(
	struct xe_vdenc_bw *bw,
	uint8_t *data,
	size_t cap)
{
	/* Points the writer at the buffer, empty, with no overflow. */
	bw->data = data;
	bw->cap = cap;
	bw->byte_pos = 0U;
	bw->bit_pos = 0U;
	bw->cur = 0U;
	bw->overflow = 0;
}

/*
 * Appends one bit; a bit past the buffer is dropped and sets the overflow.
 */
static void
vdenc_bw_put_bit(
	struct xe_vdenc_bw *bw,
	unsigned int bit)
{
	/* Drops the bit once the writer overflowed. */
	if (bw->overflow != 0)
		return;

	/* Places the bit below the ones of its byte written so far. */
	if ((bit & 1U) != 0U)
		bw->cur = (uint8_t)(bw->cur | (0x80U >> bw->bit_pos));
	bw->bit_pos++;

	/* Keeps a byte that is not full yet. */
	if (bw->bit_pos < 8U)
		return;

	/* Refuses to write a full byte past the buffer. */
	if (bw->byte_pos >= bw->cap) {
		bw->overflow = 1;
		return;
	}

	/* Stores the full byte and starts the next. */
	bw->data[bw->byte_pos] = bw->cur;
	bw->byte_pos++;
	bw->cur = 0U;
	bw->bit_pos = 0U;
}

/*
 * Appends the low `count` bits of a value, the highest first (H.264 u(n)).
 */
static void
vdenc_bw_put_bits(
	struct xe_vdenc_bw *bw,
	uint64_t value,
	unsigned int count)
{
	unsigned int index;

	/* Appends the bits from the highest one. */
	for (index = 0U;
	     index < count;
	     index++)
		vdenc_bw_put_bit(bw, (unsigned int)((value >> (count - 1U - index)) & 1U));
}

/*
 * Appends an unsigned Exp-Golomb code ue(v): the value plus one in binary,
 * with one leading zero for each bit after its first.
 *
 * Procedure referenced: ITU-T H.264 (08/2021) 9.1.
 */
static void
vdenc_bw_put_ue(
	struct xe_vdenc_bw *bw,
	uint64_t value)
{
	uint64_t code;
	unsigned int length;
	unsigned int index;

	/* Finds how many bits the code has (the value is below 2^40, so the code has at most 41). */
	code = value + 1U;
	length = 0U;
	while ((code >> length) != 0U)
		length++;

	/* Writes the leading zeros, then the code. */
	for (index = 0U;
	     index + 1U < length;
	     index++)
		vdenc_bw_put_bit(bw, 0U);
	vdenc_bw_put_bits(bw, code, length);
}

/*
 * Appends a signed Exp-Golomb code se(v): the mapping of 9.1.1 (k > 0 is
 * 2k - 1, otherwise -2k) written as ue(v).
 *
 * Procedure referenced: ITU-T H.264 (08/2021) 9.1.1, Table 9-3.
 */
static void
vdenc_bw_put_se(
	struct xe_vdenc_bw *bw,
	int64_t value)
{
	uint64_t mapped;

	/* Maps the value to the unsigned code number in 64 bits (no shift of a negative value). */
	if (value > 0)
		mapped = (uint64_t)value * 2U - 1U;
	else
		mapped = (uint64_t)(-value) * 2U;
	vdenc_bw_put_ue(bw, mapped);
}

/*
 * Appends rbsp_trailing_bits(): a one, then zeros to the byte's end.
 *
 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.2.11.
 */
static void
vdenc_bw_trailing(
	struct xe_vdenc_bw *bw)
{
	/* Writes the stop bit. */
	vdenc_bw_put_bit(bw, 1U);

	/* Pads to the end of the byte. */
	while (bw->bit_pos != 0U &&
	       bw->overflow == 0)
		vdenc_bw_put_bit(bw, 0U);
}

/*
 * Counts the bits written and stores the last partial byte, its low bits
 * zero.  Returns the bit count; a partial byte past the buffer sets the
 * overflow.
 */
static size_t
vdenc_bw_finish(
	struct xe_vdenc_bw *bw)
{
	size_t bits;

	/* Counts the full bytes and the bits of the partial one. */
	bits = bw->byte_pos * 8U + bw->bit_pos;

	/* Stores the partial byte unless the writer overflowed already. */
	if (bw->overflow == 0 &&
	    bw->bit_pos != 0U) {
		if (bw->byte_pos >= bw->cap) {
			bw->overflow = 1;
		} else {
			bw->data[bw->byte_pos] = bw->cur;
		}
	}

	/* Reports the bit count. */
	return bits;
}

/*
 * Wraps an RBSP in an Annex-B NAL unit: the start code, the NAL header and
 * the RBSP with an emulation prevention byte (0x03) before every byte of 0
 * to 3 that follows two zero bytes.  Returns 0 and the length, or ENOBUFS
 * (with a length of 0) when the unit does not fit `cap`.
 *
 * Procedure referenced: ITU-T H.264 (08/2021) 7.3.1, 7.4.1 (emulation
 * prevention), Annex B.1.1 (the byte stream's start code).
 */
static int
vdenc_rbsp_to_annexb(
	const uint8_t *rbsp,
	size_t rbsp_len,
	uint8_t nal_header,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	size_t pos;
	size_t index;
	unsigned int zeros;

	/* Reports a buffer that cannot hold the start code and the NAL header. */
	if (cap < 5U) {
		*out_len = 0U;
		return ENOBUFS;
	}

	/* Writes the start code 00 00 00 01 and the NAL header. */
	out[0] = 0x00U;
	out[1] = 0x00U;
	out[2] = 0x00U;
	out[3] = 0x01U;
	out[4] = nal_header;
	pos = 5U;

	/* Copies the RBSP, inserting 0x03 where two zero bytes meet a byte of 0 to 3. */
	zeros = 0U;
	for (index = 0U;
	     index < rbsp_len;
	     index++) {
		if (zeros == 2U &&
		    rbsp[index] <= 0x03U) {
			if (pos >= cap) {
				*out_len = 0U;
				return ENOBUFS;
			}
			out[pos] = 0x03U;
			pos++;
			zeros = 0U;
		}

		/* Copies the byte and counts the zero bytes in a row. */
		if (pos >= cap) {
			*out_len = 0U;
			return ENOBUFS;
		}
		out[pos] = rbsp[index];
		pos++;
		if (rbsp[index] == 0x00U)
			zeros++;
		else
			zeros = 0U;
	}

	/* Succeeded: the unit is complete. */
	*out_len = pos;
	return 0;
}
