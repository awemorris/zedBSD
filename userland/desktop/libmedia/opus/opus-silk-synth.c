/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The synthesis of a SILK frame of one channel (RFC 6716 4.2.7.9): the LTP
 * filter on the excitation of voiced frames, the gain, and the LPC filter.
 * The excitation and the LTP filter work on the residual of the LPC filter,
 * which is made again for each subframe from the past output with that
 * subframe's filter and gain.  The samples are floating point, about -1 to 1.
 */

#include "opus-silk-private.h"

#include <string.h>

/*
 * The largest value of the LPC filter before the limit of the output; a
 * stream made to pump the filter must not overflow to infinity.
 */
#define OPUS_SILK_FILTER_MOST	65536.0f

/* The Q14 value of the LTP scaling that the last subframes of an interpolated frame use. */
#define OPUS_SILK_SCALE_ONE	16384

/*
 * The buffers of one frame's synthesis.  Index 0 of output, filtered and
 * residual is the frame's first sample; the places before it hold the past.
 */
struct opus_silk_work {
	float *output;
	float *filtered;
	float *residual;
	float coefficient[MEDIA_OPUS_SILK_ORDER_WIDE];
	unsigned order;
	unsigned samples;
};

static void opus_silk_rewhiten(struct opus_silk_work *work, const struct media_opus_silk_frame *frame, unsigned subframe);
static void opus_silk_long_term(struct opus_silk_work *work, const struct media_opus_silk_frame *frame, unsigned subframe);
static void opus_silk_short_term(struct opus_silk_work *work, const struct media_opus_silk_frame *frame, unsigned subframe);
static float opus_silk_limit(float value, float most);
static float opus_silk_prediction(const struct opus_silk_work *work, const float *samples, int place);

/*
 * Makes the sound of a coded frame of one channel.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9
 */
void
media_opus_silk_synthesize(
	struct media_opus_silk_synthesis *past,
	unsigned rate,
	const struct media_opus_silk_frame *frame,
	float *output)
{
	float limited[MEDIA_OPUS_SILK_PAST + MEDIA_OPUS_SILK_SAMPLES];
	float filtered[MEDIA_OPUS_SILK_ORDER_WIDE + MEDIA_OPUS_SILK_SAMPLES];
	float residual[MEDIA_OPUS_SILK_PAST + MEDIA_OPUS_SILK_SAMPLES];
	struct opus_silk_work work;
	unsigned length;
	unsigned subframe;
	unsigned half;
	unsigned k;

	/* Five milliseconds a subframe, and the order of this width. */
	work.samples = (rate / 1000U) * 5U;
	work.order = MEDIA_OPUS_SILK_ORDER_NARROW;
	if (rate == 16000U)
		work.order = MEDIA_OPUS_SILK_ORDER_WIDE;
	length = work.samples * frame->subframes;

	/* The past goes in front of the frame's own samples. */
	memset(limited, 0, sizeof(limited));
	memset(filtered, 0, sizeof(filtered));
	memset(residual, 0, sizeof(residual));
	memcpy(limited, past->output, sizeof(past->output));
	memcpy(filtered, past->filter, sizeof(past->filter));
	work.output = limited + MEDIA_OPUS_SILK_PAST;
	work.filtered = filtered + MEDIA_OPUS_SILK_ORDER_WIDE;
	work.residual = residual + MEDIA_OPUS_SILK_PAST;

	/* Each subframe in turn, since gain, filter and lag change between them. */
	for (subframe = 0; subframe < frame->subframes; subframe++) {
		/* The second half of the frame may use another LPC filter. */
		half = 0;
		if (subframe >= 2U)
			half = 1;
		for (k = 0; k < work.order; k++)
			work.coefficient[k] = (float)frame->lpc[half][k] / 4096.0f;

		/* A voiced frame needs the residual of the past for its LTP filter. */
		if (frame->voiced != 0)
			opus_silk_rewhiten(&work, frame, subframe);
		opus_silk_long_term(&work, frame, subframe);
		opus_silk_short_term(&work, frame, subframe);
	}

	/* The frame's output, and the ends of both as the next frame's past. */
	memcpy(output, work.output, length * sizeof(output[0]));
	memcpy(past->output, limited + length, sizeof(past->output));
	memcpy(past->filter, filtered + length, sizeof(past->filter));
}

/*
 * Makes the residual of the samples before a voiced subframe that its LTP
 * filter reaches back over, from the past output and the past values of the
 * LPC filter with the subframe's filter and gain.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9.1
 */
static void
opus_silk_rewhiten(
	struct opus_silk_work *work,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	float gain;
	float scaling;
	float value;
	float predicted;
	int32_t scale;
	int start;
	int end;
	int place;

	/*
	 * The subframe's first sample, and where the output part of the past
	 * ends: at the frame's start, or for the third and fourth subframes of
	 * an interpolated frame at the second half, without LTP scaling.
	 */
	start = (int)(subframe * work->samples);
	scale = frame->ltp_scale;
	end = 0;
	if (subframe >= 2U && frame->interpolated != 0) {
		end = (int)(2U * work->samples);
		scale = OPUS_SILK_SCALE_ONE;
	}
	gain = (float)frame->gain[subframe] / 65536.0f;
	scaling = 4.0f * (float)scale / (float)frame->gain[subframe];

	/* The output part, rewhitened and scaled. */
	for (place = start - frame->lag[subframe] - 2; place < end; place++) {
		predicted = opus_silk_prediction(work, work->output, place);
		value = opus_silk_limit(work->output[place] - predicted, 1.0f);
		work->residual[place] = scaling * value;
	}

	/* The part of this frame not yet covered, from the values before the limit. */
	if (end < start - frame->lag[subframe] - 2)
		end = start - frame->lag[subframe] - 2;
	for (place = end; place < start; place++) {
		predicted = opus_silk_prediction(work, work->filtered, place);
		work->residual[place] = (work->filtered[place] - predicted) / gain;
	}
}

/*
 * Makes the residual of a subframe: the excitation, plus the LTP filter of the
 * residual a lag back when the frame is voiced.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9.1
 */
static void
opus_silk_long_term(
	struct opus_silk_work *work,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	float taps[MEDIA_OPUS_SILK_TAPS];
	float value;
	int start;
	int back;
	int place;
	unsigned k;

	/* The subframe's filter; an unvoiced frame's taps are all 0. */
	start = (int)(subframe * work->samples);
	for (k = 0; k < MEDIA_OPUS_SILK_TAPS; k++)
		taps[k] = (float)frame->ltp[subframe][k] / 128.0f;

	/* Each sample in order, since the filter reads the ones just made. */
	for (place = start; place < start + (int)work->samples; place++) {
		value = (float)frame->excitation[place] / 8388608.0f;
		if (frame->voiced != 0) {
			back = place - frame->lag[subframe] + 2;
			for (k = 0; k < MEDIA_OPUS_SILK_TAPS; k++)
				value += work->residual[back - (int)k] * taps[k];
		}
		work->residual[place] = value;
	}
}

/*
 * Makes the output of a subframe: the residual times the gain through the
 * LPC filter, then limited to -1 to 1.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9.2
 */
static void
opus_silk_short_term(
	struct opus_silk_work *work,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	float gain;
	float predicted;
	float value;
	int start;
	int place;

	start = (int)(subframe * work->samples);
	gain = (float)frame->gain[subframe] / 65536.0f;

	for (place = start; place < start + (int)work->samples; place++) {
		/* The filter keeps the value before the limit; the output has it. */
		predicted = opus_silk_prediction(work, work->filtered, place);
		value = opus_silk_limit(gain * work->residual[place] + predicted, OPUS_SILK_FILTER_MOST);
		work->filtered[place] = value;
		work->output[place] = opus_silk_limit(value, 1.0f);
	}
}

/* Keeps a value within -most to most. */
static float
opus_silk_limit(
	float value,
	float most)
{
	/* The two ends of the range. */
	if (value > most)
		return most;
	if (value < -most)
		return -most;

	return value;
}

/* Gives what the LPC filter predicts for a place from the samples before it. */
static float
opus_silk_prediction(
	const struct opus_silk_work *work,
	const float *samples,
	int place)
{
	float predicted;
	unsigned k;

	/* One coefficient a sample back. */
	predicted = 0.0f;
	for (k = 0; k < work->order; k++)
		predicted += samples[place - (int)k - 1] * work->coefficient[k];

	return predicted;
}
