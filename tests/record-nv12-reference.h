/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The NV12 picture a source should give, worked out on the CPU from the
 * colour formulas (BT.709, limited range), for checking the GPU pass of the
 * recording against it (record-nv12-host-test.c, record-bench.c).
 */

#ifndef RECORD_NV12_REFERENCE_H
#define RECORD_NV12_REFERENCE_H

#include <stddef.h>
#include <stdint.h>

/* The most one byte may differ from the computed value (the GPU rounds in float, and its filtering in fixed point). */
#define RECORD_NV12_TOLERANCE	2U

/* The picture read: rows of four byte pixels, in R G B A order, or B G R A when bgra is 1. */
struct record_nv12_picture {
	const uint8_t *pixels;
	size_t stride;
	uint32_t width;
	uint32_t height;
	int bgra;
};

/*
 * What a comparison found: the bytes past the tolerance, the largest
 * difference, and the plane, column and row of the first one past it.
 */
struct record_nv12_difference {
	uint64_t over;
	unsigned worst;
	unsigned plane;
	uint32_t column;
	uint32_t row;
};

void record_nv12_expected(const struct record_nv12_picture *picture, uint32_t coded_width, uint32_t coded_height, uint8_t *luma, uint8_t *chroma);
void record_nv12_compare(const uint8_t *seen, size_t pitch, const uint8_t *expected, uint32_t width, uint32_t rows, unsigned plane, struct record_nv12_difference *difference);

#endif
