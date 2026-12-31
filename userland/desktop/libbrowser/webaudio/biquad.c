/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The biquad filter of Web Audio (effect.h): eight second order filters, each
 * the difference equation
 *
 *   y[n] = b0 x[n] + b1 x[n-1] + b2 x[n-2] - a1 y[n-1] - a2 y[n-2]
 *
 * with the coefficients the Web Audio specification gives for its type from
 * the frequency (detuned), Q and gain of each frame.  Where a formula has no
 * value (a frequency at 0 or at half the rate, a Q of 0 or less where Q is a
 * ratio) the filter is the limit of the formula, a plain factor.  Each
 * channel keeps the last two samples in and out.  While any of them, or any
 * sample the last quantum gave, is loud enough to be heard the node lingers,
 * so that a filter rings to its end after its input stops.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"
#include "webaudio/param.h"

#include <float.h>
#include <math.h>
#include <string.h>

/* Pi, to double precision. */
#define BIQUAD_PI		3.14159265358979323846

/* The samples kept of each channel: x[n-1], x[n-2], y[n-1] and y[n-2]. */
#define BIQUAD_KEPT		4U

/* The coefficients of one frame, already divided by a0. */
struct biquad_coefficients {
	double b0;
	double b1;
	double b2;
	double a1;
	double a2;
};

/* The values of the four parameters at one frame. */
struct biquad_settings {
	float frequency;
	float detune;
	float quality;
	float gain;
};

/*
 * A biquad filter node: its type, the samples it keeps of each channel and
 * whether it still rings after the last quantum.
 */
struct biquad_node {
	struct webaudio_node node;
	enum webaudio_filter type;
	uint32_t channels;			/* whose samples are kept */
	int ringing;				/* what it keeps or gave last is loud enough to be heard */
	double state[WEBAUDIO_CHANNELS_MAX][BIQUAD_KEPT];
};

static int biquad_open(struct webaudio_node *node);
static void biquad_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void biquad_reshape(struct biquad_node *biquad, uint32_t channels);
static int biquad_keeps_sound(const struct biquad_node *biquad);
static void biquad_forget(struct biquad_node *biquad);
static int biquad_table(struct biquad_node *biquad, const struct webaudio_quantum *quantum, int design, struct biquad_coefficients *table);
static void biquad_design(enum webaudio_filter type, const struct biquad_settings *settings, double rate, struct biquad_coefficients *coefficients);
static double biquad_frequency(const struct biquad_settings *settings, double rate);
static int biquad_uses_ratio(enum webaudio_filter type);
static void biquad_factor(double factor, struct biquad_coefficients *coefficients);
static double biquad_edge(enum webaudio_filter type, int bottom, double amplitude);
static double biquad_flat(enum webaudio_filter type, double amplitude);
static int biquad_finite(const struct biquad_coefficients *coefficients);
static void biquad_formula(enum webaudio_filter type, double angle, double quality, double amplitude, struct biquad_coefficients *coefficients);
static void biquad_filter(double *state, const float *input, float *output, const struct biquad_coefficients *table, int constant);
static void biquad_mute(struct webaudio_node *node);

/* The four parameters: the frequency is held to half the rate by the node, and the most gain is 40 log10(FLT_MAX). */
static const struct webaudio_param_info biquad_params[] = {
	{ "frequency", 350.0f, 0.0f, FLT_MAX, 1 },
	{ "detune", 0.0f, -153600.0f, 153600.0f, 1 },
	{ "Q", 1.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "gain", 0.0f, -FLT_MAX, 1541.27368f, 1 }
};

const struct webaudio_kind webaudio_kind_biquad = {
	"biquad-filter", 1, 1, sizeof(struct biquad_node), 0, biquad_open, NULL, biquad_process, biquad_params, 4, 0
};

/*
 * Chooses the filter's type; the samples it keeps go on.
 */
void
webaudio_biquad_set_type(
	struct webaudio_node *node,
	enum webaudio_filter type)
{
	/* Only a biquad has a type, and only the eight there are. */
	if (node->kind != &webaudio_kind_biquad || type > WEBAUDIO_ALLPASS)
		return;

	/* The next quantum is filtered by it. */
	webaudio_graph_lock(node->graph);

	((struct biquad_node *)node)->type = type;

	webaudio_graph_unlock(node->graph);
}

/*
 * Gives the filter's magnitude and phase at each frequency in hertz, by its
 * parameters' values now; a frequency below 0 or above half the rate gives
 * NaN for both.
 */
void
webaudio_biquad_response(
	struct webaudio_node *node,
	const float *frequency,
	float *magnitude,
	float *phase,
	uint32_t count)
{
	struct biquad_settings settings;
	struct biquad_coefficients coefficients;
	enum webaudio_filter type;
	double rate;
	double angle;
	double cosine;
	double sine;
	double twice_cosine;
	double twice_sine;
	double above_real;
	double above_imaginary;
	double below_real;
	double below_imaginary;
	double above_size;
	double below_size;
	double across;
	double along;
	uint32_t index;

	/* Only a biquad has a response. */
	if (node->kind != &webaudio_kind_biquad)
		return;

	/* The parameters' values and the type as they are now. */
	settings.frequency = webaudio_param_read(&node->params[0]);
	settings.detune = webaudio_param_read(&node->params[1]);
	settings.quality = webaudio_param_read(&node->params[2]);
	settings.gain = webaudio_param_read(&node->params[3]);
	webaudio_graph_lock(node->graph);

	type = ((struct biquad_node *)node)->type;

	webaudio_graph_unlock(node->graph);

	/* The coefficients they give. */
	rate = webaudio_graph_rate(node->graph);
	biquad_design(type, &settings, rate, &coefficients);

	/* The transfer function at each frequency on the unit circle. */
	for (index = 0; index < count; index++) {
		/* A frequency the graph cannot carry has no response. */
		if (!(frequency[index] >= 0.0f) || (double)frequency[index] > rate / 2.0) {
			magnitude[index] = NAN;
			phase[index] = NAN;
			continue;
		}

		/* z^-1 and z^-2 at the angle of the frequency. */
		angle = 2.0 * BIQUAD_PI * (double)frequency[index] / rate;
		cosine = cos(angle);
		sine = sin(angle);
		twice_cosine = cos(2.0 * angle);
		twice_sine = sin(2.0 * angle);

		/* The numerator and the denominator. */
		above_real = coefficients.b0 + coefficients.b1 * cosine + coefficients.b2 * twice_cosine;
		above_imaginary = -(coefficients.b1 * sine + coefficients.b2 * twice_sine);
		below_real = 1.0 + coefficients.a1 * cosine + coefficients.a2 * twice_cosine;
		below_imaginary = -(coefficients.a1 * sine + coefficients.a2 * twice_sine);

		/* Their ratio's size, and the angle of the numerator times the conjugate of the denominator. */
		above_size = hypot(above_real, above_imaginary);
		below_size = hypot(below_real, below_imaginary);
		across = above_imaginary * below_real - above_real * below_imaginary;
		along = above_real * below_real + above_imaginary * below_imaginary;
		magnitude[index] = (float)(above_size / below_size);
		phase[index] = (float)atan2(across, along);
	}
}

/* A new biquad is a lowpass with nothing kept of one channel. */
static int
biquad_open(
	struct webaudio_node *node)
{
	struct biquad_node *biquad;

	/* The rest, the samples kept among it, is 0 already. */
	biquad = (struct biquad_node *)node;
	biquad->type = WEBAUDIO_LOWPASS;
	biquad->channels = 1;

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Filters one quantum, and lingers while the filter rings. */
static void
biquad_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct biquad_coefficients table[WEBAUDIO_QUANTUM];
	struct biquad_node *biquad;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	const float *samples;
	uint32_t channels;
	uint32_t channel;
	uint32_t index;
	int constant;
	int idle;
	int audible;
	int ringing;
	int finite;
	int silent;
	int error;

	biquad = (struct biquad_node *)node;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* Silence into a filter that does not ring leaves nothing to filter. */
	idle = 0;
	if (input->silent && !biquad->ringing)
		idle = 1;

	/* The parameters move on whatever comes in; coefficients only for something to filter. */
	constant = biquad_table(biquad, quantum, !idle, table);

	/* The input's channels; a silent input leaves those still ringing. */
	channels = input->channels;
	if (input->silent && node->lingering)
		channels = biquad->channels;
	biquad_reshape(biquad, channels);

	/* Nothing to filter is silence out. */
	if (idle) {
		biquad_forget(biquad);

		/* A filter that lingered has rung out. */
		if (node->lingering)
			webaudio_graph_finish(node);

		/* Gives silence of as many channels. */
		error = webaudio_bus_set(output, channels);
		if (error != 0) {
			biquad_mute(node);
			return;
		}
		webaudio_bus_silence(output);
		return;
	}

	/* An output that cannot be made is silence this quantum. */
	error = webaudio_bus_set(output, channels);
	if (error != 0) {
		biquad_mute(node);
		return;
	}

	/* Each channel through the equation, silence where the input has none. */
	for (channel = 0; channel < channels; channel++) {
		samples = NULL;
		if (!input->silent && channel < input->channels)
			samples = input->samples + (size_t)channel * WEBAUDIO_QUANTUM;
		biquad_filter(biquad->state[channel], samples, output->samples + (size_t)channel * WEBAUDIO_QUANTUM, table, constant);

		/* A filter that ran away starts again from nothing. */
		finite = isfinite(biquad->state[channel][2]);
		if (finite)
			finite = isfinite(biquad->state[channel][3]);
		if (!finite)
			memset(biquad->state[channel], 0, sizeof(biquad->state[channel]));
	}

	/* An output of zeros is marked silent, so that what it feeds need not work. */
	silent = 1;
	for (index = 0; index < channels * WEBAUDIO_QUANTUM; index++) {
		if (output->samples[index] != 0.0f) {
			silent = 0;
			break;
		}
	}
	output->silent = silent;

	/*
	 * The filter rings while a sample it keeps, or one it gave, is heard:
	 * two kept samples near a crossing of 0 alone say little of a low
	 * ringing.
	 */
	ringing = biquad_keeps_sound(biquad);
	if (!ringing)
		ringing = webaudio_bus_audible(output);
	biquad->ringing = ringing;

	/* Keeps the node while sound comes in or rings, and ends it after. */
	audible = webaudio_bus_audible(input);
	if (audible || ringing) {
		webaudio_graph_linger(node);
		return;
	}

	/* Silence in and nothing left to ring: what is kept is dropped. */
	biquad_forget(biquad);
	if (node->lingering)
		webaudio_graph_finish(node);
}

/* Keeps samples of that many channels: the added ones, and those given up, start from 0. */
static void
biquad_reshape(
	struct biquad_node *biquad,
	uint32_t channels)
{
	uint32_t channel;

	/* The channels between the old number and the new. */
	for (channel = channels; channel < biquad->channels; channel++)
		memset(biquad->state[channel], 0, sizeof(biquad->state[channel]));
	for (channel = biquad->channels; channel < channels; channel++)
		memset(biquad->state[channel], 0, sizeof(biquad->state[channel]));
	biquad->channels = channels;
}

/* Whether any sample kept is loud enough to be heard again. */
static int
biquad_keeps_sound(
	const struct biquad_node *biquad)
{
	uint32_t channel;
	uint32_t index;
	double sample;

	/* The first sample that is loud enough answers. */
	for (channel = 0; channel < biquad->channels; channel++) {
		for (index = 0; index < BIQUAD_KEPT; index++) {
			sample = biquad->state[channel][index];
			if (fabs(sample) >= (double)WEBAUDIO_AUDIBLE)
				return 1;
		}
	}

	/* Every one is silence. */
	return 0;
}

/* Keeps nothing of any channel. */
static void
biquad_forget(
	struct biquad_node *biquad)
{
	memset(biquad->state, 0, (size_t)biquad->channels * sizeof(biquad->state[0]));
	biquad->ringing = 0;
}

/*
 * Computes the parameters and, when design is set, the coefficients of the
 * quantum: 1 when table[0] holds for every frame, else 0 with one entry a
 * frame.
 */
static int
biquad_table(
	struct biquad_node *biquad,
	const struct webaudio_quantum *quantum,
	int design,
	struct biquad_coefficients *table)
{
	struct webaudio_param *params;
	struct biquad_settings settings;
	struct biquad_settings last;
	int constant_frequency;
	int constant_detune;
	int constant_quality;
	int constant_gain;
	int same;
	uint32_t frame;

	/* Every parameter moves on, whatever is heard. */
	params = biquad->node.params;
	constant_frequency = webaudio_param_compute(&params[0], quantum);
	constant_detune = webaudio_param_compute(&params[1], quantum);
	constant_quality = webaudio_param_compute(&params[2], quantum);
	constant_gain = webaudio_param_compute(&params[3], quantum);

	/* Nothing to filter needs no coefficients. */
	if (!design)
		return 1;

	/* The first frame's coefficients. */
	settings.frequency = params[0].values[0];
	settings.detune = params[1].values[0];
	settings.quality = params[2].values[0];
	settings.gain = params[3].values[0];
	biquad_design(biquad->type, &settings, quantum->rate, &table[0]);

	/* Values that hold for the quantum give one set of coefficients. */
	if (constant_frequency && constant_detune && constant_quality && constant_gain)
		return 1;

	/* Else a set for each frame, worked out again only where a value changed. */
	last = settings;
	for (frame = 1; frame < WEBAUDIO_QUANTUM; frame++) {
		if (!constant_frequency)
			settings.frequency = params[0].values[frame];
		if (!constant_detune)
			settings.detune = params[1].values[frame];
		if (!constant_quality)
			settings.quality = params[2].values[frame];
		if (!constant_gain)
			settings.gain = params[3].values[frame];

		/* The same values as the frame before give the same coefficients. */
		same = 0;
		if (settings.frequency == last.frequency &&
		    settings.detune == last.detune &&
		    settings.quality == last.quality &&
		    settings.gain == last.gain)
			same = 1;
		if (same) {
			table[frame] = table[frame - 1U];
			continue;
		}
		biquad_design(biquad->type, &settings, quantum->rate, &table[frame]);
		last = settings;
	}

	/* The coefficients differ from frame to frame. */
	return 0;
}

/* Works out the coefficients of a type at one set of values. */
static void
biquad_design(
	enum webaudio_filter type,
	const struct biquad_settings *settings,
	double rate,
	struct biquad_coefficients *coefficients)
{
	double frequency;
	double quality;
	double amplitude;
	double factor;
	int ratio;
	int finite;

	/* The frequency the values give, Q and the amplitude of the gain. */
	frequency = biquad_frequency(settings, rate);
	quality = (double)settings->quality;
	amplitude = pow(10.0, (double)settings->gain / 40.0);

	/* At either end of the band the filter is a factor. */
	if (frequency <= 0.0 || frequency >= rate / 2.0) {
		factor = biquad_edge(type, frequency <= 0.0, amplitude);
		biquad_factor(factor, coefficients);
		return;
	}

	/* A ratio Q of 0 or less is the limit of an ever wider band. */
	ratio = biquad_uses_ratio(type);
	if (ratio && quality <= 0.0) {
		factor = biquad_flat(type, amplitude);
		biquad_factor(factor, coefficients);
		return;
	}

	/* The formulas of the specification. */
	biquad_formula(type, 2.0 * BIQUAD_PI * frequency / rate, quality, amplitude, coefficients);

	/* Values past what a double holds make no filter: silence. */
	finite = biquad_finite(coefficients);
	if (!finite)
		biquad_factor(0.0, coefficients);
}

/* The frequency in hertz, detuned in cents, from 0 to half the rate. */
static double
biquad_frequency(
	const struct biquad_settings *settings,
	double rate)
{
	double frequency;
	double nyquist;

	/* The parameter is held to its own range first. */
	nyquist = rate / 2.0;
	frequency = (double)settings->frequency;
	if (frequency > nyquist)
		frequency = nyquist;

	/* 1200 cents are an octave. */
	if (settings->detune != 0.0f)
		frequency *= pow(2.0, (double)settings->detune / 1200.0);
	if (!(frequency > 0.0))
		frequency = 0.0;
	if (frequency > nyquist)
		frequency = nyquist;

	/* Reports the frequency the filter is made for. */
	return frequency;
}

/* Whether a type reads Q as a ratio rather than as decibels, or not at all. */
static int
biquad_uses_ratio(
	enum webaudio_filter type)
{
	/* The bandpass, the notch, the allpass and the peaking filter. */
	if (type == WEBAUDIO_BANDPASS || type == WEBAUDIO_NOTCH || type == WEBAUDIO_ALLPASS || type == WEBAUDIO_PEAKING)
		return 1;

	/* The others. */
	return 0;
}

/* The coefficients of a filter that only multiplies. */
static void
biquad_factor(
	double factor,
	struct biquad_coefficients *coefficients)
{
	coefficients->b0 = factor;
	coefficients->b1 = 0.0;
	coefficients->b2 = 0.0;
	coefficients->a1 = 0.0;
	coefficients->a2 = 0.0;
}

/* The factor a type is at a frequency of 0 (bottom) or of half the rate. */
static double
biquad_edge(
	enum webaudio_filter type,
	int bottom,
	double amplitude)
{
	/* A lowpass at the bottom passes nothing and a highpass at the top likewise. */
	switch (type) {
	case WEBAUDIO_LOWPASS:
		if (bottom)
			return 0.0;
		return 1.0;
	case WEBAUDIO_HIGHPASS:
		if (bottom)
			return 1.0;
		return 0.0;
	case WEBAUDIO_BANDPASS:
		return 0.0;
	case WEBAUDIO_LOWSHELF:
		if (bottom)
			return 1.0;
		return amplitude * amplitude;
	case WEBAUDIO_HIGHSHELF:
		if (bottom)
			return amplitude * amplitude;
		return 1.0;
	case WEBAUDIO_PEAKING:
	case WEBAUDIO_NOTCH:
	case WEBAUDIO_ALLPASS:
		break;
	}

	/* The peaking filter, the notch and the allpass pass everything. */
	return 1.0;
}

/* The factor a type that reads Q as a ratio is at a Q of 0 or less. */
static double
biquad_flat(
	enum webaudio_filter type,
	double amplitude)
{
	/* A band as wide as everything. */
	if (type == WEBAUDIO_BANDPASS)
		return 1.0;
	if (type == WEBAUDIO_NOTCH)
		return 0.0;
	if (type == WEBAUDIO_ALLPASS)
		return -1.0;

	/* The peaking filter lifts everything by its gain. */
	return amplitude * amplitude;
}

/* Whether every coefficient is a number a filter can run with. */
static int
biquad_finite(
	const struct biquad_coefficients *coefficients)
{
	int finite;

	/* The three of the input. */
	finite = isfinite(coefficients->b0);
	if (!finite)
		return 0;
	finite = isfinite(coefficients->b1);
	if (!finite)
		return 0;
	finite = isfinite(coefficients->b2);
	if (!finite)
		return 0;

	/* The two of the output. */
	finite = isfinite(coefficients->a1);
	if (!finite)
		return 0;
	finite = isfinite(coefficients->a2);
	if (!finite)
		return 0;

	/* Every one is a number. */
	return 1;
}

/* The specification's coefficients of a type, at an angle strictly between 0 and pi. */
static void
biquad_formula(
	enum webaudio_filter type,
	double angle,
	double quality,
	double amplitude,
	struct biquad_coefficients *coefficients)
{
	double cosine;
	double sine;
	double alpha;
	double shelf;
	double more;
	double less;
	double a0;
	double b0;
	double b1;
	double b2;
	double a1;
	double a2;

	/* The terms of the angle and of the amplitude. */
	cosine = cos(angle);
	sine = sin(angle);
	more = amplitude + 1.0;
	less = amplitude - 1.0;

	/* The lowpass and highpass read Q in decibels, the shelves not at all, the rest as a ratio. */
	if (type == WEBAUDIO_LOWPASS || type == WEBAUDIO_HIGHPASS) {
		alpha = sine / (2.0 * pow(10.0, quality / 20.0));
	} else if (type == WEBAUDIO_LOWSHELF || type == WEBAUDIO_HIGHSHELF) {
		alpha = sine * sqrt(2.0) / 2.0;
	} else {
		alpha = sine / (2.0 * quality);
	}
	shelf = 2.0 * alpha * sqrt(amplitude);

	/* The terms of each type; the values of the allpass's are those of the lowpass's middle. */
	a0 = 1.0 + alpha;
	a1 = -2.0 * cosine;
	a2 = 1.0 - alpha;
	switch (type) {
	case WEBAUDIO_LOWPASS:
		b0 = (1.0 - cosine) / 2.0;
		b1 = 1.0 - cosine;
		b2 = (1.0 - cosine) / 2.0;
		break;
	case WEBAUDIO_HIGHPASS:
		b0 = (1.0 + cosine) / 2.0;
		b1 = -(1.0 + cosine);
		b2 = (1.0 + cosine) / 2.0;
		break;
	case WEBAUDIO_BANDPASS:
		b0 = alpha;
		b1 = 0.0;
		b2 = -alpha;
		break;
	case WEBAUDIO_NOTCH:
		b0 = 1.0;
		b1 = -2.0 * cosine;
		b2 = 1.0;
		break;
	case WEBAUDIO_ALLPASS:
		b0 = 1.0 - alpha;
		b1 = -2.0 * cosine;
		b2 = 1.0 + alpha;
		break;
	case WEBAUDIO_PEAKING:
		b0 = 1.0 + alpha * amplitude;
		b1 = -2.0 * cosine;
		b2 = 1.0 - alpha * amplitude;
		a0 = 1.0 + alpha / amplitude;
		a2 = 1.0 - alpha / amplitude;
		break;
	case WEBAUDIO_LOWSHELF:
		b0 = amplitude * (more - less * cosine + shelf);
		b1 = 2.0 * amplitude * (less - more * cosine);
		b2 = amplitude * (more - less * cosine - shelf);
		a0 = more + less * cosine + shelf;
		a1 = -2.0 * (less + more * cosine);
		a2 = more + less * cosine - shelf;
		break;
	case WEBAUDIO_HIGHSHELF:
	default:
		b0 = amplitude * (more + less * cosine + shelf);
		b1 = -2.0 * amplitude * (less + more * cosine);
		b2 = amplitude * (more + less * cosine - shelf);
		a0 = more - less * cosine + shelf;
		a1 = 2.0 * (less - more * cosine);
		a2 = more - less * cosine - shelf;
		break;
	}

	/* Divided by a0, so that the equation need not be. */
	coefficients->b0 = b0 / a0;
	coefficients->b1 = b1 / a0;
	coefficients->b2 = b2 / a0;
	coefficients->a1 = a1 / a0;
	coefficients->a2 = a2 / a0;
}

/* Runs one quantum of one channel through the equation; a NULL input is silence. */
static void
biquad_filter(
	double *state,
	const float *input,
	float *output,
	const struct biquad_coefficients *table,
	int constant)
{
	const struct biquad_coefficients *coefficients;
	double in;
	double out;
	double in_last;
	double in_before;
	double out_last;
	double out_before;
	uint32_t frame;

	/* The samples kept from the quantum before. */
	in_last = state[0];
	in_before = state[1];
	out_last = state[2];
	out_before = state[3];
	coefficients = &table[0];

	/* Each frame from the two before it. */
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (!constant)
			coefficients = &table[frame];
		in = 0.0;
		if (input != NULL)
			in = (double)input[frame];
		out = coefficients->b0 * in + coefficients->b1 * in_last + coefficients->b2 * in_before -
		    coefficients->a1 * out_last - coefficients->a2 * out_before;
		output[frame] = (float)out;
		in_before = in_last;
		in_last = in;
		out_before = out_last;
		out_last = out;
	}

	/* Keeps the last two for the next quantum. */
	state[0] = in_last;
	state[1] = in_before;
	state[2] = out_last;
	state[3] = out_before;
}

/* Makes the output one channel of silence. */
static void
biquad_mute(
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
