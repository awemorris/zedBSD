/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The IIR filter node of Web Audio (effect.h): the filter whose coefficients
 * the maker gives, by the difference equation
 *
 *   a0 y[n] = sum b[k] x[n-k] - sum (k >= 1) a[k] y[n-k]
 *
 * with 1 to 20 of each.  The coefficients are divided by a0 once, at the
 * making, and never change.  Each channel keeps the last 20 samples in and
 * out in two rings, in double.
 *
 * While the input is heard, or any sample kept is at least 1e-10, the node
 * lingers, so that a filter rings to its end after its input stops.  That is
 * well below the level of silence elsewhere, as the tail of a filter is
 * compared closely.  A channel whose answer is not a number a float holds
 * starts again from nothing and gives 0 for the rest of the quantum.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <string.h>

/* Pi, to double precision. */
#define IIR_PI			3.14159265358979323846

/* The most coefficients of one side, and so the samples kept of each side of a channel. */
#define IIR_MOST		20U

/* An answer this near 0 is kept as 0, so that a dying tail never turns into slow denormal numbers. */
#define IIR_TINY		1.0e-30

/* A filter rings while a sample it keeps is at least this. */
#define IIR_QUIET		1.0e-10

/*
 * An IIR filter node: its coefficients, divided by a0, and what it keeps of
 * each channel.  newest is the place in the rings of the last frame taken,
 * the same for every channel.
 */
struct iir_node {
	struct webaudio_node node;
	double forward[IIR_MOST];		/* b */
	double back[IIR_MOST];			/* a; the first is 1 */
	uint32_t forward_count;
	uint32_t back_count;
	uint32_t channels;			/* whose samples are kept */
	uint32_t newest;
	int ringing;				/* what it keeps is loud enough to be heard again */
	double input[WEBAUDIO_CHANNELS_MAX][IIR_MOST];
	double output[WEBAUDIO_CHANNELS_MAX][IIR_MOST];
};

static int iir_open(struct webaudio_node *node);
static void iir_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static int iir_usable(const struct webaudio_coefficients *coefficients);
static int iir_all_finite(const double *values, uint32_t count);
static void iir_filter(struct iir_node *iir, uint32_t channel, const float *input, float *output);
static void iir_reshape(struct iir_node *iir, uint32_t channels);
static int iir_keeps_sound(const struct iir_node *iir);
static void iir_forget(struct iir_node *iir);
static void iir_mute(struct webaudio_node *node);
static void iir_polynomial(const double *values, uint32_t count, double step_real, double step_imaginary, double *real, double *imaginary);

const struct webaudio_kind webaudio_kind_iir = {
	"iir-filter", 1, 1, sizeof(struct iir_node), 0, iir_open, NULL, iir_process, NULL, 0, 0
};

/*
 * Gives the filter's magnitude and phase at each frequency in hertz; a
 * frequency below 0 or above half the rate gives NaN for both.
 */
void
webaudio_iir_response(
	struct webaudio_node *node,
	const float *frequency,
	float *magnitude,
	float *phase,
	uint32_t count)
{
	const struct iir_node *iir;
	double rate;
	double angle;
	double cosine;
	double sine;
	double above_real;
	double above_imaginary;
	double below_real;
	double below_imaginary;
	double above_size;
	double below_size;
	double across;
	double along;
	uint32_t index;

	/* Only an IIR filter has this response; its coefficients never change, so no lock is needed. */
	if (node->kind != &webaudio_kind_iir)
		return;
	iir = (const struct iir_node *)node;

	/* The transfer function at each frequency on the unit circle. */
	rate = webaudio_graph_rate(node->graph);
	for (index = 0; index < count; index++) {
		/* A frequency the graph cannot carry has no response. */
		if (!(frequency[index] >= 0.0f) || (double)frequency[index] > rate / 2.0) {
			magnitude[index] = NAN;
			phase[index] = NAN;
			continue;
		}

		/* z^-1 at the angle of the frequency, and both polynomials of it. */
		angle = 2.0 * IIR_PI * (double)frequency[index] / rate;
		cosine = cos(angle);
		sine = sin(angle);
		iir_polynomial(iir->forward, iir->forward_count, cosine, -sine, &above_real, &above_imaginary);
		iir_polynomial(iir->back, iir->back_count, cosine, -sine, &below_real, &below_imaginary);

		/* Their ratio's size, and the angle of the numerator times the conjugate of the denominator. */
		above_size = hypot(above_real, above_imaginary);
		below_size = hypot(below_real, below_imaginary);
		across = above_imaginary * below_real - above_real * below_imaginary;
		along = above_real * below_real + above_imaginary * below_imaginary;
		magnitude[index] = (float)(above_size / below_size);
		phase[index] = (float)atan2(across, along);
	}
}

/* Takes the coefficients of the setting, divided by a0; nothing kept of one channel. */
static int
iir_open(
	struct webaudio_node *node)
{
	const struct webaudio_coefficients *coefficients;
	struct iir_node *iir;
	uint32_t index;
	double first;
	int usable;

	/* The coefficients make a filter. */
	coefficients = node->setting;
	if (coefficients == NULL)
		return EINVAL;
	usable = iir_usable(coefficients);
	if (!usable)
		return EINVAL;

	/* Divided by a0 once, so that the equation need not be. */
	iir = (struct iir_node *)node;
	first = coefficients->back[0];
	for (index = 0; index < coefficients->forward_count; index++)
		iir->forward[index] = coefficients->forward[index] / first;
	for (index = 0; index < coefficients->back_count; index++)
		iir->back[index] = coefficients->back[index] / first;
	iir->forward_count = coefficients->forward_count;
	iir->back_count = coefficients->back_count;
	iir->channels = 1;

	/* Succeeded: the rest, the samples kept among it, is 0 already. */
	return 0;
}

/* Filters one quantum, and lingers while the filter rings. */
static void
iir_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct iir_node *iir;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	const float *samples;
	uint32_t channels;
	uint32_t channel;
	uint32_t index;
	int idle;
	int audible;
	int ringing;
	int silent;
	int error;

	(void)quantum;
	iir = (struct iir_node *)node;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* Silence into a filter that does not ring leaves nothing to filter. */
	idle = 0;
	if (input->silent && !iir->ringing)
		idle = 1;

	/* The input's channels; a silent input leaves those still ringing. */
	channels = input->channels;
	if (input->silent && node->lingering)
		channels = iir->channels;
	iir_reshape(iir, channels);

	/* Nothing to filter is silence out. */
	if (idle) {
		iir_forget(iir);

		/* A filter that lingered has rung out. */
		if (node->lingering)
			webaudio_graph_finish(node);

		/* Gives silence of as many channels. */
		error = webaudio_bus_set(output, channels);
		if (error != 0) {
			iir_mute(node);
			return;
		}
		webaudio_bus_silence(output);
		return;
	}

	/* An output that cannot be made is silence this quantum. */
	error = webaudio_bus_set(output, channels);
	if (error != 0) {
		iir_mute(node);
		return;
	}

	/* Each channel through the equation, silence where the input has none. */
	for (channel = 0; channel < channels; channel++) {
		samples = NULL;
		if (!input->silent && channel < input->channels)
			samples = input->samples + (size_t)channel * WEBAUDIO_QUANTUM;
		iir_filter(iir, channel, samples, output->samples + (size_t)channel * WEBAUDIO_QUANTUM);
	}
	iir->newest = (iir->newest + WEBAUDIO_QUANTUM) % IIR_MOST;

	/* An output of zeros is marked silent, so that what it feeds need not work. */
	silent = 1;
	for (index = 0; index < channels * WEBAUDIO_QUANTUM; index++) {
		if (output->samples[index] != 0.0f) {
			silent = 0;
			break;
		}
	}
	output->silent = silent;

	/* Keeps the node while sound comes in or rings. */
	ringing = iir_keeps_sound(iir);
	iir->ringing = ringing;
	audible = webaudio_bus_audible(input);
	if (audible || ringing) {
		webaudio_graph_linger(node);
		return;
	}

	/* Silence in and nothing left to ring: what is kept is dropped. */
	iir_forget(iir);
	if (node->lingering)
		webaudio_graph_finish(node);
}

/* Whether the coefficients make a filter: 1 to 20 of each, all finite, a0 not 0 and some b not 0. */
static int
iir_usable(
	const struct webaudio_coefficients *coefficients)
{
	uint32_t index;
	int finite;

	/* The counts first: the arrays are read by them. */
	if (coefficients->forward_count == 0U || coefficients->forward_count > IIR_MOST)
		return 0;
	if (coefficients->back_count == 0U || coefficients->back_count > IIR_MOST)
		return 0;

	/* Then every coefficient is a number. */
	finite = iir_all_finite(coefficients->forward, coefficients->forward_count);
	if (!finite)
		return 0;
	finite = iir_all_finite(coefficients->back, coefficients->back_count);
	if (!finite)
		return 0;

	/* The equation is solved for y[n], which a0 multiplies. */
	if (coefficients->back[0] == 0.0)
		return 0;

	/* A numerator of zeros is no filter. */
	for (index = 0; index < coefficients->forward_count; index++) {
		if (coefficients->forward[index] != 0.0)
			return 1;
	}

	/* Every forward coefficient is 0. */
	return 0;
}

/* Whether every value is a finite number. */
static int
iir_all_finite(
	const double *values,
	uint32_t count)
{
	uint32_t index;
	int finite;

	/* The first that is not answers. */
	for (index = 0; index < count; index++) {
		finite = isfinite(values[index]);
		if (!finite)
			return 0;
	}

	/* Every one is. */
	return 1;
}

/* Runs one quantum of one channel through the equation; a NULL input is silence. */
static void
iir_filter(
	struct iir_node *iir,
	uint32_t channel,
	const float *input,
	float *output)
{
	double *in;
	double *out;
	double sum;
	double size;
	uint32_t frame;
	uint32_t at;
	uint32_t k;

	/* The channel's rings, at the last frame of the quantum before. */
	in = iir->input[channel];
	out = iir->output[channel];
	at = iir->newest;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		/* The frame's input takes the place of the oldest kept. */
		at = (at + 1U) % IIR_MOST;
		in[at] = 0.0;
		if (input != NULL)
			in[at] = (double)input[frame];

		/* The inputs, newest first, and then the outputs before this frame. */
		sum = 0.0;
		for (k = 0; k < iir->forward_count; k++)
			sum += iir->forward[k] * in[(at + IIR_MOST - k) % IIR_MOST];
		for (k = 1; k < iir->back_count; k++)
			sum -= iir->back[k] * out[(at + IIR_MOST - k) % IIR_MOST];

		/* An answer no float holds starts the channel again from nothing. */
		size = fabs(sum);
		if (!(size <= (double)FLT_MAX)) {
			memset(in, 0, sizeof(iir->input[channel]));
			memset(out, 0, sizeof(iir->output[channel]));
			memset(output + frame, 0, (size_t)(WEBAUDIO_QUANTUM - frame) * sizeof(float));
			return;
		}
		if (size < IIR_TINY)
			sum = 0.0;
		out[at] = sum;
		output[frame] = (float)sum;
	}
}

/* Keeps samples of that many channels: the added ones, and those given up, start from 0. */
static void
iir_reshape(
	struct iir_node *iir,
	uint32_t channels)
{
	uint32_t channel;

	/* The channels between the old number and the new. */
	for (channel = channels; channel < iir->channels; channel++) {
		memset(iir->input[channel], 0, sizeof(iir->input[channel]));
		memset(iir->output[channel], 0, sizeof(iir->output[channel]));
	}
	for (channel = iir->channels; channel < channels; channel++) {
		memset(iir->input[channel], 0, sizeof(iir->input[channel]));
		memset(iir->output[channel], 0, sizeof(iir->output[channel]));
	}
	iir->channels = channels;
}

/* Whether any sample kept is loud enough to be heard again. */
static int
iir_keeps_sound(
	const struct iir_node *iir)
{
	uint32_t channel;
	uint32_t index;
	double taken;
	double given;

	/* The first sample that is loud enough answers. */
	for (channel = 0; channel < iir->channels; channel++) {
		for (index = 0; index < IIR_MOST; index++) {
			taken = fabs(iir->input[channel][index]);
			given = fabs(iir->output[channel][index]);
			if (taken >= IIR_QUIET || given >= IIR_QUIET)
				return 1;
		}
	}

	/* Every one is silence. */
	return 0;
}

/* Keeps nothing of any channel. */
static void
iir_forget(
	struct iir_node *iir)
{
	memset(iir->input, 0, (size_t)iir->channels * sizeof(iir->input[0]));
	memset(iir->output, 0, (size_t)iir->channels * sizeof(iir->output[0]));
	iir->ringing = 0;
}

/* Makes the output one channel of silence. */
static void
iir_mute(
	struct webaudio_node *node)
{
	struct webaudio_bus *output;
	int error;

	/* One channel always fits, as every bus holds one from the start. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);
}

/* A polynomial in z^-1 at one value of it, by Horner's rule. */
static void
iir_polynomial(
	const double *values,
	uint32_t count,
	double step_real,
	double step_imaginary,
	double *real,
	double *imaginary)
{
	double held_real;
	double held_imaginary;
	double next;
	uint32_t index;

	/* From the highest power down: times z^-1, plus the next coefficient. */
	held_real = values[count - 1U];
	held_imaginary = 0.0;
	for (index = count - 1U; index > 0U; index--) {
		next = held_real * step_real - held_imaginary * step_imaginary + values[index - 1U];
		held_imaginary = held_real * step_imaginary + held_imaginary * step_real;
		held_real = next;
	}

	/* Gives the value's two parts. */
	*real = held_real;
	*imaginary = held_imaginary;
}
