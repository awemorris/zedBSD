/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The synthesis of a SILK frame of one channel (RFC 6716 4.2.7.9): the LTP
 * filter on the excitation of voiced frames, the LPC filter and the gain.
 *
 * The encoder codes each frame against the samples that a decoder of the
 * same rounding makes, so all of it is integer arithmetic with fixed widths.
 * The LPC filter keeps its past divided by the gain, and the residual of the
 * LTP filter is kept from subframe to subframe; a change of the gain between
 * them is made up with the ratio of the two gains.  A right shift of a
 * negative value and sums that a damaged stream could overflow go through
 * helpers of this file, which the unmixing and the conversion share.
 */

#include "opus-silk-private.h"

#include <string.h>

/* A ratio of one, Q16: the gain has not changed. */
#define OPUS_SILK_ONE_Q16	65536

/*
 * The buffers of one frame's synthesis.  Index 0 of the parts that output,
 * residual and filtered point to is the frame's first sample; the places
 * before it hold the past.  input holds what the LTP filter gives the LPC
 * filter.
 */
struct opus_silk_work {
	int16_t *output;
	int32_t *residual;
	int32_t *filtered;
	int32_t *input;
	const int16_t *lpc;
	unsigned order;
	unsigned samples;
};

static void opus_silk_gain_change(struct opus_silk_work *work, struct media_opus_silk_synthesis *past, const struct media_opus_silk_frame *frame, unsigned subframe);
static void opus_silk_rewhiten(struct opus_silk_work *work, const struct media_opus_silk_frame *frame, unsigned subframe);
static void opus_silk_long_term(struct opus_silk_work *work, const struct media_opus_silk_frame *frame, unsigned subframe);
static void opus_silk_short_term(struct opus_silk_work *work, const struct media_opus_silk_frame *frame, unsigned subframe);
static int32_t opus_silk_inverse(int32_t gain);
static int32_t opus_silk_ratio(int32_t previous, int32_t gain);
static unsigned opus_silk_headroom(int32_t value);
static int32_t opus_silk_scaled(int64_t value, int places);
static int32_t opus_silk_low(int64_t value);

/*
 * Makes the sound of a coded frame of one channel.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9 and Appendix A
 */
void
media_opus_silk_synthesize(
	struct media_opus_silk_synthesis *past,
	unsigned rate,
	const struct media_opus_silk_frame *frame,
	int16_t *output)
{
	int16_t samples_out[MEDIA_OPUS_SILK_PAST + MEDIA_OPUS_SILK_SAMPLES];
	int32_t residual[MEDIA_OPUS_SILK_PAST + MEDIA_OPUS_SILK_SAMPLES];
	int32_t filtered[MEDIA_OPUS_SILK_ORDER_WIDE + MEDIA_OPUS_SILK_SAMPLES];
	int32_t input[MEDIA_OPUS_SILK_SAMPLES];
	struct opus_silk_work work;
	unsigned length;
	unsigned subframe;

	/* Five milliseconds a subframe, and the order of this width. */
	work.samples = (rate / 1000U) * 5U;
	work.order = MEDIA_OPUS_SILK_ORDER_NARROW;
	if (rate == 16000U)
		work.order = MEDIA_OPUS_SILK_ORDER_WIDE;

	/* Counts the samples of the frame. */
	length = work.samples * frame->subframes;

	/* The past goes in front of the frame's own samples; the residual starts empty. */
	memset(samples_out, 0, sizeof(samples_out));
	memset(residual, 0, sizeof(residual));
	memset(filtered, 0, sizeof(filtered));
	memcpy(samples_out, past->output, sizeof(past->output));
	memcpy(filtered, past->filter, sizeof(past->filter));
	work.output = samples_out + MEDIA_OPUS_SILK_PAST;
	work.residual = residual + MEDIA_OPUS_SILK_PAST;
	work.filtered = filtered + MEDIA_OPUS_SILK_ORDER_WIDE;
	work.input = input;

	/* Each subframe in turn, since gain, filter and lag change between them. */
	for (subframe = 0; subframe < frame->subframes; subframe++) {
		/* The second half of the frame may use another LPC filter. */
		work.lpc = frame->lpc[0];
		if (subframe >= 2U)
			work.lpc = frame->lpc[1];

		/* The past takes on the new gain, then the subframe's filters run. */
		opus_silk_gain_change(&work, past, frame, subframe);
		opus_silk_long_term(&work, frame, subframe);
		opus_silk_short_term(&work, frame, subframe);
	}

	/* The frame's output, and the ends of both as the next frame's past. */
	memcpy(output, work.output, length * sizeof(output[0]));
	memcpy(past->output, samples_out + length, sizeof(past->output));
	memcpy(past->filter, filtered + length, sizeof(past->filter));
}

/*
 * The product of two values over 65536, the low 32 bits of it.
 *
 * Procedure referenced: RFC 6716 Appendix A
 */
int32_t
media_opus_silk_multiply(
	int32_t a,
	int32_t b)
{
	/* Reports the product without its lowest 16 bits. */
	return (int32_t)(uint32_t)((uint64_t)((int64_t)a * b) >> 16);
}

/*
 * Divides by 2 to places, rounding down for negative values too.
 */
int64_t
media_opus_silk_floor(
	int64_t value,
	unsigned places)
{
	/* A value of 0 or more shifts as it is. */
	if (value >= 0)
		return value >> places;

	/* Reports the quotient of a negative value, rounded down. */
	return -((-(value + 1)) >> places) - 1;
}

/*
 * Keeps a sample within 16 bits.
 */
int16_t
media_opus_silk_sample(
	int64_t value)
{
	/* The two ends of the range. */
	if (value > INT16_MAX)
		return INT16_MAX;

	/* The lower end. */
	if (value < INT16_MIN)
		return INT16_MIN;

	/* Reports the value, which fits. */
	return (int16_t)value;
}

/*
 * Brings the past of a subframe to its gain: the LPC filter's values are
 * scaled by the ratio of the two gains, and the residual that a voiced
 * subframe's LTP filter looks back over is made again from the output at the
 * start of a frame and of the second half of an interpolated frame, and is
 * scaled by the same ratio otherwise.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9 and Appendix A
 */
static void
opus_silk_gain_change(
	struct opus_silk_work *work,
	struct media_opus_silk_synthesis *past,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	int32_t gain;
	int32_t ratio;
	int start;
	int place;

	/* The ratio of the last gain to this one; one when nothing changes. */
	start = (int)(subframe * work->samples);
	gain = frame->gain[subframe];
	ratio = OPUS_SILK_ONE_Q16;
	if (past->gain != 0 && past->gain != gain) {
		ratio = opus_silk_ratio(past->gain, gain);
		for (place = start - (int)MEDIA_OPUS_SILK_ORDER_WIDE; place < start; place++)
			work->filtered[place] = media_opus_silk_multiply(work->filtered[place], ratio);
	}

	/* Keeps the gain for the next subframe. */
	past->gain = gain;

	/* Only a voiced frame's LTP filter needs the residual of the past. */
	if (frame->voiced == 0)
		return;

	/* Made again from the output where the frame's filters begin. */
	if (subframe == 0U ||
	    (subframe == 2U && frame->interpolated != 0)) {
		opus_silk_rewhiten(work, frame, subframe);
		return;
	}

	/* Otherwise it goes on, at the new gain. */
	if (ratio != OPUS_SILK_ONE_Q16) {
		for (place = start - frame->lag[subframe] - 2; place < start; place++)
			work->residual[place] = media_opus_silk_multiply(work->residual[place], ratio);
	}
}

/*
 * Makes the residual of the samples before a voiced subframe that its LTP
 * filter reaches back over, from the output with the subframe's LPC filter,
 * divided by its gain.  The first subframe also scales it with the frame's
 * LTP scaling.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9 and Appendix A
 */
static void
opus_silk_rewhiten(
	struct opus_silk_work *work,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	int64_t sum;
	int32_t factor;
	int32_t whitened;
	int start;
	int place;
	unsigned k;

	/* The inverse of the gain, times four times the scaling at the start. */
	start = (int)(subframe * work->samples);
	factor = opus_silk_inverse(frame->gain[subframe]);
	if (subframe == 0U) {
		factor = media_opus_silk_multiply(factor, frame->ltp_scale);
		factor = opus_silk_low((int64_t)factor * 4);
	}

	/* Each sample the filter reaches, out of the output before it. */
	for (place = start - frame->lag[subframe] - 2; place < start; place++) {
		sum = (int64_t)work->output[place] * 4096;
		for (k = 0; k < work->order; k++)
			sum -= (int64_t)work->lpc[k] * work->output[place - (int)k - 1];

		/* Takes what the filter did not predict, as a sample. */
		whitened = media_opus_silk_sample(media_opus_silk_floor(sum + 2048, 12));
		work->residual[place] = media_opus_silk_multiply(factor, whitened);
	}
}

/*
 * Makes what a subframe's excitation and, when the frame is voiced, the LTP
 * filter of the residual a lag back give the LPC filter; a voiced frame also
 * keeps it as the residual.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9 and Appendix A
 */
static void
opus_silk_long_term(
	struct opus_silk_work *work,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	int64_t predicted;
	int64_t value;
	int start;
	int back;
	int place;
	unsigned k;

	/* Each sample in order, since the filter reads the ones just made. */
	start = (int)(subframe * work->samples);
	for (place = start; place < start + (int)work->samples; place++) {
		value = (int64_t)frame->excitation[place] * 64;
		if (frame->voiced != 0) {
			back = place - frame->lag[subframe] + 2;
			predicted = 2;
			for (k = 0; k < MEDIA_OPUS_SILK_TAPS; k++)
				predicted += media_opus_silk_multiply(work->residual[back - (int)k], 128 * (int32_t)frame->ltp[subframe][k]);

			/* Adds the prediction of the LTP filter. */
			value += 2 * (int64_t)opus_silk_low(predicted);
		}

		/* Gives the LPC filter the subframe's sample. */
		work->input[place] = opus_silk_low(value);
		if (frame->voiced != 0)
			work->residual[place] = opus_silk_low((int64_t)work->input[place] * 2);
	}
}

/*
 * Makes the output of a subframe: the LPC filter, then the gain, limited to
 * 16 bits.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.9 and Appendix A
 */
static void
opus_silk_short_term(
	struct opus_silk_work *work,
	const struct media_opus_silk_frame *frame,
	unsigned subframe)
{
	int64_t predicted;
	int32_t gain;
	int32_t scaled;
	int start;
	int place;
	unsigned k;

	/* The gain's top bits, which multiply the filter's values. */
	start = (int)(subframe * work->samples);
	gain = frame->gain[subframe] / 64;

	/* Filters each sample and applies the gain. */
	for (place = start; place < start + (int)work->samples; place++) {
		/* The prediction in Q10 from the values before, then this value in Q14. */
		predicted = (int64_t)(work->order / 2U);
		for (k = 0; k < work->order; k++)
			predicted += media_opus_silk_multiply(work->filtered[place - (int)k - 1], work->lpc[k]);

		/* Keeps the filter's new value. */
		work->filtered[place] = opus_silk_low((int64_t)work->input[place] + 16 * (int64_t)opus_silk_low(predicted));

		/* The sample: the value times the gain, rounded and limited. */
		scaled = media_opus_silk_multiply(work->filtered[place], gain);
		work->output[place] = media_opus_silk_sample(media_opus_silk_floor((int64_t)scaled + 128, 8));
	}
}

/* Gives the inverse of a Q16 gain, Q31. */
static int32_t
opus_silk_inverse(
	int32_t gain)
{
	int64_t value;
	int32_t normal;
	int32_t quotient;
	int32_t error;
	unsigned headroom;

	/* The gain moved up to 30 bits, a first quotient, and one step that corrects it. */
	headroom = opus_silk_headroom(gain);
	normal = opus_silk_low((int64_t)gain * ((int64_t)1 << headroom));
	quotient = 536870911 / (normal / 65536);
	error = opus_silk_low(((int64_t)536870912 - media_opus_silk_multiply(normal, quotient)) * 8);
	value = (int64_t)quotient * 65536 + media_opus_silk_floor((int64_t)error * quotient, 16);

	/* The quotient takes the places the gain was moved up by. */
	quotient = opus_silk_scaled(value, 14 - (int)headroom);

	/* Reports the inverse, Q31. */
	return quotient;
}

/* Gives the ratio of the previous Q16 gain to a new one, Q16. */
static int32_t
opus_silk_ratio(
	int32_t previous,
	int32_t gain)
{
	int64_t value;
	int32_t top;
	int32_t bottom;
	int32_t quotient;
	int32_t first;
	int32_t error;
	unsigned top_headroom;
	unsigned bottom_headroom;
	int places;

	/* Both moved up to 30 bits, a first quotient, and one step that corrects it. */
	top_headroom = opus_silk_headroom(previous);
	bottom_headroom = opus_silk_headroom(gain);
	top = opus_silk_low((int64_t)previous * ((int64_t)1 << top_headroom));
	bottom = opus_silk_low((int64_t)gain * ((int64_t)1 << bottom_headroom));
	quotient = 536870911 / (bottom / 65536);
	first = media_opus_silk_multiply(top, quotient);
	error = opus_silk_low((int64_t)top - 8 * media_opus_silk_floor((int64_t)bottom * first, 32));
	value = (int64_t)first + media_opus_silk_multiply(error, quotient);

	/* Back to Q16; a ratio too small for 32 places is nothing. */
	places = 13 + (int)top_headroom - (int)bottom_headroom;
	if (places >= 32)
		return 0;

	/* The quotient takes the places the two gains were moved up by. */
	quotient = opus_silk_scaled(value, places);

	/* Reports the ratio, Q16. */
	return quotient;
}

/* Gives the free bits below the sign bit of a positive value. */
static unsigned
opus_silk_headroom(
	int32_t value)
{
	unsigned places;

	/* A gain is at least 1.25 in Q16, so this ends. */
	places = 0;
	while (value < (1 << 30)) {
		value *= 2;
		places++;
	}

	/* Reports the free bits. */
	return places;
}

/* Gives value over 2 to places, or times it when places is negative, within 32 bits. */
static int32_t
opus_silk_scaled(
	int64_t value,
	int places)
{
	/* Down by a floor, or up. */
	if (places > 0)
		value = media_opus_silk_floor(value, (unsigned)places);
	else
		value *= (int64_t)1 << -places;

	/* The upper end. */
	if (value > INT32_MAX)
		return INT32_MAX;

	/* The lower end. */
	if (value < INT32_MIN)
		return INT32_MIN;

	/* Reports the value, which fits. */
	return (int32_t)value;
}

/* The low 32 bits of a sum, as the filters keep it. */
static int32_t
opus_silk_low(
	int64_t value)
{
	/* Reports the low 32 bits. */
	return (int32_t)(uint32_t)(uint64_t)value;
}
