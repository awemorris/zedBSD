/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numeric tables of the CELT layer's reading of the energy, the
 * time-frequency changes and the bit allocation.
 */

#ifndef LIBMEDIA_OPUS_CELT_TABLES_H
#define LIBMEDIA_OPUS_CELT_TABLES_H

#include "opus-celt-private.h"

/* The frame lengths, 2.5 to 20 ms. */
#define MEDIA_OPUS_CELT_SHIFTS	4U

/* The qualities of the static allocation table. */
#define MEDIA_OPUS_CELT_QUALITIES	11U

/* The pairs of the Laplace model of the coarse energy, one for each band. */
#define MEDIA_OPUS_CELT_LAPLACE		(2U * MEDIA_OPUS_BANDS)

/* The time prediction of the coarse energy and, for each frame length, the frequency prediction, in 32768ths. */
extern const unsigned short media_opus_celt_alpha[MEDIA_OPUS_CELT_SHIFTS];
extern const unsigned short media_opus_celt_beta[MEDIA_OPUS_CELT_SHIFTS];

/* The Laplace model: by frame length, intra or not, then two numbers for each band. */
extern const unsigned char media_opus_celt_laplace[MEDIA_OPUS_CELT_SHIFTS][2][MEDIA_OPUS_CELT_LAPLACE];

/* The most bits of each band, by frame length and number of channels. */
extern const unsigned char media_opus_celt_caps[2U * MEDIA_OPUS_CELT_SHIFTS][MEDIA_OPUS_BANDS];

/* The static allocation in 32nds of a bit for each bin, by band then quality. */
extern const unsigned char media_opus_celt_allocation[MEDIA_OPUS_BANDS][MEDIA_OPUS_CELT_QUALITIES];

/* The time-frequency change, by transient, frame length, tf_select and the band's choice. */
extern const signed char media_opus_celt_changes[2][MEDIA_OPUS_CELT_SHIFTS][2][2];

/* Eight times the base-2 logarithm of each band's width, rounded up. */
extern const unsigned char media_opus_celt_log_widths[MEDIA_OPUS_BANDS];

/* The bits in eighths that the intensity stereo band takes, by the number of bands. */
extern const unsigned char media_opus_celt_intensity_bits[MEDIA_OPUS_BANDS + 1U];

#endif
