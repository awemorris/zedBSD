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
#include "vk-genxml-video.h"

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

/* The QPs the VDEnc cost tables hold (10 to 51; a lower QP takes the row of 10). */
#define XE_VDENC_CMD3_QP_MIN		10U
#define XE_VDENC_CMD3_QPS		42U

/* The masks of the surface state fields: the width and height less one (14 bits) and the pitch less one (17 bits). */
#define XE_VDENC_SURFACE_EXTENT_MASK	0x3fffU
#define XE_VDENC_SURFACE_PITCH_MASK	0x1ffffU

/* The largest pitch, in bytes, a surface state can hold. */
#define XE_VDENC_PITCH_MAX		0x20000U

/* The largest row a chroma plane may start at (the 15-bit Y offset of a surface state). */
#define XE_VDENC_CHROMA_ROWS_MAX	0x7fffU

/* The samples of a side of a macroblock. */
#define XE_VDENC_MB_SIDE		16U

/* The value of the source surface's chroma downsample filter field. */
#define XE_VDENC_SOURCE_FILTER		7U

/* The mask of the two-bit slice fields: the CABAC init index and the deblocking mode. */
#define XE_VDENC_SLICE_TWO_BITS		3U

/* The rounding of an intra macroblock, and of an inter one in an I frame and in a P frame. */
#define XE_VDENC_ROUND_INTRA		5U
#define XE_VDENC_ROUND_INTER_I		2U
#define XE_VDENC_ROUND_INTER_P		3U

/* The weight of a reference with no weighted prediction: 1. */
#define XE_VDENC_WEIGHT_ONE		1U

/* The dwords of a flat quantizer matrix (H.264 Table 7-2): four 8-bit entries of 16, and the two 16-bit entries (1/16 as 0x1000) of the inverse form. */
#define XE_VDENC_FLAT_BYTES		0x10101010U
#define XE_VDENC_FLAT_FORWARD		0x10001000U

/* The unused entry of the VDEnc image state's reference list. */
#define XE_VDENC_REF_UNUSED		0xfU

/*
 * The dw8 of VDENC_AVC_IMG_STATE for each StdVideoH264LevelIdc value, in the
 * order of vdenc_level_idc: the dword's low bits and the bits the level
 * decides.  Constant; filled at build time.
 *
 * Values referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/codec/hal/enc/avc/features/
 * encode_avc_vdenc_const_settings_xe2_lpm_open.h (the dw8 table, the
 * entries of the sixteen level_idc values 10 to 52; the three levels 6.0 to
 * 6.2 take the common value, as Mesa 26.3.1 src/intel/vulkan/
 * genX_cmd_video_enc.c does for a level past 5.2).
 */
static const uint32_t vdenc_level_dw8[XE_VDENC_LEVEL_COUNT] = {
	0x1002000U, 0x2002000U, 0x2002000U, 0x2002000U, 0x2002000U, 0x4002000U, 0x4002000U, 0x4002000U,
	0x8002000U, 0x8002000U, 0x8002000U, 0x8002000U, 0x8002000U, 0x8002000U, 0x8002000U, 0x8002000U,
	0x2002000U, 0x2002000U, 0x2002000U
};

/*
 * The constant dwords of VDENC_AVC_IMG_STATE for target usage 4, an I frame
 * and a P frame: the dwords the frame's own fields are ORed into.  Index 0
 * is the header and 8 the level's, both left zero; the dwords no field
 * names are zero.
 *
 * Values referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/codec/hal/enc/avc/features/
 * encode_avc_vdenc_const_settings_xe2_lpm_open.h (the tables of dw1, dw2,
 * dw4, dw5, dw7, dw10 to dw19, dw22 and dw25, at target usage 4, coding type
 * 1 (I) and 2 (P), no rolling intra refresh, no low delay, no slice level
 * rate control); the dwords' bit assignments are those of
 * mhw_vdbox_vdenc_hwcmd_xe2_lpm.h.
 */
static const uint32_t vdenc_img_constants[2][XE_VCMD_VDENC_AVC_IMG_STATE_DWORDS] = {
	{
		0U, 0x00000301U, 0x40028240U, 0U, 0U, 0U, 0U, 0xffff0000U,
		0U, 0U, 0x03e80000U, 0x0bb807d0U, 0x0f000000U, 0x07d00000U, 0xff200000U, 0x0bb80002U,
		0x0e100004U, 0x13880006U, 0x1f40000aU, 0x23280012U, 0U, 0U, 0x33000000U, 0U,
		0U, 0x006000c0U
	},
	{
		0U, 0x00000301U, 0x40028247U, 0U, 0U, 0x80000000U, 0U, 0xffff0000U,
		0U, 0U, 0x03200000U, 0x09600640U, 0x0f000000U, 0x06400000U, 0xff200000U, 0x0bb80002U,
		0x0e100004U, 0x13880006U, 0x1f40000aU, 0x23280012U, 0U, 0U, 0x33000000U, 0U,
		0U, 0x006000c0U
	}
};


/*
 * The VDENC_CMD3 values of an I frame and of a P frame for each QP from 10
 * to 51, 22 dwords each.  Constant; filled at build time.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/h264_vdenc_tables.h
 * (h264_vdenc_cmd3_table, the tables of slice types 0 (I) and 2 (P)).
 */
static const uint32_t vdenc_cmd3_intra[XE_VDENC_CMD3_QPS][XE_VCMD_VDENC_CMD3_VALUES] = {
	{ /* QP 10 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001c0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00020002U },
	{ /* QP 11 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001c0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00020002U },
	{ /* QP 12 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001c0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00020002U },
	{ /* QP 13 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00200000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00020003U },
	{ /* QP 14 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00240000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00030004U },
	{ /* QP 15 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x002c0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00030005U },
	{ /* QP 16 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00300000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00040006U },
	{ /* QP 17 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001a0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00040008U },
	{ /* QP 18 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0005000aU },
	{ /* QP 19 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00200000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0005000dU },
	{ /* QP 20 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00240000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00060010U },
	{ /* QP 21 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001a0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00070014U },
	{ /* QP 22 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0008001aU },
	{ /* QP 23 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00090021U },
	{ /* QP 24 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00180000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000a0029U },
	{ /* QP 25 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x001c0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000b0034U },
	{ /* QP 26 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00180000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000d0042U },
	{ /* QP 27 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00180000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000e0053U },
	{ /* QP 28 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00140000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00100068U },
	{ /* QP 29 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00140000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00120084U },
	{ /* QP 30 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00160000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x001400a6U },
	{ /* QP 31 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00140000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x001700d1U },
	{ /* QP 32 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00140000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x001a0108U },
	{ /* QP 33 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00140000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x001d014cU },
	{ /* QP 34 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00120000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x002101a3U },
	{ /* QP 35 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00120000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00250210U },
	{ /* QP 36 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00290299U },
	{ /* QP 37 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x002e0346U },
	{ /* QP 38 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00340420U },
	{ /* QP 39 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x003a0533U },
	{ /* QP 40 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0042068dU },
	{ /* QP 41 */
		0x05010000U, 0x1a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x004a0841U },
	{ /* QP 42 */
		0x05010000U, 0x1f1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00530a66U },
	{ /* QP 43 */
		0x05010000U, 0x2a1a0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x005d0d1aU },
	{ /* QP 44 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00681082U },
	{ /* QP 45 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x007514ccU },
	{ /* QP 46 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00841a34U },
	{ /* QP 47 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00942104U },
	{ /* QP 48 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00a62999U },
	{ /* QP 49 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00ba3469U },
	{ /* QP 50 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00d14209U },
	{ /* QP 51 */
		0x05010000U, 0x2d1f0a0aU, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x00000004U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x0c0e2406U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00eb5333U },
};

static const uint32_t vdenc_cmd3_inter[XE_VDENC_CMD3_QPS][XE_VCMD_VDENC_CMD3_VALUES] = {
	{ /* QP 10 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00030003U },
	{ /* QP 11 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00030003U },
	{ /* QP 12 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00030003U },
	{ /* QP 13 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00040004U },
	{ /* QP 14 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00040005U },
	{ /* QP 15 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x00120000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00050006U },
	{ /* QP 16 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x00140000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00050008U },
	{ /* QP 17 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000a0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0006000aU },
	{ /* QP 18 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0007000cU },
	{ /* QP 19 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00080010U },
	{ /* QP 20 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x00100000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00090014U },
	{ /* QP 21 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000a0019U },
	{ /* QP 22 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000b0020U },
	{ /* QP 23 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000c0028U },
	{ /* QP 24 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x000e0033U },
	{ /* QP 25 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00100040U },
	{ /* QP 26 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00120051U },
	{ /* QP 27 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00140066U },
	{ /* QP 28 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00160081U },
	{ /* QP 29 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000c0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x001900a2U },
	{ /* QP 30 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x001c00ccU },
	{ /* QP 31 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00200102U },
	{ /* QP 32 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00240145U },
	{ /* QP 33 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00280199U },
	{ /* QP 34 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x002d0204U },
	{ /* QP 35 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x0033028aU },
	{ /* QP 36 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00390333U },
	{ /* QP 37 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00400408U },
	{ /* QP 38 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00480514U },
	{ /* QP 39 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00510666U },
	{ /* QP 40 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x005b0810U },
	{ /* QP 41 */
		0x05010000U, 0x1a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00660a28U },
	{ /* QP 42 */
		0x05010000U, 0x1f1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00730cccU },
	{ /* QP 43 */
		0x05010000U, 0x2a1a0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00811020U },
	{ /* QP 44 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00911451U },
	{ /* QP 45 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00a21999U },
	{ /* QP 46 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00b62041U },
	{ /* QP 47 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00cd28a3U },
	{ /* QP 48 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00e63333U },
	{ /* QP 49 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x01024082U },
	{ /* QP 50 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x01225146U },
	{ /* QP 51 */
		0x05010000U, 0x2d1f0a0aU, 0x1c140c04U, 0x3c342c24U, 0x5c544c44U, 0x16100a03U, 0x302a231dU, 0x4a433d36U, 0x00000000U, 0x00000000U, 0x00000000U,
		0x101a061dU, 0x0c040000U, 0x0c240400U, 0x00000000U, 0x000e0000U, 0x20103506U, 0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U, 0x01456666U },
};

static void vdenc_bw_init(struct xe_vdenc_bw *bw, uint8_t *data, size_t cap);
static void vdenc_bw_put_bit(struct xe_vdenc_bw *bw, unsigned int bit);
static void vdenc_bw_put_bits(struct xe_vdenc_bw *bw, uint64_t value, unsigned int count);
static void vdenc_bw_put_ue(struct xe_vdenc_bw *bw, uint64_t value);
static void vdenc_bw_put_se(struct xe_vdenc_bw *bw, int64_t value);
static void vdenc_bw_trailing(struct xe_vdenc_bw *bw);
static size_t vdenc_bw_finish(struct xe_vdenc_bw *bw);
static int vdenc_rbsp_to_annexb(const uint8_t *rbsp, size_t rbsp_len, uint8_t nal_header, uint8_t *out, size_t cap, size_t *out_len);
static int vdenc_check(const struct xe_video_vdenc_encode *enc);
static void vdenc_put(uint32_t *dw, unsigned index, uint64_t address, uint32_t mocs);
static void vdenc_put_address(uint32_t *dw, unsigned index, uint64_t address);
static void vdenc_zeros(struct xe_gfx_batch *batch, unsigned count);
static void vdenc_head(struct xe_gfx_batch *batch);
static void vdenc_mfx_mode(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_mfx_surface(struct xe_gfx_batch *batch, uint32_t id, uint32_t width, uint32_t height, uint32_t pitch, uint32_t chroma_rows);
static void vdenc_mfx_scaled(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_mfx_buffers(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_mfx_bitstream(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_mode(struct xe_gfx_batch *batch);
static void vdenc_surface(struct xe_gfx_batch *batch, uint32_t opcode, uint32_t dwords, uint32_t width, uint32_t height, uint32_t pitch, uint32_t chroma_rows, uint32_t extent_flags, uint32_t layout_flags);
static void vdenc_surfaces(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_buffers(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_mfx_image(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_cmd3(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_image(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_matrix(struct xe_gfx_batch *batch, uint32_t opcode, uint32_t dwords, uint32_t kind, uint32_t filled, uint32_t value);
static void vdenc_matrices(struct xe_gfx_batch *batch);
static void vdenc_ref_idx(struct xe_gfx_batch *batch);
static void vdenc_mfx_slice(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_slice(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_inserts(struct xe_gfx_batch *batch, const uint8_t *header, size_t bits);
static void vdenc_walk(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);
static void vdenc_tail(struct xe_gfx_batch *batch, const struct xe_video_vdenc_encode *enc);

/*
 * Works out the 4x down-scaled surface of a picture.
 */
void
drv_xe_video_vdenc_ds_layout(
	uint32_t width,
	uint32_t height,
	struct xe_video_vdenc_ds_layout *ds)
{
	uint64_t columns;
	uint64_t rows;
	uint64_t luma;
	uint64_t pitch;
	uint64_t bytes;

	/*
	 * The width: sixteen samples for each 64 of the picture, rounded up.
	 *
	 * Procedure referenced: Mesa 26.3.1 src/intel/vulkan/anv_private.h
	 * (anv_video_get_enc_ds_layout, the 4x part).
	 */
	columns = (((uint64_t)width + 63U) / 64U) * 16U;

	/*
	 * The luma rows: sixteen for each 128 rows of the picture (rounded up
	 * to a whole number of 64-row units, then to pairs), aligned up to 32;
	 * the chroma plane starts below them on a tile row, so the height is
	 * twice that.
	 */
	rows = ((((uint64_t)height + 63U) / 64U + 1U) / 2U) * 16U;
	luma = (rows + 31U) / 32U * 32U;

	/* The pitch: the width aligned up to 128 bytes; the size: luma and chroma, aligned up to a page. */
	pitch = (columns + 127U) / 128U * 128U;
	bytes = pitch * (luma * 2U) * 3U / 2U;
	bytes = (bytes + 4095U) / 4096U * 4096U;

	/* Reports the layout (an out of range extent is cut to 32 bits, which nothing uses). */
	ds->width = (uint32_t)columns;
	ds->height = (uint32_t)(luma * 2U);
	ds->pitch = (uint32_t)pitch;
	ds->bytes = (uint32_t)bytes;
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
	struct xe_video_vdenc_ds_layout ds;
	uint64_t row_store;
	uint64_t offset;

	/* Takes no slots as one. */
	if (slots == 0U)
		slots = 1U;

	/* The 4x surface each slot holds. */
	drv_xe_video_vdenc_ds_layout(width, height, &ds);

	/* The row store: a cache line for each macroblock column, aligned up to a page. */
	row_store = (((uint64_t)width + 15U) / 16U) * XE_VIDEO_VDENC_ROW_STORE_MB_BYTES;
	row_store = (row_store + 4095U) / 4096U * 4096U;

	/* The fixed regions in order: the stream-out, the macroblock status, the row store, the statistics. */
	layout->streamout_offset = 0U;
	layout->mb_status_offset = layout->streamout_offset + XE_VIDEO_VDENC_STREAMOUT_BYTES;
	layout->row_store_offset = layout->mb_status_offset + XE_VIDEO_VDENC_MB_STATUS_BYTES;
	layout->row_store_bytes = (uint32_t)row_store;
	layout->stats_offset = layout->row_store_offset + layout->row_store_bytes;

	/* Then the slots' 4x surfaces, ds_slice_bytes apart, and the end of the last one. */
	layout->ds_offset = layout->stats_offset + XE_VIDEO_VDENC_STATS_BYTES;
	layout->ds_slice_bytes = ds.bytes;
	layout->ds_slots = slots;
	offset = (uint64_t)layout->ds_offset + (uint64_t)slots * ds.bytes;
	layout->bytes = (uint32_t)offset;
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
	uint8_t header[XE_VIDEO_VDENC_SLICE_HDR_MAX + 8U];
	size_t bits;
	size_t index;
	int error;

	/* Refuses a missing batch or encode. */
	if (batch == NULL || enc == NULL)
		return EINVAL;

	/* Packs the slice header first: one that cannot be packed leaves the batch as it was. */
	for (index = 0U; index < sizeof(header); index++)
		header[index] = 0U;
	error = drv_xe_video_vdenc_pack_slice_header(enc, header, XE_VIDEO_VDENC_SLICE_HDR_MAX, &bits);
	if (error != 0)
		return EINVAL;

	/* Refuses an encode the builder does not take. */
	error = vdenc_check(enc);
	if (error != 0)
		return error;

	/* The start: the caches invalidated, the power well awake, the pipeline initialised and set to an AVC VDEnc encode. */
	vdenc_head(batch);
	vdenc_mfx_mode(batch, enc);

	/* The MFX surfaces: the reconstruction, the source and the 4x down-scaled reconstruction. */
	vdenc_mfx_surface(batch, XE_VCMD_SURFACE_ID_REFERENCE, enc->width, enc->height, enc->pitch, enc->chroma_rows);
	vdenc_mfx_surface(batch, XE_VCMD_SURFACE_ID_SOURCE, enc->width, enc->height, enc->pitch, enc->chroma_rows);
	vdenc_mfx_scaled(batch, enc);

	/* The MFX buffers and the bitstream, then the VDEnc's mode, surfaces and buffers. */
	vdenc_mfx_buffers(batch, enc);
	vdenc_mfx_bitstream(batch, enc);
	vdenc_mode(batch);
	vdenc_surfaces(batch, enc);
	vdenc_buffers(batch, enc);

	/* The frame's states: the MFX and VDEnc images and the flat quantizer matrices. */
	vdenc_mfx_image(batch, enc);
	vdenc_cmd3(batch, enc);
	vdenc_image(batch, enc);
	vdenc_matrices(batch);

	/* The slice: the reference list of a P frame, the slice states, the header the PAK inserts, the walk. */
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P)
		vdenc_ref_idx(batch);
	vdenc_mfx_slice(batch, enc);
	vdenc_slice(batch, enc);
	vdenc_inserts(batch, header, bits);
	vdenc_walk(batch, enc);

	/* The end: the pipeline drained, its caches flushed and the frame's byte count stored. */
	vdenc_tail(batch, enc);
	drv_xe_batch_end(batch);

	/* Reports a batch that did not hold the commands. */
	if (batch->overflow != 0)
		return ENOBUFS;

	/* Succeeded. */
	return 0;
}

/*
 * Checks the parts of an encode the builder takes beyond the slice header:
 * the picture's geometry against the sets, the reference of each frame type
 * and the addresses.
 */
static int
vdenc_check(
	const struct xe_video_vdenc_encode *enc)
{
	const struct xe_video_sps *sps;
	unsigned index;

	/* The sets (the slice header packer has taken them). */
	sps = enc->sps;

	/* Refuses a level the dw8 table has no entry for. */
	if (sps->level_idc >= XE_VDENC_LEVEL_COUNT)
		return EINVAL;

	/* Refuses an extent that is not whole macroblocks, is empty or past the limit, or one the sequence set does not name. */
	if (enc->width == 0U || enc->height == 0U)
		return EINVAL;
	if (enc->width % XE_VDENC_MB_SIDE != 0U || enc->height % XE_VDENC_MB_SIDE != 0U)
		return EINVAL;
	if (enc->width / XE_VDENC_MB_SIDE > XE_VIDEO_MFX_MAX_SIDE_MBS ||
	    enc->height / XE_VDENC_MB_SIDE > XE_VIDEO_MFX_MAX_SIDE_MBS)
		return EINVAL;
	if (enc->width / XE_VDENC_MB_SIDE != sps->pic_width_in_mbs_minus1 + 1U ||
	    enc->height / XE_VDENC_MB_SIDE != sps->pic_height_in_map_units_minus1 + 1U)
		return EINVAL;

	/* Refuses a pitch the surface states cannot hold or that is shorter than a row, and chroma that starts above the luma's end. */
	if (enc->pitch < enc->width || enc->pitch > XE_VDENC_PITCH_MAX)
		return EINVAL;
	if (enc->chroma_rows < enc->height || enc->chroma_rows > XE_VDENC_CHROMA_ROWS_MAX)
		return EINVAL;

	/* Refuses an I frame with a reference and a P frame without exactly one, or without its addresses. */
	if (enc->slice.slice_type == XE_VIDEO_SLICE_I) {
		if (enc->reference_count != 0U)
			return EINVAL;
	} else {
		if (enc->reference_count != 1U)
			return EINVAL;
		if (enc->references[0].picture == 0U || enc->references[0].ds_picture == 0U)
			return EINVAL;
	}

	/* Refuses a missing address (the motion vector buffer is the one that may be 0). */
	if (enc->source == 0U || enc->reconstructed == 0U)
		return EINVAL;
	for (index = 0U; index < XE_VIDEO_MFX_ROW_STORES; index++) {
		if (enc->row_stores[index] == 0U)
			return EINVAL;
	}
	if (enc->vdenc_row_store == 0U || enc->streamout_buffer == 0U || enc->mb_status_buffer == 0U ||
	    enc->vdenc_stats_buffer == 0U || enc->ds_recon_buffer == 0U)
		return EINVAL;

	/* Refuses a bitstream range that is empty or reversed, and a feedback address that is missing or not dword aligned. */
	if (enc->bitstream_base == 0U || enc->bitstream_base >= enc->bitstream_end)
		return EINVAL;
	if (enc->feedback_addr == 0U || (enc->feedback_addr & 3U) != 0U)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Puts a buffer in a command: its address in two dwords and its attributes (the MOCS, nothing for no buffer). */
static void
vdenc_put(
	uint32_t *dw,
	unsigned index,
	uint64_t address,
	uint32_t mocs)
{
	/* The address, low then high. */
	dw[index] = (uint32_t)address;
	dw[index + 1U] = (uint32_t)(address >> 32);

	/* The attributes of a buffer there is. */
	dw[index + 2U] = 0U;
	if (address != 0U)
		dw[index + 2U] = mocs & XE_VCMD_ATTRIBUTES_MOCS_MASK;
}

/* Puts an address in a command without attributes. */
static void
vdenc_put_address(
	uint32_t *dw,
	unsigned index,
	uint64_t address)
{
	/* The address, low then high. */
	dw[index] = (uint32_t)address;
	dw[index + 1U] = (uint32_t)(address >> 32);
}

/* Writes a run of zero dwords: fields the encoder does not use. */
static void
vdenc_zeros(
	struct xe_gfx_batch *batch,
	unsigned count)
{
	unsigned index;

	/* One zero for each. */
	for (index = 0U; index < count; index++)
		drv_xe_batch_emit(batch, 0U);
}

/*
 * Writes the start: the video pipeline's caches invalidated, the MFX power
 * well held awake, the VDEnc initialised, and a wait for the pipeline to be
 * idle.
 *
 * Procedure referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/common/codec/hal/enc/avc/packet/
 * encode_avc_vdenc_packet.cpp (AvcVdencPkt) and Mesa 26.3.1
 * src/intel/vulkan/genX_cmd_video_enc.c (anv_h264_encode_video).
 */
static void
vdenc_head(
	struct xe_gfx_batch *batch)
{
	/* Invalidates the video pipeline's caches. */
	drv_xe_batch_emit(batch, XE_VCMD_MI_FLUSH_DW | XE_VCMD_MI_FLUSH_DW_INVALIDATE);
	vdenc_zeros(batch, XE_VCMD_MI_FLUSH_DW_DWORDS - 1U);

	/* Holds the MFX power well awake. */
	drv_xe_batch_emit(batch, XE_VCMD_MI_FORCE_WAKEUP);
	drv_xe_batch_emit(batch, XE_VCMD_FORCE_WAKEUP_MFX |
	    (XE_VCMD_FORCE_WAKEUP_MASK << XE_VCMD_FORCE_WAKEUP_MASK_SHIFT));

	/* Initialises the VDEnc. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VDENC_CONTROL_STATE, XE_VCMD_VDENC_CONTROL_STATE_DWORDS));
	drv_xe_batch_emit(batch, XE_VCMD_VDENC_INITIALIZATION);

	/* Waits for the pipeline to be idle. */
	drv_xe_batch_emit(batch, XE_VCMD_MFX_WAIT | XE_VCMD_MFX_WAIT_SYNC);
}

/*
 * Writes the MFX pipe mode: an AVC encode in the long format with the
 * VDEnc doing the motion search and the frame statistics written, between
 * two waits.  The reconstruction leaves the pipe deblocked unless the
 * frame turns the filter off.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_pipe_mode_select, anv_post_deblock_enable).
 */
static void
vdenc_mfx_mode(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t mode;

	/* AVC, encode, frame statistics, the long format, with the VDEnc. */
	mode = XE_VCMD_MODE_STANDARD_AVC |
	    XE_VCMD_MODE_CODEC_ENCODE |
	    XE_VCMD_MODE_FRAME_STATISTICS |
	    XE_VCMD_MODE_LONG_FORMAT |
	    XE_VCMD_MODE_VDENC;

	/* The deblocked picture is written out unless the filter is off for the frame. */
	if ((enc->pps->flags & XE_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U &&
	    enc->slice.disable_deblocking_filter_idc == 1U)
		mode |= XE_VCMD_MODE_PRE_DEBLOCKING;
	else
		mode |= XE_VCMD_MODE_POST_DEBLOCKING;

	/* The mode, then the wait for it to settle. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_MFX_PIPE_MODE_SELECT, XE_VCMD_MFX_PIPE_MODE_SELECT_DWORDS));
	drv_xe_batch_emit(batch, mode);
	vdenc_zeros(batch, XE_VCMD_MFX_PIPE_MODE_SELECT_DWORDS - 2U);
	drv_xe_batch_emit(batch, XE_VCMD_MFX_WAIT | XE_VCMD_MFX_WAIT_SYNC);
}

/*
 * Writes one MFX surface: NV12 in Tile4 (a tiled surface walked Y-major),
 * the CbCr plane interleaved below the Y plane at `chroma_rows`.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_surface_state).
 */
static void
vdenc_mfx_surface(
	struct xe_gfx_batch *batch,
	uint32_t id,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	uint32_t chroma_rows)
{
	uint32_t extent;
	uint32_t layout;

	/* The extent and the pitch, less one each. */
	extent = (((width - 1U) & XE_VDENC_SURFACE_EXTENT_MASK) << XE_VCMD_SURFACE_WIDTH_SHIFT) |
	    (((height - 1U) & XE_VDENC_SURFACE_EXTENT_MASK) << XE_VCMD_SURFACE_HEIGHT_SHIFT);
	layout = XE_VCMD_SURFACE_WALK_YMAJOR |
	    XE_VCMD_SURFACE_TILED |
	    (((pitch - 1U) & XE_VDENC_SURFACE_PITCH_MASK) << XE_VCMD_SURFACE_PITCH_SHIFT) |
	    XE_VCMD_SURFACE_INTERLEAVE_CHROMA |
	    (XE_VCMD_SURFACE_PLANAR_420_8 << XE_VCMD_SURFACE_FORMAT_SHIFT);

	/* The surface of the given ID, and its chroma offsets (both are the CbCr plane's row). */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_MFX_SURFACE_STATE, XE_VCMD_MFX_SURFACE_STATE_DWORDS));
	drv_xe_batch_emit(batch, id);
	drv_xe_batch_emit(batch, extent);
	drv_xe_batch_emit(batch, layout);
	drv_xe_batch_emit(batch, chroma_rows & XE_VCMD_SURFACE_Y_OFFSET_U_MASK);
	drv_xe_batch_emit(batch, chroma_rows & XE_VCMD_SURFACE_Y_OFFSET_V_MASK);
}

/* Writes the MFX surface of the 4x down-scaled reconstruction, which has its own layout. */
static void
vdenc_mfx_scaled(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	struct xe_video_vdenc_ds_layout ds;

	/* The layout of the picture's 4x surface, its chroma plane starting at its height. */
	drv_xe_video_vdenc_ds_layout(enc->width, enc->height, &ds);
	vdenc_mfx_surface(batch, XE_VCMD_SURFACE_ID_SCALED_RECONSTRUCTION, ds.width, ds.height, ds.pitch, ds.height);
}

/*
 * Writes the MFX buffers: the reconstruction as the output before and after
 * deblocking, the source, the statistics stream-out, the intra and the
 * deblocking filter row stores, the sixteen reference pictures (an unused
 * one names the reconstruction) and the macroblock status.  A buffer that
 * is not used has address 0 and no attributes.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_pipe_buf_addr_state); Intel media-driver
 * intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h (the 68-dword length).
 */
static void
vdenc_mfx_buffers(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t dw[XE_VCMD_MFX_PIPE_BUF_ADDR_STATE_ENCODE_DWORDS];
	uint64_t address;
	unsigned index;

	/* All zero but the header. */
	for (index = 0U; index < XE_VCMD_MFX_PIPE_BUF_ADDR_STATE_ENCODE_DWORDS; index++)
		dw[index] = 0U;
	dw[0] = XE_VCMD_HEADER(XE_VCMD_MFX_PIPE_BUF_ADDR_STATE, XE_VCMD_MFX_PIPE_BUF_ADDR_STATE_ENCODE_DWORDS);

	/* The reconstruction before and after deblocking, the source and the stream-out. */
	vdenc_put(dw, XE_VCMD_BUF_PRE_DEBLOCKING, enc->reconstructed, enc->mocs);
	vdenc_put(dw, XE_VCMD_BUF_POST_DEBLOCKING, enc->reconstructed, enc->mocs);
	vdenc_put(dw, XE_VCMD_BUF_ORIGINAL_SOURCE, enc->source, enc->mocs);
	vdenc_put(dw, XE_VCMD_BUF_STREAM_OUT, enc->streamout_buffer, enc->mocs);

	/* The intra and the deblocking filter row stores (the session's first two bindings). */
	vdenc_put(dw, XE_VCMD_BUF_INTRA_ROW_STORE, enc->row_stores[0], enc->mocs);
	vdenc_put(dw, XE_VCMD_BUF_DEBLOCKING_ROW_STORE, enc->row_stores[1], enc->mocs);

	/* The reference pictures in the encode's order, then the reconstruction for every unused entry. */
	for (index = 0U; index < XE_VIDEO_MFX_REFERENCES; index++) {
		address = enc->reconstructed;
		if (index < enc->reference_count)
			address = enc->references[index].picture;
		vdenc_put_address(dw, XE_VCMD_BUF_REFERENCES + 2U * index, address);
	}
	dw[XE_VCMD_BUF_REFERENCE_ATTRIBUTES] = enc->mocs & XE_VCMD_ATTRIBUTES_MOCS_MASK;

	/* The macroblock status. */
	vdenc_put(dw, XE_VCMD_BUF_MB_STATUS, enc->mb_status_buffer, enc->mocs);

	/* Writes the command. */
	drv_xe_batch_words(batch, dw, XE_VCMD_MFX_PIPE_BUF_ADDR_STATE_ENCODE_DWORDS);
}

/*
 * Writes the bitstream the PAK writes: its range as the PAK-BSE indirect
 * object (the other indirect objects are the decoder's, left at 0), then
 * the bitstream decoder's two row stores (the session's third and fourth
 * bindings) and a wait.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_ind_obj_base_addr_state,
 * anv_h264_emit_mfx_bsp_buf_base_addr_state).
 */
static void
vdenc_mfx_bitstream(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t dw[XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE_DWORDS];
	unsigned index;

	/* All zero but the header, then the PAK-BSE object's base, attributes and upper bound. */
	for (index = 0U; index < XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE_DWORDS; index++)
		dw[index] = 0U;
	dw[0] = XE_VCMD_HEADER(XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE, XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE_DWORDS);
	vdenc_put(dw, 1U + XE_VCMD_IND_PAK_BSE_OBJECT * XE_VCMD_IND_OBJECT_DWORDS, enc->bitstream_base, enc->mocs);
	vdenc_put_address(dw, 1U + XE_VCMD_IND_PAK_BSE_OBJECT * XE_VCMD_IND_OBJECT_DWORDS + XE_VCMD_IND_OBJECT_UPPER_BOUND,
	    enc->bitstream_end);
	drv_xe_batch_words(batch, dw, XE_VCMD_MFX_IND_OBJ_BASE_ADDR_STATE_DWORDS);

	/* The bitstream decoder's row stores; no bitplane buffer. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_MFX_BSP_BUF_BASE_ADDR_STATE, XE_VCMD_MFX_BSP_BUF_BASE_ADDR_STATE_DWORDS));
	drv_xe_batch_emit(batch, (uint32_t)enc->row_stores[2]);
	drv_xe_batch_emit(batch, (uint32_t)(enc->row_stores[2] >> 32));
	drv_xe_batch_emit(batch, enc->mocs & XE_VCMD_ATTRIBUTES_MOCS_MASK);
	drv_xe_batch_emit(batch, (uint32_t)enc->row_stores[3]);
	drv_xe_batch_emit(batch, (uint32_t)(enc->row_stores[3] >> 32));
	drv_xe_batch_emit(batch, enc->mocs & XE_VCMD_ATTRIBUTES_MOCS_MASK);
	vdenc_zeros(batch, 3U);

	/* Waits for the buffers to be set. */
	drv_xe_batch_emit(batch, XE_VCMD_MFX_WAIT | XE_VCMD_MFX_WAIT_SYNC);
}

/*
 * Writes the VDEnc pipe mode: AVC with 4:2:0 chroma, the channel selection of
 * the RGB path and the prefetch of the references and of the source at the
 * values the command's definition starts from; the statistics streams are
 * off.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_vdenc_pipe_mode_select, the GFX_VER >= 12 values) and
 * src/intel/genxml/xe2.xml (the defaults of VDENC_PIPE_MODE_SELECT).
 */
static void
vdenc_mode(
	struct xe_gfx_batch *batch)
{
	/* The standard, the chroma format and the channels of the RGB path. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VDENC_PIPE_MODE_SELECT, XE_VCMD_VDENC_PIPE_MODE_SELECT_DWORDS));
	drv_xe_batch_emit(batch, XE_VCMD_MODE_STANDARD_AVC |
	    (XE_VCMD_VDENC_MODE_CHROMA_420 << XE_VCMD_VDENC_MODE_CHROMA_SHIFT) |
	    (1U << XE_VCMD_VDENC_MODE_RGB_PRIMARY_SHIFT) |
	    (2U << XE_VCMD_VDENC_MODE_RGB_SECONDARY_SHIFT));

	/* The references' prefetch: the HME region, the top, the left at wrap around, the shift and the requests. */
	drv_xe_batch_emit(batch, XE_VCMD_VDENC_MODE_HME_PREFETCH |
	    (1U << XE_VCMD_VDENC_MODE_TOP_PREFETCH_SHIFT) |
	    XE_VCMD_VDENC_MODE_LEFT_PREFETCH |
	    (3U << XE_VCMD_VDENC_MODE_HZ_SHIFT_SHIFT) |
	    (11U << XE_VCMD_VDENC_MODE_VERTICAL_SHIFT) |
	    (2U << XE_VCMD_VDENC_MODE_HORIZONTAL_SHIFT));

	/* The source's prefetch: luma and chroma TLBs, the horizontal shift and the offset. */
	drv_xe_batch_emit(batch, XE_VCMD_VDENC_MODE_SOURCE_LUMA_TLB |
	    XE_VCMD_VDENC_MODE_SOURCE_CHROMA_TLB |
	    (3U << XE_VCMD_VDENC_MODE_SOURCE_HZ_SHIFT) |
	    (4U << XE_VCMD_VDENC_MODE_SOURCE_OFFSET_SHIFT));
	vdenc_zeros(batch, 2U);
}

/*
 * Writes one VDEnc surface state (the source, the reference or the
 * down-scaled reference): NV12 in Tile4, its chroma plane at `chroma_rows`.
 * The unused dwords after the first surface (the down-scaled reference has a
 * second one) are zero.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_vdenc_surface_state, anv_vdenc_emit_ds_ref_surface_state);
 * Intel media-driver intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/
 * Xe2_LPM/hw/vdbox/mhw_vdbox_vdenc_hwcmd_xe2_lpm.h (the chroma
 * downsample filter field of the source).
 */
static void
vdenc_surface(
	struct xe_gfx_batch *batch,
	uint32_t opcode,
	uint32_t dwords,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	uint32_t chroma_rows,
	uint32_t extent_flags,
	uint32_t layout_flags)
{
	uint32_t extent;
	uint32_t layout;

	/* The extent and the pitch, less one each. */
	extent = (((width - 1U) & XE_VDENC_SURFACE_EXTENT_MASK) << XE_VCMD_SURFACE_WIDTH_SHIFT) |
	    (((height - 1U) & XE_VDENC_SURFACE_EXTENT_MASK) << XE_VCMD_SURFACE_HEIGHT_SHIFT) |
	    extent_flags;
	layout = XE_VCMD_SURFACE_WALK_YMAJOR |
	    XE_VCMD_SURFACE_TILED |
	    (((pitch - 1U) & XE_VDENC_SURFACE_PITCH_MASK) << XE_VCMD_SURFACE_PITCH_SHIFT) |
	    (XE_VCMD_VDENC_SURFACE_PLANAR_420_8 << XE_VCMD_VDENC_SURFACE_FORMAT_SHIFT) |
	    layout_flags;

	/* The header, no surface control bits, the surface and the chroma offsets. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(opcode, dwords));
	drv_xe_batch_emit(batch, 0U);
	drv_xe_batch_emit(batch, extent);
	drv_xe_batch_emit(batch, layout);
	drv_xe_batch_emit(batch, chroma_rows & XE_VCMD_SURFACE_Y_OFFSET_U_MASK);
	drv_xe_batch_emit(batch, chroma_rows & XE_VCMD_SURFACE_Y_OFFSET_V_MASK);
	vdenc_zeros(batch, dwords - 6U);
}

/* Writes the VDEnc's source, reference and 4x down-scaled reference surfaces. */
static void
vdenc_surfaces(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	struct xe_video_vdenc_ds_layout ds;

	/* The source, with its colour space selected and the chroma downsampling filter. */
	vdenc_surface(batch, XE_VCMD_VDENC_SRC_SURFACE_STATE, XE_VCMD_VDENC_SRC_SURFACE_STATE_DWORDS,
	    enc->width, enc->height, enc->pitch, enc->chroma_rows,
	    XE_VCMD_VDENC_SURFACE_COLORSPACE, XE_VDENC_SOURCE_FILTER << XE_VCMD_VDENC_SURFACE_FILTER_SHIFT);

	/* The reference (the picture's own geometry: every picture shares it). */
	vdenc_surface(batch, XE_VCMD_VDENC_REF_SURFACE_STATE, XE_VCMD_VDENC_REF_SURFACE_STATE_DWORDS,
	    enc->width, enc->height, enc->pitch, enc->chroma_rows, 0U, 0U);

	/* The down-scaled reference, the layout of the picture's 4x surface. */
	drv_xe_video_vdenc_ds_layout(enc->width, enc->height, &ds);
	vdenc_surface(batch, XE_VCMD_VDENC_DS_REF_SURFACE_STATE, XE_VCMD_VDENC_DS_REF_SURFACE_STATE_DWORDS,
	    ds.width, ds.height, ds.pitch, ds.height, 0U, 0U);
}

/*
 * Writes the VDEnc buffers: the source, the row store, the statistics, the
 * intra prediction row store, the 4x down-scaled reconstruction the encoder
 * writes, and for a P frame the reference picture, its 4x down-scaled
 * picture and, when the frame is a reference, the motion vector buffer it
 * writes.  A buffer that is not used has address 0 and no attributes.
 *
 * Values referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/common/hw/vdbox/mhw_vdbox_vdenc_impl.h
 * (VDENC_PIPE_BUF_ADDR_STATE), media_softlet/agnostic/common/codec/hal/enc/
 * avc/features/encode_avc_basic_feature.cpp (the motion vector write
 * condition) and Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_vdenc_emit_pipe_buf_addr_state).
 */
static void
vdenc_buffers(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t dw[XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE_DWORDS];
	unsigned index;

	/* All zero but the header. */
	for (index = 0U; index < XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE_DWORDS; index++)
		dw[index] = 0U;
	dw[0] = XE_VCMD_HEADER(XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE, XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE_DWORDS);

	/* The source, the row store, the statistics, the intra prediction row store and the 4x reconstruction. */
	vdenc_put(dw, XE_VCMD_VDENC_BUF_ORIGINAL, enc->source, enc->mocs);
	vdenc_put(dw, XE_VCMD_VDENC_BUF_ROW_STORE, enc->vdenc_row_store, enc->mocs);
	vdenc_put(dw, XE_VCMD_VDENC_BUF_STATISTICS, enc->vdenc_stats_buffer, enc->mocs);
	vdenc_put(dw, XE_VCMD_VDENC_BUF_INTRA_ROW_STORE, enc->row_stores[0], enc->mocs);
	vdenc_put(dw, XE_VCMD_VDENC_BUF_SCALED_8X, enc->ds_recon_buffer, enc->mocs);

	/* A P frame's reference picture, its 4x picture and the motion vectors written for a reference frame. */
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P) {
		vdenc_put(dw, XE_VCMD_VDENC_BUF_DS_FWD_REF0, enc->references[0].ds_picture, enc->mocs);
		vdenc_put(dw, XE_VCMD_VDENC_BUF_FWD_REF0, enc->references[0].picture, enc->mocs);
		vdenc_put(dw, XE_VCMD_VDENC_BUF_COLOCATED_WRITE, enc->motion_write, enc->mocs);
	}

	/* Writes the command. */
	drv_xe_batch_words(batch, dw, XE_VCMD_VDENC_PIPE_BUF_ADDR_STATE_DWORDS);
}

/*
 * Writes the MFX image state: the picture's size in macroblocks, the coding
 * tools of its sets, the constant-QP settings of the rate fields (no rate
 * control: the largest macroblock and frame sizes) and the syntax of the
 * slice header the sets decide.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_avc_img_state); Intel media-driver
 * intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h (the rho domain statistics bits, which the
 * media driver turns on for a VDEnc encode).
 */
static void
vdenc_mfx_image(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	const struct xe_video_sps *sps;
	const struct xe_video_pps *pps;
	uint32_t dw[XE_VCMD_MFX_AVC_IMG_STATE_DWORDS];
	uint32_t width;
	uint32_t height;
	uint32_t coding;
	uint32_t order;
	uint32_t active;
	unsigned index;

	/* The sets and the extent in macroblocks. */
	sps = enc->sps;
	pps = enc->pps;
	width = enc->width / XE_VDENC_MB_SIDE;
	height = enc->height / XE_VDENC_MB_SIDE;

	/* All zero but the header. */
	for (index = 0U; index < XE_VCMD_MFX_AVC_IMG_STATE_DWORDS; index++)
		dw[index] = 0U;
	dw[0] = XE_VCMD_HEADER(XE_VCMD_MFX_AVC_IMG_STATE, XE_VCMD_MFX_AVC_IMG_STATE_DWORDS);

	/* The frame size and its extent, less one each way. */
	dw[1] = (width * height) & 0xffffU;
	dw[2] = ((width - 1U) & 0xffU) | (((height - 1U) & 0xffU) << XE_VCMD_IMG_HEIGHT_SHIFT);

	/* The weighted prediction, the rho domain statistics and the two chroma QP offsets (5-bit signed). */
	dw[3] = ((pps->weighted_bipred_idc & 3U) << XE_VCMD_IMG_WEIGHTED_BIPRED_SHIFT) |
	    XE_VCMD_IMG_RHO_DOMAIN |
	    (((uint32_t)pps->chroma_qp_index_offset & XE_VCMD_IMG_QP_OFFSET_MASK) << XE_VCMD_IMG_CHROMA_OFFSET_SHIFT) |
	    (((uint32_t)pps->second_chroma_qp_index_offset & XE_VCMD_IMG_QP_OFFSET_MASK) << XE_VCMD_IMG_SECOND_CHROMA_SHIFT);
	if ((pps->flags & XE_VIDEO_PPS_WEIGHTED_PRED) != 0U)
		dw[3] |= XE_VCMD_IMG_WEIGHTED_PRED;

	/* The coding tools the sets turn on; the motion vectors follow the picture and are unpacked. */
	coding = ((sps->chroma_format_idc & 3U) << XE_VCMD_IMG_CHROMA_FORMAT_SHIFT) |
	    XE_VCMD_IMG_MB_MV_FOLLOW |
	    XE_VCMD_IMG_MV_UNPACKED;
	if ((sps->flags & XE_VIDEO_SPS_FRAME_MBS_ONLY) != 0U)
		coding |= XE_VCMD_IMG_FRAME_MB_ONLY;
	if ((pps->flags & XE_VIDEO_PPS_TRANSFORM_8X8) != 0U)
		coding |= XE_VCMD_IMG_TRANSFORM_8X8;
	if ((sps->flags & XE_VIDEO_SPS_DIRECT_8X8_INFERENCE) != 0U)
		coding |= XE_VCMD_IMG_DIRECT_8X8;
	if ((pps->flags & XE_VIDEO_PPS_CONSTRAINED_INTRA) != 0U)
		coding |= XE_VCMD_IMG_CONSTRAINED_INTRA;
	if ((pps->flags & XE_VIDEO_PPS_CABAC) != 0U)
		coding |= XE_VCMD_IMG_CABAC;
	dw[4] = coding;

	/* The size limits and the report bits of a frame with no rate control. */
	dw[5] = XE_VCMD_IMG_INTRA_MB_MAX_BIT |
	    XE_VCMD_IMG_INTER_MB_MAX_BIT |
	    XE_VCMD_IMG_BITRATE_MAX_REPORT |
	    XE_VCMD_IMG_BITRATE_MIN_REPORT |
	    XE_VCMD_IMG_FORCE_IPCM |
	    XE_VCMD_IMG_TRELLIS_CHROMA_DISABLE;
	dw[6] = 2700U | (4095U << XE_VCMD_IMG_INTER_MB_SIZE_SHIFT);

	/* The frame size bounds: no minimum, the widest maximum, both in their units. */
	dw[10] = XE_VCMD_IMG_BITRATE_MIN_UNIT_MODE |
	    XE_VCMD_IMG_BITRATE_MIN_UNIT |
	    (XE_VCMD_IMG_BITRATE_MAX_MASK << XE_VCMD_IMG_BITRATE_MAX_SHIFT) |
	    XE_VCMD_IMG_BITRATE_MAX_UNIT_MODE |
	    XE_VCMD_IMG_BITRATE_MAX_UNIT;

	/* The active references of the slice (one L0 reference for a P frame, none for an I frame) and the reference count. */
	active = 0U;
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P)
		active = (enc->slice.num_ref_idx_l0_active_minus1 + 1U) & 0x3fU;
	dw[13] = (active << XE_VCMD_IMG_L0_SHIFT) |
	    ((enc->reference_count & 0x1fU) << XE_VCMD_IMG_REFERENCES_SHIFT);

	/* The order count and the slice header syntax the sets decide. */
	order = ((sps->pic_order_cnt_type & 3U) << XE_VCMD_IMG_POC_TYPE_SHIFT) |
	    ((sps->log2_max_frame_num_minus4 & 0xffU) << XE_VCMD_IMG_LOG2_FRAME_NUM_SHIFT) |
	    ((sps->log2_max_pic_order_cnt_lsb_minus4 & 0xffU) << XE_VCMD_IMG_LOG2_POC_LSB_SHIFT);
	if ((pps->flags & XE_VIDEO_PPS_BOTTOM_FIELD_POC) != 0U)
		order |= XE_VCMD_IMG_PIC_ORDER_PRESENT;
	if ((sps->flags & XE_VIDEO_SPS_DELTA_ALWAYS_ZERO) != 0U)
		order |= XE_VCMD_IMG_DELTA_ALWAYS_ZERO;
	if ((pps->flags & XE_VIDEO_PPS_REDUNDANT_PIC_COUNT) != 0U)
		order |= XE_VCMD_IMG_REDUNDANT_PIC_COUNT;
	if ((pps->flags & XE_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U)
		order |= XE_VCMD_IMG_DEBLOCKING_CONTROL;
	dw[14] = order;

	/* The extended rho domain statistics. */
	dw[17] = XE_VCMD_IMG_EXTENDED_RHO_DOMAIN;

	/* Writes the command. */
	drv_xe_batch_words(batch, dw, XE_VCMD_MFX_AVC_IMG_STATE_DWORDS);
}

/*
 * Writes VDENC_CMD3: the cost values of the QP, an I frame's or a P frame's
 * row (a QP below 10 takes the row of 10).  An I frame has its dword 12
 * cleared in the bits 8 to 11 (no L0 references).
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/h264_vdenc_tables.h
 * (h264_vdenc_cmd3_table, the tables of slice types 0 and 2, QP 10 to 51)
 * and genX_cmd_video_enc.c (anv_h264_emit_vdenc_cmd3).
 */
static void
vdenc_cmd3(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	const uint32_t *values;
	uint32_t qp;
	unsigned index;

	/* The QP's row: the QP clamped to what the table holds. */
	qp = (uint32_t)enc->slice.qp;
	if (qp < XE_VDENC_CMD3_QP_MIN)
		qp = XE_VDENC_CMD3_QP_MIN;
	if (qp > XE_VDENC_CMD3_QP_MIN + XE_VDENC_CMD3_QPS - 1U)
		qp = XE_VDENC_CMD3_QP_MIN + XE_VDENC_CMD3_QPS - 1U;
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P)
		values = vdenc_cmd3_inter[qp - XE_VDENC_CMD3_QP_MIN];
	else
		values = vdenc_cmd3_intra[qp - XE_VDENC_CMD3_QP_MIN];

	/* The header and the values; an I frame clears the bits of the L0 references in dword 12. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VDENC_CMD3, XE_VCMD_VDENC_CMD3_DWORDS));
	for (index = 0U; index < XE_VCMD_VDENC_CMD3_VALUES; index++) {
		if (index == 12U && enc->slice.slice_type != XE_VIDEO_SLICE_P)
			drv_xe_batch_emit(batch, values[index] & 0xf0ffU);
		else
			drv_xe_batch_emit(batch, values[index]);
	}
}

/*
 * Writes the VDEnc image state: the picture type, the transform and the
 * motion vector write, the picture's size in macroblocks, the QP and the
 * order counts, then the cost constants of the frame type.  Where the
 * media driver's Xe2 command differs from Mesa's layout (the size's fields,
 * the L1 count, 26 dwords), the media driver's is followed.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_vdenc_avc_img_state); Intel media-driver
 * intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_vdenc_hwcmd_xe2_lpm.h (_VDENC_AVC_IMG_STATE_CMD, the fields'
 * positions).
 */
static void
vdenc_image(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t dw[XE_VCMD_VDENC_AVC_IMG_STATE_DWORDS];
	unsigned type;
	unsigned index;

	/* The constants of the frame type; P (type 1) with a reference, I (type 0) without. */
	type = 0U;
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P)
		type = 1U;
	for (index = 0U; index < XE_VCMD_VDENC_AVC_IMG_STATE_DWORDS; index++)
		dw[index] = vdenc_img_constants[type][index];
	dw[0] = XE_VCMD_HEADER(XE_VCMD_VDENC_AVC_IMG_STATE, XE_VCMD_VDENC_AVC_IMG_STATE_DWORDS);

	/* The picture type, the 8x8 transform and the quarter-sample motion (mode 3). */
	dw[1] |= (type << XE_VCMD_VDENC_IMG_PICTURE_SHIFT) |
	    (3U << XE_VCMD_VDENC_IMG_SUBPEL_SHIFT);
	if ((enc->pps->flags & XE_VIDEO_PPS_TRANSFORM_8X8) != 0U)
		dw[1] |= XE_VCMD_VDENC_IMG_TRANSFORM_8X8;

	/* A P frame that is a reference writes its motion vectors. */
	if (type == 1U && enc->motion_write != 0U)
		dw[1] |= XE_VCMD_VDENC_IMG_COLOCATED_WRITE;

	/* The picture's size in macroblocks: the height less one, and the width. */
	dw[3] = (((enc->height / XE_VDENC_MB_SIDE) - 1U) & XE_VCMD_VDENC_IMG_HEIGHT_MASK) |
	    (((enc->width / XE_VDENC_MB_SIDE) & XE_VCMD_VDENC_IMG_WIDTH_MASK) << XE_VCMD_VDENC_IMG_WIDTH_SHIFT);

	/* A P frame names its one L0 reference (index 0) and leaves the other two unused. */
	if (type == 1U) {
		dw[5] |= (XE_VDENC_REF_UNUSED << XE_VCMD_VDENC_IMG_FWD_REF1_SHIFT) |
		    (XE_VDENC_REF_UNUSED << XE_VCMD_VDENC_IMG_FWD_REF2_SHIFT);
	}

	/* The level's bits, the QP range of the encode (10 to 51) and the frame's QP. */
	dw[8] = vdenc_level_dw8[enc->sps->level_idc];
	dw[12] |= 0x0aU | (0x33U << XE_VCMD_VDENC_IMG_MAX_QP_SHIFT);
	dw[14] |= (uint32_t)enc->slice.qp & 0xffU;

	/* The order counts of the frame and of the reference. */
	dw[15] |= ((uint32_t)enc->poc & 0xffU) << XE_VCMD_VDENC_IMG_POC_SHIFT;
	if (type == 1U)
		dw[16] |= ((uint32_t)enc->references[0].poc & 0xffU) << XE_VCMD_VDENC_IMG_POC_SHIFT;

	/* Writes the command. */
	drv_xe_batch_words(batch, dw, XE_VCMD_VDENC_AVC_IMG_STATE_DWORDS);
}

/*
 * Writes one quantizer matrix state: its header, its kind, then `filled`
 * dwords of `value` and zeros for the rest of the matrix.
 */
static void
vdenc_matrix(
	struct xe_gfx_batch *batch,
	uint32_t opcode,
	uint32_t dwords,
	uint32_t kind,
	uint32_t filled,
	uint32_t value)
{
	uint32_t index;

	/* The header and the kind. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(opcode, dwords));
	drv_xe_batch_emit(batch, kind);

	/* The matrix's dwords: the flat values, then the unused rest. */
	for (index = 0U; index < dwords - 2U; index++) {
		if (index < filled)
			drv_xe_batch_emit(batch, value);
		else
			drv_xe_batch_emit(batch, 0U);
	}
}

/*
 * Writes the quantizer matrices, all flat (every entry 16): the forward
 * matrices of the four kinds (the 4x4 ones hold three 16-entry lists, the
 * 8x8 ones one 64-entry list), then the inverse-quantizer forms (each entry
 * 16 bits, 0x1000 for 1/16).
 *
 * Values referenced: ITU-T H.264 (08/2021) 8.5.6 and Table 7-2 (Flat_4x4_16,
 * Flat_8x8_16); Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_qm_state, anv_h264_emit_mfx_fqm_state, the flat case).
 */
static void
vdenc_matrices(
	struct xe_gfx_batch *batch)
{
	uint32_t kind;
	uint32_t filled;

	/* The forward matrices: 48 bytes (12 dwords) of the 4x4 kinds, 64 bytes (16 dwords) of the 8x8 kinds. */
	for (kind = XE_VCMD_QM_4X4_INTRA; kind <= XE_VCMD_QM_8X8_INTER; kind++) {
		filled = 12U;
		if (kind >= XE_VCMD_QM_8X8_INTRA)
			filled = 16U;
		vdenc_matrix(batch, XE_VCMD_MFX_QM_STATE, XE_VCMD_MFX_QM_STATE_DWORDS, kind, filled, XE_VDENC_FLAT_BYTES);
	}

	/* The inverse forms: 24 dwords of the 4x4 kinds, 32 of the 8x8 kinds. */
	for (kind = XE_VCMD_QM_4X4_INTRA; kind <= XE_VCMD_QM_8X8_INTER; kind++) {
		filled = 24U;
		if (kind >= XE_VCMD_QM_8X8_INTRA)
			filled = 32U;
		vdenc_matrix(batch, XE_VCMD_MFX_FQM_STATE, XE_VCMD_MFX_FQM_STATE_DWORDS, kind, filled, XE_VDENC_FLAT_FORWARD);
	}
}

/*
 * Writes the reference list of a P frame's L0: its one reference is the
 * first of the picture list (entry 0, at index 0 shifted past the field
 * flag), the 31 others unused.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_avc_ref_idx_state).
 */
static void
vdenc_ref_idx(
	struct xe_gfx_batch *batch)
{
	uint32_t entry;
	unsigned index;

	/* The header and the list: L0. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_MFX_AVC_REF_IDX_STATE, XE_VCMD_MFX_AVC_REF_IDX_STATE_DWORDS));
	drv_xe_batch_emit(batch, 0U);

	/* The 32 entries, four to a dword from the low byte: the first names the reference, the rest are unused. */
	for (index = 0U; index < XE_VCMD_MFX_AVC_REF_IDX_STATE_DWORDS - 2U; index++) {
		entry = XE_VCMD_REF_IDX_UNUSED * 0x01010101U;
		if (index == 0U)
			entry = (entry & ~0xffU) | (0U << XE_VCMD_REF_IDX_PLACE_SHIFT);
		drv_xe_batch_emit(batch, entry);
	}
}

/*
 * Writes the MFX slice state: the slice type and its reference count, the
 * deblocking and the QP, the slice's extent (the whole picture, the last
 * slice), the rate control fields (no rate control: the loose trigger and
 * the CBP panic) and the roundings.  The slice header is inserted by the
 * PAK, with the emulation prevention.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_mfx_avc_slice_state); Intel media-driver
 * intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h (the length of 11 dwords and the offsets'
 * 4-bit signed fields).
 */
static void
vdenc_mfx_slice(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t dw[XE_VCMD_MFX_AVC_SLICE_STATE_ENCODE_DWORDS];
	uint32_t deblocking;
	unsigned index;

	/* All zero but the header. */
	for (index = 0U; index < XE_VCMD_MFX_AVC_SLICE_STATE_ENCODE_DWORDS; index++)
		dw[index] = 0U;
	dw[0] = XE_VCMD_HEADER(XE_VCMD_MFX_AVC_SLICE_STATE, XE_VCMD_MFX_AVC_SLICE_STATE_ENCODE_DWORDS);

	/* The slice type, and the references of the P list. */
	dw[1] = enc->slice.slice_type & 0xfU;
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P)
		dw[2] = (enc->slice.num_ref_idx_l0_active_minus1 + 1U) << XE_VCMD_SLICE_L0_SHIFT;

	/* The deblocking offsets (4-bit signed), the QP, the CABAC table and the deblocking mode (only with the control in the set). */
	deblocking = 0U;
	if ((enc->pps->flags & XE_VIDEO_PPS_DEBLOCKING_CONTROL) != 0U)
		deblocking = enc->slice.disable_deblocking_filter_idc & XE_VDENC_SLICE_TWO_BITS;
	dw[3] = ((uint32_t)enc->slice.slice_alpha_c0_offset_div2 & XE_VCMD_SLICE_OFFSET_MASK) |
	    (((uint32_t)enc->slice.slice_beta_offset_div2 & XE_VCMD_SLICE_OFFSET_MASK) << XE_VCMD_SLICE_BETA_SHIFT) |
	    (((uint32_t)enc->slice.qp & XE_VCMD_SLICE_QP_MASK) << XE_VCMD_SLICE_QP_SHIFT) |
	    ((enc->slice.cabac_init_idc & XE_VDENC_SLICE_TWO_BITS) << XE_VCMD_SLICE_CABAC_INIT_SHIFT) |
	    (deblocking << XE_VCMD_SLICE_DEBLOCKING_SHIFT);

	/* The slice starts at the picture's start (dword 4 is 0) and the next one at the picture's end. */
	dw[5] = (((enc->height / XE_VDENC_MB_SIDE) & XE_VCMD_SLICE_POSITION_MASK) << XE_VCMD_SLICE_NEXT_VPOS_SHIFT);

	/* The header and data inserted, the last slice, and the rate control left loose. */
	dw[6] = XE_VCMD_SLICE_CABAC_ZERO_WORD |
	    XE_VCMD_SLICE_EMULATION_INSERT |
	    XE_VCMD_SLICE_DATA_INSERT |
	    XE_VCMD_SLICE_HEADER_INSERT |
	    XE_VCMD_SLICE_LAST |
	    XE_VCMD_SLICE_PANIC_CBP |
	    (XE_VCMD_SLICE_TRIGGER_LOOSE << XE_VCMD_SLICE_TRIGGER_SHIFT) |
	    XE_VCMD_SLICE_RESET_COUNTER;

	/* The roundings: the intra enabled, the inter's value unused. */
	dw[9] = (XE_VDENC_ROUND_INTRA << XE_VCMD_SLICE_ROUND_INTRA_SHIFT) |
	    XE_VCMD_SLICE_ROUND_INTRA_ENABLE |
	    (XE_VDENC_ROUND_INTER_I << XE_VCMD_SLICE_ROUND_INTER_SHIFT);

	/* Writes the command. */
	drv_xe_batch_words(batch, dw, XE_VCMD_MFX_AVC_SLICE_STATE_ENCODE_DWORDS);
}

/*
 * Writes the VDEnc slice state: the roundings of the intra and of the inter
 * macroblocks, the inter one by the frame type.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_vdenc_avc_slice_state).
 */
static void
vdenc_slice(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	uint32_t inter;

	/* The inter rounding: 3 for a P frame, 2 for an I frame. */
	inter = XE_VDENC_ROUND_INTER_I;
	if (enc->slice.slice_type == XE_VIDEO_SLICE_P)
		inter = XE_VDENC_ROUND_INTER_P;

	/* The header, the roundings (the inter one disabled) and the unused rest. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VDENC_AVC_SLICE_STATE, XE_VCMD_VDENC_AVC_SLICE_STATE_DWORDS));
	drv_xe_batch_emit(batch, XE_VDENC_ROUND_INTRA |
	    XE_VCMD_VDENC_SLICE_ROUND_INTRA_ENABLE |
	    (inter << XE_VCMD_VDENC_SLICE_ROUND_INTER_SHIFT));
	vdenc_zeros(batch, 2U);
}

/*
 * Writes the slice header the PAK inserts before the slice data, as two
 * inserts.  The first is the leading zero byte of the start code: the
 * hardware writes it as one byte of 8 bits.  The second is the rest of the
 * header (the 3-byte start code, the NAL header and slice_header()) as the
 * last header of the slice, with the emulation prevention after its first
 * 4 bytes.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_h264_emit_slice_header: the zero byte first, then the header from its
 * second byte, the bits of its last dword); Intel media-driver
 * intel-media-26.3.5 media_softlet/agnostic/Xe2_M_plus/Xe2_LPM/hw/vdbox/
 * mhw_vdbox_mfx_hwcmd_xe2_lpm.h (MFX_PAK_INSERT_OBJECT_CMD, the control
 * dword).
 */
static void
vdenc_inserts(
	struct xe_gfx_batch *batch,
	const uint8_t *header,
	size_t bits)
{
	uint32_t rest;
	uint32_t words;
	uint32_t last;
	uint32_t index;
	uint32_t base;

	/* The first insert: one data dword holding the byte, all 8 bits of it used. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_MFX_PAK_INSERT_OBJECT, 3U));
	drv_xe_batch_emit(batch, 8U << XE_VCMD_PAK_INSERT_DATABITS_SHIFT);
	drv_xe_batch_emit(batch, 0U);

	/* The second insert's size: the bits after the first byte, in whole dwords, and the bits of the last. */
	rest = (uint32_t)bits - 8U;
	words = (rest + 31U) / 32U;
	last = rest & 31U;
	if (last == 0U)
		last = 32U;

	/* Its header and control dword: the last header, the emulation prevention (skipping the first 4 bytes), the slice header. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_MFX_PAK_INSERT_OBJECT, 2U + words));
	drv_xe_batch_emit(batch, XE_VCMD_PAK_INSERT_LAST_HEADER |
	    XE_VCMD_PAK_INSERT_EMULATION |
	    (4U << XE_VCMD_PAK_INSERT_SKIP_EMUL_SHIFT) |
	    (last << XE_VCMD_PAK_INSERT_DATABITS_SHIFT) |
	    XE_VCMD_PAK_INSERT_SLICE_HEADER);

	/* Its data: the header's bytes from the second, four to a dword from the low byte. */
	for (index = 0U; index < words; index++) {
		base = 1U + 4U * index;
		drv_xe_batch_emit(batch,
		    (uint32_t)header[base] |
		    ((uint32_t)header[base + 1U] << 8) |
		    ((uint32_t)header[base + 2U] << 16) |
		    ((uint32_t)header[base + 3U] << 24));
	}
}

/*
 * Writes the weights (no weighted prediction: every weight 1, no offset) and
 * the walker over the whole picture as its first and only slice.
 *
 * Values referenced: Mesa 26.3.1 src/intel/vulkan/genX_cmd_video_enc.c
 * (anv_vdenc_emit_weightsoffsets_state, anv_h264_emit_vdenc_walker_state).
 */
static void
vdenc_walk(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	/* The weights of the three forward references and the backward one. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VDENC_WEIGHTSOFFSETS_STATE, XE_VCMD_VDENC_WEIGHTSOFFSETS_STATE_DWORDS));
	drv_xe_batch_emit(batch, XE_VDENC_WEIGHT_ONE | (XE_VDENC_WEIGHT_ONE << XE_VCMD_VDENC_WEIGHTS_REF1_SHIFT));
	drv_xe_batch_emit(batch, XE_VDENC_WEIGHT_ONE | (XE_VDENC_WEIGHT_ONE << XE_VCMD_VDENC_WEIGHTS_BWD_SHIFT));
	vdenc_zeros(batch, XE_VCMD_VDENC_WEIGHTSOFFSETS_STATE_DWORDS - 3U);

	/* The walker: the first slice, ending at the picture's last row. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VDENC_WALKER_STATE, XE_VCMD_VDENC_WALKER_STATE_DWORDS));
	drv_xe_batch_emit(batch, XE_VCMD_VDENC_WALKER_FIRST_SLICE);
	drv_xe_batch_emit(batch, (enc->height / XE_VDENC_MB_SIDE) & XE_VCMD_VDENC_WALKER_NEXT_Y_MASK);
}

/*
 * Writes the end: a wait for the pipeline, the pipeline flush of the MFX
 * and the VDEnc, the video caches flushed, and the frame's byte count read
 * from the PAK's register into the feedback address.
 *
 * Values referenced: Intel media-driver intel-media-26.3.5
 * media_softlet/agnostic/common/codec/hal/enc/avc/packet/
 * encode_avc_vdenc_packet.cpp (AvcVdencPkt), media_softlet/agnostic/common/
 * hw/mhw_mi_impl.h (the relative register address) and Mesa 26.3.1
 * src/intel/vulkan/genX_cmd_video_enc.c (anv_vdenc_emit_vd_pipeline_flush).
 */
static void
vdenc_tail(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	/* Waits for the pipeline to be idle. */
	drv_xe_batch_emit(batch, XE_VCMD_MFX_WAIT | XE_VCMD_MFX_WAIT_SYNC);

	/* Flushes the MFX and the VDEnc and waits for the command parser. */
	drv_xe_batch_emit(batch, XE_VCMD_HEADER(XE_VCMD_VD_PIPELINE_FLUSH, XE_VCMD_VD_PIPELINE_FLUSH_DWORDS));
	drv_xe_batch_emit(batch, XE_VCMD_VD_PIPELINE_FLUSH_MFX_DONE |
	    XE_VCMD_VD_PIPELINE_FLUSH_VDENC_DONE |
	    XE_VCMD_VD_PARSER_DONE |
	    XE_VCMD_VD_PIPELINE_FLUSH_VDENC_COMMAND);

	/* Flushes the video caches. */
	drv_xe_batch_emit(batch, XE_VCMD_MI_FLUSH_DW | XE_VCMD_MI_FLUSH_DW_INVALIDATE);
	vdenc_zeros(batch, XE_VCMD_MI_FLUSH_DW_DWORDS - 1U);

	/* Stores the byte count register (read relative to the engine's registers) at the feedback address. */
	drv_xe_batch_emit(batch, XE_VCMD_MI_STORE_REGISTER_MEM | XE_VCMD_MI_SRM_MMIO_RELATIVE);
	drv_xe_batch_emit(batch, XE_VCMD_MFC_BITSTREAM_BYTECOUNT_FRAME);
	drv_xe_batch_emit(batch, (uint32_t)enc->feedback_addr);
	drv_xe_batch_emit(batch, (uint32_t)(enc->feedback_addr >> 32));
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
