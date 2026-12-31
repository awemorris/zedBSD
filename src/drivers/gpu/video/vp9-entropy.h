/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VP9 frame contexts for a decoder that neither reads the compressed
 * header nor adapts the probabilities itself: the four contexts of a
 * session, the reading of each picture's compressed header into the
 * probabilities it is decoded with, and the adaptation from the decoder's
 * counts after it.
 *
 * It touches no hardware, calls nothing of the kernel, keeps no state of its
 * own and takes no memory, so a host test runs it.  The probabilities and
 * the counts are in the order of the specification's indices; the driver
 * moves them to and from its hardware's layout.
 */

#ifndef DRIVERS_GPU_VIDEO_VP9_ENTROPY_H
#define DRIVERS_GPU_VIDEO_VP9_ENTROPY_H

#include "vp9-picture.h"
#include "vp9-tables.h"

#include <stdbool.h>
#include <stdint.h>

#define DRV_GPU_VP9_CONTEXTS		4U

/* The transform mode that lets each block choose its size, and the three reference modes. */
#define DRV_GPU_VP9_TRANSFORM_SELECT	4U
#define DRV_GPU_VP9_REFERENCE_SINGLE	0U
#define DRV_GPU_VP9_REFERENCE_COMPOUND	1U
#define DRV_GPU_VP9_REFERENCE_SELECT	2U

/*
 * How often a decoder read each value of the syntax elements in one
 * picture.  The last index is the value, as the specification numbers it;
 * the others are the contexts of struct drv_gpu_vp9_probabilities.
 */
struct drv_gpu_vp9_counts {
	uint32_t transform8[2][2];
	uint32_t transform16[2][3];
	uint32_t transform32[2][4];
	uint32_t token[4][2][2][6][6][3];		/* zero, one, more than one */
	uint32_t more_coefficients[4][2][2][6][6][2];	/* no more, more */
	uint32_t skip[3][2];
	uint32_t inter_mode[7][4];			/* nearest, near, zero, new */
	uint32_t filter[4][3];				/* regular, smooth, sharp */
	uint32_t inter[4][2];
	uint32_t compound[5][2];
	uint32_t single_reference[5][2][2];
	uint32_t compound_reference[5][2];
	uint32_t y_mode[4][10];
	uint32_t uv_mode[10][10];
	uint32_t partition[16][4];
	uint32_t motion_joint[4];
	uint32_t motion_sign[2][2];
	uint32_t motion_class[2][11];
	uint32_t motion_class0[2][2];
	uint32_t motion_bits[2][10][2];
	uint32_t motion_class0_fraction[2][2][4];
	uint32_t motion_fraction[2][4];
	uint32_t motion_class0_high[2][2];
	uint32_t motion_high[2][2];
};

/* The frame contexts of a session.  Too large for the stack: the session holds it. */
struct drv_gpu_vp9_entropy {
	struct drv_gpu_vp9_probabilities contexts[DRV_GPU_VP9_CONTEXTS];
	uint32_t needs_reset;		/* the contexts hold nothing usable */
	uint32_t last_key;		/* the last picture decoded was a key frame */
};

/*
 * What one picture is decoded with, from drv_gpu_vp9_entropy_begin() until
 * its end; also held by the session.
 */
struct drv_gpu_vp9_entropy_frame {
	struct drv_gpu_vp9_probabilities probabilities;	/* the context with the header's changes */
	uint32_t context;		/* the context read and written */
	uint32_t transform_mode;	/* 0 only 4x4 to 3 up to 32x32, or DRV_GPU_VP9_TRANSFORM_SELECT */
	uint32_t reference_mode;	/* DRV_GPU_VP9_REFERENCE_* */
	uint32_t fixed_reference;	/* 1 last to 3 altref; 0 unless the picture may predict from two */
	uint32_t variable_reference[2];
};

/* Puts a session's contexts before its first picture. */
void drv_gpu_vp9_entropy_reset(struct drv_gpu_vp9_entropy *entropy);

/*
 * Prepares the contexts for an accepted picture and reads its compressed
 * header, of bytes bytes, into frame.  Returns 0, or EBADMSG for a header
 * that is not one; the caller then calls drv_gpu_vp9_entropy_lost().
 */
int drv_gpu_vp9_entropy_begin(struct drv_gpu_vp9_entropy *entropy, const struct drv_gpu_vp9_picture *picture, const uint8_t *header, uint32_t bytes, struct drv_gpu_vp9_entropy_frame *frame);

/*
 * Reports whether the end of the picture reads the counts, so that a
 * caller need not fetch them for one that does not.
 */
bool drv_gpu_vp9_entropy_adapts(const struct drv_gpu_vp9_picture *picture);

/* Leaves the contexts for the next picture, after a successful decode; counts may be NULL when they are not read. */
void drv_gpu_vp9_entropy_end(struct drv_gpu_vp9_entropy *entropy, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_entropy_frame *frame, const struct drv_gpu_vp9_counts *counts);

/* Records that a picture was skipped or failed. */
void drv_gpu_vp9_entropy_lost(struct drv_gpu_vp9_entropy *entropy);

#endif
