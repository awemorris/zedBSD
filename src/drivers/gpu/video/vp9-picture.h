/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The part of a VP9 decode that every GPU driver does the same way: the
 * picture information read from libvulkan's wire, the check of what the
 * application may have put there, the record of the DPB slots, and the
 * numbers the decoders compute from the picture.
 *
 * It touches no hardware, calls nothing of the kernel but the wire reader,
 * keeps no state and takes no memory, so a host test runs it.
 *
 * The values come from the application.  A driver gives a picture to its
 * decoder only after drv_gpu_vp9_picture_check() has accepted it: the check
 * is what keeps the decoder inside the images and the bitstream range,
 * whatever the application wrote.
 */

#ifndef DRIVERS_GPU_VIDEO_VP9_PICTURE_H
#define DRIVERS_GPU_VIDEO_VP9_PICTURE_H

#include <stdint.h>

struct i915_wire_reader;

/* What the arrays below are sized by. */
#define DRV_GPU_VP9_SLOTS		16U	/* the DPB slots a session has at most */
#define DRV_GPU_VP9_REFERENCES		3U	/* last, golden, altref */
#define DRV_GPU_VP9_SEGMENTS		8U
#define DRV_GPU_VP9_FEATURES		4U

/* The features of a segment, by index; segment_enabled has a bit for each. */
#define DRV_GPU_VP9_FEATURE_QUANTIZER	0U
#define DRV_GPU_VP9_FEATURE_FILTER	1U
#define DRV_GPU_VP9_FEATURE_REFERENCE	2U
#define DRV_GPU_VP9_FEATURE_SKIP	3U

/* The picture's flags.  Bits 0 to 7 are the picture information's own, in its declared order. */
#define DRV_GPU_VP9_ERROR_RESILIENT	(1U << 0)
#define DRV_GPU_VP9_INTRA_ONLY		(1U << 1)
#define DRV_GPU_VP9_HIGH_PRECISION	(1U << 2)
#define DRV_GPU_VP9_REFRESH_CONTEXT	(1U << 3)
#define DRV_GPU_VP9_PARALLEL		(1U << 4)
#define DRV_GPU_VP9_SEGMENTATION	(1U << 5)
#define DRV_GPU_VP9_SHOW		(1U << 6)
#define DRV_GPU_VP9_PREVIOUS_MOTION	(1U << 7)
#define DRV_GPU_VP9_KEY			(1U << 8)
#define DRV_GPU_VP9_HAS_COLOR		(1U << 9)
#define DRV_GPU_VP9_HAS_FILTER		(1U << 10)
#define DRV_GPU_VP9_HAS_SEGMENTS	(1U << 11)
#define DRV_GPU_VP9_FILTER_DELTA	(1U << 12)
#define DRV_GPU_VP9_FILTER_DELTA_UPDATE	(1U << 13)
#define DRV_GPU_VP9_SEGMENT_MAP		(1U << 14)
#define DRV_GPU_VP9_SEGMENT_TEMPORAL	(1U << 15)
#define DRV_GPU_VP9_SEGMENT_DATA	(1U << 16)
#define DRV_GPU_VP9_SEGMENT_ABSOLUTE	(1U << 17)

/*
 * What a session knows of the picture in one of its DPB slots.
 *
 * The session keeps one per slot and updates it after each successful
 * decode with drv_gpu_vp9_slots_done().
 */
struct drv_gpu_vp9_slot {
	uint32_t valid;
	uint32_t width;			/* the extent it was decoded with */
	uint32_t height;
};

/*
 * One of the three references a picture predicts from, as the decode
 * command and the bound images name it.
 */
struct drv_gpu_vp9_reference {
	int32_t slot;			/* the DPB slot */
	uint32_t width;			/* the extent the command names */
	uint32_t height;
	uint32_t image_width;		/* the bound image's own extent */
	uint32_t image_height;
};

/*
 * The picture of one VP9 decode command.
 *
 * drv_gpu_vp9_picture_read() clears the whole record and reads the picture
 * information.  It leaves width, height, image_width, image_height, setup,
 * range_bytes and everything of reference[] but the slot zero: the driver
 * fills them from the decode command and its own images before the check.
 */
struct drv_gpu_vp9_picture {
	uint32_t width;			/* the frame's extent */
	uint32_t height;
	uint32_t image_width;		/* the output image's own extent */
	uint32_t image_height;
	int32_t setup;			/* the DPB slot the picture goes into */
	uint32_t range_bytes;		/* the whole bitstream range */

	uint32_t flags;			/* DRV_GPU_VP9_* */
	uint32_t profile;
	uint32_t bit_depth;
	uint32_t subsampling_x;
	uint32_t subsampling_y;
	uint32_t context;		/* the frame context the header names */
	uint32_t reset_context;
	uint32_t refresh;		/* a bit for each of the eight reference names */
	uint32_t sign_bias;		/* bits 1 to 3: last, golden and altref */
	uint32_t filter;		/* 0 regular, 1 smooth, 2 sharp, 3 bilinear, 4 switchable */
	uint32_t quantizer;
	int32_t delta_y_dc;
	int32_t delta_uv_dc;
	int32_t delta_uv_ac;
	uint32_t tile_columns_log2;
	uint32_t tile_rows_log2;
	uint32_t loop_level;
	uint32_t loop_sharpness;
	int32_t loop_reference[4];	/* intra, last, golden, altref */
	int32_t loop_mode[2];
	uint8_t tree_probability[7];
	uint8_t prediction_probability[3];
	uint32_t segment_enabled[DRV_GPU_VP9_SEGMENTS];
	int32_t segment_value[DRV_GPU_VP9_SEGMENTS][DRV_GPU_VP9_FEATURES];
	struct drv_gpu_vp9_reference reference[DRV_GPU_VP9_REFERENCES];
	uint32_t header_offset;		/* the uncompressed header, in the range */
	uint32_t compressed_offset;
	uint32_t tiles_offset;
};

/*
 * What the video session allows, against which a picture is checked.
 *
 * The driver makes it from the session it created; none of it comes from
 * the application's decode command.
 */
struct drv_gpu_vp9_limits {
	uint32_t min_width;
	uint32_t min_height;
	uint32_t session_width;		/* the session's greatest extent */
	uint32_t session_height;
	uint32_t slots;			/* the session's DPB slots, at most DRV_GPU_VP9_SLOTS */
};

/*
 * Reads the picture information's own fields, after its sType and chain.
 *
 * Returns 0, or EBADMSG for a wire that is short or holds a value no
 * libvulkan sends.
 */
int drv_gpu_vp9_picture_read(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);

/*
 * Checks a filled picture against the session and its DPB slots.
 *
 * slots has limits->slots entries.  Returns NULL, or the reason the picture
 * cannot be decoded.  An accepted picture may have two values corrected: a
 * reference of a size that cannot be scaled is replaced by the first one
 * that can, and an intra picture's segment reference values become intra.
 * A refused picture is left as it was.  On a key or intra-only picture the
 * references are not checked, and the driver must not use them.
 */
const char *drv_gpu_vp9_picture_check(struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_limits *limits, const struct drv_gpu_vp9_slot *slots);

/*
 * Records the picture in the slot it was decoded into; called after a
 * successful decode of a picture the check accepted.
 */
void drv_gpu_vp9_slots_done(struct drv_gpu_vp9_slot *slots, const struct drv_gpu_vp9_picture *picture);

/* Reports the quantizer index of one segment (0 to 255). */
uint32_t drv_gpu_vp9_segment_quantizer(const struct drv_gpu_vp9_picture *picture, unsigned segment);

/* Reports the loop filter level (0 to 63) of a segment, a reference (0 intra to 3 altref) and a mode (0 or 1). */
uint32_t drv_gpu_vp9_loop_level(const struct drv_gpu_vp9_picture *picture, unsigned segment, unsigned reference, unsigned mode);

/* Reports the fixed-point factor, with 14 fraction bits, from a frame's side to its reference's. */
uint32_t drv_gpu_vp9_scale(uint32_t reference_side, uint32_t side);

#endif
