/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AArch64 NEON entries of the table of sample operations of the
 * software H.264 decoder (h264sw-dsp.h), and the condition under which a
 * build has them.
 *
 * H264SW_DSP_NEON is defined when the build targets AArch64 with NEON and
 * the compiler's <arm_neon.h> can be found; a build that hides that header
 * (-nostdinc without the compiler's own include directory) has the C code
 * alone.  Without H264SW_DSP_NEON the NEON entries do not exist.
 */

#ifndef LIBMEDIA_H264SW_DSP_NEON_H
#define LIBMEDIA_H264SW_DSP_NEON_H

#include "h264sw-dsp.h"

#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__has_include)
#if __has_include(<arm_neon.h>)
#define H264SW_DSP_NEON 1
#endif
#endif

#ifdef H264SW_DSP_NEON

/*
 * The NEON entries of luma_inside, chroma_inside, average, single and
 * bipred.  Each gives the same samples as the C entry and takes what the
 * contract of h264sw-dsp.h allows.  None reads outside the range the C
 * entry reads.
 */
void h264sw_neon_luma_inside(const uint8_t *src, size_t src_stride, unsigned position, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
void h264sw_neon_chroma_inside(const uint8_t *src, size_t src_stride, const int *weight, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
void h264sw_neon_average(const uint8_t *p0, const uint8_t *p1, size_t p_stride, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
void h264sw_neon_single(const uint8_t *source, size_t source_stride, int weight, int offset, unsigned log_wd, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
void h264sw_neon_bipred(const struct h264sw_weight_factors *factors, const uint8_t *p0, const uint8_t *p1, size_t p_stride, unsigned width, unsigned height, uint8_t *out, size_t out_stride);

/*
 * The NEON entries of residual4x4 and residual8x8.  Each gives the same
 * samples as the C entry and takes what the contract of h264sw-dsp.h
 * allows.  Each reads and writes only the samples of its block.
 */
void h264sw_neon_residual4x4(const int16_t *coeffs, int dc_present, int32_t dc, const int32_t *scale, int qp, uint8_t *dst, size_t stride);
void h264sw_neon_residual8x8(const int16_t *coeffs, const int32_t *scale, int qp, uint8_t *dst, size_t stride);

/*
 * The NEON entries of luma_edge_across, luma_edge_down, chroma_edge_across
 * and chroma_edge_down.  Each gives the same samples as the C entry and
 * takes what the contract of h264sw-dsp.h allows.  None reads outside the
 * samples that contract names.
 */
void h264sw_neon_luma_edge_across(uint8_t *q0, size_t stride, const struct h264sw_dsp_edge *edge);
void h264sw_neon_luma_edge_down(uint8_t *q0, size_t stride, const struct h264sw_dsp_edge *edge);
void h264sw_neon_chroma_edge_across(uint8_t *cb, uint8_t *cr, size_t cb_stride, size_t cr_stride, const struct h264sw_dsp_chroma_edge *edge);
void h264sw_neon_chroma_edge_down(uint8_t *cb, uint8_t *cr, size_t cb_stride, size_t cr_stride, const struct h264sw_dsp_chroma_edge *edge);

#endif

#endif
