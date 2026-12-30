/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The residual blocks of the software H.264 encoder: the 4x4 integer
 * transform, the DC transforms of Intra16x16 and chroma, the quantization and
 * its inverse, and the CAVLC coding of a block (ITU-T H.264 (08/2021) 8.5 and
 * 9.2).  Blocks are 16 values in raster order unless said otherwise.
 */

#ifndef LIBMEDIA_H264ENC_RESIDUAL_H
#define LIBMEDIA_H264ENC_RESIDUAL_H

#include "h264enc-bits.h"

#include <stdint.h>

/*
 * Makes the coeff_token tables, once in the process.  An encoder calls it
 * before it codes a block.
 */
void h264enc_residual_init(void);

/*
 * Writes one residual block with CAVLC (residual_block_cavlc, 7.3.5.3.2).
 *
 * count is maxNumCoeff: 16 (a 4x4 block or Intra16x16DCLevel), 15 (an AC
 * block, whose DC is coded elsewhere) or 4 (the chroma DC of 4:2:0, in its
 * own order).  context is nC, or -1 for the chroma DC.  *nonzero receives
 * TotalCoeff.
 */
void h264enc_block(struct h264enc_bits *bits, const int16_t *coefficients, unsigned count, int context, uint8_t *nonzero);

/* The forward 4x4 integer transform of residual samples. */
void h264enc_forward(const int16_t *samples, int16_t *coefficients);

/* The inverse 4x4 integer transform, rounded back to samples (8.5.12.2). */
void h264enc_inverse(const int16_t *coefficients, int16_t *samples);

/*
 * Quantizes a transformed block in place with quantizer qp, as intra or
 * inter; skip_dc leaves the first value, coded elsewhere.  Returns 1 when a
 * value it quantized is not 0, else 0.
 */
unsigned h264enc_quantize(int16_t *block, uint32_t qp, int intra, int skip_dc);

/* Scales a quantized block back in place (8.5.12.1); skip_dc leaves the first value. */
void h264enc_dequantize(int16_t *block, uint32_t qp, int skip_dc);

/* The 4x4 Hadamard transform of the sixteen luma DC values, halved. */
void h264enc_hadamard(const int16_t *samples, int16_t *coefficients);

/* The inverse 4x4 Hadamard transform of the luma DC values (8.5.10). */
void h264enc_hadamard_inverse(const int16_t *coefficients, int16_t *samples);

/* Quantizes count DC values in place with quantizer qp. */
void h264enc_quantize_dc(int16_t *block, unsigned count, uint32_t qp);

/*
 * Scales count DC values back in place: those of chroma (8.5.11) when
 * chroma is not 0, else those of luma (8.5.10).
 */
void h264enc_dequantize_dc(int16_t *block, unsigned count, uint32_t qp, int chroma);

#endif
