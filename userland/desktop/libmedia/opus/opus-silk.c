/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SILK layer of the Opus decoder: the state that one Opus frame leaves to
 * the next and when it starts over, the reading and synthesis of each
 * interval, the unmixing of mid and side into left and right, and the
 * conversion of each to 48 kHz (RFC 6716 4.2).
 */

#include "opus-silk.h"
#include "opus-silk-private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The samples of one interval, and the two before it that the unmixing reaches. */
#define OPUS_SILK_KEPT		2U
#define OPUS_SILK_ROOM		(OPUS_SILK_KEPT + MEDIA_OPUS_SILK_SAMPLES)

/* The most 48 kHz samples of one interval. */
#define OPUS_SILK_OUTPUT	(48U * 20U)

/*
 * A decoder: the values read from the current Opus frame, the history of the
 * reading, synthesis and conversion of each channel, what the unmixing keeps
 * of the last interval (two samples of mid and side, the two weights in
 * Q13), and the rate and channel count of the last frame, 0 before the first.
 */
struct media_opus_silk {
	struct media_opus_silk_layer layer;
	struct media_opus_silk_history history[MEDIA_OPUS_SILK_CHANNELS];
	struct media_opus_silk_synthesis synthesis[MEDIA_OPUS_SILK_CHANNELS];
	struct media_opus_silk_resampler resampler[MEDIA_OPUS_SILK_CHANNELS];
	float mid_past[OPUS_SILK_KEPT];
	float side_past[OPUS_SILK_KEPT];
	int32_t weight_past[2];
	unsigned rate;
	unsigned channels;
};

static int opus_silk_prepare(struct media_opus_silk *silk, unsigned rate, unsigned channels);
static void opus_silk_channel_reset(struct media_opus_silk *silk, unsigned channel);
static void opus_silk_interval(struct media_opus_silk *silk, unsigned interval, unsigned rate, unsigned channels, unsigned samples, int both, float *stereo);
static void opus_silk_unmix(struct media_opus_silk *silk, const int32_t *weight, unsigned rate, unsigned samples, const float *mid, const float *side, float *left, float *right);
static float opus_silk_limit_sound(float value);
static void opus_silk_float(const int16_t *input, unsigned samples, float *output);

/*
 * Makes a decoder at its start.
 */
int
media_opus_silk_create(
	struct media_opus_silk **silk)
{
	struct media_opus_silk *made;

	/* One block holds all the state. */
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	media_opus_silk_reset(made);
	*silk = made;

	/* Succeeded: the caller owns the decoder. */
	return 0;
}

/*
 * Gives the decoder's memory back.
 */
void
media_opus_silk_free(
	struct media_opus_silk *silk)
{
	/* The state is one block; NULL is allowed by free. */
	free(silk);
}

/*
 * Puts every part of the state at its start, as before the first frame.
 *
 * Procedure referenced: RFC 6716 section 4.5.2 and Appendix A
 */
void
media_opus_silk_reset(
	struct media_opus_silk *silk)
{
	unsigned channel;

	/* Zeros everywhere, then the gain index and lag a decoder starts from. */
	memset(silk, 0, sizeof(*silk));
	for (channel = 0; channel < MEDIA_OPUS_SILK_CHANNELS; channel++)
		media_opus_silk_history_reset(&silk->history[channel]);
}

/*
 * Reads and makes the sound of the SILK layer of one Opus frame.
 *
 * Procedure referenced: RFC 6716 sections 4.2 and 4.2.8
 */
void
media_opus_silk_decode(
	struct media_opus_silk *silk,
	struct media_opus_range *coder,
	unsigned rate,
	unsigned channels,
	unsigned milliseconds,
	float *stereo)
{
	unsigned interval;
	unsigned interval_milliseconds;
	unsigned samples;
	int both;

	/* The state that the new rate or channel count starts over, then the symbols. */
	both = opus_silk_prepare(silk, rate, channels);
	media_opus_silk_read(coder, rate, channels, milliseconds, silk->history, &silk->layer);

	/* The intervals are 20 ms long, but for a 10 ms frame. */
	interval_milliseconds = 20;
	if (milliseconds == 10U)
		interval_milliseconds = 10;
	samples = (rate / 1000U) * interval_milliseconds;

	/* Each interval's sound, one after the other. */
	for (interval = 0; interval < silk->layer.intervals; interval++)
		opus_silk_interval(silk, interval, rate, channels, samples, both, stereo + (size_t)interval * 2U * 48U * interval_milliseconds);
}

/*
 * Starts over what a change of the internal rate or of the channel count
 * needs.  Returns 1 when a mono frame after stereo feeds both conversions, so
 * that the right one's end is not cut.
 *
 * Procedure referenced: RFC 6716 sections 4.2.8 and 4.5.2, and Appendix A
 */
static int
opus_silk_prepare(
	struct media_opus_silk *silk,
	unsigned rate,
	unsigned channels)
{
	unsigned channel;
	int both;

	/* A new internal rate starts the frame's channels and the conversions over. */
	both = 0;
	if (silk->rate != rate) {
		for (channel = 0; channel < channels; channel++)
			opus_silk_channel_reset(silk, channel);
		memset(silk->resampler, 0, sizeof(silk->resampler));
	} else if (channels == 1U && silk->channels == 2U) {
		both = 1;
	}

	/* A side channel that comes back starts over, and its conversion continues the left one's. */
	if (channels == 2U && silk->channels == 1U) {
		opus_silk_channel_reset(silk, 1);
		memset(silk->weight_past, 0, sizeof(silk->weight_past));
		memset(silk->side_past, 0, sizeof(silk->side_past));
		silk->resampler[1] = silk->resampler[0];
	}

	silk->rate = rate;
	silk->channels = channels;

	return both;
}

/* Puts one channel's history of reading and synthesis at its start. */
static void
opus_silk_channel_reset(
	struct media_opus_silk *silk,
	unsigned channel)
{
	/* The reading's history, then the LTP and LPC filters' past. */
	media_opus_silk_history_reset(&silk->history[channel]);
	memset(&silk->synthesis[channel], 0, sizeof(silk->synthesis[channel]));
}

/*
 * Makes the sound of one interval of samples (at the internal rate) and
 * writes it at 48 kHz, interleaved left and right.
 */
static void
opus_silk_interval(
	struct media_opus_silk *silk,
	unsigned interval,
	unsigned rate,
	unsigned channels,
	unsigned samples,
	int both,
	float *stereo)
{
	float mid[OPUS_SILK_ROOM];
	float side[OPUS_SILK_ROOM];
	float left[MEDIA_OPUS_SILK_SAMPLES];
	float right[MEDIA_OPUS_SILK_SAMPLES];
	int16_t sound[MEDIA_OPUS_SILK_SAMPLES];
	const struct media_opus_silk_frame *frame;
	unsigned outputs;
	unsigned index;

	/* The mid channel after its last two samples. */
	memcpy(mid, silk->mid_past, sizeof(silk->mid_past));
	media_opus_silk_synthesize(&silk->synthesis[0], rate, &silk->layer.frame[interval][0], sound);
	opus_silk_float(sound, samples, mid + OPUS_SILK_KEPT);
	memcpy(silk->mid_past, mid + samples, sizeof(silk->mid_past));

	outputs = samples * 48U / (rate / 1000U);
	if (channels == 1U) {
		/* Mono is delayed by one sample like stereo, and goes to both sides. */
		media_opus_silk_resample(&silk->resampler[0], rate, mid + OPUS_SILK_KEPT - 1U, samples, stereo, 2);
		if (both != 0) {
			media_opus_silk_resample(&silk->resampler[1], rate, mid + OPUS_SILK_KEPT - 1U, samples, stereo + 1, 2);
		} else {
			for (index = 0; index < outputs; index++)
				stereo[2U * index + 1U] = stereo[2U * index];
		}
		return;
	}

	/* The side channel; one that was not coded is silent and starts its filters over. */
	memcpy(side, silk->side_past, sizeof(silk->side_past));
	frame = &silk->layer.frame[interval][1];
	if (frame->coded != 0) {
		media_opus_silk_synthesize(&silk->synthesis[1], rate, frame, sound);
		opus_silk_float(sound, samples, side + OPUS_SILK_KEPT);
	} else {
		memset(&silk->synthesis[1], 0, sizeof(silk->synthesis[1]));
		memset(side + OPUS_SILK_KEPT, 0, samples * sizeof(side[0]));
	}
	memcpy(silk->side_past, side + samples, sizeof(silk->side_past));

	/* Left and right from mid and side, each converted by itself. */
	opus_silk_unmix(silk, silk->layer.weight[interval], rate, samples, mid, side, left, right);
	media_opus_silk_resample(&silk->resampler[0], rate, left, samples, stereo, 2);
	media_opus_silk_resample(&silk->resampler[1], rate, right, samples, stereo + 1, 2);
}

/*
 * Unmixes mid and side into left and right: the side is predicted from the
 * mid and its low pass with two weights that move from the last interval's to
 * this one's over the first 8 ms.  mid and side begin with the two samples
 * before the interval, and the output is one sample late.
 *
 * Procedure referenced: RFC 6716 section 4.2.8
 */
static void
opus_silk_unmix(
	struct media_opus_silk *silk,
	const int32_t *weight,
	unsigned rate,
	unsigned samples,
	const float *mid,
	const float *side,
	float *left,
	float *right)
{
	float first;
	float second;
	float first_step;
	float second_step;
	float first_now;
	float second_now;
	float low;
	float centre;
	float added;
	unsigned ramp;
	unsigned moved;
	unsigned index;

	/* The weights of the last interval, and the step a sample of the change to these. */
	ramp = (rate / 1000U) * 8U;
	first = (float)silk->weight_past[0] / 8192.0f;
	second = (float)silk->weight_past[1] / 8192.0f;
	first_step = (float)(weight[0] - silk->weight_past[0]) / (8192.0f * (float)ramp);
	second_step = (float)(weight[1] - silk->weight_past[1]) / (8192.0f * (float)ramp);

	for (index = 0; index < samples; index++) {
		/* The weights at this sample. */
		moved = index;
		if (moved > ramp)
			moved = ramp;
		first_now = first + (float)moved * first_step;
		second_now = second + (float)moved * second_step;

		/* The mid one sample late, its low pass, and the part predicted and coded for the side. */
		low = (mid[index] + 2.0f * mid[index + 1U] + mid[index + 2U]) / 4.0f;
		centre = mid[index + 1U];
		added = side[index + 1U] + first_now * low;
		left[index] = opus_silk_limit_sound((1.0f + second_now) * centre + added);
		right[index] = opus_silk_limit_sound((1.0f - second_now) * centre - added);
	}

	silk->weight_past[0] = weight[0];
	silk->weight_past[1] = weight[1];
}

/* Keeps a sample within -1 to 1. */
static float
opus_silk_limit_sound(
	float value)
{
	/* The two ends of the range. */
	if (value > 1.0f)
		return 1.0f;
	if (value < -1.0f)
		return -1.0f;

	return value;
}

/* Turns 16-bit samples into floating point, 32768 for one. */
static void
opus_silk_float(
	const int16_t *input,
	unsigned samples,
	float *output)
{
	unsigned index;

	for (index = 0; index < samples; index++)
		output[index] = (float)input[index] / 32768.0f;
}
