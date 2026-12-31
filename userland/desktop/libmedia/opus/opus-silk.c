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
	int16_t mid_past[OPUS_SILK_KEPT];
	int16_t side_past[OPUS_SILK_KEPT];
	int32_t weight_past[2];
	unsigned rate;
	unsigned channels;
};

static int opus_silk_prepare(struct media_opus_silk *silk, unsigned rate, unsigned channels);
static void opus_silk_channel_reset(struct media_opus_silk *silk, unsigned channel);
static void opus_silk_interval(struct media_opus_silk *silk, unsigned interval, unsigned rate, unsigned channels, unsigned samples, int both, float *stereo);
static void opus_silk_unmix(struct media_opus_silk *silk, const int32_t *weight, unsigned rate, unsigned samples, const int16_t *mid, const int16_t *side, int16_t *left, int16_t *right);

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

	/* Starts the decoder as before the first frame and hands it out. */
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

	/* Counts the samples of one interval at the internal rate. */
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

		/* Starts both conversions over. */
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

	/* Keeps the rate and channel count to compare the next frame with. */
	silk->rate = rate;
	silk->channels = channels;

	/* Reports whether a mono frame feeds both conversions. */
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
	int16_t mid[OPUS_SILK_ROOM];
	int16_t side[OPUS_SILK_ROOM];
	int16_t left[MEDIA_OPUS_SILK_SAMPLES];
	int16_t right[MEDIA_OPUS_SILK_SAMPLES];
	const struct media_opus_silk_frame *frame;
	unsigned outputs;
	unsigned index;

	/* The mid channel after its last two samples. */
	memcpy(mid, silk->mid_past, sizeof(silk->mid_past));
	media_opus_silk_synthesize(&silk->synthesis[0], rate, &silk->layer.frame[interval][0], mid + OPUS_SILK_KEPT);

	/* Keeps the mid's last two samples for the next interval. */
	memcpy(silk->mid_past, mid + samples, sizeof(silk->mid_past));

	/* Counts the interval's samples at 48 kHz. */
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

		/* The mono interval is written. */
		return;
	}

	/* The side channel; one that was not coded is silent and starts its filters over. */
	memcpy(side, silk->side_past, sizeof(silk->side_past));
	frame = &silk->layer.frame[interval][1];
	if (frame->coded != 0) {
		media_opus_silk_synthesize(&silk->synthesis[1], rate, frame, side + OPUS_SILK_KEPT);
	} else {
		memset(&silk->synthesis[1], 0, sizeof(silk->synthesis[1]));
		memset(side + OPUS_SILK_KEPT, 0, samples * sizeof(side[0]));
	}

	/* Keeps the side's last two samples for the next interval. */
	memcpy(silk->side_past, side + samples, sizeof(silk->side_past));

	/* Left and right from mid and side, each converted by itself. */
	opus_silk_unmix(silk, silk->layer.weight[interval], rate, samples, mid, side, left, right);
	media_opus_silk_resample(&silk->resampler[0], rate, left, samples, stereo, 2);
	media_opus_silk_resample(&silk->resampler[1], rate, right, samples, stereo + 1, 2);
}

/*
 * Unmixes mid and side into left and right: the side is predicted from the
 * mid and its low pass with two Q13 weights that move from the last
 * interval's by a whole step a sample over the first 8 ms, then jump to this
 * one's.  mid and side begin with the two samples before the interval, and
 * the output is one sample late.
 *
 * Procedure referenced: RFC 6716 section 4.2.8 and Appendix A
 */
static void
opus_silk_unmix(
	struct media_opus_silk *silk,
	const int32_t *weight,
	unsigned rate,
	unsigned samples,
	const int16_t *mid,
	const int16_t *side,
	int16_t *left,
	int16_t *right)
{
	int64_t sum;
	int32_t first_step;
	int32_t second_step;
	int32_t first_now;
	int32_t second_now;
	int32_t low;
	int32_t centre;
	int32_t added;
	unsigned ramp;
	int32_t up;
	unsigned index;

	/* The step a sample of the change from the last weights to these. */
	ramp = (rate / 1000U) * 8U;
	up = 65536 / (int32_t)ramp;
	first_step = (int32_t)media_opus_silk_floor((int64_t)(weight[0] - silk->weight_past[0]) * up + 32768, 16);
	second_step = (int32_t)media_opus_silk_floor((int64_t)(weight[1] - silk->weight_past[1]) * up + 32768, 16);

	/* Unmixes the interval sample by sample as the weights move. */
	for (index = 0; index < samples; index++) {
		/* The weights at this sample. */
		first_now = weight[0];
		second_now = weight[1];
		if (index < ramp) {
			first_now = silk->weight_past[0] + (int32_t)(index + 1U) * first_step;
			second_now = silk->weight_past[1] + (int32_t)(index + 1U) * second_step;
		}

		/* The mid one sample late, its low pass, and the part predicted and coded for the side. */
		low = (int32_t)mid[index] + 2 * (int32_t)mid[index + 1U] + (int32_t)mid[index + 2U];
		centre = mid[index + 1U];
		sum = (int64_t)side[index + 1U] * 256;
		sum += media_opus_silk_multiply(512 * low, first_now);
		sum += media_opus_silk_multiply(2048 * centre, second_now);
		added = media_opus_silk_sample(media_opus_silk_floor(sum + 128, 8));

		/* Makes left the mid plus the side, and right the mid less the side. */
		left[index] = media_opus_silk_sample((int64_t)centre + added);
		right[index] = media_opus_silk_sample((int64_t)centre - added);
	}

	/* Keeps these weights: the next interval's move starts from them. */
	silk->weight_past[0] = weight[0];
	silk->weight_past[1] = weight[1];
}
