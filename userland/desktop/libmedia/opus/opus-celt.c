/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CELT layer of Opus (RFC 6716 4.3), one frame: the symbols of the head,
 * the band shapes, the anti-collapse of short blocks, the energy of each band
 * on its shape, and the synthesis.  What one frame passes to the next (the
 * energies, the noise's seed, the post-filter's parameters and past and the
 * overlap) is kept here.
 */

#include "opus-celt.h"

#include "opus-celt-tables.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The energy of a silent or uncoded band before the last frames, in log2. */
#define OPUS_CELT_NO_ENERGY	(-28.0f)

/* The largest exponent of a band's gain. */
#define OPUS_CELT_EXPONENT_MOST	32.0f

/* The root of 2, the anti-collapse's extra weight of a 20 ms frame. */
#define OPUS_CELT_ROOT_TWO	1.41421356237309505f

/*
 * A CELT decoder: the frame being read, the work of its band shapes and its
 * synthesis, and what is carried from frame to frame.  energy holds each
 * channel's band energies of the last frame, past1 and past2 those of the
 * last two frames for anti-collapse, seed the noise's state.  older and last
 * are the post-filter's parameters of the frame before the last and of the
 * last.  create allocates it whole; nothing is allocated for a frame.
 */
struct media_opus_celt {
	struct media_opus_celt_frame frame;
	struct media_opus_celt_bands bands;
	struct media_opus_celt_workspace work;
	struct media_opus_celt_output output[2];
	struct media_opus_celt_pitch older;
	struct media_opus_celt_pitch last;
	float energy[2][MEDIA_OPUS_BANDS];
	float past1[2][MEDIA_OPUS_BANDS];
	float past2[2][MEDIA_OPUS_BANDS];
	uint32_t seed;
};

static void opus_celt_finish(struct media_opus_celt *celt, float *stereo);
static void opus_celt_mute(struct media_opus_celt *celt, float *stereo);
static void opus_celt_anti_collapse(struct media_opus_celt *celt);
static void opus_celt_collapse_band(struct media_opus_celt *celt, unsigned band, unsigned channel);
static float opus_celt_past_energy(float past[2][MEDIA_OPUS_BANDS], unsigned channels, unsigned channel, unsigned band);
static void opus_celt_denormalize(struct media_opus_celt *celt);
static void opus_celt_remember(struct media_opus_celt *celt);

/*
 * Makes a CELT decoder.
 */
int
media_opus_celt_create(
	struct media_opus_celt **celt)
{
	struct media_opus_celt *made;
	int error;

	/* A refused creation gives no decoder. */
	*celt = NULL;

	/* The tables that all decoders share. */
	error = media_opus_celt_bands_prepare();
	if (error != 0)
		return error;

	/* Builds the synthesis's tables. */
	error = media_opus_celt_synth_prepare();
	if (error != 0)
		return error;

	/* The decoder with all its work arrays. */
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Starts the decoder before its first frame and hands it out. */
	media_opus_celt_reset(made);
	*celt = made;

	/* Succeeded: the decoder starts a stream. */
	return 0;
}

/*
 * Gives back a CELT decoder.
 */
void
media_opus_celt_free(
	struct media_opus_celt *celt)
{
	/* Frees the one block; NULL is allowed. */
	free(celt);
}

/*
 * Forgets the frames before: energies, seed, post-filter, overlap.
 */
void
media_opus_celt_reset(
	struct media_opus_celt *celt)
{
	unsigned channel;
	unsigned band;

	/* Everything the frames carry starts at 0. */
	memset(celt, 0, sizeof(*celt));

	/* No past energy makes anti-collapse add next to nothing. */
	for (channel = 0; channel < 2U; channel++) {
		for (band = 0; band < MEDIA_OPUS_BANDS; band++) {
			celt->past1[channel][band] = OPUS_CELT_NO_ENERGY;
			celt->past2[channel][band] = OPUS_CELT_NO_ENERGY;
		}
	}

	/* No post-filter has its shortest period and no gain. */
	celt->older.period = 15U;
	celt->last.period = 15U;
}

/*
 * Decodes one CELT frame into stereo samples.
 *
 * Procedure referenced: RFC 6716 section 4.3 and Appendix A
 */
void
media_opus_celt_decode(
	struct media_opus_celt *celt,
	struct media_opus_range *coder,
	size_t size,
	unsigned shift,
	unsigned channels,
	unsigned start,
	unsigned end,
	float *stereo)
{
	struct media_opus_celt_frame *frame;
	uint32_t collapse;

	/* Takes the frame's size and shape from the caller. */
	frame = &celt->frame;
	frame->size = size;
	frame->shift = shift;
	frame->channels = channels;
	frame->start = start;
	frame->end = end;

	/* The symbols up to the shapes. */
	media_opus_celt_read_head(coder, frame, celt->energy);
	if (frame->silence != 0) {
		opus_celt_mute(celt, stereo);
		celt->seed = coder->range;
		return;
	}

	/* The shapes, the anti-collapse flag and the last bits of energy. */
	celt->bands.seed = celt->seed;
	media_opus_celt_decode_bands(&celt->bands, coder, frame);
	collapse = 0;
	if (frame->reserve != 0)
		collapse = media_opus_range_raw(coder, 1);

	/* Spends the bits left over on more energy. */
	media_opus_celt_read_tail(coder, frame, celt->energy);
	if (collapse != 0U)
		opus_celt_anti_collapse(celt);

	/* The next frame's noise starts from where the range ended. */
	celt->seed = coder->range;

	/* Puts the energies on the shapes, then makes the samples. */
	opus_celt_denormalize(celt);
	opus_celt_finish(celt, stereo);
}

/*
 * Makes a silent frame.
 */
void
media_opus_celt_silence(
	struct media_opus_celt *celt,
	unsigned shift,
	float *stereo)
{
	struct media_opus_celt_frame *frame;

	/* A frame of every band of both channels with nothing in it. */
	frame = &celt->frame;
	memset(frame, 0, sizeof(*frame));
	frame->shift = shift;
	frame->channels = 2U;
	frame->end = MEDIA_OPUS_BANDS;
	frame->silence = 1;
	frame->period = 15U;

	/* Synthesizes the empty frame. */
	opus_celt_mute(celt, stereo);
}

/* The synthesis of the frame's coefficients, and what the next frames keep. */
static void
opus_celt_finish(
	struct media_opus_celt *celt,
	float *stereo)
{
	const struct media_opus_celt_frame *frame;
	struct media_opus_celt_pitch current;
	unsigned channel;

	/* Takes the post-filter's parameters of this frame. */
	frame = &celt->frame;
	current.period = frame->period;
	current.tapset = frame->tapset;
	current.gain = frame->gain;

	/* Each output channel's synthesis, into its own place of the pairs. */
	for (channel = 0; channel < 2U; channel++) {
		media_opus_celt_synthesize(&celt->work, &celt->output[channel], celt->bands.shape[channel],
					   frame->shift, frame->transient, &celt->older, &celt->last,
					   &current, stereo + channel);
	}

	/* A frame of 2.5 ms moves the parameters one frame; a longer one has reached its own. */
	celt->older = celt->last;
	if (frame->shift > 0U)
		celt->older = current;

	/* This frame's parameters are the last ones now. */
	celt->last = current;

	/* Keeps the energies for the next frames. */
	opus_celt_remember(celt);
}

/*
 * A silent frame: no coefficients, no energy, no post-filter of its own.
 *
 * Procedure referenced: RFC 6716 section 4.3 and Appendix A
 */
static void
opus_celt_mute(
	struct media_opus_celt *celt,
	float *stereo)
{
	unsigned channel;
	unsigned band;

	/* The coded channels keep no energy. */
	for (channel = 0; channel < celt->frame.channels; channel++) {
		for (band = 0; band < MEDIA_OPUS_BANDS; band++)
			celt->energy[channel][band] = OPUS_CELT_NO_ENERGY;
	}

	/* No coefficients. */
	memset(celt->bands.shape, 0, sizeof(celt->bands.shape));

	/* Synthesizes, so that the overlap and the filters go on. */
	opus_celt_finish(celt, stereo);
}

/*
 * Fills with noise the short blocks of a band that got no pulses, at most as
 * loud as the quieter of the last two frames.
 *
 * Procedure referenced: RFC 6716 section 4.3.5 and Appendix A
 */
static void
opus_celt_anti_collapse(
	struct media_opus_celt *celt)
{
	unsigned band;
	unsigned channel;

	/* Band by band, and channel by channel, in the order of the noise. */
	for (band = celt->frame.start; band < celt->frame.end; band++) {
		for (channel = 0; channel < celt->frame.channels; channel++)
			opus_celt_collapse_band(celt, band, channel);
	}
}

/* Fills the empty short blocks of one band of one channel, and makes it a unit vector again. */
static void
opus_celt_collapse_band(
	struct media_opus_celt *celt,
	unsigned band,
	unsigned channel)
{
	const struct media_opus_celt_frame *frame;
	float *vector;
	float threshold;
	float past1;
	float past2;
	float quieter;
	float difference;
	float height;
	float energy;
	float scale;
	int32_t depth;
	uint32_t seed;
	unsigned blocks;
	unsigned width;
	unsigned bins;
	unsigned block;
	unsigned index;
	int filled;

	/* Finds the band's coefficients and its short blocks. */
	frame = &celt->frame;
	width = (unsigned)(media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]);
	bins = width << frame->shift;
	blocks = 1U << frame->shift;
	vector = celt->bands.shape[channel] + ((unsigned)media_opus_celt_edges[band] << frame->shift);

	/* The loudest noise allowed: less for a band whose shape got more bits. */
	depth = (1 + frame->bits[band]) / (int32_t)bins;
	threshold = (float)(0.5 * pow(2.0, -(double)depth / 8.0));

	/* The band's energy against the quieter of the last two frames. */
	past1 = opus_celt_past_energy(celt->past1, frame->channels, channel, band);
	past2 = opus_celt_past_energy(celt->past2, frame->channels, channel, band);
	quieter = past1;
	if (past2 < quieter)
		quieter = past2;

	/* Takes how far this band rose above the quieter frame. */
	difference = celt->energy[channel][band] - quieter;
	if (difference < 0.0f)
		difference = 0.0f;

	/* The noise is quieter the more the band rose. */
	height = (float)(2.0 * pow(2.0, -(double)difference));
	if (frame->shift == 3U)
		height *= OPUS_CELT_ROOT_TWO;

	/* The noise is no louder than the allocation allows. */
	if (height > threshold)
		height = threshold;

	/* Spreads the height over the band's bins. */
	scale = (float)sqrt((double)bins);
	height /= scale;

	/* Each empty block gets noise at that height. */
	filled = 0;
	for (block = 0; block < blocks; block++) {
		if ((celt->bands.masks[channel][band] & (1U << block)) != 0U)
			continue;

		/* A sign from the noise for each bin of the block, which are blocks apart. */
		for (index = 0; index < width; index++) {
			celt->bands.seed = celt->bands.seed * MEDIA_OPUS_CELT_NOISE_STEP + MEDIA_OPUS_CELT_NOISE_ADD;
			seed = celt->bands.seed;
			if ((seed & 0x8000U) != 0U) {
				vector[(index << frame->shift) + block] = height;
			} else {
				vector[(index << frame->shift) + block] = -height;
			}
		}

		/* The band has noise now. */
		filled = 1;
	}

	/* A band that got noise is made a unit vector again. */
	if (filled == 0)
		return;

	/* A little energy keeps the division safe. */
	energy = 1.0e-15f;
	for (index = 0; index < bins; index++)
		energy += vector[index] * vector[index];

	/* The scale that makes the length 1. */
	scale = (float)sqrt((double)energy);
	scale = 1.0f / scale;
	for (index = 0; index < bins; index++)
		vector[index] *= scale;
}

/*
 * Gives a band's energy of an earlier frame; a mono frame takes the louder of the two channels'.
 *
 * Procedure referenced: RFC 6716 section 4.3.5 and Appendix A
 */
static float
opus_celt_past_energy(
	float past[2][MEDIA_OPUS_BANDS],
	unsigned channels,
	unsigned channel,
	unsigned band)
{
	/* The louder of the two, for a mono frame. */
	if (channels == 1U && past[1][band] > past[0][band])
		return past[1][band];

	/* Reports the channel's own energy. */
	return past[channel][band];
}

/*
 * Puts each band's energy on its shape, leaves the bands not coded at zero,
 * and gives a mono frame's coefficients to both channels.
 *
 * Procedure referenced: RFC 6716 section 4.3.6, RFC 8251 section 8
 */
static void
opus_celt_denormalize(
	struct media_opus_celt *celt)
{
	const struct media_opus_celt_frame *frame;
	float *shape;
	float exponent;
	float gain;
	unsigned channel;
	unsigned band;
	unsigned bin;
	unsigned from;
	unsigned after;
	unsigned length;

	/* Takes the frame and the number of coefficients of the block. */
	frame = &celt->frame;
	length = MEDIA_OPUS_CELT_OVERLAP << frame->shift;

	/* Each band's unit vector times its energy, the energy in log2 with the band's mean. */
	for (channel = 0; channel < frame->channels; channel++) {
		shape = celt->bands.shape[channel];
		for (band = frame->start; band < frame->end; band++) {
			exponent = celt->energy[channel][band] + (float)media_opus_celt_means[band] / 16.0f;

			/* Damaged input cannot ask for an infinite gain. */
			if (exponent > OPUS_CELT_EXPONENT_MOST)
				exponent = OPUS_CELT_EXPONENT_MOST;

			/* Turns the logarithm into the gain. */
			gain = (float)pow(2.0, (double)exponent);

			/* Takes the band's bins. */
			from = (unsigned)media_opus_celt_edges[band] << frame->shift;
			after = (unsigned)media_opus_celt_edges[band + 1U] << frame->shift;

			/* The gain over the band's bins. */
			for (bin = from; bin < after; bin++)
				shape[bin] *= gain;
		}

		/* Nothing below the first band or above the last. */
		from = (unsigned)media_opus_celt_edges[frame->start] << frame->shift;
		memset(shape, 0, from * sizeof(shape[0]));
		after = (unsigned)media_opus_celt_edges[frame->end] << frame->shift;
		memset(shape + after, 0, (length - after) * sizeof(shape[0]));
	}

	/* A mono frame sounds on both channels. */
	if (frame->channels == 1U)
		memcpy(celt->bands.shape[1], celt->bands.shape[0], length * sizeof(celt->bands.shape[0][0]));
}

/*
 * Keeps the frame's energies for the next frames.
 *
 * Procedure referenced: RFC 6716 section 4.3 and Appendix A
 */
static void
opus_celt_remember(
	struct media_opus_celt *celt)
{
	const struct media_opus_celt_frame *frame;
	unsigned channel;
	unsigned band;

	/* Takes the frame whose energies are kept. */
	frame = &celt->frame;

	/* A mono frame's energy is that of both channels. */
	if (frame->channels == 1U)
		memcpy(celt->energy[1], celt->energy[0], sizeof(celt->energy[0]));

	/* Both channels remember, whether the frame coded them or not. */
	for (channel = 0; channel < 2U; channel++) {
		for (band = 0; band < MEDIA_OPUS_BANDS; band++) {
			/* A band outside the frame keeps nothing. */
			if (band < frame->start || band >= frame->end) {
				celt->energy[channel][band] = 0.0f;
				celt->past1[channel][band] = OPUS_CELT_NO_ENERGY;
				celt->past2[channel][band] = OPUS_CELT_NO_ENERGY;
				continue;
			}

			/* A transient frame keeps the quieter of the two, the others move on. */
			if (frame->transient == 0) {
				celt->past2[channel][band] = celt->past1[channel][band];
				celt->past1[channel][band] = celt->energy[channel][band];
			} else if (celt->energy[channel][band] < celt->past1[channel][band]) {
				celt->past1[channel][band] = celt->energy[channel][band];
			}
		}
	}
}
