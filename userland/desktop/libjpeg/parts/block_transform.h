/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turning one block of JPEG coefficients into samples.
 *
 * A block is 64 coefficients in natural order: the vertical frequency v and
 * the horizontal frequency u select element 8 * v + u.  Undoing the zigzag
 * order is the caller's work.
 *
 * Nothing here keeps state, allocates memory or fails, so any number of
 * threads may call these functions at once.
 */

#ifndef ZJPEG_BLOCK_TRANSFORM_H
#define ZJPEG_BLOCK_TRANSFORM_H

#include <stddef.h>
#include <stdint.h>

/* The number of coefficients, and of quantizer steps, in one block. */
#define ZJPEG_BLOCK_COEFFICIENTS 64

/*
 * Computes the 8 x 8 samples of one block.
 *
 * Input: `coefficient` and `quantizer` each point to 64 values in natural
 * order.  `sample` points to the top left sample and `stride` is the distance
 * in bytes from one row to the next; it may be negative.  No pointer may be
 * NULL, and `sample` does not overlap the inputs.
 *
 * Output: eight bytes in each of eight rows.  No other byte is written.
 *
 * The result is exact, not an approximation of the cosine transform.  With M
 * the matrix of integers, scaled by 8192, that block_transform.c holds, d the
 * products of coefficients and steps, and >> rounding down:
 *
 *	t[y][u] = (sum over v of M[y][v] * d[v][u] + 1024) >> 11
 *	o[y][x] = (sum over u of M[x][u] * t[y][u] + 131072) >> 18
 *
 * and the sample is o[y][x] + 128, limited to 0..255.  This holds for every
 * value the two input types can carry, so a damaged file cannot cause an
 * overflow.
 *
 * Reference: ITU-T T.81 (09/92) A.3.3 and A.3.4.
 */
void zjpeg_block_to_samples(const int16_t *coefficient, const uint16_t *quantizer, uint8_t *sample, ptrdiff_t stride);

/*
 * Computes the samples of one block at a half, a quarter or an eighth of its
 * size.
 *
 * Input: `size` is the number of samples on a side: 4, 2 or 1.  The other
 * arguments are those of zjpeg_block_to_samples().
 *
 * Output: `size` bytes in each of `size` rows.  For any other `size` nothing
 * is written.
 *
 * For 4 and 2 the result is the one of the same two passes, with a matrix that
 * adds up the neighbouring rows of M and with one or two more bits taken off
 * after each pass.  For 1 it is the rounded eighth of the DC coefficient.
 */
void zjpeg_block_to_reduced_samples(const int16_t *coefficient, const uint16_t *quantizer, int size, uint8_t *sample, ptrdiff_t stride);

#endif
