/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dynamics compressor node of Web Audio (effect.h): loud sound is turned
 * down, after the steps of the specification's processing algorithm.
 *
 * Each frame, the loudest of the input's channels goes through a curve of
 * decibels: unchanged up to the threshold, bending over the knee, and above it
 * rising by 1/ratio.  The curve's factor feeds a detector, which drops at once
 * and recovers slowly, and the gain follows the detector at the pace of attack
 * (down) and release (up).  The sound itself is held back 6 milliseconds, so
 * that the gain is set before a loud sound comes out, and it goes out times
 * the gain and a makeup gain that lifts what the curve takes off a full scale
 * signal.  While the held sound is heard, or the gain has not come back to 1,
 * the node lingers.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"
#include "webaudio/param.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The seconds the sound is held back. */
#define COMPRESSOR_LATE		0.006

/* The time constant in seconds by which the detector recovers. */
#define COMPRESSOR_RECOVERY	0.01

/* A gain this near 1 has come back. */
#define COMPRESSOR_SETTLED	1.0e-4

/* The power of the full scale gain the makeup gain undoes. */
#define COMPRESSOR_MAKEUP_POWER	0.6

/* The most channels a compressor takes. */
#define COMPRESSOR_CHANNELS	2U

/* The places of the parameters in the kind's list. */
enum compressor_param {
	COMPRESSOR_THRESHOLD,
	COMPRESSOR_KNEE,
	COMPRESSOR_RATIO,
	COMPRESSOR_ATTACK,
	COMPRESSOR_RELEASE,
	COMPRESSOR_PARAMS
};

/*
 * A compressor node: the sound it holds back, the coefficients made from the
 * parameters' values, and where its detector and gain are.  The ring holds
 * length frames of each of two channels, one channel after the other, and
 * lives as long as the node.
 */
struct compressor_node {
	struct webaudio_node node;
	float *ring;
	uint32_t length;			/* frames of each channel of the ring */
	uint32_t position;			/* the ring's next frame to read and then write */
	uint32_t channels;			/* whose sound the ring holds */
	uint32_t quiet;				/* frames since the input was last audible, up to length */
	int designed;				/* the coefficients below have been made */
	float settings[COMPRESSOR_PARAMS];	/* the values they were made from */
	double threshold;			/* decibels */
	double knee;				/* decibels */
	double ratio;
	double edge;				/* the threshold as a sample's magnitude */
	double attack;				/* the part of the way down to the detector taken in one frame */
	double release;				/* the growth of the gain in one frame, 0 for at once */
	double makeup;
	double recovery;			/* the part of the way up the detector takes in one frame */
	double detector;			/* the factor the loudness asks for, at most 1 */
	double gain;				/* the factor applied, at most 1 */
	float reduction;			/* the gain in decibels at the end of the last quantum */
};

static int compressor_open(struct webaudio_node *node);
static void compressor_close(struct webaudio_node *node);
static void compressor_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void compressor_design(struct compressor_node *compressor, const struct webaudio_quantum *quantum);
static double compressor_change(const struct compressor_node *compressor, double level);
static int compressor_finite(const struct webaudio_bus *input);
static void compressor_reshape(struct compressor_node *compressor, uint32_t channels);
static void compressor_run(struct compressor_node *compressor, const struct webaudio_bus *input, struct webaudio_bus *output);
static void compressor_follow(struct compressor_node *compressor, double loudest);
static void compressor_hear(struct compressor_node *compressor, const struct webaudio_bus *input);
static void compressor_reset(struct compressor_node *compressor);
static void compressor_mute(struct webaudio_node *node);

/* The five parameters, each one value a quantum. */
static const struct webaudio_param_info compressor_params[] = {
	{ "threshold", -24.0f, -100.0f, 0.0f, 0 },
	{ "knee", 30.0f, 0.0f, 40.0f, 0 },
	{ "ratio", 12.0f, 1.0f, 20.0f, 0 },
	{ "attack", 0.003f, 0.0f, 1.0f, 0 },
	{ "release", 0.25f, 0.0f, 1.0f, 0 }
};

const struct webaudio_kind webaudio_kind_compressor = {
	"dynamics-compressor", 1, 1, sizeof(struct compressor_node), 0, compressor_open, compressor_close, compressor_process, compressor_params, COMPRESSOR_PARAMS, 0
};

/*
 * Reports how much a compressor turned the sound down at the end of the last
 * quantum, in decibels without the makeup gain: 0 or less, and 0 for another
 * kind of node.
 */
float
webaudio_compressor_reduction(
	struct webaudio_node *node)
{
	float reduction;

	/* Only a compressor turns anything down. */
	if (node->kind != &webaudio_kind_compressor)
		return 0.0f;

	/* Reads what the computation writes. */
	webaudio_graph_lock(node->graph);

	reduction = ((struct compressor_node *)node)->reduction;

	webaudio_graph_unlock(node->graph);

	/* Reports the decibels. */
	return reduction;
}

/* Takes at most two channels and makes the empty ring of the held sound. */
static int
compressor_open(
	struct webaudio_node *node)
{
	struct compressor_node *compressor;
	double rate;
	double frames;

	compressor = (struct compressor_node *)node;
	node->channel_count = COMPRESSOR_CHANNELS;
	node->count_mode = WEBAUDIO_COUNT_CLAMPED_MAX;
	node->interpretation = WEBAUDIO_SPEAKERS;

	/* The sound is held back a whole number of frames, at least one. */
	rate = webaudio_graph_rate(node->graph);
	frames = floor(COMPRESSOR_LATE * rate + 0.5);
	if (frames < 1.0)
		frames = 1.0;
	compressor->length = (uint32_t)frames;

	/* The ring holds that long of both channels. */
	compressor->ring = calloc(compressor->length, COMPRESSOR_CHANNELS * sizeof(float));
	if (compressor->ring == NULL)
		return ENOMEM;

	/* Nothing has been heard and nothing is turned down. */
	compressor->channels = 1;
	compressor->recovery = 1.0 - exp(-1.0 / (COMPRESSOR_RECOVERY * rate));
	compressor_reset(compressor);

	/* Succeeded: the compressor holds silence. */
	return 0;
}

/* Frees the ring. */
static void
compressor_close(
	struct webaudio_node *node)
{
	free(((struct compressor_node *)node)->ring);
}

/* Compresses one quantum, and lingers while the held sound or the gain has something left. */
static void
compressor_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct compressor_node *compressor;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	uint32_t channels;
	int finite;
	int error;

	compressor = (struct compressor_node *)node;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* The parameters move on whatever comes in. */
	compressor_design(compressor, quantum);

	/* The input's channels, two at most; a silent input leaves those still held. */
	channels = input->channels;
	if (input->silent && node->lingering)
		channels = compressor->channels;
	if (channels > COMPRESSOR_CHANNELS)
		channels = COMPRESSOR_CHANNELS;
	compressor_reshape(compressor, channels);

	/* An output that cannot be made is silence this quantum. */
	error = webaudio_bus_set(output, channels);
	if (error != 0) {
		compressor_mute(node);
		return;
	}

	/* A sample that is no number would stay in the detector: the node starts again, silent this quantum. */
	finite = compressor_finite(input);
	if (!finite) {
		compressor_reset(compressor);
		webaudio_bus_silence(output);

		/* A node that lingered has nothing left to give. */
		if (node->lingering)
			webaudio_graph_finish(node);
		return;
	}

	/* Turns the sound down, and keeps the node while there is something left of it. */
	compressor_run(compressor, input, output);
	compressor_hear(compressor, input);
}

/* Computes the parameters and, where a value changed, the coefficients made of them. */
static void
compressor_design(
	struct compressor_node *compressor,
	const struct webaudio_quantum *quantum)
{
	double rate;
	double at_full;
	uint32_t index;
	float value;
	int changed;

	/* Every parameter's one value for this quantum. */
	changed = 0;
	for (index = 0; index < COMPRESSOR_PARAMS; index++) {
		(void)webaudio_param_compute(&compressor->node.params[index], quantum);
		value = compressor->node.params[index].values[0];
		if (value != compressor->settings[index])
			changed = 1;
		compressor->settings[index] = value;
	}

	/* The same values give the same coefficients. */
	if (compressor->designed && !changed)
		return;

	/* The curve. */
	compressor->threshold = (double)compressor->settings[COMPRESSOR_THRESHOLD];
	compressor->knee = (double)compressor->settings[COMPRESSOR_KNEE];
	compressor->ratio = (double)compressor->settings[COMPRESSOR_RATIO];
	compressor->edge = pow(10.0, compressor->threshold / 20.0);

	/* The pace down: the whole way at once for an attack of 0. */
	rate = quantum->rate;
	compressor->attack = 1.0;
	if (compressor->settings[COMPRESSOR_ATTACK] > 0.0f)
		compressor->attack = 1.0 - pow(10.0, -0.5 / ((double)compressor->settings[COMPRESSOR_ATTACK] * rate));

	/* The pace up: 10 decibels in the release time, or at once for a release of 0. */
	compressor->release = 0.0;
	if (compressor->settings[COMPRESSOR_RELEASE] > 0.0f)
		compressor->release = pow(10.0, 0.5 / ((double)compressor->settings[COMPRESSOR_RELEASE] * rate));

	/* The makeup gain lifts part of what the curve takes off a full scale signal. */
	at_full = pow(10.0, compressor_change(compressor, 0.0) / 20.0);
	compressor->makeup = pow(1.0 / at_full, COMPRESSOR_MAKEUP_POWER);
	compressor->designed = 1;
}

/* The decibels the curve adds (0 or less) to a sound of level decibels. */
static double
compressor_change(
	const struct compressor_node *compressor,
	double level)
{
	double over;
	double slope;

	/* Up to the threshold nothing changes. */
	over = level - compressor->threshold;
	if (over <= 0.0)
		return 0.0;

	/* Over the knee the slope goes from 1 to 1/ratio, with no corner. */
	slope = 1.0 / compressor->ratio - 1.0;
	if (over < compressor->knee)
		return slope * over * over / (2.0 * compressor->knee);

	/* Above the knee the level rises by 1/ratio. */
	return slope * (over - compressor->knee / 2.0);
}

/* Whether every sample of the input is a number. */
static int
compressor_finite(
	const struct webaudio_bus *input)
{
	size_t samples;
	size_t index;
	int finite;

	/* A silent input holds zeros. */
	if (input->silent)
		return 1;

	/* The first sample that is not a number answers. */
	samples = (size_t)input->channels * WEBAUDIO_QUANTUM;
	for (index = 0; index < samples; index++) {
		finite = isfinite(input->samples[index]);
		if (!finite)
			return 0;
	}

	/* Every sample is a number. */
	return 1;
}

/* Carries the held sound over to one or two channels by the speakers rules. */
static void
compressor_reshape(
	struct compressor_node *compressor,
	uint32_t channels)
{
	float *left;
	float *right;
	uint32_t frame;

	/* The ring holds them already. */
	if (channels == compressor->channels)
		return;

	/* One channel goes to both sides; two are averaged into one. */
	left = compressor->ring;
	right = compressor->ring + compressor->length;
	for (frame = 0; frame < compressor->length; frame++) {
		if (channels == COMPRESSOR_CHANNELS)
			right[frame] = left[frame];
		else
			left[frame] = 0.5f * (left[frame] + right[frame]);
	}
	compressor->channels = channels;
}

/* Gives each frame of the held sound at the gain the input of that frame leads to. */
static void
compressor_run(
	struct compressor_node *compressor,
	const struct webaudio_bus *input,
	struct webaudio_bus *output)
{
	float *held;
	float sample;
	double loudest;
	double magnitude;
	double factor;
	uint32_t channel;
	uint32_t frame;
	size_t index;

	/* One frame after another, as the detector and the gain move with each. */
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		/* The loudest channel of the input not yet held back. */
		loudest = 0.0;
		for (channel = 0; channel < input->channels; channel++) {
			magnitude = fabs((double)input->samples[(size_t)channel * WEBAUDIO_QUANTUM + frame]);
			if (magnitude > loudest)
				loudest = magnitude;
		}
		compressor_follow(compressor, loudest);
		factor = compressor->gain * compressor->makeup;

		/* The oldest frame goes out and the new one takes its place, silence where the input has none. */
		for (channel = 0; channel < compressor->channels; channel++) {
			sample = 0.0f;
			if (channel < input->channels)
				sample = input->samples[(size_t)channel * WEBAUDIO_QUANTUM + frame];
			held = compressor->ring + (size_t)channel * compressor->length + compressor->position;
			output->samples[(size_t)channel * WEBAUDIO_QUANTUM + frame] = (float)((double)*held * factor);
			*held = sample;
		}

		/* The ring's next frame, from its start again after its end. */
		compressor->position++;
		if (compressor->position == compressor->length)
			compressor->position = 0;
	}

	/* An output of zeros is marked silent, so that what it feeds need not work. */
	output->silent = 1;
	for (index = 0; index < (size_t)output->channels * WEBAUDIO_QUANTUM; index++) {
		if (output->samples[index] != 0.0f) {
			output->silent = 0;
			break;
		}
	}
}

/* Moves the detector and the gain on by one frame whose loudest sample is loudest. */
static void
compressor_follow(
	struct compressor_node *compressor,
	double loudest)
{
	double shaped;
	double change;
	double rate;

	/* The factor the curve asks for; below the threshold it is 1 with no work. */
	shaped = 1.0;
	if (loudest > compressor->edge) {
		change = compressor_change(compressor, 20.0 * log10(loudest));
		shaped = pow(10.0, change / 20.0);
	}

	/* The detector falls at once and recovers slowly. */
	rate = 1.0;
	if (shaped >= compressor->detector)
		rate = compressor->recovery;
	compressor->detector += (shaped - compressor->detector) * rate;
	if (compressor->detector > 1.0)
		compressor->detector = 1.0;

	/* The gain goes down at the attack's pace and up at the release's, never above the detector. */
	if (compressor->detector < compressor->gain) {
		compressor->gain += (compressor->detector - compressor->gain) * compressor->attack;
	} else if (compressor->release == 0.0) {
		compressor->gain = compressor->detector;
	} else {
		compressor->gain *= compressor->release;
		if (compressor->gain > compressor->detector)
			compressor->gain = compressor->detector;
	}
	if (compressor->gain > 1.0)
		compressor->gain = 1.0;
}

/* Lingers until the held sound is out and the gain is back, and notes how much is turned down. */
static void
compressor_hear(
	struct compressor_node *compressor,
	const struct webaudio_bus *input)
{
	int audible;
	int settled;

	/* The frames since the input was last heard; after length of them the ring holds silence. */
	audible = webaudio_bus_audible(input);
	if (audible)
		compressor->quiet = 0;
	else if (compressor->quiet < compressor->length)
		compressor->quiet += WEBAUDIO_QUANTUM;

	/* The gain is back once it is all but 1. */
	settled = 0;
	if (1.0 - compressor->gain < COMPRESSOR_SETTLED)
		settled = 1;

	/* A node with nothing left starts from nothing the next time. */
	if (compressor->quiet >= compressor->length && settled) {
		/* A node that lingered ends; one that never did has nothing to end. */
		if (compressor->node.lingering) {
			compressor_reset(compressor);
			webaudio_graph_finish(&compressor->node);
		}
	} else {
		webaudio_graph_linger(&compressor->node);
	}

	/* What a script reads until the next quantum. */
	compressor->reduction = (float)(20.0 * log10(compressor->gain));
}

/* Holds silence, with nothing turned down. */
static void
compressor_reset(
	struct compressor_node *compressor)
{
	memset(compressor->ring, 0, (size_t)compressor->length * COMPRESSOR_CHANNELS * sizeof(float));
	compressor->quiet = compressor->length;
	compressor->detector = 1.0;
	compressor->gain = 1.0;
	compressor->reduction = 0.0f;
}

/* Makes the output one channel of silence. */
static void
compressor_mute(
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
