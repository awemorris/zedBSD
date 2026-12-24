/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AArch64 NEON rows of the CPU scaler of video pictures (picture.c) and
 * of the copy of decoded chroma into a picture, and the condition under which
 * a build has them.
 *
 * MEDIA_PICTURE_NEON is defined when the build targets little-endian AArch64
 * with NEON and the compiler's <arm_neon.h> can be found; a build that hides
 * that header (-nostdinc without the compiler's own include directory) has
 * the C code alone.  Without MEDIA_PICTURE_NEON none of these exist.
 *
 * Each function does the leading whole groups of a row and returns how far it
 * got; the C code finishes the row.  Each gives exactly the bytes the C code
 * gives, and reads and writes only what the C code reads and writes for the
 * samples it does.
 */

#ifndef LIBMEDIA_PICTURE_NEON_H
#define LIBMEDIA_PICTURE_NEON_H

#include <stdint.h>

#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(__ARM_BIG_ENDIAN) && defined(__has_include)
#if __has_include(<arm_neon.h>)
#define MEDIA_PICTURE_NEON 1
#endif
#endif

#ifdef MEDIA_PICTURE_NEON

/*
 * The colour contributions of one colour space and range as factors, in the
 * order of the five tables of picture.c: luma, red from Cr, green from Cb,
 * green from Cr and blue from Cb.
 *
 * The table entry of a sample less its zero point, n, is
 * n * whole + (n * fraction) / 65536 with the division truncated toward zero;
 * the two green factors are magnitudes, whose entries are subtracted.
 * luma_offset is the zero point of the luma samples (the chroma samples have
 * 128).
 */
struct media_picture_factors {
	int32_t luma_offset;
	int32_t whole[5];
	int32_t fraction[5];
};

uint32_t media_picture_neon_convert_row(const struct media_picture_factors *factors, const uint8_t *luma, const uint8_t *chroma, uint32_t width, uint32_t *pixels);
uint32_t media_picture_neon_blend_row(const uint32_t *top_row, const uint32_t *bottom_row, const unsigned *indices, const unsigned *fractions, unsigned fraction, uint32_t width, uint32_t *pixels);
uint32_t media_picture_neon_interleave_row(const uint8_t *cb, const uint8_t *cr, uint32_t width, uint8_t *pairs);

#endif

#endif
