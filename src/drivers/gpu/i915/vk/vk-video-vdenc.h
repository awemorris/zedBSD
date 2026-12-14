/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Gen12 VDEnc + MFX command builder and H.264 RBSP header packer.
 *
 * vk-video.c resolves an encode operation into struct i915_video_vdenc_encode
 * and this module emits the Gen12 VDEnc + MFX batch commands and packs
 * Annex-B SPS/PPS and slice header bitstreams without touching kernel state
 * objects, so it can be built and verified on the host.
 */

#ifndef DRIVERS_GPU_I915_VK_VK_VIDEO_VDENC_H
#define DRIVERS_GPU_I915_VK_VK_VIDEO_VDENC_H

#include "vk-batch.h"
#include "vk-video-mfx.h"

#include <stddef.h>
#include <stdint.h>

/* Maximum dwords emitted for a single-slice H.264 VDEnc + MFX encode frame. */
#define I915_VIDEO_VDENC_MAX_DWORDS	1024U

/* Maximum packed Annex-B SPS or PPS byte length. */
#define I915_VIDEO_VDENC_PS_MAX_BYTES	256U

/* Maximum packed slice header byte length. */
#define I915_VIDEO_VDENC_SLICE_HDR_MAX	64U

/* Slice types as encoded in H.264 slice_header and MFX_AVC_SLICE_STATE. */
#define I915_VIDEO_SLICE_P		0U
#define I915_VIDEO_SLICE_I		2U

/*
 * The sizes of the regions of the encode scratch binding, in bytes.  The
 * streamout, MB status and VDEnc statistics regions are fixed; the intra row
 * store grows with the picture width (drv_i915_video_vdenc_scratch_layout).
 */
#define I915_VIDEO_VDENC_STREAMOUT_BYTES	4096U
#define I915_VIDEO_VDENC_MB_STATUS_BYTES	4096U
#define I915_VIDEO_VDENC_STATS_BYTES		4096U

/*
 * One reference picture of an encode, in the order of pReferenceSlots[].
 *
 * ds_picture is the address of the picture's 4x down-scaled surface (its
 * DPB slot's region of the scratch binding), 0 when the caller names none.
 */
struct i915_video_vdenc_reference {
	int32_t slot_index;
	uint32_t frame_num;
	int32_t poc;
	uint64_t picture;
	uint64_t ds_picture;
};

/*
 * The geometry of a picture's 4x down-scaled surface: its width and height
 * in samples (the height is also where the chroma plane starts), its pitch
 * in bytes and the size of one surface (luma and chroma) in bytes, rounded
 * up to 4 KiB.  It is the layout Mesa's anv gives the surface.
 */
struct i915_video_vdenc_ds_layout {
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t bytes;
};

/*
 * Where each region of the encode scratch binding starts.  The regions do
 * not overlap and all end within bytes.  The down-scaled surfaces of the
 * DPB slots follow the others, one ds_slice_bytes apart, slot 0 first.
 */
struct i915_video_vdenc_scratch {
	uint32_t streamout_offset;
	uint32_t mb_status_offset;
	uint32_t row_store_offset;
	uint32_t row_store_bytes;
	uint32_t stats_offset;
	uint32_t ds_offset;
	uint32_t ds_slice_bytes;
	uint32_t ds_slots;
	uint32_t bytes;
};

/*
 * Slice parameters of one H.264 encode slice.
 */
struct i915_video_vdenc_slice {
	uint32_t slice_type;
	uint32_t first_mb_in_slice;
	int32_t qp;
	uint32_t cabac_init_idc;
	uint32_t disable_deblocking_filter_idc;
	int32_t slice_alpha_c0_offset_div2;
	int32_t slice_beta_offset_div2;
	uint32_t num_ref_idx_l0_active_minus1;
	uint32_t l0_slot;
	uint32_t l0_frame_num;
	int32_t l0_poc;
};

/*
 * Resolved parameters for one H.264 frame encode on Gen12 VDEnc + MFX.
 */
struct i915_video_vdenc_encode {
	const struct i915_video_sps *sps;
	const struct i915_video_pps *pps;
	int is_idr;
	int is_reference;
	uint32_t frame_num;
	uint32_t idr_pic_id;
	int32_t poc;

	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t chroma_rows;

	uint64_t source;
	uint64_t reconstructed;
	uint64_t row_stores[I915_VIDEO_MFX_ROW_STORES];
	uint64_t vdenc_row_store;
	uint64_t streamin_buffer;
	uint64_t streamout_buffer;
	uint64_t mb_status_buffer;
	uint64_t vdenc_stats_buffer;
	uint64_t ds_recon_buffer;

	uint64_t bitstream_base;
	uint64_t bitstream_end;
	uint64_t feedback_addr;

	uint32_t reference_count;
	struct i915_video_vdenc_reference references[I915_VIDEO_MFX_REFERENCES];
	struct i915_video_vdenc_slice slice;

	uint32_t mocs;

	/* The register block of the video engine the batch runs on (0: VCS0's), for the byte count read. */
	uint32_t mmio_base;
};

void drv_i915_video_vdenc_ds_layout(uint32_t width, uint32_t height, struct i915_video_vdenc_ds_layout *ds);
void drv_i915_video_vdenc_scratch_layout(uint32_t width, uint32_t height, uint32_t slots, struct i915_video_vdenc_scratch *layout);
const char *drv_i915_video_vdenc_check_sets(const struct i915_video_sps *sps, const struct i915_video_pps *pps);
int drv_i915_video_vdenc_pack_sps(const struct i915_video_sps *sps, uint8_t *out, size_t cap, size_t *out_len);
int drv_i915_video_vdenc_pack_pps(const struct i915_video_pps *pps, uint8_t *out, size_t cap, size_t *out_len);
int drv_i915_video_vdenc_pack_slice_header(const struct i915_video_vdenc_encode *enc, uint8_t *out, size_t cap, size_t *out_bits);
void drv_i915_video_vdenc_build(struct i915_gfx_batch *batch, const struct i915_video_vdenc_encode *enc);

#endif
