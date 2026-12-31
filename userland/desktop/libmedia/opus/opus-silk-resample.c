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
 * The arithmetic is integer with 16-bit samples, as the synthesis's; only the
 * 48 kHz output is floating point.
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
static const int32_t opus_silk_all_pass[2][MEDIA_OPUS_SILK_STAGES] = {
	{ 1746, 14986, 39083 },
	{ 6854, 25769, 55542 }
};

/*
 * The interpolator's filter for each twelfth of a sample, in 1/32768: the
 * four taps of the first half, the other half being the taps of the mirrored
 * phase in the reverse order.
 *
 * Values referenced: RFC 6716 Appendix A silk/resampler_rom.c (silk_resampler_frac_FIR_12)
 */
static const int16_t opus_silk_interpolator[OPUS_SILK_PHASES][4] = {
	{ 189, -600, 617, 30567 },
	{ 117, -159, -1070, 29704 },
	{ 52, 221, -2392, 28276 },
	{ -4, 529, -3350, 26341 },
	{ -48, 758, -3956, 23973 },
	{ -80, 905, -4235, 21254 },
	{ -99, 972, -4222, 18278 },
	{ -107, 967, -3957, 15143 },
	{ -103, 896, -3487, 11950 },
	{ -91, 773, -2865, 8798 },
	{ -71, 611, -2143, 5784 },
	{ -46, 425, -1375, 2996 }
};

static void opus_silk_delayed(struct media_opus_silk_resampler *resampler, unsigned rate, const int16_t *input, unsigned count, int16_t *delayed);
static int16_t opus_silk_all_pass_chain(int32_t *state, const int32_t *coefficient, int16_t sample);

/*
 * Converts one channel's frame to 48 kHz.
 *
 * Procedure referenced: RFC 6716 section 4.2.9 and Appendix A
 */
void
media_opus_silk_resample(
	struct media_opus_silk_resampler *resampler,
	unsigned rate,
	const int16_t *input,
	unsigned count,
	float *output,
	unsigned stride)
{
	int16_t delayed[OPUS_SILK_RESAMPLE_MOST];
	int16_t doubled[MEDIA_OPUS_SILK_TAIL + 2U * OPUS_SILK_RESAMPLE_MOST];
	int32_t sum;
	int16_t sample;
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

	/* Keeps the end of the doubled signal for the next call. */
	memcpy(resampler->tail, doubled + 2U * count, sizeof(resampler->tail));

	/* The interpolation at 48 kHz, stepping in twelfths of a doubled sample. */
	step = rate / 2000U;
	outputs = count * 48U / (rate / 1000U);
	for (index = 0; index < outputs; index++) {
		position = index * step;
		place = position / OPUS_SILK_PHASES;
		phase = position % OPUS_SILK_PHASES;
		sum = 0;
		for (k = 0; k < 4U; k++) {
			sum += (int32_t)doubled[place + k] * opus_silk_interpolator[phase][k];
			sum += (int32_t)doubled[place + 4U + k] * opus_silk_interpolator[OPUS_SILK_PHASES - 1U - phase][3U - k];
		}

		/* Rounds the sum to a 16-bit sample. */
		sample = media_opus_silk_sample(media_opus_silk_floor((int64_t)sum + 16384, 15));
		output[index * stride] = (float)sample / 32768.0f;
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
	const int16_t *input,
	unsigned count,
	int16_t *delayed)
{
	unsigned length;

	/* The delay at each rate. */
	length = 0;
	if (rate == 12000U)
		length = 4;

	/* Takes the longer delay of 16 kHz. */
	if (rate == 16000U)
		length = 7;

	/* The samples kept from last time, then this time's but for the last ones, which are kept. */
	memcpy(delayed, resampler->delay, length * sizeof(delayed[0]));
	memcpy(delayed + length, input, (count - length) * sizeof(delayed[0]));
	memcpy(resampler->delay, input + count - length, length * sizeof(delayed[0]));
}

/*
 * Passes one sample through a chain of first-order all-pass filters in Q10
 * and rounds what comes out to 16 bits.
 */
static int16_t
opus_silk_all_pass_chain(
	int32_t *state,
	const int32_t *coefficient,
	int16_t sample)
{
	int32_t value;
	int32_t change;
	int32_t out;
	int16_t rounded;
	unsigned stage;

	/* Each stage feeds the next. */
	value = (int32_t)sample * 1024;
	for (stage = 0; stage < MEDIA_OPUS_SILK_STAGES; stage++) {
		change = media_opus_silk_multiply(value - state[stage], coefficient[stage]);
		out = state[stage] + change;
		state[stage] = value + change;
		value = out;
	}

	/* Rounds the Q10 value to a sample. */
	rounded = media_opus_silk_sample(media_opus_silk_floor((int64_t)value + 512, 10));

	/* Reports the sample. */
	return rounded;
}
