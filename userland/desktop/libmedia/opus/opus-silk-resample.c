/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversion of SILK's sound from its own rate, 8, 12 or 16 kHz, to
 * 48 kHz: a short delay, doubling the rate with two chains of first-order
 * all-pass filters, and an 8-tap interpolator from the doubled rate.  The
 * delay of the whole is near what the format gives each rate (RFC 6716 4.2.9).
 */

#include "opus-silk-private.h"

#include <string.h>

/* The most samples of one call: 20 ms at 16 kHz. */
#define OPUS_SILK_RESAMPLE_MOST		MEDIA_OPUS_SILK_SAMPLES

/* The twelfths of a sample of the doubled rate that a step is counted in. */
#define OPUS_SILK_PHASES		12U

/*
 * The coefficients of the two chains of all-pass filters, for the even and
 * the odd samples of the doubled rate, in 1/65536.
 *
 * Values referenced: RFC 6716 Appendix A silk/resampler_rom.c (silk_resampler_up2_hq_0, silk_resampler_up2_hq_1)
 */
static const float opus_silk_all_pass[2][MEDIA_OPUS_SILK_STAGES] = {
	{ 1746.0f, 14986.0f, 39083.0f },
	{ 6854.0f, 25769.0f, 55542.0f }
};

/*
 * The interpolator's filter for each twelfth of a sample, in 1/32768: the
 * four taps of the first half, the other half being the taps of the mirrored
 * phase in the reverse order.
 *
 * Values referenced: RFC 6716 Appendix A silk/resampler_rom.c (silk_resampler_frac_FIR_12)
 */
static const float opus_silk_interpolator[OPUS_SILK_PHASES][4] = {
	{ 189.0f, -600.0f, 617.0f, 30567.0f },
	{ 117.0f, -159.0f, -1070.0f, 29704.0f },
	{ 52.0f, 221.0f, -2392.0f, 28276.0f },
	{ -4.0f, 529.0f, -3350.0f, 26341.0f },
	{ -48.0f, 758.0f, -3956.0f, 23973.0f },
	{ -80.0f, 905.0f, -4235.0f, 21254.0f },
	{ -99.0f, 972.0f, -4222.0f, 18278.0f },
	{ -107.0f, 967.0f, -3957.0f, 15143.0f },
	{ -103.0f, 896.0f, -3487.0f, 11950.0f },
	{ -91.0f, 773.0f, -2865.0f, 8798.0f },
	{ -71.0f, 611.0f, -2143.0f, 5784.0f },
	{ -46.0f, 425.0f, -1375.0f, 2996.0f }
};

static void opus_silk_delayed(struct media_opus_silk_resampler *resampler, unsigned rate, const float *input, unsigned count, float *delayed);
static float opus_silk_all_pass_chain(float *state, const float *coefficient, float value);

/*
 * Converts one channel's frame to 48 kHz.
 *
 * Procedure referenced: RFC 6716 section 4.2.9 and Appendix A
 */
void
media_opus_silk_resample(
	struct media_opus_silk_resampler *resampler,
	unsigned rate,
	const float *input,
	unsigned count,
	float *output,
	unsigned stride)
{
	float delayed[OPUS_SILK_RESAMPLE_MOST];
	float doubled[MEDIA_OPUS_SILK_TAIL + 2U * OPUS_SILK_RESAMPLE_MOST];
	float value;
	unsigned step;
	unsigned position;
	unsigned place;
	unsigned phase;
	unsigned outputs;
	unsigned index;
	unsigned k;

	/* The input through its delay line. */
	opus_silk_delayed(resampler, rate, input, count, delayed);

	/* The doubled rate, after the end of the last call's. */
	memcpy(doubled, resampler->tail, sizeof(resampler->tail));
	for (index = 0; index < count; index++) {
		doubled[MEDIA_OPUS_SILK_TAIL + 2U * index] = opus_silk_all_pass_chain(resampler->stage[0], opus_silk_all_pass[0], delayed[index]);
		doubled[MEDIA_OPUS_SILK_TAIL + 2U * index + 1U] = opus_silk_all_pass_chain(resampler->stage[1], opus_silk_all_pass[1], delayed[index]);
	}
	memcpy(resampler->tail, doubled + 2U * count, sizeof(resampler->tail));

	/* The interpolation at 48 kHz, stepping in twelfths of a doubled sample. */
	step = rate / 2000U;
	outputs = count * 48U / (rate / 1000U);
	for (index = 0; index < outputs; index++) {
		position = index * step;
		place = position / OPUS_SILK_PHASES;
		phase = position % OPUS_SILK_PHASES;
		value = 0.0f;
		for (k = 0; k < 4U; k++) {
			value += doubled[place + k] * opus_silk_interpolator[phase][k];
			value += doubled[place + 4U + k] * opus_silk_interpolator[OPUS_SILK_PHASES - 1U - phase][3U - k];
		}
		output[index * stride] = value / 32768.0f;
	}
}

/*
 * Passes the input through the delay line of its rate.
 *
 * Values referenced: RFC 6716 Appendix A silk/resampler.c (delay_matrix_dec, the 48 kHz column)
 */
static void
opus_silk_delayed(
	struct media_opus_silk_resampler *resampler,
	unsigned rate,
	const float *input,
	unsigned count,
	float *delayed)
{
	unsigned length;

	/* The delay at each rate. */
	length = 0;
	if (rate == 12000U)
		length = 4;
	if (rate == 16000U)
		length = 7;

	/* The samples kept from last time, then this time's but for the last ones, which are kept. */
	memcpy(delayed, resampler->delay, length * sizeof(delayed[0]));
	memcpy(delayed + length, input, (count - length) * sizeof(delayed[0]));
	memcpy(resampler->delay, input + count - length, length * sizeof(delayed[0]));
}

/* Passes one value through a chain of first-order all-pass filters. */
static float
opus_silk_all_pass_chain(
	float *state,
	const float *coefficient,
	float value)
{
	float change;
	float out;
	unsigned stage;

	/* Each stage feeds the next. */
	for (stage = 0; stage < MEDIA_OPUS_SILK_STAGES; stage++) {
		change = coefficient[stage] / 65536.0f * (value - state[stage]);
		out = state[stage] + change;
		state[stage] = value + change;
		value = out;
	}

	return value;
}
