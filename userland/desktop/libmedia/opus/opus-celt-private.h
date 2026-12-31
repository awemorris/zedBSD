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

/* The overlap of two frames, the past output the post-filter reads, and the most bins of a band. */
#define MEDIA_OPUS_CELT_OVERLAP	120U
#define MEDIA_OPUS_CELT_HISTORY	1026U
#define MEDIA_OPUS_CELT_BINS	176U

/* The noise generator of the band shapes and anti-collapse: its multiplier and increment. */
#define MEDIA_OPUS_CELT_NOISE_STEP	1664525U
#define MEDIA_OPUS_CELT_NOISE_ADD	1013904223U

/* The transform's largest size: half the longest block. */
#define MEDIA_OPUS_CELT_POINTS	480U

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

/*
 * What the decoding of a frame's band shapes works in.  seed is the noise
 * generator's state, which anti-collapse goes on with.  coder, frame and
 * rest (the eighths of a bit that are left for the band) are the frame being
 * decoded.  shape holds each channel's unit vectors at their bins, norm the
 * copies that later bands fold from, masks the short blocks of each band that
 * got pulses.  The rest is scratch.
 */
struct media_opus_celt_bands {
	uint32_t seed;
	struct media_opus_range *coder;
	const struct media_opus_celt_frame *frame;
	int32_t rest;
	unsigned band;
	unsigned blocks;
	float shape[2][MEDIA_OPUS_CELT_LONG];
	float norm[2][MEDIA_OPUS_CELT_LONG];
	unsigned masks[2][MEDIA_OPUS_BANDS];
	float source[MEDIA_OPUS_CELT_BINS];
	float scratch[MEDIA_OPUS_CELT_BINS];
	int32_t pulses[MEDIA_OPUS_CELT_BINS];
};

/* The post-filter's parameters of one frame; a gain of 0 filters nothing. */
struct media_opus_celt_pitch {
	unsigned period;
	unsigned tapset;
	float gain;
};

/*
 * What the synthesis keeps of one output channel from frame to frame: the
 * second half of the last block's window, the post-filter's output (the past
 * MEDIA_OPUS_CELT_HISTORY samples, then room for the frame) and the
 * de-emphasis's last value.
 */
struct media_opus_celt_output {
	float overlap[MEDIA_OPUS_CELT_OVERLAP];
	float line[MEDIA_OPUS_CELT_HISTORY + MEDIA_OPUS_CELT_LONG];
	float deemphasis;
};

/* A complex number of the inverse transform. */
struct media_opus_celt_complex {
	float re;
	float im;
};

/* The scratch of the synthesis of one channel's frame. */
struct media_opus_celt_workspace {
	struct media_opus_celt_complex input[MEDIA_OPUS_CELT_POINTS];
	struct media_opus_celt_complex output[MEDIA_OPUS_CELT_POINTS];
	float transform[MEDIA_OPUS_CELT_LONG];
	float segment[MEDIA_OPUS_CELT_LONG + MEDIA_OPUS_CELT_OVERLAP];
	float sum[MEDIA_OPUS_CELT_LONG + MEDIA_OPUS_CELT_OVERLAP];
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

/* Builds the codebooks' tables once in the process.  Returns 0 or an errno value. */
int media_opus_celt_bands_prepare(void);

/* Decodes the shapes of every band of a frame whose head was read, into bands->shape and bands->masks. */
void media_opus_celt_decode_bands(struct media_opus_celt_bands *bands, struct media_opus_range *coder, const struct media_opus_celt_frame *frame);

/* Builds the transform's tables once in the process.  Returns 0 or an errno value. */
int media_opus_celt_synth_prepare(void);

/*
 * Turns one channel's 120 << shift coefficients into that many samples of the
 * channel (of the stereo output, two floats apart).  transient says that the
 * coefficients are 1 << shift short blocks, interleaved.  older, last and
 * current are the post-filter's parameters of the frame before the last, of
 * the last and of this frame.
 */
void media_opus_celt_synthesize(struct media_opus_celt_workspace *work, struct media_opus_celt_output *output, const float *coefficients, unsigned shift, int transient, const struct media_opus_celt_pitch *older, const struct media_opus_celt_pitch *last, const struct media_opus_celt_pitch *current, float *stereo);

#endif
