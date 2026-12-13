/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MFX command builder of an H.264 decode.
 *
 * vk-video.c resolves a decode -- its parameter sets, its picture, its
 * references and the GPU addresses of everything the decoder reads and
 * writes -- into a struct xe_video_mfx_decode, and the builder writes the
 * Xe2 MFX commands of that one picture into a batch.  The builder reads
 * nothing else: it checks nothing the checks before it decided and
 * touches no object, so it can be run and compared on the host.
 *
 * The H.264 parameter sets the decode points to are the ones of
 * vk-video-h264.h.  The decoder's output and every reference picture are
 * Tile4 NV12 images (the only layout a video image has), so the builder has
 * no linear form.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_VIDEO_MFX_H
#define DRIVERS_GPU_XE_VK_VK_VIDEO_MFX_H

#include "vk-batch.h"
#include "vk-video-h264.h"

#include <stdint.h>

/* The most references a decode reads: the sixteen entries of the MFX DPB. */
#define XE_VIDEO_MFX_REFERENCES		16U

/* The row stores of a session, in their binding order. */
#define XE_VIDEO_MFX_ROW_STORES		4U

/*
 * The most dwords one decode writes: the commands before the slices (322
 * with four quantizer matrices), the closing flush (5) and at most eleven
 * a slice for 256 slices.
 */
#define XE_VIDEO_MFX_MAX_DWORDS		(327U + 256U * 11U)

/*
 * One reference picture of a decode, in the order of the decode's
 * pReferenceSlots[]: its DPB slot, its StdVideoDecodeH264ReferenceInfo and
 * the GPU addresses of its picture and of its slot's motion vectors.
 */
struct xe_video_mfx_reference {
	int32_t slot_index;
	uint32_t flags;
	uint32_t frame_num;
	int32_t poc[2];
	uint64_t picture;
	uint64_t motion;
};

/*
 * One picture to decode, resolved: what the MFX commands of the picture are
 * built from.  It lives on the stack of the decode; the sets it points to
 * are the parameters object's.
 */
struct xe_video_mfx_decode {
	/* The picture's sets and its StdVideoDecodeH264PictureInfo. */
	const struct xe_video_sps *sps;
	const struct xe_video_pps *pps;
	uint32_t picture_flags;
	uint32_t frame_num;
	int32_t poc[2];

	/*
	 * The output picture: its Tile4 NV12 image's address (the Y plane),
	 * extent, pitch and the rows of the Y plane (where the CbCr plane
	 * starts).
	 */
	uint64_t destination;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t chroma_rows;

	/* The session's four row stores and the motion vector buffer the picture writes. */
	uint64_t row_stores[XE_VIDEO_MFX_ROW_STORES];
	uint64_t motion_write;

	/*
	 * The bitstream: the 4 KiB page the decode's range starts in, the
	 * end of the buffer's bound range, and the bytes from the page to the
	 * range's start.
	 */
	uint64_t bitstream_base;
	uint64_t bitstream_end;
	uint32_t skew;

	/*
	 * The slices, as byte offsets from the range's start: where each one's
	 * NAL unit begins (after its start code) and where it ends.
	 */
	uint32_t slice_count;
	const uint32_t *slice_starts;
	const uint32_t *slice_ends;

	/* The references, in the decode's order. */
	uint32_t reference_count;
	struct xe_video_mfx_reference references[XE_VIDEO_MFX_REFERENCES];

	/* The MOCS value of every buffer the commands name. */
	uint32_t mocs;
};

/* The H.264 tables of vk-video-h264-tables.c. */
extern const uint8_t drv_xe_video_zigzag4[16];
extern const uint8_t drv_xe_video_zigzag8[64];
extern const uint8_t drv_xe_video_default4_intra[16];
extern const uint8_t drv_xe_video_default4_inter[16];
extern const uint8_t drv_xe_video_default8_intra[64];
extern const uint8_t drv_xe_video_default8_inter[64];

/*
 * Derives the six 4x4 and the two 8x8 scaling matrices a picture decodes
 * with from its sequence and picture sets (H.264 7.4.2.1.1, 7.4.2.2 and
 * Table 7-2, fall-back rules A and B).
 */
void drv_xe_video_mfx_matrices(const struct xe_video_sps *sps, const struct xe_video_pps *pps, struct xe_video_matrices *matrices);

/*
 * Writes the MFX commands of one picture into a batch.  The sets passed the
 * check below and the decode has one to 256 slices.  A batch without room
 * for the commands is marked overflowed (vk-batch.h) and nothing is written
 * past its capacity.
 */
void drv_xe_video_mfx_build(struct xe_gfx_batch *batch, const struct xe_video_mfx_decode *decode);

/*
 * Checks a picture's sets against what the decoder takes (Baseline, Main
 * and High, 8-bit 4:2:0 frames, at most 256 macroblocks a side and 36864 in
 * all): NULL when it takes them, otherwise why not.
 */
const char *drv_xe_video_mfx_check_sets(const struct xe_video_sps *sps, const struct xe_video_pps *pps);

#endif
