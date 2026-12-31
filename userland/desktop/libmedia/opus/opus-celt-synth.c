/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * From a CELT frame's coefficients to sound (RFC 6716 4.3.6 and 4.3.7): the
 * inverse MDCT with its short window and the overlap of two frames, the
 * post-filter that sharpens the pitch, and the de-emphasis.
 *
 * The inverse transform of n coefficients is one complex FFT of n/2 points,
 * whose size is always 15 times a power of two (60, 120, 240 or 480).
 */

#include "opus-celt-private.h"
#include "opus-celt.h"

#include "userland/desktop/libmedia/media-os.h"

#include <math.h>
#include <string.h>

#define OPUS_CELT_PI		3.14159265358979323846

/* The block lengths a transform can have, 120 to 960 coefficients. */
#define OPUS_CELT_LENGTHS	4U

/* The rotations of all block lengths, one for each point of each transform: 60 + 120 + 240 + 480. */
#define OPUS_CELT_ROTATIONS	900U

/* The shortest pitch period of the post-filter. */
#define OPUS_CELT_LEAST_PERIOD	15U

/* The de-emphasis filter's pole. */
#define OPUS_CELT_DEEMPHASIS	0.8500061035f

/* The scale from the transform's 16-bit range to samples from -1 to 1. */
#define OPUS_CELT_OUTPUT_SCALE	(1.0f / 32768.0f)

/*
 * The post-filter's three taps of each tapset, from the newest.
 *
 * Values referenced: RFC 6716 section 4.3.7.1.
 */
static const float opus_celt_taps[3][3] = {
	{ 0.3066406250f, 0.2170410156f, 0.1296386719f },
	{ 0.4638671875f, 0.2680664062f, 0.0f },
	{ 0.7998046875f, 0.1000976562f, 0.0f },
};

/*
 * The tables of the transform, built once and then only read: the low-overlap
 * window's rising half, the roots of unity of 480 points (a smaller transform
 * takes every second, fourth or eighth), and the rotations before and after
 * the FFT of each block length, the shortest first.
 */
static float opus_celt_window[MEDIA_OPUS_CELT_OVERLAP];
static struct media_opus_celt_complex opus_celt_roots[MEDIA_OPUS_CELT_POINTS];
static struct media_opus_celt_complex opus_celt_before[OPUS_CELT_ROTATIONS];
static struct media_opus_celt_complex opus_celt_after[OPUS_CELT_ROTATIONS];
static struct media_os_once opus_celt_synth_once = MEDIA_OS_ONCE_INIT;

static void opus_celt_synth_initialize(void);
static struct media_opus_celt_complex opus_celt_unit(double angle);
static void opus_celt_fft(const struct media_opus_celt_complex *input, unsigned stride, struct media_opus_celt_complex *output, unsigned points);
static void opus_celt_combine_two(struct media_opus_celt_complex *output, unsigned part, unsigned step);
static void opus_celt_combine_four(struct media_opus_celt_complex *output, unsigned part, unsigned step);
static void opus_celt_combine_any(struct media_opus_celt_complex *output, unsigned radix, unsigned part, unsigned step);
static struct media_opus_celt_complex opus_celt_multiply(struct media_opus_celt_complex a, struct media_opus_celt_complex b);
static void opus_celt_inverse(struct media_opus_celt_workspace *work, const float *coefficients, unsigned stride, unsigned length);
static void opus_celt_post_filter(float *sound, const float *input, unsigned from, unsigned count, const struct media_opus_celt_pitch *before, const struct media_opus_celt_pitch *now);
static float opus_celt_predict(const float *sound, const struct media_opus_celt_pitch *pitch);

/*
 * Builds the transform's tables once in the process.
 */
int
media_opus_celt_synth_prepare(
	void)
{
	int error;

	/* The first decoder builds the tables; the others wait for it. */
	error = media_os_once(&opus_celt_synth_once, opus_celt_synth_initialize);
	if (error != 0)
		return error;

	/* Succeeded: the tables are ready. */
	return 0;
}

/*
 * Gives the rising half of the window.
 */
const float *
media_opus_celt_window(
	void)
{
	/* The table that prepare built. */
	return opus_celt_window;
}

/*
 * Turns one channel's coefficients into sound.
 *
 * Procedure referenced: RFC 6716 section 4.3.7 and Appendix A
 */
void
media_opus_celt_synthesize(
	struct media_opus_celt_workspace *work,
	struct media_opus_celt_output *output,
	const float *coefficients,
	unsigned shift,
	int transient,
	const struct media_opus_celt_pitch *older,
	const struct media_opus_celt_pitch *last,
	const struct media_opus_celt_pitch *current,
	float *stereo)
{
	float *sound;
	float memory;
	unsigned frame;
	unsigned blocks;
	unsigned length;
	unsigned block;
	unsigned index;

	/* The frame's blocks: one long one, or 1 << shift short ones interleaved. */
	frame = MEDIA_OPUS_CELT_OVERLAP << shift;
	blocks = 1U;
	if (transient != 0)
		blocks = 1U << shift;

	/* Takes the length of each block. */
	length = frame / blocks;

	/* Each block's windowed samples add up at their place. */
	memset(work->sum, 0, (frame + MEDIA_OPUS_CELT_OVERLAP) * sizeof(work->sum[0]));
	for (block = 0; block < blocks; block++) {
		opus_celt_inverse(work, coefficients + block, blocks, length);
		for (index = 0; index < length + MEDIA_OPUS_CELT_OVERLAP; index++)
			work->sum[block * length + index] += work->segment[index];
	}

	/* The last frame's tail falls on this frame's start, and this frame's tail waits for the next. */
	for (index = 0; index < MEDIA_OPUS_CELT_OVERLAP; index++) {
		work->sum[index] += output->overlap[index];
		output->overlap[index] = work->sum[frame + index];
	}

	/* The post-filter goes from the parameters of the frame before the last to the last's. */
	sound = output->line + MEDIA_OPUS_CELT_HISTORY;
	opus_celt_post_filter(sound, work->sum, 0U, MEDIA_OPUS_CELT_OVERLAP, older, last);

	/* A frame longer than the window goes on to this frame's parameters. */
	if (shift > 0U)
		opus_celt_post_filter(sound, work->sum, MEDIA_OPUS_CELT_OVERLAP, frame - MEDIA_OPUS_CELT_OVERLAP, last, current);

	/* The de-emphasis undoes the encoder's high-pass tilt. */
	memory = output->deemphasis;
	for (index = 0; index < frame; index++) {
		memory = sound[index] + OPUS_CELT_DEEMPHASIS * memory;
		stereo[2U * index] = memory * OPUS_CELT_OUTPUT_SCALE;
	}

	/* Keeps the last value for the next frame. */
	output->deemphasis = memory;

	/* The newest samples stay as the past for the next frame. */
	memmove(output->line, output->line + frame, MEDIA_OPUS_CELT_HISTORY * sizeof(output->line[0]));
}

/* Builds the window, the roots of unity and the rotations. */
static void
opus_celt_synth_initialize(
	void)
{
	double angle;
	double rise;
	unsigned length;
	unsigned coefficients;
	unsigned base;
	unsigned point;

	/* The rising half of the window: the sine of pi/2 times the squared sine. */
	for (point = 0; point < MEDIA_OPUS_CELT_OVERLAP; point++) {
		angle = OPUS_CELT_PI * ((double)point + 0.5) / 240.0;
		rise = sin(angle);
		opus_celt_window[point] = (float)sin(0.5 * OPUS_CELT_PI * rise * rise);
	}

	/* The forward transform's roots of unity. */
	for (point = 0; point < MEDIA_OPUS_CELT_POINTS; point++) {
		angle = -2.0 * OPUS_CELT_PI * (double)point / (double)MEDIA_OPUS_CELT_POINTS;
		opus_celt_roots[point] = opus_celt_unit(angle);
	}

	/* Each length's rotations before and after its FFT. */
	base = 0;
	for (length = 0; length < OPUS_CELT_LENGTHS; length++) {
		coefficients = MEDIA_OPUS_CELT_OVERLAP << length;
		for (point = 0; point < coefficients / 2U; point++) {
			angle = -OPUS_CELT_PI * (double)(4U * point + 1U) / (double)(4U * coefficients);
			opus_celt_before[base + point] = opus_celt_unit(angle);
			angle = -OPUS_CELT_PI * (double)point / (double)coefficients;
			opus_celt_after[base + point] = opus_celt_unit(angle);
		}

		/* The next length's rotations follow. */
		base += coefficients / 2U;
	}
}

/* Gives the point of the unit circle at an angle. */
static struct media_opus_celt_complex
opus_celt_unit(
	double angle)
{
	struct media_opus_celt_complex unit;

	/* The angle's cosine and sine. */
	unit.re = (float)cos(angle);
	unit.im = (float)sin(angle);

	/* Reports the point. */
	return unit;
}

/*
 * The forward FFT of points numbers taken every stride-th from input, by
 * decimation in time with the radices 4, 2, 3 and 5.
 */
static void
opus_celt_fft(
	const struct media_opus_celt_complex *input,
	unsigned stride,
	struct media_opus_celt_complex *output,
	unsigned points)
{
	unsigned radix;
	unsigned part;
	unsigned step;
	unsigned index;

	/* One point is its own transform. */
	if (points == 1U) {
		output[0] = input[0];
		return;
	}

	/* The radix of this level. */
	if (points % 4U == 0U) {
		radix = 4U;
	} else if (points % 2U == 0U) {
		radix = 2U;
	} else if (points % 3U == 0U) {
		radix = 3U;
	} else {
		radix = 5U;
	}

	/* The transforms of the parts. */
	part = points / radix;
	for (index = 0; index < radix; index++)
		opus_celt_fft(input + index * stride, stride * radix, output + index * part, part);

	/* The parts combine into the whole, with the roots of this size. */
	step = MEDIA_OPUS_CELT_POINTS / points;
	if (radix == 4U) {
		opus_celt_combine_four(output, part, step);
	} else if (radix == 2U) {
		opus_celt_combine_two(output, part, step);
	} else {
		opus_celt_combine_any(output, radix, part, step);
	}
}

/* Combines two transforms of part points. */
static void
opus_celt_combine_two(
	struct media_opus_celt_complex *output,
	unsigned part,
	unsigned step)
{
	struct media_opus_celt_complex even;
	struct media_opus_celt_complex odd;
	unsigned index;

	/* The sum and difference of the two parts, the second turned by its root. */
	for (index = 0; index < part; index++) {
		even = output[index];
		odd = opus_celt_multiply(output[part + index], opus_celt_roots[index * step]);
		output[index].re = even.re + odd.re;
		output[index].im = even.im + odd.im;
		output[part + index].re = even.re - odd.re;
		output[part + index].im = even.im - odd.im;
	}
}

/* Combines four transforms of part points; the roots of four points are 1, -i, -1 and i. */
static void
opus_celt_combine_four(
	struct media_opus_celt_complex *output,
	unsigned part,
	unsigned step)
{
	struct media_opus_celt_complex term[4];
	struct media_opus_celt_complex sum;
	struct media_opus_celt_complex difference;
	struct media_opus_celt_complex odd_sum;
	struct media_opus_celt_complex odd_difference;
	unsigned index;

	/* One butterfly of four for each place in the parts. */
	for (index = 0; index < part; index++) {
		/* Each part turned by its root. */
		term[0] = output[index];
		term[1] = opus_celt_multiply(output[part + index], opus_celt_roots[index * step]);
		term[2] = opus_celt_multiply(output[2U * part + index], opus_celt_roots[2U * index * step]);
		term[3] = opus_celt_multiply(output[3U * part + index], opus_celt_roots[3U * index * step]);

		/* The sums and differences of the pairs. */
		sum.re = term[0].re + term[2].re;
		sum.im = term[0].im + term[2].im;
		difference.re = term[0].re - term[2].re;
		difference.im = term[0].im - term[2].im;
		odd_sum.re = term[1].re + term[3].re;
		odd_sum.im = term[1].im + term[3].im;
		odd_difference.re = term[1].re - term[3].re;
		odd_difference.im = term[1].im - term[3].im;

		/* The four outputs. */
		output[index].re = sum.re + odd_sum.re;
		output[index].im = sum.im + odd_sum.im;
		output[part + index].re = difference.re + odd_difference.im;
		output[part + index].im = difference.im - odd_difference.re;
		output[2U * part + index].re = sum.re - odd_sum.re;
		output[2U * part + index].im = sum.im - odd_sum.im;
		output[3U * part + index].re = difference.re - odd_difference.im;
		output[3U * part + index].im = difference.im + odd_difference.re;
	}
}

/* Combines radix (at most 5) transforms of part points. */
static void
opus_celt_combine_any(
	struct media_opus_celt_complex *output,
	unsigned radix,
	unsigned part,
	unsigned step)
{
	struct media_opus_celt_complex term[5];
	struct media_opus_celt_complex sum;
	struct media_opus_celt_complex turned;
	unsigned index;
	unsigned from;
	unsigned to;
	unsigned root;

	/* One butterfly of radix for each place in the parts. */
	for (index = 0; index < part; index++) {
		/* Each part turned by its root. */
		for (from = 0; from < radix; from++)
			term[from] = opus_celt_multiply(output[from * part + index], opus_celt_roots[from * index * step]);

		/* The transform of radix points over the turned values. */
		for (to = 0; to < radix; to++) {
			sum = term[0];
			for (from = 1; from < radix; from++) {
				root = from * to % radix;
				turned = opus_celt_multiply(term[from], opus_celt_roots[root * part * step]);
				sum.re += turned.re;
				sum.im += turned.im;
			}

			/* The point of the whole transform. */
			output[to * part + index] = sum;
		}
	}
}

/* Multiplies two complex numbers. */
static struct media_opus_celt_complex
opus_celt_multiply(
	struct media_opus_celt_complex a,
	struct media_opus_celt_complex b)
{
	struct media_opus_celt_complex product;

	/* The real and imaginary parts of the product. */
	product.re = a.re * b.re - a.im * b.im;
	product.im = a.re * b.im + a.im * b.re;

	/* Reports the product. */
	return product;
}

/*
 * The inverse MDCT of a block: length coefficients, taken every stride-th,
 * into the length + 120 samples that the window keeps, in work->segment.
 *
 * Procedure referenced: RFC 6716 section 4.3.7 and Appendix A
 */
static void
opus_celt_inverse(
	struct media_opus_celt_workspace *work,
	const float *coefficients,
	unsigned stride,
	unsigned length)
{
	const struct media_opus_celt_complex *before;
	const struct media_opus_celt_complex *after;
	struct media_opus_celt_complex folded;
	float *transform;
	float sample;
	unsigned half;
	unsigned base;
	unsigned first;
	unsigned time;
	unsigned point;
	unsigned index;

	/* The rotations of this length: they start after those of the shorter lengths. */
	half = length / 2U;
	base = half - MEDIA_OPUS_CELT_OVERLAP / 2U;
	before = opus_celt_before + base;
	after = opus_celt_after + base;

	/* Folds the coefficients into half as many complex numbers. */
	for (point = 0; point < half; point++) {
		folded.re = coefficients[2U * point * stride];
		folded.im = coefficients[(length - 1U - 2U * point) * stride];
		work->input[point] = opus_celt_multiply(folded, before[point]);
	}

	/* The FFT, then each result turned into two samples of the middle. */
	opus_celt_fft(work->input, 1U, work->output, half);
	transform = work->transform;
	for (point = 0; point < half; point++) {
		folded = opus_celt_multiply(work->output[point], after[point]);
		transform[2U * point] = folded.re;
		transform[length - 1U - 2U * point] = -folded.im;
	}

	/* The kept part of the 2 * length samples, by the transform's symmetries. */
	first = (length - MEDIA_OPUS_CELT_OVERLAP) / 2U;
	for (index = 0; index < length + MEDIA_OPUS_CELT_OVERLAP; index++) {
		time = first + index;
		if (time < half) {
			sample = transform[time + half];
		} else if (time < 3U * half) {
			sample = -transform[3U * half - 1U - time];
		} else {
			sample = -transform[time - 3U * half];
		}

		/* The window rises over the first 120 samples and falls over the last. */
		if (index < MEDIA_OPUS_CELT_OVERLAP) {
			sample *= opus_celt_window[index];
		} else if (index >= length) {
			sample *= opus_celt_window[MEDIA_OPUS_CELT_OVERLAP - 1U - (index - length)];
		}

		/* Keeps the windowed sample. */
		work->segment[index] = sample;
	}
}

/*
 * Runs the post-filter over count samples from the from-th: each output adds
 * the output of a pitch period before.  Over the first 120 samples the filter
 * of the old parameters fades into that of the new ones.
 *
 * Procedure referenced: RFC 6716 section 4.3.7.1 and Appendix A
 */
static void
opus_celt_post_filter(
	float *sound,
	const float *input,
	unsigned from,
	unsigned count,
	const struct media_opus_celt_pitch *before,
	const struct media_opus_celt_pitch *now)
{
	float rise;
	float old_part;
	float new_part;
	unsigned index;
	unsigned at;

	/* Without any gain the filter only copies. */
	if (before->gain == 0.0f && now->gain == 0.0f) {
		memcpy(sound + from, input + from, count * sizeof(sound[0]));
		return;
	}

	/* The cross-fade by the window's square, then the new filter alone. */
	for (index = 0; index < count; index++) {
		at = from + index;
		if (index < MEDIA_OPUS_CELT_OVERLAP) {
			rise = opus_celt_window[index] * opus_celt_window[index];
			old_part = opus_celt_predict(sound + at, before);
			new_part = opus_celt_predict(sound + at, now);
			sound[at] = input[at] + (1.0f - rise) * old_part + rise * new_part;
		} else {
			new_part = opus_celt_predict(sound + at, now);
			sound[at] = input[at] + new_part;
		}
	}
}

/* Gives what the pitch filter adds at the sample that sound points to, from the samples before it. */
static float
opus_celt_predict(
	const float *sound,
	const struct media_opus_celt_pitch *pitch)
{
	const float *taps;
	const float *past;
	unsigned period;
	float sum;

	/* A period below 15 would reach the samples not made yet. */
	period = pitch->period;
	if (period < OPUS_CELT_LEAST_PERIOD)
		period = OPUS_CELT_LEAST_PERIOD;

	/* Five taps around one period back. */
	taps = opus_celt_taps[pitch->tapset];
	past = sound - period;
	sum = taps[0] * past[0];
	sum += taps[1] * (past[-1] + past[1]);
	sum += taps[2] * (past[-2] + past[2]);

	/* Reports what the filter adds. */
	return pitch->gain * sum;
}
