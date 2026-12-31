/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the SILK layer of Opus share: the values that reading a
 * frame's symbols gives to its synthesis (opus-silk-read.c), the parts of
 * the reading that make the numbers of a frame from its indices
 * (opus-silk-lpc.c), the filters that make the sound of a frame
 * (opus-silk-synth.c) and the conversion to 48 kHz
 * (opus-silk-resample.c).  The numbers of a frame and its sound are exact
 * integer arithmetic with fixed widths.
 */

#ifndef LIBMEDIA_OPUS_SILK_PRIVATE_H
#define LIBMEDIA_OPUS_SILK_PRIVATE_H

#include "opus-range.h"

/* The most subframes of a 20 ms frame, and the most samples of one at 16 kHz. */
#define MEDIA_OPUS_SILK_SUBFRAMES	4U
#define MEDIA_OPUS_SILK_SAMPLES		320U

/* The order of the LPC filter of NB and MB, and of WB (the most). */
#define MEDIA_OPUS_SILK_ORDER_NARROW	10U
#define MEDIA_OPUS_SILK_ORDER_WIDE	16U

/* The taps of the LTP filter. */
#define MEDIA_OPUS_SILK_TAPS		5U

/* The most intervals of 10 or 20 ms in one Opus frame, and channels. */
#define MEDIA_OPUS_SILK_INTERVALS	3U
#define MEDIA_OPUS_SILK_CHANNELS	2U

/*
 * The samples of past output that the LTP filter may look back over: the
 * largest lag, two taps and the LPC order (306 at WB), and a little more.
 */
#define MEDIA_OPUS_SILK_PAST		320U

/* The longest delay line before the conversion to 48 kHz (at 16 kHz). */
#define MEDIA_OPUS_SILK_DELAY		7U

/* The stages of each all-pass filter, and the samples the interpolator looks back over. */
#define MEDIA_OPUS_SILK_STAGES		3U
#define MEDIA_OPUS_SILK_TAIL		8U

/*
 * One 10 or 20 ms frame of one channel, with every number that the synthesis
 * needs.  coded is 0 for a side channel frame that was not coded; the other
 * members then mean nothing.  gain is Q16, lpc Q12 (lpc[0] for the first two
 * subframes of a 20 ms frame and lpc[1] for the others; both are the same
 * when interpolated is 0), lag samples at the internal rate, ltp Q7,
 * ltp_scale Q14 and excitation Q23.  weight of the stereo prediction is in
 * the layer.  For an unvoiced or inactive frame lag and ltp are 0.
 */
struct media_opus_silk_frame {
	int coded;
	int voiced;
	unsigned subframes;
	int32_t gain[MEDIA_OPUS_SILK_SUBFRAMES];
	int16_t lpc[2][MEDIA_OPUS_SILK_ORDER_WIDE];
	int interpolated;
	int lag[MEDIA_OPUS_SILK_SUBFRAMES];
	int8_t ltp[MEDIA_OPUS_SILK_SUBFRAMES][MEDIA_OPUS_SILK_TAPS];
	int32_t ltp_scale;
	int32_t excitation[MEDIA_OPUS_SILK_SAMPLES];
};

/*
 * What reading a frame needs of the channel's earlier frames: the gain index,
 * the primary pitch lag (not clamped), whether the frame was voiced, the LSFs
 * of the last frame, and first, set after a reset until a frame is read.
 */
struct media_opus_silk_history {
	int gain;
	int lag;
	int voiced;
	int first;
	int16_t lsf[MEDIA_OPUS_SILK_ORDER_WIDE];
};

/*
 * A whole Opus frame's SILK layer: up to three intervals of up to two
 * channels, mid then side, and each interval's stereo weights w0 and w1 (Q13,
 * 0 for mono).
 */
struct media_opus_silk_layer {
	unsigned intervals;
	int32_t weight[MEDIA_OPUS_SILK_INTERVALS][2];
	struct media_opus_silk_frame frame[MEDIA_OPUS_SILK_INTERVALS][MEDIA_OPUS_SILK_CHANNELS];
};

/*
 * What a channel's synthesis keeps of the frames before.  All zero at the
 * start.
 */
struct media_opus_silk_synthesis {
	int16_t output[MEDIA_OPUS_SILK_PAST];		/* the output itself */
	int32_t filter[MEDIA_OPUS_SILK_ORDER_WIDE];	/* the LPC filter's values, divided by gain, Q14 */
	int32_t gain;					/* the last subframe's gain, Q16; 0 after a reset */
};

/*
 * The state of one channel's conversion to 48 kHz: the delay line before it,
 * the states of the two all-pass filters that double the rate, and the last
 * samples at that double rate.  All zero at the start.
 */
struct media_opus_silk_resampler {
	int16_t delay[MEDIA_OPUS_SILK_DELAY];
	int32_t stage[2][MEDIA_OPUS_SILK_STAGES];	/* Q10 */
	int16_t tail[MEDIA_OPUS_SILK_TAIL];
};

/* Puts a channel's history at its start, as after a reset of the decoder. */
void media_opus_silk_history_reset(struct media_opus_silk_history *history);

/*
 * Reads the SILK layer of one Opus frame: rate 8000, 12000 or 16000,
 * channels 1 or 2, milliseconds 10, 20, 40 or 60.  history holds one entry
 * a channel.  LBRR frames are read and dropped.  When the side channel is not
 * coded, its history is reset at once.  Damaged bytes give a layer of values
 * within their ranges.
 */
void media_opus_silk_read(struct media_opus_range *coder, unsigned rate, unsigned channels, unsigned milliseconds, struct media_opus_silk_history *history, struct media_opus_silk_layer *layer);

/* Gives the Q16 gain of a gain index, 0 to 63. */
int32_t media_opus_silk_gain(unsigned index);

/*
 * Makes the order (10 or 16) LSFs, Q15, from the first-stage index and the
 * second-stage indices, -10 to 10, and spaces them.
 */
void media_opus_silk_lsf(unsigned order, unsigned first, const int *second, int16_t *lsf);

/* Spaces LSFs, Q15, by at least the least distances of the order. */
void media_opus_silk_stabilize(unsigned order, int32_t *lsf);

/* Mixes the previous and current LSFs for the first half of a 20 ms frame, weight 0 to 4. */
void media_opus_silk_interpolate(unsigned order, unsigned weight, const int16_t *previous, const int16_t *current, int16_t *mixed);

/* Turns LSFs into a stable LPC filter, Q12. */
void media_opus_silk_lpc(unsigned order, const int16_t *lsf, int16_t *lpc);

/*
 * The arithmetic that the sound of SILK is made with: the product over 65536
 * (its low 32 bits), a division by 2 to places rounding down, and the limit of
 * a sample to 16 bits.
 */
int32_t media_opus_silk_multiply(int32_t a, int32_t b);
int64_t media_opus_silk_floor(int64_t value, unsigned places);
int16_t media_opus_silk_sample(int64_t value);

/*
 * Makes the sound of a coded frame at rate (8000, 12000 or 16000): the
 * frame's samples (5 ms a subframe) in output, 16 bits each.
 */
void media_opus_silk_synthesize(struct media_opus_silk_synthesis *past, unsigned rate, const struct media_opus_silk_frame *frame, int16_t *output);

/*
 * Converts count samples at rate (a whole number of milliseconds, 10 to 20)
 * to count * 48000 / rate samples at 48 kHz, written stride places apart.
 */
void media_opus_silk_resample(struct media_opus_silk_resampler *resampler, unsigned rate, const int16_t *input, unsigned count, float *output, unsigned stride);

#endif
