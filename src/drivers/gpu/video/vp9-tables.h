/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fixed tables of VP9 that the GPU drivers share: the probabilities the
 * frame contexts start from and those of key frames, and the quantizers of
 * eight-bit samples.
 *
 * The values are in the order of the specification's indices.  No decoder
 * takes them in this layout; each driver places them as its hardware reads
 * them.
 */

#ifndef DRIVERS_GPU_VIDEO_VP9_TABLES_H
#define DRIVERS_GPU_VIDEO_VP9_TABLES_H

#include <stdint.h>

/*
 * The probabilities a VP9 frame context starts from.  The members follow
 * the specification's own order of indices, not the memory of any decoder.
 */
struct drv_gpu_vp9_probabilities {
	/* The transform size, of blocks whose largest is 8x8, 16x16 and 32x32. */
	uint8_t transform8[2][1];
	uint8_t transform16[2][2];
	uint8_t transform32[2][3];

	/* The coefficients: [transform size][luma, chroma][intra, inter][band][context][node]; band 0 has three contexts, the rest of its rows are zero. */
	uint8_t coefficient[4][2][2][6][6][3];

	/* The block's modes. */
	uint8_t skip[3];
	uint8_t inter_mode[7][3];
	uint8_t filter[4][2];
	uint8_t inter[4];
	uint8_t compound[5];
	uint8_t single_reference[5][2];
	uint8_t compound_reference[5];
	uint8_t y_mode[4][9];
	uint8_t uv_mode[10][9];
	uint8_t partition[16][3];

	/* The motion vectors, vertical component first. */
	uint8_t motion_joint[3];
	uint8_t motion_sign[2];
	uint8_t motion_class[2][10];
	uint8_t motion_class0[2];
	uint8_t motion_bits[2][10];
	uint8_t motion_class0_fraction[2][2][3];
	uint8_t motion_fraction[2][3];
	uint8_t motion_class0_high[2];
	uint8_t motion_high[2];
};

/* The fixed probabilities of a key or intra-only frame's modes. */
struct drv_gpu_vp9_key_probabilities {
	uint8_t y_mode[10][10][9];	/* [mode above][mode to the left] */
	uint8_t uv_mode[10][9];
	uint8_t partition[16][3];
};

extern const struct drv_gpu_vp9_probabilities drv_gpu_vp9_default_probabilities;
extern const struct drv_gpu_vp9_key_probabilities drv_gpu_vp9_key_probabilities;

/* The quantizers of eight-bit samples, by index. */
extern const uint16_t drv_gpu_vp9_dc_quantizer8[256];
extern const uint16_t drv_gpu_vp9_ac_quantizer8[256];

#endif
