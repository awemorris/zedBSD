/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nodes of Web Audio that move channels (effect.h): the channel splitter,
 * which gives each channel of its input an output of its own; the channel
 * merger, which makes the channels of its output from its inputs; and the
 * stereo panner, which places a mono or stereo input between left and right
 * with the specification's equal-power gains.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"
#include "webaudio/param.h"

#include <math.h>
#include <string.h>

/* The outputs of a splitter and the inputs of a merger made with no number. */
#define CHANNEL_PORTS_DEFAULT	6

/* A quarter of a turn in radians, the angle of a signal placed all on one side. */
#define CHANNEL_QUARTER_TURN	1.57079632679489661923

/*
 * The gains the stereo panner gives at one value of pan: cos and sin of a
 * part of a quarter turn, and which side a stereo input moves toward.
 */
struct panner_gains {
	float left;			/* cos */
	float right;			/* sin */
	int leftward;			/* pan is 0 or less */
};

static int splitter_open(struct webaudio_node *node);
static void splitter_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static int merger_open(struct webaudio_node *node);
static void merger_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static int panner_open(struct webaudio_node *node);
static void panner_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void panner_gains_of(float pan, int mono, struct panner_gains *gains);
static void channel_mute(struct webaudio_bus *output);

/* The stereo panner's one parameter, from all left (-1) to all right (1). */
static const struct webaudio_param_info panner_params[] = {
	{ "pan", 0.0f, -1.0f, 1.0f, 1 }
};

const struct webaudio_kind webaudio_kind_splitter = {
	"channel-splitter", 1, CHANNEL_PORTS_DEFAULT, sizeof(struct webaudio_node), 0, splitter_open, NULL, splitter_process, NULL, 0, 0
};

const struct webaudio_kind webaudio_kind_merger = {
	"channel-merger", CHANNEL_PORTS_DEFAULT, 1, sizeof(struct webaudio_node), 0, merger_open, NULL, merger_process, NULL, 0, 0
};

const struct webaudio_kind webaudio_kind_stereo_panner = {
	"stereo-panner", 1, 1, sizeof(struct webaudio_node), 0, panner_open, NULL, panner_process, panner_params, 1, 0
};

/* Takes its input in as many channels as it has outputs, channel by channel. */
static int
splitter_open(
	struct webaudio_node *node)
{
	node->channel_count = node->output_count;
	node->count_mode = WEBAUDIO_COUNT_EXPLICIT;
	node->interpretation = WEBAUDIO_DISCRETE;

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Gives channel i of the input at output i; an output with no channel is silent. */
static void
splitter_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *input;
	struct webaudio_bus *output;
	uint32_t index;
	int error;

	(void)quantum;

	input = &node->inputs[0].bus;
	for (index = 0; index < node->output_count; index++) {
		/* One channel always fits, as every bus holds one from the start. */
		output = &node->outputs[index].bus;
		error = webaudio_bus_set(output, 1);
		if (error != 0)
			continue;

		/* Silence in, or a channel the input has not, is silence out. */
		if (input->silent || index >= input->channels) {
			webaudio_bus_silence(output);
			continue;
		}

		memcpy(output->samples, input->samples + (size_t)index * WEBAUDIO_QUANTUM, WEBAUDIO_QUANTUM * sizeof(float));
		output->silent = 0;
	}
}

/* Takes each input mixed down to one channel. */
static int
merger_open(
	struct webaudio_node *node)
{
	node->channel_count = 1;
	node->count_mode = WEBAUDIO_COUNT_EXPLICIT;
	node->interpretation = WEBAUDIO_SPEAKERS;

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Gives input i as channel i of the output. */
static void
merger_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *input;
	struct webaudio_bus *output;
	uint32_t index;
	int sounds;
	int error;

	(void)quantum;

	/* The output has a channel for each input, silence where nothing comes. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, node->input_count);
	if (error != 0) {
		channel_mute(output);
		return;
	}
	webaudio_bus_silence(output);

	/* Each input that sounds goes to its channel. */
	sounds = 0;
	for (index = 0; index < node->input_count; index++) {
		input = &node->inputs[index].bus;
		if (input->silent)
			continue;
		memcpy(output->samples + (size_t)index * WEBAUDIO_QUANTUM, input->samples, WEBAUDIO_QUANTUM * sizeof(float));
		sounds = 1;
	}

	/* An output of nothing but silence keeps the mark. */
	if (sounds)
		output->silent = 0;
}

/* Takes at most two channels, mixed by the speakers rules. */
static int
panner_open(
	struct webaudio_node *node)
{
	node->channel_count = 2;
	node->count_mode = WEBAUDIO_COUNT_CLAMPED_MAX;
	node->interpretation = WEBAUDIO_SPEAKERS;

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Places the input between the two channels of the output by pan, frame by frame. */
static void
panner_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_param *pan;
	const struct webaudio_bus *input;
	struct webaudio_bus *output;
	struct panner_gains gains;
	const float *first;
	const float *second;
	float *left;
	float *right;
	uint32_t frame;
	int constant;
	int mono;
	int error;

	/* The pan of the quantum, computed whatever comes in. */
	constant = webaudio_param_compute(&node->params[0], quantum);
	pan = &node->params[0];
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* The output is always two channels. */
	error = webaudio_bus_set(output, 2);
	if (error != 0) {
		channel_mute(output);
		return;
	}

	/* Silence in is silence out. */
	if (input->silent) {
		webaudio_bus_silence(output);
		return;
	}

	/* A mono input, or the first two channels of a wider one. */
	mono = 0;
	if (input->channels == 1)
		mono = 1;
	first = input->samples;
	second = first;
	if (!mono)
		second = input->samples + WEBAUDIO_QUANTUM;
	left = output->samples;
	right = output->samples + WEBAUDIO_QUANTUM;

	/* A mono input is spread; a stereo one moves the far side toward the near one. */
	if (constant)
		panner_gains_of(pan->values[0], mono, &gains);
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (!constant)
			panner_gains_of(pan->values[frame], mono, &gains);
		if (mono) {
			left[frame] = first[frame] * gains.left;
			right[frame] = first[frame] * gains.right;
		} else if (gains.leftward) {
			left[frame] = first[frame] + second[frame] * gains.left;
			right[frame] = second[frame] * gains.right;
		} else {
			left[frame] = first[frame] * gains.left;
			right[frame] = first[frame] * gains.right + second[frame];
		}
	}
	output->silent = 0;
}

/* Works out the gains of one value of pan, for a mono or a stereo input. */
static void
panner_gains_of(
	float pan,
	int mono,
	struct panner_gains *gains)
{
	double part;

	/* Which way a stereo input moves. */
	gains->leftward = 0;
	if (pan <= 0.0f)
		gains->leftward = 1;

	/* The part of a quarter turn: over the whole range for mono, over one side for stereo. */
	if (mono) {
		part = ((double)pan + 1.0) / 2.0;
	} else if (gains->leftward) {
		part = (double)pan + 1.0;
	} else {
		part = (double)pan;
	}

	/* The equal-power pair. */
	gains->left = (float)cos(part * CHANNEL_QUARTER_TURN);
	gains->right = (float)sin(part * CHANNEL_QUARTER_TURN);
}

/* Makes an output one channel of silence. */
static void
channel_mute(
	struct webaudio_bus *output)
{
	int error;

	/* One channel always fits, as every bus holds one from the start. */
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);
}
