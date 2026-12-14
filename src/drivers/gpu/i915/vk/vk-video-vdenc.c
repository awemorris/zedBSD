/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Gen12 VDEnc + MFX H.264 CQP command builder and Annex-B RBSP packer
 * (see vk-video-vdenc.h).
 */

#include "vk-video-vdenc.h"
#include "vk-batch.h"

#include "../intel/genxml-video.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The P frame tables of VDENC_CONST_QPT_STATE, 27 entries each (the
 * hardware picks the entry from the frame quantizer).  Skip Threshold and
 * the SIC forward transform coefficient threshold of matrix 0 are 16 bits
 * an entry; the SIC thresholds of matrix 1/3/5, matrix 2 and matrix 4/6
 * are 8 bits an entry.  The tables are constant.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/h264_vdenc_tables.h
 * (vdenc_const_skip_threshold_p and vdenc_const_sic_forward_transform_
 * coeff_threshold_0_p .. _3_p), which are Intel media-driver's Gen11 AVC
 * VDEnc constants.
 */
static const uint16_t vdenc_qpt_skip_threshold_p[27] = {
	0x0000U, 0x0000U, 0x0000U, 0x0000U, 0x0002U, 0x0004U, 0x0007U, 0x000bU,
	0x0011U, 0x0019U, 0x0023U, 0x0032U, 0x0044U, 0x005bU, 0x0077U, 0x0099U,
	0x00c2U, 0x00f1U, 0x0128U, 0x0168U, 0x01b0U, 0x0201U, 0x025cU, 0x02c2U,
	0x0333U, 0x03b0U, 0x0000U
};

static const uint16_t vdenc_qpt_sic_matrix0_p[27] = {
	0x02U, 0x02U, 0x03U, 0x04U, 0x04U, 0x05U, 0x07U, 0x09U, 0x0bU, 0x0eU,
	0x12U, 0x14U, 0x18U, 0x1dU, 0x20U, 0x25U, 0x2aU, 0x34U, 0x39U, 0x3fU,
	0x4eU, 0x51U, 0x5bU, 0x63U, 0x6fU, 0x7fU, 0x00U
};

static const uint8_t vdenc_qpt_sic_matrix135_p[27] = {
	0x03U, 0x04U, 0x05U, 0x05U, 0x07U, 0x09U, 0x0bU, 0x0eU, 0x12U, 0x17U,
	0x1cU, 0x21U, 0x27U, 0x2cU, 0x33U, 0x3bU, 0x41U, 0x51U, 0x5cU, 0x1aU,
	0x1eU, 0x21U, 0x22U, 0x26U, 0x2cU, 0x30U, 0x00U
};

static const uint8_t vdenc_qpt_sic_matrix2_p[27] = {
	0x02U, 0x02U, 0x03U, 0x04U, 0x04U, 0x05U, 0x07U, 0x09U, 0x0bU, 0x0eU,
	0x12U, 0x14U, 0x18U, 0x1dU, 0x20U, 0x25U, 0x2aU, 0x34U, 0x39U, 0x0fU,
	0x13U, 0x14U, 0x16U, 0x18U, 0x1bU, 0x1fU, 0x00U
};

static const uint8_t vdenc_qpt_sic_matrix46_p[27] = {
	0x04U, 0x05U, 0x06U, 0x09U, 0x0bU, 0x0dU, 0x12U, 0x16U, 0x1bU, 0x23U,
	0x2cU, 0x33U, 0x3dU, 0x45U, 0x4fU, 0x5bU, 0x66U, 0x7fU, 0x8eU, 0x2aU,
	0x2fU, 0x32U, 0x37U, 0x3cU, 0x45U, 0x4cU, 0x00U
};

/* Bit writer for H.264 RBSP construction before emulation prevention. */
struct i915_vdenc_bw {
	uint8_t *data;
	size_t cap;
	size_t byte_pos;
	uint8_t cur;
	unsigned bit_pos;
	int overflow;
};

static void vdenc_bw_init(struct i915_vdenc_bw *bw, uint8_t *buf, size_t cap);
static void vdenc_bw_put_bit(struct i915_vdenc_bw *bw, unsigned bit);
static void vdenc_bw_put_bits(struct i915_vdenc_bw *bw, uint32_t val, unsigned n);
static void vdenc_bw_put_ue(struct i915_vdenc_bw *bw, uint32_t val);
static void vdenc_bw_put_se(struct i915_vdenc_bw *bw, int32_t val);
static void vdenc_bw_trailing(struct i915_vdenc_bw *bw);
static size_t vdenc_rbsp_to_annexb(const uint8_t *rbsp, size_t rbsp_len, uint8_t nal_hdr, uint8_t *out, size_t cap);

static void vdenc_emit_addr(struct i915_gfx_batch *batch, uint64_t addr);
static void vdenc_emit_buf(struct i915_gfx_batch *batch, uint64_t addr, uint32_t mocs);
static void vdenc_emit_zeros(struct i915_gfx_batch *batch, unsigned count);
static void vdenc_emit_head(struct i915_gfx_batch *batch);
static void vdenc_emit_mfx_surface(struct i915_gfx_batch *batch, uint32_t id, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_mfx_bufs(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_mfx_ind_obj(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_mfx_bsp_buf(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_mfx_qm(struct i915_gfx_batch *batch);
static void vdenc_emit_mfx_fqm(struct i915_gfx_batch *batch);
static void vdenc_emit_mfx_avc_img(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_mfx_ref_idx(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_vdenc_pipe_mode(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_vdenc_surface(struct i915_gfx_batch *batch, uint32_t opcode, uint32_t dwords, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_vdenc_bufs(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_vdenc_const_qpt(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_vdenc_weights_offsets(struct i915_gfx_batch *batch);
static void vdenc_emit_vdenc_img(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_pak_insert(struct i915_gfx_batch *batch, const uint8_t *data, size_t bits, uint32_t ctrl);
static void vdenc_emit_pak_insert_slice(struct i915_gfx_batch *batch, const uint8_t *hdr, size_t hdr_bits);
static void vdenc_emit_mfx_slice(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_vdenc_walker(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);
static void vdenc_emit_tail(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);

/*
 * Works out the 4x down-scaled surface of a picture of width by height.
 *
 * The width is a whole number of 16 sample blocks of the quarter-size
 * picture, the height twice a 32-aligned number of rows (so the chroma
 * plane that follows at that row is aligned), the pitch is 128-aligned.
 * Same as Mesa 26.3.1 anv_video_get_enc_ds_layout.
 */
void
drv_i915_video_vdenc_ds_layout(
	uint32_t width,
	uint32_t height,
	struct i915_video_vdenc_ds_layout *ds)
{
	uint32_t blocks_w;
	uint32_t blocks_h;
	uint32_t rows;
	uint32_t bytes;

	blocks_w = (width + 63U) / 64U;
	blocks_h = (height + 63U) / 64U;

	ds->width = blocks_w * 16U;

	rows = ((blocks_h + 1U) >> 1) * 16U;
	rows = (rows + 31U) & ~31U;
	ds->height = rows * 2U;

	ds->pitch = (ds->width + 127U) & ~127U;

	/* Luma plus the half-size chroma plane, in whole pages. */
	bytes = ds->pitch * ds->height * 3U / 2U;
	ds->bytes = (bytes + 4095U) & ~4095U;
}

/*
 * Lays out the scratch binding of an encode session for pictures up to
 * width by height with the given number of DPB slots.
 *
 * Order: streamout, MB status, the VDEnc intra row store (one 64-byte
 * line per macroblock column, whole pages), the VDEnc statistics, then
 * one 4x down-scaled surface for each slot.  Each region begins where the
 * one before it ends.
 */
void
drv_i915_video_vdenc_scratch_layout(
	uint32_t width,
	uint32_t height,
	uint32_t slots,
	struct i915_video_vdenc_scratch *layout)
{
	struct i915_video_vdenc_ds_layout ds;
	uint32_t width_mbs;
	uint32_t offset;

	width_mbs = (width + 15U) / 16U;
	if (slots == 0U)
		slots = 1U;

	offset = 0U;

	layout->streamout_offset = offset;
	offset += I915_VIDEO_VDENC_STREAMOUT_BYTES;

	layout->mb_status_offset = offset;
	offset += I915_VIDEO_VDENC_MB_STATUS_BYTES;

	layout->row_store_offset = offset;
	layout->row_store_bytes = (width_mbs * 64U + 4095U) & ~4095U;
	offset += layout->row_store_bytes;

	layout->stats_offset = offset;
	offset += I915_VIDEO_VDENC_STATS_BYTES;

	drv_i915_video_vdenc_ds_layout(width, height, &ds);
	layout->ds_offset = offset;
	layout->ds_slice_bytes = ds.bytes;
	layout->ds_slots = slots;
	layout->bytes = offset + slots * ds.bytes;
}

/*
 * Checks SPS and PPS values against what the Gen12 VDEnc + MFX CQP encoder supports.
 * Returns NULL on acceptance, or a short reason string on refusal.
 */
const char *
drv_i915_video_vdenc_check_sets(
	const struct i915_video_sps *sps,
	const struct i915_video_pps *pps)
{
	uint32_t width_mbs;
	uint32_t height_mbs;

	/* Only 8-bit 4:2:0 progressive frames are supported. */
	if (sps->chroma_format_idc != 1U)
		return "chroma format is not 4:2:0";
	if (sps->bit_depth_luma_minus8 != 0U || sps->bit_depth_chroma_minus8 != 0U)
		return "bit depth is not 8";
	if ((sps->flags & I915_VIDEO_SPS_FRAME_MBS_ONLY) == 0U)
		return "interlaced coding not supported";
	if (sps->pic_order_cnt_type != 0U && sps->pic_order_cnt_type != 2U)
		return "unsupported pic_order_cnt_type";

	/* Level 5.1 frame size ceiling (4096x4096, 36864 MBs). */
	width_mbs = sps->pic_width_in_mbs_minus1 + 1U;
	height_mbs = sps->pic_height_in_map_units_minus1 + 1U;
	if (width_mbs > I915_VIDEO_MFX_MAX_SIDE_MBS || height_mbs > I915_VIDEO_MFX_MAX_SIDE_MBS)
		return "picture dimension past 4096";
	if (width_mbs * height_mbs > I915_VIDEO_MFX_MAX_FRAME_MBS)
		return "picture past 36864 macroblocks";

	/* PPS quantizer and reference bounds. */
	if (pps->pic_init_qp_minus26 < -26 || pps->pic_init_qp_minus26 > 25)
		return "pic_init_qp_minus26 out of range";
	if (pps->chroma_qp_index_offset < -12 || pps->chroma_qp_index_offset > 12)
		return "chroma_qp_index_offset out of range";
	if (pps->num_ref_idx_l0_default_active_minus1 > 15U)
		return "num_ref_idx_l0_default_active_minus1 past 15";

	return NULL;
}

/*
 * level_idc values of H.264 Table A-1 (level 1.0 .. 6.2) in the order of the
 * Vulkan StdVideoH264LevelIdc enumeration, which is what sps->level_idc holds.
 */
static const uint8_t vdenc_level_idc[] = {
	10U, 11U, 12U, 13U, 20U, 21U, 22U, 30U, 31U, 32U,
	40U, 41U, 42U, 50U, 51U, 52U, 60U, 61U, 62U
};

/*
 * Packs one H.264 SPS into an Annex-B NAL unit (start code + 0x67 + RBSP).
 * Returns 0 on success, -1 if the output buffer is too small or level_idc is
 * not a StdVideoH264LevelIdc value.
 */
int
drv_i915_video_vdenc_pack_sps(
	const struct i915_video_sps *sps,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	uint8_t rbsp[192];
	struct i915_vdenc_bw bw;
	uint32_t constraint_bits;
	uint32_t bit;
	int has_crop;
	size_t bytes;

	/* level_idc is the StdVideoH264LevelIdc enumeration (0 = 1.0 .. 18 = 6.2). */
	if (sps->level_idc >= sizeof(vdenc_level_idc) / sizeof(vdenc_level_idc[0]))
		return -1;

	vdenc_bw_init(&bw, rbsp, sizeof(rbsp));

	/*
	 * profile_idc, then constraint_set0_flag..constraint_set5_flag (sps->flags
	 * bits 0..5; constraint_set0_flag is the most significant bit of the byte,
	 * the low two bits are reserved_zero_2bits), then level_idc as Table A-1 gives it.
	 */
	vdenc_bw_put_bits(&bw, sps->profile_idc, 8U);
	constraint_bits = 0U;
	for (bit = 0U; bit < 6U; bit++) {
		if ((sps->flags & (1U << bit)) != 0U)
			constraint_bits |= 0x80U >> bit;
	}
	vdenc_bw_put_bits(&bw, constraint_bits, 8U);
	vdenc_bw_put_bits(&bw, vdenc_level_idc[sps->level_idc], 8U);
	vdenc_bw_put_ue(&bw, sps->id);

	/* High profile syntax elements (chroma_format_idc, bit depths, qpprime, seq_scaling_matrix). */
	if (sps->profile_idc == 100U || sps->profile_idc == 110U ||
	    sps->profile_idc == 122U || sps->profile_idc == 244U) {
		vdenc_bw_put_ue(&bw, sps->chroma_format_idc);
		vdenc_bw_put_ue(&bw, sps->bit_depth_luma_minus8);
		vdenc_bw_put_ue(&bw, sps->bit_depth_chroma_minus8);
		vdenc_bw_put_bit(&bw, (sps->flags >> 13) & 1U);
		vdenc_bw_put_bit(&bw, 0U);
	}

	/* Frame numbering and POC configuration. */
	vdenc_bw_put_ue(&bw, sps->log2_max_frame_num_minus4);
	vdenc_bw_put_ue(&bw, sps->pic_order_cnt_type);
	if (sps->pic_order_cnt_type == 0U)
		vdenc_bw_put_ue(&bw, sps->log2_max_pic_order_cnt_lsb_minus4);

	vdenc_bw_put_ue(&bw, sps->max_num_ref_frames);
	vdenc_bw_put_bit(&bw, (sps->flags >> 11) & 1U);
	vdenc_bw_put_ue(&bw, sps->pic_width_in_mbs_minus1);
	vdenc_bw_put_ue(&bw, sps->pic_height_in_map_units_minus1);
	vdenc_bw_put_bit(&bw, 1U);
	vdenc_bw_put_bit(&bw, (sps->flags & I915_VIDEO_SPS_DIRECT_8X8_INFERENCE) != 0U ? 1U : 0U);

	/* Frame cropping rectangle. */
	has_crop = (sps->crop[0] | sps->crop[1] | sps->crop[2] | sps->crop[3]) != 0U;
	vdenc_bw_put_bit(&bw, has_crop ? 1U : 0U);
	if (has_crop) {
		vdenc_bw_put_ue(&bw, sps->crop[0]);
		vdenc_bw_put_ue(&bw, sps->crop[1]);
		vdenc_bw_put_ue(&bw, sps->crop[2]);
		vdenc_bw_put_ue(&bw, sps->crop[3]);
	}

	/* vui_parameters_present_flag = 0, then rbsp_trailing_bits. */
	vdenc_bw_put_bit(&bw, 0U);
	vdenc_bw_trailing(&bw);
	if (bw.overflow)
		return -1;

	bytes = vdenc_rbsp_to_annexb(rbsp, bw.byte_pos, 0x67U, out, cap);
	if (bytes == 0U)
		return -1;

	*out_len = bytes;
	return 0;
}

/*
 * Packs one H.264 PPS into an Annex-B NAL unit (start code + 0x68 + RBSP).
 * Returns 0 on success, -1 if the output buffer is too small.
 */
int
drv_i915_video_vdenc_pack_pps(
	const struct i915_video_pps *pps,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	uint8_t rbsp[64];
	struct i915_vdenc_bw bw;
	size_t bytes;

	vdenc_bw_init(&bw, rbsp, sizeof(rbsp));

	vdenc_bw_put_ue(&bw, pps->pps_id);
	vdenc_bw_put_ue(&bw, pps->sps_id);
	vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_CABAC) != 0U ? 1U : 0U);
	vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_BOTTOM_FIELD_POC) != 0U ? 1U : 0U);
	vdenc_bw_put_ue(&bw, 0U);
	vdenc_bw_put_ue(&bw, pps->num_ref_idx_l0_default_active_minus1);
	vdenc_bw_put_ue(&bw, pps->num_ref_idx_l1_default_active_minus1);
	vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_WEIGHTED_PRED) != 0U ? 1U : 0U);
	vdenc_bw_put_bits(&bw, pps->weighted_bipred_idc, 2U);
	vdenc_bw_put_se(&bw, pps->pic_init_qp_minus26);
	vdenc_bw_put_se(&bw, pps->pic_init_qs_minus26);
	vdenc_bw_put_se(&bw, pps->chroma_qp_index_offset);
	vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U ? 1U : 0U);
	vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_CONSTRAINED_INTRA) != 0U ? 1U : 0U);
	vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_REDUNDANT_PIC_COUNT) != 0U ? 1U : 0U);

	/* Emit transform_8x8_mode_flag and second_chroma_qp_index_offset when 8x8 is enabled. */
	if ((pps->flags & I915_VIDEO_PPS_TRANSFORM_8X8) != 0U ||
	    pps->second_chroma_qp_index_offset != pps->chroma_qp_index_offset) {
		vdenc_bw_put_bit(&bw, (pps->flags & I915_VIDEO_PPS_TRANSFORM_8X8) != 0U ? 1U : 0U);
		vdenc_bw_put_bit(&bw, 0U);
		vdenc_bw_put_se(&bw, pps->second_chroma_qp_index_offset);
	}

	vdenc_bw_trailing(&bw);
	if (bw.overflow)
		return -1;

	bytes = vdenc_rbsp_to_annexb(rbsp, bw.byte_pos, 0x68U, out, cap);
	if (bytes == 0U)
		return -1;

	*out_len = bytes;
	return 0;
}

/*
 * Packs the H.264 NAL unit start code + NAL header + slice_header() bits for
 * MFX_PAK_INSERT_OBJECT.  Returns 0 on success and stores the total bit count
 * in *out_bits.
 */
int
drv_i915_video_vdenc_pack_slice_header(
	const struct i915_video_vdenc_encode *enc,
	uint8_t *out,
	size_t cap,
	size_t *out_bits)
{
	struct i915_vdenc_bw bw;
	uint8_t nal_hdr;
	uint32_t frame_num_bits;
	uint32_t poc_lsb_bits;
	int32_t pic_init_qp;
	int32_t qp_delta;

	/* Start code (4 bytes) + NAL header (1 byte) + slice_header bits. */
	if (cap < 8U)
		return -1;

	out[0] = 0x00U;
	out[1] = 0x00U;
	out[2] = 0x00U;
	out[3] = 0x01U;
	if (enc->is_idr)
		nal_hdr = 0x65U;
	else if (enc->is_reference)
		nal_hdr = 0x41U;
	else
		nal_hdr = 0x01U;
	out[4] = nal_hdr;

	vdenc_bw_init(&bw, out + 5U, cap - 5U);

	/* first_mb_in_slice, slice_type, pic_parameter_set_id. */
	vdenc_bw_put_ue(&bw, enc->slice.first_mb_in_slice);
	vdenc_bw_put_ue(&bw, enc->slice.slice_type);
	vdenc_bw_put_ue(&bw, enc->pps->pps_id);

	/* frame_num (log2_max_frame_num_minus4 + 4 bits). */
	frame_num_bits = enc->sps->log2_max_frame_num_minus4 + 4U;
	vdenc_bw_put_bits(&bw, enc->frame_num, frame_num_bits);

	/* idr_pic_id for IDR frames. */
	if (enc->is_idr)
		vdenc_bw_put_ue(&bw, enc->idr_pic_id);

	/* pic_order_cnt_lsb for POC type 0. */
	if (enc->sps->pic_order_cnt_type == 0U) {
		poc_lsb_bits = enc->sps->log2_max_pic_order_cnt_lsb_minus4 + 4U;
		vdenc_bw_put_bits(&bw, (uint32_t)enc->poc, poc_lsb_bits);
	}

	/* num_ref_idx_active_override_flag for P slices. */
	if (enc->slice.slice_type == I915_VIDEO_SLICE_P) {
		vdenc_bw_put_bit(&bw, 1U);
		vdenc_bw_put_ue(&bw, enc->slice.num_ref_idx_l0_active_minus1);
		/* ref_pic_list_modification_flag_l0 = 0. */
		vdenc_bw_put_bit(&bw, 0U);
	}

	/* dec_ref_pic_marking for reference pictures. */
	if (enc->is_idr) {
		vdenc_bw_put_bit(&bw, 0U);
		vdenc_bw_put_bit(&bw, 0U);
	} else if (enc->is_reference) {
		vdenc_bw_put_bit(&bw, 0U);
	}

	/* cabac_init_idc for P slices when CABAC is active. */
	if ((enc->pps->flags & I915_VIDEO_PPS_CABAC) != 0U &&
	    enc->slice.slice_type != I915_VIDEO_SLICE_I)
		vdenc_bw_put_ue(&bw, enc->slice.cabac_init_idc);

	/* slice_qp_delta = slice.qp - (26 + pic_init_qp_minus26). */
	pic_init_qp = 26 + enc->pps->pic_init_qp_minus26;
	qp_delta = enc->slice.qp - pic_init_qp;
	vdenc_bw_put_se(&bw, qp_delta);

	/* Deblocking filter control if signaled in PPS. */
	if ((enc->pps->flags & I915_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U) {
		vdenc_bw_put_ue(&bw, enc->slice.disable_deblocking_filter_idc);
		if (enc->slice.disable_deblocking_filter_idc != 1U) {
			vdenc_bw_put_se(&bw, enc->slice.slice_alpha_c0_offset_div2);
			vdenc_bw_put_se(&bw, enc->slice.slice_beta_offset_div2);
		}
	}

	if (bw.overflow)
		return -1;
	if (bw.bit_pos > 0U) {
		if (bw.byte_pos >= bw.cap)
			return -1;
		bw.data[bw.byte_pos] = bw.cur;
	}

	*out_bits = 40U + bw.byte_pos * 8U + bw.bit_pos;
	return 0;
}

/*
 * Writes the Gen12 VDEnc + MFX commands that encode one H.264 frame into a batch.
 */
void
drv_i915_video_vdenc_build(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint8_t slice_hdr[I915_VIDEO_VDENC_SLICE_HDR_MAX];
	size_t slice_bits;

	/* Flush, power well wakeup (MFX + VDEnc), and MFX_PIPE_MODE_SELECT. */
	vdenc_emit_head(batch);

	/* MFX surface states: ID 0 reconstructed DPB, ID 4 original source, ID 5 4x DS recon. */
	vdenc_emit_mfx_surface(batch, 0U, enc);
	vdenc_emit_mfx_surface(batch, 4U, enc);
	vdenc_emit_mfx_surface(batch, 5U, enc);

	/* MFX pipe buffer addresses, indirect PAK bitstream, and row stores. */
	vdenc_emit_mfx_bufs(batch, enc);
	vdenc_emit_mfx_ind_obj(batch, enc);
	vdenc_emit_mfx_bsp_buf(batch, enc);

	/* VDEnc pipeline setup. */
	vdenc_emit_vdenc_pipe_mode(batch, enc);
	vdenc_emit_vdenc_surface(batch, GEN12_VIDEO_VDENC_SRC_SURFACE_STATE,
				 GEN12_VIDEO_VDENC_SRC_SURFACE_STATE_DWORDS, enc);
	vdenc_emit_vdenc_surface(batch, GEN12_VIDEO_VDENC_REF_SURFACE_STATE,
				 GEN12_VIDEO_VDENC_REF_SURFACE_STATE_DWORDS, enc);
	vdenc_emit_vdenc_surface(batch, GEN12_VIDEO_VDENC_DS_REF_SURFACE_STATE,
				 GEN12_VIDEO_VDENC_DS_REF_SURFACE_STATE_DWORDS, enc);
	vdenc_emit_vdenc_bufs(batch, enc);
	vdenc_emit_vdenc_const_qpt(batch, enc);

	/* MFX AVC image state and VDEnc image state, then quantizer matrices. */
	vdenc_emit_mfx_avc_img(batch, enc);
	if (enc->slice.slice_type == I915_VIDEO_SLICE_P)
		vdenc_emit_mfx_ref_idx(batch, enc);
	vdenc_emit_vdenc_img(batch, enc);

	/* Forward and inverse quantizer matrices. */
	vdenc_emit_mfx_qm(batch);
	vdenc_emit_mfx_fqm(batch);

	/* MFX slice state, inline slice header, weights/offsets, VDEnc walker trigger, pipeline flush, and bytecount readback. */
	vdenc_emit_mfx_slice(batch, enc);

	slice_bits = 0U;
	if (drv_i915_video_vdenc_pack_slice_header(enc, slice_hdr, sizeof(slice_hdr), &slice_bits) == 0)
		vdenc_emit_pak_insert_slice(batch, slice_hdr, slice_bits);

	vdenc_emit_vdenc_weights_offsets(batch);
	vdenc_emit_vdenc_walker(batch, enc);
	vdenc_emit_tail(batch, enc);
}

static void
vdenc_bw_init(
	struct i915_vdenc_bw *bw,
	uint8_t *buf,
	size_t cap)
{
	bw->data = buf;
	bw->cap = cap;
	bw->byte_pos = 0U;
	bw->cur = 0U;
	bw->bit_pos = 0U;
	bw->overflow = 0;
}

static void
vdenc_bw_put_bit(
	struct i915_vdenc_bw *bw,
	unsigned bit)
{
	if (bw->overflow)
		return;
	if (bit != 0U)
		bw->cur |= (uint8_t)(1U << (7U - bw->bit_pos));
	bw->bit_pos++;
	if (bw->bit_pos == 8U) {
		if (bw->byte_pos >= bw->cap) {
			bw->overflow = 1;
			return;
		}
		bw->data[bw->byte_pos++] = bw->cur;
		bw->cur = 0U;
		bw->bit_pos = 0U;
	}
}

static void
vdenc_bw_put_bits(
	struct i915_vdenc_bw *bw,
	uint32_t val,
	unsigned n)
{
	unsigned i;

	for (i = 0U; i < n; i++)
		vdenc_bw_put_bit(bw, (val >> (n - 1U - i)) & 1U);
}

static void
vdenc_bw_put_ue(
	struct i915_vdenc_bw *bw,
	uint32_t val)
{
	uint32_t code;
	unsigned len;
	unsigned i;

	code = val + 1U;
	len = 0U;
	while ((code >> len) != 0U)
		len++;
	for (i = 0U; i + 1U < len; i++)
		vdenc_bw_put_bit(bw, 0U);
	vdenc_bw_put_bits(bw, code, len);
}

static void
vdenc_bw_put_se(
	struct i915_vdenc_bw *bw,
	int32_t val)
{
	uint32_t mapped;

	if (val <= 0)
		mapped = (uint32_t)(-val) * 2U;
	else
		mapped = (uint32_t)val * 2U - 1U;
	vdenc_bw_put_ue(bw, mapped);
}

static void
vdenc_bw_trailing(
	struct i915_vdenc_bw *bw)
{
	vdenc_bw_put_bit(bw, 1U);
	while (bw->bit_pos != 0U && !bw->overflow)
		vdenc_bw_put_bit(bw, 0U);
}

static size_t
vdenc_rbsp_to_annexb(
	const uint8_t *rbsp,
	size_t rbsp_len,
	uint8_t nal_hdr,
	uint8_t *out,
	size_t cap)
{
	size_t pos;
	size_t i;
	unsigned zeros;

	if (cap < 5U)
		return 0U;
	out[0] = 0x00U;
	out[1] = 0x00U;
	out[2] = 0x00U;
	out[3] = 0x01U;
	out[4] = nal_hdr;
	pos = 5U;
	zeros = 0U;

	for (i = 0U; i < rbsp_len; i++) {
		if (zeros == 2U && rbsp[i] <= 0x03U) {
			if (pos >= cap)
				return 0U;
			out[pos++] = 0x03U;
			zeros = 0U;
		}
		if (pos >= cap)
			return 0U;
		out[pos++] = rbsp[i];
		if (rbsp[i] == 0x00U)
			zeros++;
		else
			zeros = 0U;
	}

	return pos;
}

static void
vdenc_emit_addr(
	struct i915_gfx_batch *batch,
	uint64_t addr)
{
	drv_i915_batch_emit(batch, (uint32_t)addr);
	drv_i915_batch_emit(batch, (uint32_t)(addr >> 32));
}

static void
vdenc_emit_buf(
	struct i915_gfx_batch *batch,
	uint64_t addr,
	uint32_t mocs)
{
	vdenc_emit_addr(batch, addr);
	drv_i915_batch_emit(batch, mocs & GEN12_VIDEO_ATTRIBUTES_MOCS_MASK);
}

static void
vdenc_emit_zeros(
	struct i915_gfx_batch *batch,
	unsigned count)
{
	unsigned index;

	for (index = 0U; index < count; index++)
		drv_i915_batch_emit(batch, 0U);
}

static void
vdenc_emit_head(
	struct i915_gfx_batch *batch)
{
	uint32_t wake_bits;

	drv_i915_batch_emit(batch, GEN12_VIDEO_MI_FLUSH_DW | GEN12_VIDEO_MI_FLUSH_DW_INVALIDATE);
	vdenc_emit_zeros(batch, GEN12_VIDEO_MI_FLUSH_DW_DWORDS - 1U);

	/* Wake the MFX power well (the value media-driver and Mesa write: 0x03000200). */
	wake_bits = GEN12_VIDEO_FORCE_WAKEUP_MFX |
		    (GEN12_VIDEO_FORCE_WAKEUP_MASK << GEN12_VIDEO_FORCE_WAKEUP_MASK_SHIFT);
	drv_i915_batch_emit(batch, GEN12_VIDEO_MI_FORCE_WAKEUP);
	drv_i915_batch_emit(batch, wake_bits);

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_CONTROL_STATE,
						      GEN12_VIDEO_VDENC_CONTROL_STATE_DWORDS));
	/* DW1 bit 1 = VdencInitialization. */
	drv_i915_batch_emit(batch, (1U << 1));

	drv_i915_batch_emit(batch, GEN12_VIDEO_MFX_WAIT | GEN12_VIDEO_MFX_WAIT_SYNC);

	/* MFX_PIPE_MODE_SELECT: Standard AVC (2), Codec Select Encode (1), FrameStats (6), ScaledSurface (7), Post-Deblock (9), VDEnc (13), LongFormat (17). */
	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_PIPE_MODE_SELECT,
						      GEN12_VIDEO_MFX_PIPE_MODE_SELECT_DWORDS));
	drv_i915_batch_emit(batch, GEN12_VIDEO_MODE_STANDARD_AVC |
				   GEN12_VIDEO_MODE_CODEC_ENCODE |
				   (1U << 6) |
				   (1U << 7) |
				   GEN12_VIDEO_MODE_POST_DEBLOCKING |
				   GEN12_VIDEO_MODE_VDENC |
				   (1U << 17));
	vdenc_emit_zeros(batch, GEN12_VIDEO_MFX_PIPE_MODE_SELECT_DWORDS - 2U);

	drv_i915_batch_emit(batch, GEN12_VIDEO_MFX_WAIT | GEN12_VIDEO_MFX_WAIT_SYNC);
}

static void
vdenc_emit_mfx_surface(
	struct i915_gfx_batch *batch,
	uint32_t id,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t w = enc->width;
	uint32_t h = enc->height;
	uint32_t pitch = enc->pitch;
	uint32_t chroma_rows = enc->chroma_rows;
	struct i915_video_vdenc_ds_layout ds;

	if (id == 5U) {
		/* The 4x down-scaled reconstruction: Mesa's layout, the chroma plane after the padded luma rows. */
		drv_i915_video_vdenc_ds_layout(enc->width, enc->height, &ds);
		w = ds.width;
		h = ds.height;
		pitch = ds.pitch;
		chroma_rows = ds.height;
	}

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_SURFACE_STATE,
						      GEN12_VIDEO_MFX_SURFACE_STATE_DWORDS));
	drv_i915_batch_emit(batch, id & 0xfU);
	drv_i915_batch_emit(batch, ((w - 1U) << GEN12_VIDEO_SURFACE_WIDTH_SHIFT) |
				   ((h - 1U) << GEN12_VIDEO_SURFACE_HEIGHT_SHIFT));
	drv_i915_batch_emit(batch, GEN12_VIDEO_SURFACE_WALK_YMAJOR |
				   GEN12_VIDEO_SURFACE_TILED |
				   ((pitch - 1U) << GEN12_VIDEO_SURFACE_PITCH_SHIFT) |
				   GEN12_VIDEO_SURFACE_INTERLEAVE_CHROMA |
				   (GEN12_VIDEO_SURFACE_PLANAR_420_8 << GEN12_VIDEO_SURFACE_FORMAT_SHIFT));
	drv_i915_batch_emit(batch, chroma_rows & 0x7fffU);
	drv_i915_batch_emit(batch, chroma_rows & 0x7fffU);
}

static void
vdenc_emit_mfx_bufs(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t index;
	uint64_t ref_addr;

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_PIPE_BUF_ADDR_STATE, 68U));
	/* Dword 1..3: Pre-Deblocking (unused = reconstructed), 4..6: Post-Deblocking (reconstructed). */
	vdenc_emit_buf(batch, enc->reconstructed, enc->mocs);
	vdenc_emit_buf(batch, enc->reconstructed, enc->mocs);
	/* Dword 7..9: Original Source Picture. */
	vdenc_emit_buf(batch, enc->source, enc->mocs);
	/* Dword 10..12: StreamOut. */
	vdenc_emit_buf(batch, enc->streamout_buffer, enc->mocs);
	/* Dword 13..15: Intra Row Store, 16..18: Deblocking Row Store. */
	vdenc_emit_buf(batch, enc->row_stores[0], enc->mocs);
	vdenc_emit_buf(batch, enc->row_stores[1], enc->mocs);

	/* Dword 19..50: 16 reference picture addresses, then dword 51: reference attributes. */
	for (index = 0U; index < I915_VIDEO_MFX_REFERENCES; index++) {
		if (index < enc->reference_count)
			ref_addr = enc->references[index].picture;
		else
			ref_addr = enc->reconstructed;
		vdenc_emit_addr(batch, ref_addr);
	}
	drv_i915_batch_emit(batch, enc->mocs & GEN12_VIDEO_ATTRIBUTES_MOCS_MASK);

	/* Dword 52..54: MB Status buffer. */
	vdenc_emit_buf(batch, enc->mb_status_buffer, enc->mocs);
	/* Dword 55..61: ILDB/compression (unused); Dword 62..64: ScaledReferenceSurface (4x DS); Dword 65..67: SliceSizeStreamOut (unused). */
	vdenc_emit_zeros(batch, 7U);
	vdenc_emit_buf(batch, enc->ds_recon_buffer, enc->mocs);
	vdenc_emit_zeros(batch, 3U);
}

static void
vdenc_emit_mfx_ind_obj(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_IND_OBJ_BASE_ADDR_STATE,
						      GEN12_VIDEO_MFX_IND_OBJ_BASE_ADDR_STATE_DWORDS));
	/* Object 0..3 (indirect bitstream/MV/IT coeff/DBLK unused): 20 zero dwords. */
	vdenc_emit_zeros(batch, 20U);
	/* Object 4 (dwords 21..25): MFC Indirect PAK-BSE Output Object base, attrs, upper bound. */
	vdenc_emit_buf(batch, enc->bitstream_base, enc->mocs);
	vdenc_emit_addr(batch, enc->bitstream_end);
}

static void
vdenc_emit_mfx_bsp_buf(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_BSP_BUF_BASE_ADDR_STATE,
						      GEN12_VIDEO_MFX_BSP_BUF_BASE_ADDR_STATE_DWORDS));
	vdenc_emit_buf(batch, enc->row_stores[2], enc->mocs);
	vdenc_emit_buf(batch, enc->row_stores[3], enc->mocs);
	vdenc_emit_zeros(batch, 3U);
}

static void
vdenc_emit_mfx_qm(
	struct i915_gfx_batch *batch)
{
	uint32_t kind;
	uint32_t index;

	/* Emit flat 16 inverse quantizer matrices for 4x4 intra/inter (and 8x8). */
	for (kind = 0U; kind < 4U; kind++) {
		drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_QM_STATE,
							      GEN12_VIDEO_MFX_QM_STATE_DWORDS));
		drv_i915_batch_emit(batch, kind);
		for (index = 0U; index < 16U; index++)
			drv_i915_batch_emit(batch, 0x10101010U);
	}
}

static void
vdenc_emit_mfx_fqm(
	struct i915_gfx_batch *batch)
{
	uint32_t kind;
	uint32_t index;

	/* Emit flat forward quantizer matrices (16-bit reciprocal entries). */
	for (kind = 0U; kind < 4U; kind++) {
		drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_FQM_STATE,
							      GEN12_VIDEO_MFX_FQM_STATE_DWORDS));
		drv_i915_batch_emit(batch, kind);
		for (index = 0U; index < 32U; index++)
			drv_i915_batch_emit(batch, 0x10001000U);
	}
}

static void
vdenc_emit_mfx_avc_img(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t width_mbs;
	uint32_t height_mbs;
	uint32_t dw3;
	uint32_t dw4;

	width_mbs = enc->sps->pic_width_in_mbs_minus1 + 1U;
	height_mbs = enc->sps->pic_height_in_map_units_minus1 + 1U;

	dw3 = (1U << 13) |
	      (((uint32_t)enc->pps->chroma_qp_index_offset & GEN12_VIDEO_IMG_QP_OFFSET_MASK) << GEN12_VIDEO_IMG_CHROMA_OFFSET_SHIFT) |
	      (((uint32_t)enc->pps->second_chroma_qp_index_offset & GEN12_VIDEO_IMG_QP_OFFSET_MASK) << GEN12_VIDEO_IMG_SECOND_CHROMA_SHIFT);

	dw4 = GEN12_VIDEO_IMG_FRAME_MB_ONLY |
	      (1U << 8) |
	      (1U << 12) |
	      (1U << GEN12_VIDEO_IMG_CHROMA_FORMAT_SHIFT);
	if ((enc->pps->flags & I915_VIDEO_PPS_TRANSFORM_8X8) != 0U)
		dw4 |= GEN12_VIDEO_IMG_TRANSFORM_8X8;
	if ((enc->sps->flags & I915_VIDEO_SPS_DIRECT_8X8_INFERENCE) != 0U)
		dw4 |= GEN12_VIDEO_IMG_DIRECT_8X8;
	if ((enc->pps->flags & I915_VIDEO_PPS_CONSTRAINED_INTRA) != 0U)
		dw4 |= GEN12_VIDEO_IMG_CONSTRAINED_INTRA;
	if (!enc->is_reference)
		dw4 |= GEN12_VIDEO_IMG_NON_REFERENCE;
	if ((enc->pps->flags & I915_VIDEO_PPS_CABAC) != 0U)
		dw4 |= GEN12_VIDEO_IMG_CABAC;

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_AVC_IMG_STATE,
						      GEN12_VIDEO_MFX_AVC_IMG_STATE_DWORDS));
	drv_i915_batch_emit(batch, width_mbs * height_mbs);
	drv_i915_batch_emit(batch, (enc->sps->pic_width_in_mbs_minus1 & 0xffU) |
				   ((enc->sps->pic_height_in_map_units_minus1 & 0xffU) << GEN12_VIDEO_IMG_HEIGHT_SHIFT));
	drv_i915_batch_emit(batch, dw3);
	drv_i915_batch_emit(batch, dw4);
	drv_i915_batch_emit(batch, 0x8fU | GEN12_VIDEO_IMG_TRELLIS_CHROMA_DISABLE);
	/* DW6: Intra MB Max Size (11:0) 2700 and Inter MB Max Size (27:16) 4095, as media-driver sets them. */
	drv_i915_batch_emit(batch, 2700U | (4095U << 16));
	vdenc_emit_zeros(batch, 10U);
	drv_i915_batch_emit(batch, 1U << 8);
	vdenc_emit_zeros(batch, GEN12_VIDEO_MFX_AVC_IMG_STATE_DWORDS - 18U);
}

static void
vdenc_emit_mfx_ref_idx(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t entry0;
	uint32_t index;

	/* L0 list (select 0), first entry = enc->slice.l0_slot. */
	entry0 = enc->slice.l0_slot & 0x1fU;
	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_AVC_REF_IDX_STATE,
						      GEN12_VIDEO_MFX_AVC_REF_IDX_STATE_DWORDS));
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, entry0 | (0x80U << 8) | (0x80U << 16) | (0x80U << 24));

	/* Every entry past the first is unused: 0x80 (Mesa and media-driver fill the whole list). */
	for (index = 0U; index < GEN12_VIDEO_MFX_AVC_REF_IDX_STATE_DWORDS - 3U; index++)
		drv_i915_batch_emit(batch, 0x80808080U);
}

static void
vdenc_emit_vdenc_pipe_mode(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	(void)enc;

	drv_i915_batch_emit(batch, GEN12_VIDEO_MFX_WAIT | GEN12_VIDEO_MFX_WAIT_SYNC);

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_PIPE_MODE_SELECT,
						      GEN12_VIDEO_VDENC_PIPE_MODE_SELECT_DWORDS));

	/*
	 * DW1: Standard Select = AVC (2), FrameStats (5), TLB Prefetch (7),
	 * Output Range (17).  DW2 and DW3 are the AVC prefetch settings of
	 * media-driver (DW3 has PrefetchOffsetForSource = 7).
	 */
	drv_i915_batch_emit(batch, GEN12_VIDEO_MODE_STANDARD_AVC |
				   (1U << 5) |
				   GEN12_VIDEO_VDENC_TLB_PREFETCH |
				   (1U << 17));
	drv_i915_batch_emit(batch, GEN12_VIDEO_VDENC_PIPE_MODE_DW2);
	drv_i915_batch_emit(batch, GEN12_VIDEO_VDENC_PIPE_MODE_DW3);
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, 0U);
}

static void
vdenc_emit_vdenc_surface(
	struct i915_gfx_batch *batch,
	uint32_t opcode,
	uint32_t dwords,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t w = enc->width;
	uint32_t h = enc->height;
	uint32_t pitch = enc->pitch;
	uint32_t chroma_rows = enc->chroma_rows;
	struct i915_video_vdenc_ds_layout ds;

	if (opcode == GEN12_VIDEO_VDENC_DS_REF_SURFACE_STATE) {
		/* The 4x down-scaled reference: the same layout as the reconstruction above. */
		drv_i915_video_vdenc_ds_layout(enc->width, enc->height, &ds);
		w = ds.width;
		h = ds.height;
		pitch = ds.pitch;
		chroma_rows = ds.height;
	}

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(opcode, dwords));
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, ((w - 1U) << GEN12_VIDEO_SURFACE_WIDTH_SHIFT) |
				   ((h - 1U) << GEN12_VIDEO_SURFACE_HEIGHT_SHIFT));
	drv_i915_batch_emit(batch, GEN12_VIDEO_SURFACE_WALK_YMAJOR |
				   GEN12_VIDEO_SURFACE_TILED |
				   ((pitch - 1U) << GEN12_VIDEO_SURFACE_PITCH_SHIFT) |
				   (7U << 20) |
				   (GEN12_VIDEO_SURFACE_PLANAR_420_8 << 27));
	drv_i915_batch_emit(batch, chroma_rows & 0x7fffU);
	drv_i915_batch_emit(batch, chroma_rows & 0x7fffU);
	vdenc_emit_zeros(batch, dwords - 6U);
}

static void
vdenc_emit_vdenc_bufs(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint64_t ref_addr;

	ref_addr = (enc->reference_count > 0U) ? enc->references[0].picture : 0U;

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_PIPE_BUF_ADDR_STATE,
						      GEN12_VIDEO_VDENC_PIPE_BUF_ADDR_STATE_DWORDS));
	/*
	 * DW1..3: DsFwdRef0 is the reference's 4x down-scaled surface (not
	 * the full-resolution picture); DW4..6: DsFwdRef1 (one L0 reference:
	 * none), DW7..9: Reserved.
	 */
	if (enc->reference_count > 0U && enc->references[0].ds_picture != 0U)
		vdenc_emit_buf(batch, enc->references[0].ds_picture, enc->mocs);
	else
		vdenc_emit_zeros(batch, 3U);
	vdenc_emit_zeros(batch, 3U);
	vdenc_emit_zeros(batch, 3U);
	/* DW10..12: OriginalUncompressedPicture, DW13..15: StreamIn (unused), DW16..18: RowStoreScratch. */
	vdenc_emit_buf(batch, enc->source, enc->mocs);
	vdenc_emit_zeros(batch, 3U);
	vdenc_emit_buf(batch, enc->vdenc_row_store, enc->mocs);
	/* DW19..21: ColocatedMv, DW22..24: FwdRef0. */
	vdenc_emit_zeros(batch, 3U);
	if (ref_addr != 0U)
		vdenc_emit_buf(batch, ref_addr, enc->mocs);
	else
		vdenc_emit_zeros(batch, 3U);
	/* DW25..33 (FwdRef1, FwdRef2, BwdRef0 = 9 dwords): zero. */
	vdenc_emit_zeros(batch, 9U);
	/* DW34..36: VdencStatisticsStreamout. */
	vdenc_emit_buf(batch, enc->vdenc_stats_buffer, enc->mocs);
	/* DW37..48 (12 dwords): DsFwdRef04X..VdencLcuPakObjCmdBuffer = 0. */
	vdenc_emit_zeros(batch, 12U);
	/* DW49..54 (6 dwords): ScaledReferenceSurface8X/4X = 0 (unused for AVC). */
	vdenc_emit_zeros(batch, 6U);
	/* Remaining dwords (DW55..70 = 16 dwords): zero. */
	vdenc_emit_zeros(batch, GEN12_VIDEO_VDENC_PIPE_BUF_ADDR_STATE_DWORDS - 55U);
}

static void
vdenc_emit_vdenc_const_qpt(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	static const uint32_t qp_lambda_dw[11] = {
		0x01010101U, 0x02010101U, 0x03020202U, 0x04040303U,
		0x07060505U, 0x0a090807U, 0x110f0d0cU, 0x1a171513U,
		0x2a25211eU, 0x423b352fU, 0x0000534aU
	};
	uint32_t dw[GEN12_VIDEO_VDENC_CONST_QPT_STATE_DWORDS];
	uint32_t skip;
	unsigned t8x8;
	unsigned i;

	for (i = 0U; i < GEN12_VIDEO_VDENC_CONST_QPT_STATE_DWORDS; i++)
		dw[i] = 0U;

	/* DW1..11: the QP lambda table (42 bytes), the same for I and P frames. */
	for (i = 0U; i < 11U; i++)
		dw[1U + i] = qp_lambda_dw[i];

	/*
	 * A P frame also has the skip threshold and the SIC forward transform
	 * coefficient threshold tables; an I frame leaves them zero (Mesa).
	 * DW12..25: Skip Threshold (16 bits an entry, halved without the 8x8
	 * transform); DW26..39: SIC matrix 0 (16 bits); DW40..46: matrix 1/3/5;
	 * DW47..53: matrix 2; DW54..60: matrix 4/6 (8 bits an entry).
	 */
	if (enc->slice.slice_type != I915_VIDEO_SLICE_I) {
		t8x8 = ((enc->pps->flags & I915_VIDEO_PPS_TRANSFORM_8X8) != 0U) ? 1U : 0U;

		for (i = 0U; i < 27U; i++) {
			skip = vdenc_qpt_skip_threshold_p[i];
			if (t8x8 == 0U)
				skip = skip / 2U;
			dw[12U + i / 2U] |= skip << ((i & 1U) * 16U);
			dw[26U + i / 2U] |= (uint32_t)vdenc_qpt_sic_matrix0_p[i] << ((i & 1U) * 16U);
			dw[40U + i / 4U] |= (uint32_t)vdenc_qpt_sic_matrix135_p[i] << ((i & 3U) * 8U);
			dw[47U + i / 4U] |= (uint32_t)vdenc_qpt_sic_matrix2_p[i] << ((i & 3U) * 8U);
			dw[54U + i / 4U] |= (uint32_t)vdenc_qpt_sic_matrix46_p[i] << ((i & 3U) * 8U);
		}
	}

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_CONST_QPT_STATE,
						      GEN12_VIDEO_VDENC_CONST_QPT_STATE_DWORDS));
	for (i = 1U; i < GEN12_VIDEO_VDENC_CONST_QPT_STATE_DWORDS; i++)
		drv_i915_batch_emit(batch, dw[i]);
}

static void
vdenc_emit_vdenc_weights_offsets(
	struct i915_gfx_batch *batch)
{
	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_WEIGHTSOFFSETS_STATE,
						      GEN12_VIDEO_VDENC_WEIGHTSOFFSETS_STATE_DWORDS));
	drv_i915_batch_emit(batch, 1U | (1U << 16));
	drv_i915_batch_emit(batch, 1U);
}

static void
vdenc_emit_vdenc_img(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	int is_intra = (enc->slice.slice_type == I915_VIDEO_SLICE_I) ? 1 : 0;
	int t8x8 = ((enc->pps->flags & I915_VIDEO_PPS_TRANSFORM_8X8) != 0U) ? 1 : 0;
	uint32_t width_mbs = enc->sps->pic_width_in_mbs_minus1 + 1U;
	uint32_t height_mbs_m1 = enc->sps->pic_height_in_map_units_minus1;
	uint32_t dw[GEN12_VIDEO_VDENC_IMG_STATE_DWORDS];
	uint32_t index;

	/*
	 * The values follow Intel media-driver (AddVdencImgStateCmd of the
	 * Gen12 AVC encoder) and Mesa's gen120 VDENC_IMG_STATE: an I frame
	 * programs only the intra SAD and the intra mode costs, a P frame the
	 * sub-pel, BME and inter SAD fields, the MV costs and the SAD Haar
	 * thresholds.  Every dword not named stays zero.
	 */
	for (index = 0U; index < GEN12_VIDEO_VDENC_IMG_STATE_DWORDS; index++)
		dw[index] = 0U;

	/* DW1: VDEnc Extended PAK Object Command Enable (bit 6) and the 8x8 transform (bit 7). */
	dw[1] = (1U << 6) | ((uint32_t)t8x8 << 7);

	/* DW3: the picture width in macroblocks. */
	dw[3] = (width_mbs & 0xffffU) << 16;

	/* DW5: the picture height less one (15:0), bit 16, and the P frame bit (29). */
	dw[5] = (height_mbs_m1 & 0xffffU) | (1U << 16) | ((is_intra != 0) ? 0U : (1U << 29));

	/* DW6: Slice MB Height, the whole picture as one slice (the height less one). */
	dw[6] = height_mbs_m1 & 0xffffU;

	/* DW14: the frame quantizer. */
	dw[14] = (uint32_t)enc->slice.qp & 0xffU;

	/* DW20: the penalties for intra non-DC prediction. */
	dw[20] = 36U | (12U << 8) | (4U << 16);

	/* DW22: the Small MB Size and Large MB Size thresholds in words (0xff each). */
	dw[22] = 0xffff0000U;

	/* DW27: MaxHmvR (15:0) and MaxVmvR (31:16). */
	dw[27] = 0x2000U | (0x200U << 16);

	/* DW33. */
	dw[33] = 0x33U | (0x0aU << 8) | (0x0fU << 24);

	if (is_intra != 0) {
		/* DW4: Intra SAD (23:22) = 2 and the intra mode mask (31:24) = 0x70; no sub-pel, BME or inter SAD. */
		dw[4] = (2U << 22) | (0x70U << 24);

		/* DW8: 8x8 intra off when the 8x8 transform is on. */
		dw[8] = (t8x8 != 0) ? 0U : 2U;

		/* DW9: the intra mode costs 0..3 = 10, 0, 3, 30; DW10..13 stay zero. */
		dw[9] = 10U | (0U << 8) | (3U << 16) | (30U << 24);
	} else {
		/* DW2: the reference window bits of a P frame. */
		dw[2] = 0x20U << 16;

		/* DW4: sub-pel mode 3 (13:12), BME disable (18), inter SAD 2 (21:20) and intra SAD 2 (23:22); the mode mask stays 0. */
		dw[4] = (3U << 12) | (1U << 18) | (2U << 20) | (2U << 22);

		/* DW8. */
		dw[8] = ((t8x8 != 0) ? 0U : 2U) | (1U << 5) | (1U << 6);

		/* DW9..13: the mode and MV costs. */
		dw[9] = 7U | (26U << 8) | (30U << 16) | (57U << 24);
		dw[10] = 8U | (2U << 8) | (4U << 16) | (6U << 24);
		dw[11] = 5U | (0U << 8) | (4U << 16) | (0U << 24);
		dw[12] = 0U | (6U << 8) | (6U << 16) | (9U << 24);
		dw[13] = 10U | (13U << 8) | (14U << 16) | (24U << 24);

		/* DW31: SAD Haar Threshold 0 (31:16).  DW32: thresholds 1 and 2.  DW34: Midpoint SAD Haar (31:16). */
		dw[31] = 800U << 16;
		dw[32] = 1600U | (2400U << 16);
		dw[34] = 0x640U << 16;
	}

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_IMG_STATE,
						      GEN12_VIDEO_VDENC_IMG_STATE_DWORDS));
	for (index = 1U; index < GEN12_VIDEO_VDENC_IMG_STATE_DWORDS; index++)
		drv_i915_batch_emit(batch, dw[index]);
}

/*
 * Emits one MFX_PAK_INSERT_OBJECT: header, ctrl (dword 1) and the bytes of
 * data packed little-endian into dwords.  bits is the number of valid bits;
 * DataBitsInLastDW (ctrl bits 13:8) is the valid bits of the last dword, 32
 * when the last dword is full.  ctrl must not carry DataBitsInLastDW.
 */
static void
vdenc_emit_pak_insert(
	struct i915_gfx_batch *batch,
	const uint8_t *data,
	size_t bits,
	uint32_t ctrl)
{
	size_t bytes;
	size_t payload_dwords;
	size_t i;
	uint32_t word;
	uint32_t last_bits;
	size_t byte_idx;

	bytes = (bits + 7U) / 8U;
	payload_dwords = (bytes + 3U) / 4U;
	last_bits = (uint32_t)(bits & 31U);
	if (last_bits == 0U && bits > 0U)
		last_bits = 32U;

	ctrl |= (last_bits & 0x3fU) << GEN12_VIDEO_PAK_INSERT_DATABITS_SHIFT;

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_PAK_INSERT_OBJECT,
						      (uint32_t)(2U + payload_dwords)));
	drv_i915_batch_emit(batch, ctrl);

	for (i = 0U; i < payload_dwords; i++) {
		word = 0U;
		for (byte_idx = 0U; byte_idx < 4U; byte_idx++) {
			size_t pos = i * 4U + byte_idx;

			if (pos < bytes)
				word |= (uint32_t)data[pos] << (byte_idx * 8U);
		}
		drv_i915_batch_emit(batch, word);
	}
}

/*
 * Inserts the slice header (hdr: 00 00 00 01, NAL header, slice_header() bits)
 * as two MFX_PAK_INSERT_OBJECT commands.
 *
 * The PAK treats the object flagged SliceHeaderIndicator as "00 00 01", the NAL
 * header byte, then first_mb_in_slice, and for every slice rewrites the start
 * code and the first bit after the NAL header with its own ue(0).  A 4-byte
 * start code in that object shifts the rewrite by one byte and turns
 * 00 00 00 01 65 into 00 00 01 01 e5 (BUG-740).  So the leading zero byte is
 * a separate insert (no flags, as media-driver WaSuperSliceHeaderPacking and
 * Mesa anv_h264_emit_slice_header do), and the slice-header insert starts with
 * the 3-byte start code.  The first_mb_in_slice that this insert holds is the
 * single bit ue(0) (the PAK replaces it).  Skip 4 leaves the start code and
 * the NAL header out of emulation prevention.
 */
static void
vdenc_emit_pak_insert_slice(
	struct i915_gfx_batch *batch,
	const uint8_t *hdr,
	size_t hdr_bits)
{
	static const uint8_t zero_byte[1] = { 0x00U };

	if (hdr_bits <= 8U)
		return;

	vdenc_emit_pak_insert(batch, zero_byte, 8U, 0U);
	vdenc_emit_pak_insert(batch, hdr + 1U, hdr_bits - 8U,
			      GEN12_VIDEO_PAK_INSERT_LAST_HEADER |
			      GEN12_VIDEO_PAK_INSERT_EMULATION |
			      (4U << GEN12_VIDEO_PAK_INSERT_SKIP_EMUL_SHIFT) |
			      GEN12_VIDEO_PAK_INSERT_SLICE_HEADER);
}

static void
vdenc_emit_mfx_slice(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t height_mbs = enc->sps->pic_height_in_map_units_minus1 + 1U;
	uint32_t l0_active = (enc->slice.slice_type == I915_VIDEO_SLICE_P) ?
		(enc->slice.num_ref_idx_l0_active_minus1 + 1U) : 0U;
	uint32_t dw2;
	uint32_t dw3;
	uint32_t dw5;
	uint32_t dw6;

	dw2 = (l0_active & 0x3fU) << 16;
	dw3 = ((uint32_t)enc->slice.slice_alpha_c0_offset_div2 & 0xfU) |
	      (((uint32_t)enc->slice.slice_beta_offset_div2 & 0xfU) << 8) |
	      (((uint32_t)enc->slice.qp & 0x3fU) << 16) |
	      ((enc->slice.cabac_init_idc & 0x3U) << 24) |
	      ((enc->slice.disable_deblocking_filter_idc & 0x3U) << 27);
	dw5 = (height_mbs & 0x1ffU) << 16;
	dw6 = (1U << 12) | (1U << 13) | (1U << 16) | (1U << 17) | (1U << 19);

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_MFX_AVC_SLICE_STATE,
						      GEN12_VIDEO_MFX_AVC_SLICE_STATE_DWORDS));
	drv_i915_batch_emit(batch, enc->slice.slice_type & 0xfU);
	drv_i915_batch_emit(batch, dw2);
	drv_i915_batch_emit(batch, dw3);
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, dw5);
	drv_i915_batch_emit(batch, dw6);
	vdenc_emit_zeros(batch, 2U);
	/* DW9: Round Intra (26:24) 5 with its enable (27), Round Inter (30:28) 2, as media-driver sets them. */
	drv_i915_batch_emit(batch, (5U << 24) | (1U << 27) | (2U << 28));
	vdenc_emit_zeros(batch, GEN12_VIDEO_MFX_AVC_SLICE_STATE_DWORDS - 10U);
}

static void
vdenc_emit_vdenc_walker(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t height_mbs = enc->sps->pic_height_in_map_units_minus1 + 1U;

	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VDENC_WALKER_STATE,
						      GEN12_VIDEO_VDENC_WALKER_STATE_DWORDS));
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, height_mbs & 0x3ffU);
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, (enc->width - 1U) & 0xffffU);
	vdenc_emit_zeros(batch, 8U);
	drv_i915_batch_emit(batch, 0x3f400000U);
	drv_i915_batch_emit(batch, 0U);
	drv_i915_batch_emit(batch, 0x003f3f3fU);
	vdenc_emit_zeros(batch, GEN12_VIDEO_VDENC_WALKER_STATE_DWORDS - 17U);
}

static void
vdenc_emit_tail(
	struct i915_gfx_batch *batch,
	const struct i915_video_vdenc_encode *enc)
{
	uint32_t mmio_base;

	/* Wait for VDEnc + MFX pipelines, then MI_FLUSH_DW, then read back MFC_BITSTREAM_BYTECOUNT_FRAME. */
	drv_i915_batch_emit(batch, GEN12_VIDEO_MFX_WAIT | GEN12_VIDEO_MFX_WAIT_SYNC);
	drv_i915_batch_emit(batch, GEN12_VIDEO_HEADER(GEN12_VIDEO_VD_PIPELINE_FLUSH,
						      GEN12_VIDEO_VD_PIPELINE_FLUSH_DWORDS));
	drv_i915_batch_emit(batch, GEN12_VIDEO_VD_PIPELINE_FLUSH_AVC_ENCODE);

	drv_i915_batch_emit(batch, GEN12_VIDEO_MI_FLUSH_DW | GEN12_VIDEO_MI_FLUSH_DW_INVALIDATE);
	vdenc_emit_zeros(batch, GEN12_VIDEO_MI_FLUSH_DW_DWORDS - 1U);

	if (enc->feedback_addr != 0U) {
		/* The byte count register of the engine the batch runs on (VCS0's when the caller names none). */
		mmio_base = (enc->mmio_base != 0U) ? enc->mmio_base : GEN12_VIDEO_VCS0_MMIO_BASE;

		drv_i915_batch_emit(batch, GEN12_VIDEO_MI_STORE_REGISTER_MEM);
		drv_i915_batch_emit(batch, mmio_base + GEN12_VIDEO_MFC_BYTECOUNT_FRAME_OFFSET);
		vdenc_emit_addr(batch, enc->feedback_addr);
	}

	drv_i915_batch_emit(batch, GEN12_VIDEO_MI_BATCH_BUFFER_END);
}
