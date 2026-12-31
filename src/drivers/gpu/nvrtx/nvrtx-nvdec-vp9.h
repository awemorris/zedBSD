/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables the video decoder (NVDEC) of the nvrtx driver reads and
 * returns for one VP9 picture, and what a session carries from one picture
 * to the next.
 *
 * The parts here touch no hardware and take no memory (a host test runs
 * them).  They check no range: they take only values that
 * drv_gpu_vp9_picture_check() has accepted and the caller has sized the
 * buffers from.
 */

#ifndef DRIVERS_GPU_NVRTX_NVDEC_VP9_H
#define DRIVERS_GPU_NVRTX_NVDEC_VP9_H

#include <stdint.h>

#include "drivers/gpu/video/vp9-entropy.h"

/* The bytes of the picture structure, the probability table, the count table and the tile table. */
#define NVRTX_NVDEC_VP9_PIC_BYTES		256U
#define NVRTX_NVDEC_VP9_PROBABILITY_BYTES	3744U
#define NVRTX_NVDEC_VP9_COUNT_BYTES		13264U
#define NVRTX_NVDEC_VP9_TILE_BYTES		0x700U

/*
 * The sizes of a session's work buffers, from its greatest extent: the
 * filter buffer with the places of its second and third parts, and one of
 * the two motion buffers and of the two segment maps (multiples of 256).
 */
struct nvrtx_nvdec_vp9_buffers {
	uint32_t filter;
	uint32_t control_at;
	uint32_t above_at;
	uint32_t motion;
	uint32_t map;
};

/*
 * What a session carries from one picture to the next.  Too large for the
 * stack: the session holds it.
 */
struct nvrtx_nvdec_vp9 {
	struct drv_gpu_vp9_slot slots[DRV_GPU_VP9_SLOTS];
	struct drv_gpu_vp9_entropy entropy;
	uint32_t last_width;		/* the last picture's extent; 0 after a failure */
	uint32_t last_height;
	uint32_t motion;		/* the motion buffer the next picture writes, 0 or 1 */
	uint32_t map;			/* the segment map the next picture writes, 0 or 1 */
};

/* What the state makes of one picture. */
struct nvrtx_nvdec_vp9_plan {
	uint32_t motion_write;		/* the read ones are the others */
	uint32_t map_write;
	uint32_t clear_map;		/* the map that is read must be cleared before the decode */
	uint32_t previous_key;
	uint32_t resized;
	uint32_t previous_motion;
};

/* What the picture structure is made from; the references' pitches are not read for an intra picture. */
struct nvrtx_nvdec_vp9_decode {
	const struct drv_gpu_vp9_picture *picture;
	const struct drv_gpu_vp9_entropy_frame *entropy;
	const struct nvrtx_nvdec_vp9_plan *plan;
	const struct nvrtx_nvdec_vp9_buffers *buffers;
	uint32_t stream_bytes;		/* of the tiles alone */
	uint32_t pitch;			/* the row bytes of both planes, at most 65535 */
	uint32_t reference_pitch[DRV_GPU_VP9_REFERENCES];
};

void nvrtx_nvdec_vp9_buffer_sizes(uint32_t width, uint32_t height, struct nvrtx_nvdec_vp9_buffers *buffers);

/* The state: at the session's start and reset, before a picture (changes nothing), after a decoded one, after a failed one. */
void nvrtx_nvdec_vp9_reset(struct nvrtx_nvdec_vp9 *state);
void nvrtx_nvdec_vp9_plan(const struct nvrtx_nvdec_vp9 *state, const struct drv_gpu_vp9_picture *picture, struct nvrtx_nvdec_vp9_plan *plan);
void nvrtx_nvdec_vp9_done(struct nvrtx_nvdec_vp9 *state, const struct drv_gpu_vp9_picture *picture);
void nvrtx_nvdec_vp9_lost(struct nvrtx_nvdec_vp9 *state, int32_t setup);

/* The tables the decoder reads, each written whole, and the one it returns. */
void nvrtx_nvdec_vp9_pic(uint8_t *pic, const struct nvrtx_nvdec_vp9_decode *decode);
void nvrtx_nvdec_vp9_probabilities(uint8_t *table, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_probabilities *probabilities);
void nvrtx_nvdec_vp9_tiles(uint8_t *table, const struct drv_gpu_vp9_picture *picture);
void nvrtx_nvdec_vp9_counts(const uint8_t *table, struct drv_gpu_vp9_counts *counts);

#endif
