/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The change of rate of a stream of two channels (resample.h).
 *
 * A frame of the new rate is the sum of the frames of the old rate around
 * its place, each weighted by a sinc function under a Kaiser window.  The
 * weights are made once for 128 places between two frames, and the weights
 * of a place between two of those are drawn on a straight line.  When the
 * rate falls, the filter passes less and reaches further, by the ratio, so
 * that nothing folds back into the sound.
 */

#include "webaudio/resample.h"
#include "webaudio/graph.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The places between two frames that have weights of their own. */
#define RESAMPLE_PHASES		128U

/* The frames taken on each side of a place when the rate does not fall. */
#define RESAMPLE_TAPS		16U

/* The part of the lower rate's half that passes, and the shape of the window. */
#define RESAMPLE_CUTOFF		0.95
#define RESAMPLE_BETA		6.5

/* The most the rate may fall by. */
#define RESAMPLE_RATIO_MAX	64.0

/* The half turn of a circle, and the most terms of the window's function. */
#define RESAMPLE_PI		3.14159265358979323846
#define RESAMPLE_TERMS		64

/*
 * A change of rate: the weights of each place and the frames of the old
 * rate not left behind yet.  position is where the next frame of the new
 * rate lies, counted in frames of history.
 */
struct webaudio_resample {
	double step;			/* frames of the old rate for one of the new */
	double position;
	size_t taps;			/* on each side of a place */
	size_t length;			/* twice taps */
	size_t fill;			/* the frames in history */
	size_t room;			/* the frames history holds, for each channel */
	float *table;			/* RESAMPLE_PHASES + 1 rows of length weights */
	float *history;			/* the left channel, then the right */
};

static double resample_bessel(double x);
static void resample_table(struct webaudio_resample *resample, double cutoff);
static void resample_frame(const struct webaudio_resample *resample, size_t base, double phase, float *frame);

/*
 * Makes the change from one rate to another.
 */
int
webaudio_resample_create(
	double from_rate,
	double to_rate,
	struct webaudio_resample **resample)
{
	struct webaudio_resample *made;
	double ratio;
	double cutoff;
	int from_finite;
	int to_finite;

	*resample = NULL;

	/* Both rates are positive numbers, and the rate does not fall too far. */
	from_finite = isfinite(from_rate);
	to_finite = isfinite(to_rate);
	if (!from_finite || !to_finite)
		return EINVAL;
	if (from_rate <= 0.0 || to_rate <= 0.0 || from_rate > to_rate * RESAMPLE_RATIO_MAX)
		return EINVAL;

	/* Allocates the change. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* A falling rate reaches further and passes less, by the ratio. */
	ratio = from_rate / to_rate;
	made->step = ratio;
	made->taps = RESAMPLE_TAPS;
	cutoff = RESAMPLE_CUTOFF;
	if (ratio > 1.0) {
		made->taps = (size_t)ceil((double)RESAMPLE_TAPS * ratio);
		cutoff = RESAMPLE_CUTOFF / ratio;
	}
	made->length = made->taps * 2U;

	/* The history holds what the filter still reaches and one quantum more. */
	made->room = made->length + WEBAUDIO_QUANTUM;

	/* The weights of every place. */
	made->table = calloc((size_t)(RESAMPLE_PHASES + 1U) * made->length, sizeof(float));
	if (made->table == NULL) {
		webaudio_resample_destroy(made);
		return ENOMEM;
	}
	resample_table(made, cutoff);

	/* The frames of both channels. */
	made->history = calloc(made->room * 2U, sizeof(float));
	if (made->history == NULL) {
		webaudio_resample_destroy(made);
		return ENOMEM;
	}

	/* Begins with silence behind the first frame. */
	webaudio_resample_reset(made);

	/* Succeeded: the caller has the change. */
	*resample = made;
	return 0;
}

/*
 * Frees a change of rate.
 */
void
webaudio_resample_destroy(
	struct webaudio_resample *resample)
{
	/* Nothing was made. */
	if (resample == NULL)
		return;

	free(resample->table);
	free(resample->history);
	free(resample);
}

/*
 * Forgets the frames given.
 */
void
webaudio_resample_reset(
	struct webaudio_resample *resample)
{
	/* Silence stands before the first frame, which is at the first place. */
	memset(resample->history, 0, resample->room * 2U * sizeof(float));
	resample->fill = resample->taps - 1U;
	resample->position = (double)(resample->taps - 1U);
}

/*
 * Reports the most frames one take gives.
 */
size_t
webaudio_resample_room(
	const struct webaudio_resample *resample,
	size_t count)
{
	double frames;

	/* The frames that fit into the new ones, and the two a rounding may add. */
	frames = ceil((double)count / resample->step);

	/* Reports the most. */
	return (size_t)frames + 2U;
}

/*
 * Takes frames of the two channels and writes what they allow.
 */
size_t
webaudio_resample_take(
	struct webaudio_resample *resample,
	const float *left,
	const float *right,
	size_t count,
	float *output)
{
	double whole;
	double phase;
	size_t base;
	size_t made;
	size_t drop;
	size_t kept;

	/* Adds the frames to the history of each channel. */
	memcpy(resample->history + resample->fill, left, count * sizeof(float));
	memcpy(resample->history + resample->room + resample->fill, right, count * sizeof(float));
	resample->fill += count;

	/* Makes every frame whose filter reaches only frames that are there. */
	made = 0;
	for (;;) {
		whole = floor(resample->position);
		base = (size_t)whole;
		if (base + resample->taps >= resample->fill)
			break;
		phase = resample->position - whole;
		resample_frame(resample, base, phase, output + made * 2U);
		made++;
		resample->position += resample->step;
	}

	/* Leaves behind the frames no filter reaches again. */
	whole = floor(resample->position);
	base = (size_t)whole;
	if (base + 1U > resample->taps) {
		drop = base + 1U - resample->taps;
		if (drop > resample->fill)
			drop = resample->fill;
		kept = resample->fill - drop;
		memmove(resample->history, resample->history + drop, kept * sizeof(float));
		memmove(resample->history + resample->room, resample->history + resample->room + drop, kept * sizeof(float));
		resample->fill = kept;
		resample->position -= (double)drop;
	}

	/* Reports the frames made. */
	return made;
}

/* The modified Bessel function of order 0, which shapes the window. */
static double
resample_bessel(
	double x)
{
	double sum;
	double term;
	double half;
	int k;

	/* The series of the function, until a term no longer counts. */
	half = x / 2.0;
	sum = 1.0;
	term = 1.0;
	for (k = 1; k < RESAMPLE_TERMS; k++) {
		term *= (half / (double)k) * (half / (double)k);
		sum += term;
		if (term < sum * 1.0e-18)
			break;
	}

	/* Reports the value. */
	return sum;
}

/* Makes the weights of every place, each row summing to 1. */
static void
resample_table(
	struct webaudio_resample *resample,
	double cutoff)
{
	float *row;
	double offset;
	double distance;
	double part;
	double window;
	double argument;
	double wave;
	double sum;
	double whole_window;
	size_t phase;
	size_t index;

	/* A row for each place, from a frame to the next one, both included. */
	whole_window = resample_bessel(RESAMPLE_BETA);
	for (phase = 0; phase <= RESAMPLE_PHASES; phase++) {
		row = resample->table + phase * resample->length;
		offset = (double)phase / (double)RESAMPLE_PHASES;
		sum = 0.0;
		for (index = 0; index < resample->length; index++) {
			/* The distance from the place to the frame, and where it lies in the window. */
			distance = offset + (double)(resample->taps - 1U) - (double)index;
			part = distance / (double)resample->taps;
			window = 0.0;
			if (part > -1.0 && part < 1.0)
				window = resample_bessel(RESAMPLE_BETA * sqrt(1.0 - part * part)) / whole_window;

			/* The sinc of the distance, which is 1 at no distance. */
			argument = RESAMPLE_PI * cutoff * distance;
			wave = 1.0;
			if (argument != 0.0)
				wave = sin(argument) / argument;

			row[index] = (float)(cutoff * wave * window);
			sum += (double)row[index];
		}

		/* A steady sound keeps its level at every place. */
		for (index = 0; index < resample->length; index++)
			row[index] = (float)((double)row[index] / sum);
	}
}

/* Weighs the frames around a place into one frame of two channels. */
static void
resample_frame(
	const struct webaudio_resample *resample,
	size_t base,
	double phase,
	float *frame)
{
	const float *first;
	const float *second;
	const float *left;
	const float *right;
	double scaled;
	double whole;
	float mix;
	float weight;
	float sum_left;
	float sum_right;
	size_t row;
	size_t index;

	/* The two rows of weights around the place, and how far between them it is. */
	scaled = phase * (double)RESAMPLE_PHASES;
	whole = floor(scaled);
	row = (size_t)whole;
	mix = (float)(scaled - whole);
	first = resample->table + row * resample->length;
	second = first + resample->length;

	/* The frames from taps - 1 before the place's frame to taps after it. */
	left = resample->history + base + 1U - resample->taps;
	right = left + resample->room;
	sum_left = 0.0f;
	sum_right = 0.0f;
	for (index = 0; index < resample->length; index++) {
		weight = first[index] + (second[index] - first[index]) * mix;
		sum_left += left[index] * weight;
		sum_right += right[index] * weight;
	}

	frame[0] = sum_left;
	frame[1] = sum_right;
}
