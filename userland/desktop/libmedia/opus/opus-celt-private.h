/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CELT layer of Opus, inside the decoder (RFC 6716 4.3): the frame's
 * description, which the reading of the energy, the time-frequency changes
 * and the bit allocation fills and the decoding of the band shapes uses.
 * The allocation is not sent; the decoder computes it from the frame's size
 * and a few symbols, and it has to match the encoder's to the bit.
 */

#ifndef LIBMEDIA_OPUS_CELT_PRIVATE_H
#define LIBMEDIA_OPUS_CELT_PRIVATE_H

#include "opus-range.h"

#include <stddef.h>
#include <stdint.h>

/* The bands of a frame, and the longest frame of a channel in samples. */
#define MEDIA_OPUS_BANDS	21U
#define MEDIA_OPUS_CELT_LONG	960U

/*
 * A CELT frame: what the caller asks for, then what its first symbols say.
 *
 * The caller fills size (the frame's bytes), shift (the frame is 120 << shift
 * samples), channels (1 or 2), start and end (the bands coded).  The head
 * fills everything else: silence, the post-filter's period, tapset and gain
 * (15, 0 and 0 when none is coded), the transient and spread flags, the
 * anti-collapse reserve (0 or 8 eighths of a bit), then per band the
 * time-frequency change, the shape bits in eighths of a bit, the fine energy
 * bits and the priority of the last bits, and the number of bands coded, the
 * first intensity stereo band, dual stereo and the eighths of a bit left over.
 */
struct media_opus_celt_frame {
	size_t size;
	unsigned shift;
	unsigned channels;
	unsigned start;
	unsigned end;
	int silence;
	unsigned period;
	unsigned tapset;
	float gain;
	int transient;
	unsigned spread;
	int32_t reserve;
	int tf[MEDIA_OPUS_BANDS];
	int32_t bits[MEDIA_OPUS_BANDS];
	int fine[MEDIA_OPUS_BANDS];
	int priority[MEDIA_OPUS_BANDS];
	unsigned coded;
	unsigned intensity;
	int dual;
	int32_t balance;
};

/* The band edges at 2.5 ms, 22 of them. */
extern const unsigned char media_opus_celt_edges[MEDIA_OPUS_BANDS + 1U];

/* The mean energy of each band in sixteenths of a base-2 logarithm. */
extern const signed char media_opus_celt_means[MEDIA_OPUS_BANDS];

/*
 * Reads a frame's symbols up to the band shapes: silence, post-filter,
 * transient, the coarse energy, the time-frequency changes, spread, the
 * boosts and trim, the allocation and the fine energy.  energy holds the
 * last frame's log2 band energies of the two channels and is updated.
 */
void media_opus_celt_read_head(struct media_opus_range *coder, struct media_opus_celt_frame *frame, float energy[2][MEDIA_OPUS_BANDS]);

/* Spends the bits left after the shapes on one more bit of energy, after the band shapes were read. */
void media_opus_celt_read_tail(struct media_opus_range *coder, const struct media_opus_celt_frame *frame, float energy[2][MEDIA_OPUS_BANDS]);

#endif
