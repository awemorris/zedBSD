/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The delay node of Web Audio (effect.h): its input, given again delayTime
 * seconds later.
 *
 * The samples go into a ring of each channel, long enough for the longest
 * delay and one quantum more, and are read back from delayTime before with a
 * straight line between two frames.  A delay on a cycle gets its input a
 * quantum late (node->late): it writes it at the frames it belongs to, and
 * its delay is then at least one quantum.  While anything in the ring is loud
 * enough to be heard the node lingers, so that echoes are heard to their end
 * after their source and their owners are gone.
 *
 * The output takes the channels of what it reads: while every frame a quantum
 * reads lies before the sound that came in (at its start, or after a longer
 * delayTime), the output is one channel of silence.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"
#include "webaudio/param.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The longest delay a node may be made for, in seconds (the specification's limit). */
#define DELAY_LONGEST_LIMIT	180.0

/* The longest delay of a node made with no setting, in seconds. */
#define DELAY_LONGEST_DEFAULT	1.0

/* A sample this near 0 is kept as 0, so that a dying echo never turns into slow denormal numbers. */
#define DELAY_TINY		1.0e-30f

/*
 * A delay node: the ring of what came in, and how long it has been silent.
 * The ring holds length frames of each of channels channels, channel after
 * channel, and lives as long as the node.
 */
struct delay_node {
	struct webaudio_node node;
	double longest;			/* seconds */
	uint32_t length;		/* frames of each channel of the ring */
	uint32_t channels;		/* of the ring */
	float *ring;
	int64_t written;		/* the frame after the last one written */
	uint32_t quiet;			/* frames since the input was last audible, up to length */
	int64_t heard;			/* the first frame of the sound the ring still holds */
};

static int delay_open(struct webaudio_node *node);
static void delay_close(struct webaudio_node *node);
static void delay_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void delay_hear(struct delay_node *delay, const struct webaudio_bus *input);
static int delay_reshape(struct delay_node *delay, uint32_t channels);
static void delay_write(struct delay_node *delay, const struct webaudio_bus *input, int64_t start);
static void delay_clear(struct delay_node *delay, int64_t from, int64_t to);
static uint32_t delay_index(const struct delay_node *delay, int64_t frame);
static int delay_unheard(const struct delay_node *delay, const struct webaudio_quantum *quantum, int constant);
static void delay_read(const struct delay_node *delay, struct webaudio_bus *output, const struct webaudio_quantum *quantum, int constant);
static void delay_frames(const struct delay_node *delay, float seconds, double rate, uint32_t *whole, double *fraction);
static void delay_read_frame(const struct delay_node *delay, struct webaudio_bus *output, uint32_t frame, int64_t position, double fraction);
static void delay_read_whole(const struct delay_node *delay, struct webaudio_bus *output, int64_t position);
static void delay_mute(struct webaudio_node *node);

/* The delay's one parameter, the seconds; the node holds it to the longest it was made for. */
static const struct webaudio_param_info delay_params[] = {
	{ "delayTime", 0.0f, 0.0f, FLT_MAX, 1 }
};

const struct webaudio_kind webaudio_kind_delay = {
	"delay", 1, 1, sizeof(struct delay_node), 1, delay_open, delay_close, delay_process, delay_params, 1, 0
};

/* Makes the ring for the longest delay of the setting, of one channel at first. */
static int
delay_open(
	struct webaudio_node *node)
{
	struct delay_node *delay;
	double longest;
	double rate;
	int finite;

	delay = (struct delay_node *)node;

	/* The longest delay is a number of seconds above 0 and below the limit. */
	longest = DELAY_LONGEST_DEFAULT;
	if (node->setting != NULL)
		longest = *(const double *)node->setting;
	finite = isfinite(longest);
	if (!finite || longest <= 0.0 || longest >= DELAY_LONGEST_LIMIT)
		return ERANGE;

	/* The ring holds the longest delay and the quantum being written. */
	rate = webaudio_graph_rate(node->graph);
	delay->longest = longest;
	delay->length = (uint32_t)ceil(longest * rate) + WEBAUDIO_QUANTUM;
	delay->channels = 1;
	delay->ring = calloc(delay->length, sizeof(float));
	if (delay->ring == NULL)
		return ENOMEM;

	/* Succeeded: the delay has an empty ring. */
	return 0;
}

/* Frees the ring. */
static void
delay_close(
	struct webaudio_node *node)
{
	free(((struct delay_node *)node)->ring);
}

/* Writes one quantum of input into the ring and reads the delayed quantum out of it. */
static void
delay_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct delay_node *delay;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	uint32_t channels;
	int64_t start;
	int constant;
	int unheard;
	int audible;
	int error;

	/* The delay of each frame, computed whatever comes in. */
	delay = (struct delay_node *)node;
	constant = webaudio_param_compute(&node->params[0], quantum);
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* The ring takes the input's channels; a silent input leaves those of the sound still in it. */
	channels = input->channels;
	if (input->silent && node->lingering)
		channels = delay->channels;

	/* The input of a delay on a cycle belongs to the quantum before this one. */
	start = (int64_t)quantum->frame;
	if (node->late)
		start -= (int64_t)WEBAUDIO_QUANTUM;

	/* A sound into a delay that holds none begins here. */
	audible = webaudio_bus_audible(input);
	if (audible && !node->lingering)
		delay->heard = start;

	/* Keeps the node while there is sound to give, and ends it after. */
	delay_hear(delay, input);

	/* A ring or an output that cannot be made is silence this quantum. */
	error = delay_reshape(delay, channels);
	if (error != 0) {
		delay_mute(node);
		return;
	}
	error = webaudio_bus_set(output, delay->channels);
	if (error != 0) {
		delay_mute(node);
		return;
	}

	delay_write(delay, input, start);

	/* A quantum that reads only frames before the sound has not heard it yet. */
	unheard = delay_unheard(delay, quantum, constant);
	if (unheard) {
		delay_mute(node);
		return;
	}

	/* Gives what came in delayTime before each frame. */
	delay_read(delay, output, quantum, constant);
}

/* Lingers while the input is audible, and finishes once the whole ring has been silent. */
static void
delay_hear(
	struct delay_node *delay,
	const struct webaudio_bus *input)
{
	int audible;

	/* Sound in keeps the node computed until the ring has been emptied of it. */
	audible = webaudio_bus_audible(input);
	if (audible) {
		delay->quiet = 0;
		webaudio_graph_linger(&delay->node);
		return;
	}

	/* Every sample of the ring is silence once the input has been silent for as long as the ring. */
	if (delay->quiet < delay->length)
		delay->quiet += WEBAUDIO_QUANTUM;
	if (delay->node.lingering && delay->quiet >= delay->length)
		webaudio_graph_finish(&delay->node);
}

/* Gives the ring another number of channels, mixing what it holds by the speakers rules. */
static int
delay_reshape(
	struct delay_node *delay,
	uint32_t channels)
{
	struct webaudio_bus from;
	struct webaudio_bus to;
	float *ring;
	uint32_t offset;
	uint32_t count;
	uint32_t channel;
	int error;

	/* The ring has them already. */
	if (channels == delay->channels)
		return 0;

	/* The new ring and two buses of a quantum to mix through. */
	ring = calloc(delay->length, (size_t)channels * sizeof(float));
	if (ring == NULL)
		return ENOMEM;
	memset(&from, 0, sizeof(from));
	memset(&to, 0, sizeof(to));
	error = webaudio_bus_set(&from, delay->channels);
	if (error == 0)
		error = webaudio_bus_set(&to, channels);
	if (error != 0) {
		webaudio_bus_release(&from);
		webaudio_bus_release(&to);
		free(ring);
		return error;
	}

	/* Mixes the ring a quantum at a time, the last one shorter. */
	for (offset = 0; offset < delay->length; offset += count) {
		count = delay->length - offset;
		if (count > WEBAUDIO_QUANTUM)
			count = WEBAUDIO_QUANTUM;

		/* The old channels' frames, and silence past them; the bus is then marked as carrying sound. */
		from.silent = 0;
		webaudio_bus_silence(&from);
		for (channel = 0; channel < delay->channels; channel++)
			memcpy(from.samples + (size_t)channel * WEBAUDIO_QUANTUM, delay->ring + (size_t)channel * delay->length + offset, (size_t)count * sizeof(float));
		from.silent = 0;

		/* Mixes them into silence and keeps what came of them. */
		to.silent = 0;
		webaudio_bus_silence(&to);
		webaudio_bus_add(&to, &from, WEBAUDIO_SPEAKERS);
		for (channel = 0; channel < channels; channel++)
			memcpy(ring + (size_t)channel * delay->length + offset, to.samples + (size_t)channel * WEBAUDIO_QUANTUM, (size_t)count * sizeof(float));
	}

	/* The new ring takes the old one's place. */
	webaudio_bus_release(&from);
	webaudio_bus_release(&to);
	free(delay->ring);
	delay->ring = ring;
	delay->channels = channels;

	/* Succeeded: the ring has the new channels. */
	return 0;
}

/* Writes a quantum of input at its frames, silence in the frames nobody wrote. */
static void
delay_write(
	struct delay_node *delay,
	const struct webaudio_bus *input,
	int64_t start)
{
	float *ring;
	const float *samples;
	uint32_t channel;
	uint32_t frame;
	uint32_t index;
	int64_t from;
	float value;

	/* The frames since the last write went unheard. */
	if (start > delay->written) {
		from = delay->written;
		if (start - from > (int64_t)delay->length)
			from = start - (int64_t)delay->length;
		delay_clear(delay, from, start);
	}

	/* Each channel of the ring takes the input's, or silence. */
	for (channel = 0; channel < delay->channels; channel++) {
		ring = delay->ring + (size_t)channel * delay->length;
		samples = NULL;
		if (!input->silent && channel < input->channels)
			samples = input->samples + (size_t)channel * WEBAUDIO_QUANTUM;
		index = delay_index(delay, start);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			value = 0.0f;
			if (samples != NULL)
				value = samples[frame];
			if (value < DELAY_TINY && value > -DELAY_TINY)
				value = 0.0f;
			ring[index] = value;
			index++;
			if (index == delay->length)
				index = 0;
		}
	}

	delay->written = start + (int64_t)WEBAUDIO_QUANTUM;
}

/* Makes the frames [from, to) of every channel silence; to - from is at most the ring. */
static void
delay_clear(
	struct delay_node *delay,
	int64_t from,
	int64_t to)
{
	uint32_t channel;
	int64_t frame;
	uint32_t index;

	/* Each frame of each channel. */
	for (frame = from; frame < to; frame++) {
		index = delay_index(delay, frame);
		for (channel = 0; channel < delay->channels; channel++)
			delay->ring[(size_t)channel * delay->length + index] = 0.0f;
	}
}

/* Reports the place in the ring of a frame, which may be before frame 0. */
static uint32_t
delay_index(
	const struct delay_node *delay,
	int64_t frame)
{
	int64_t index;

	index = frame % (int64_t)delay->length;
	if (index < 0)
		index += (int64_t)delay->length;

	/* Reports the place. */
	return (uint32_t)index;
}

/* Tells whether every frame the quantum reads lies before the sound in the ring. */
static int
delay_unheard(
	const struct delay_node *delay,
	const struct webaudio_quantum *quantum,
	int constant)
{
	const struct webaudio_param *time;
	uint32_t frame;
	uint32_t whole;
	double fraction;
	int64_t position;

	time = &delay->node.params[0];

	/* One delay for the whole quantum reads latest at its last frame. */
	if (constant) {
		delay_frames(delay, time->values[0], quantum->rate, &whole, &fraction);
		position = (int64_t)quantum->frame + (int64_t)WEBAUDIO_QUANTUM - 1 - (int64_t)whole;
		if (position >= delay->heard)
			return 0;

		/* The whole quantum reads before it. */
		return 1;
	}

	/* Otherwise each frame reads at its own delay. */
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		delay_frames(delay, time->values[frame], quantum->rate, &whole, &fraction);
		position = (int64_t)quantum->frame + (int64_t)frame - (int64_t)whole;
		if (position >= delay->heard)
			return 0;
	}

	/* Every one reads before it. */
	return 1;
}

/* Reads the quantum's output, each frame from delayTime before it. */
static void
delay_read(
	const struct delay_node *delay,
	struct webaudio_bus *output,
	const struct webaudio_quantum *quantum,
	int constant)
{
	const struct webaudio_param *time;
	uint32_t frame;
	uint32_t whole;
	double fraction;
	size_t samples;
	size_t index;
	int silent;

	time = &delay->node.params[0];

	/* One delay of whole frames copies the ring in one or two pieces; any other reads frame by frame. */
	whole = 0;
	fraction = 0.0;
	if (constant)
		delay_frames(delay, time->values[0], quantum->rate, &whole, &fraction);
	if (constant && fraction == 0.0) {
		delay_read_whole(delay, output, (int64_t)quantum->frame - (int64_t)whole);
	} else {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			if (!constant)
				delay_frames(delay, time->values[frame], quantum->rate, &whole, &fraction);
			delay_read_frame(delay, output, frame, (int64_t)quantum->frame + (int64_t)frame - (int64_t)whole, fraction);
		}
	}

	/* An output of zeros is marked silent, so that what it feeds need not work. */
	samples = (size_t)output->channels * WEBAUDIO_QUANTUM;
	silent = 1;
	for (index = 0; index < samples; index++) {
		if (output->samples[index] != 0.0f) {
			silent = 0;
			break;
		}
	}
	output->silent = silent;
}

/* Works out a delay of seconds as whole frames and a part of a frame, within the node's limits. */
static void
delay_frames(
	const struct delay_node *delay,
	float seconds,
	double rate,
	uint32_t *whole,
	double *fraction)
{
	double time;
	double frames;
	double low;

	/* From 0 up to the longest the ring was made for. */
	time = (double)seconds;
	if (!(time > 0.0))
		time = 0.0;
	if (time > delay->longest)
		time = delay->longest;

	/* A delay on a cycle is at least the quantum its input is late by. */
	frames = time * rate;
	if (delay->node.late && frames < (double)WEBAUDIO_QUANTUM)
		frames = (double)WEBAUDIO_QUANTUM;

	/* Parts them. */
	low = floor(frames);
	*whole = (uint32_t)low;
	*fraction = frames - low;
}

/* Reads one output frame: the ring at position, or between position - 1 and position for a part of a frame. */
static void
delay_read_frame(
	const struct delay_node *delay,
	struct webaudio_bus *output,
	uint32_t frame,
	int64_t position,
	double fraction)
{
	const float *ring;
	uint32_t channel;
	uint32_t later;
	uint32_t earlier;
	double sample;

	/* The frame at the delay, and the one before it. */
	later = delay_index(delay, position);
	earlier = delay_index(delay, position - 1);

	/* Each channel, a straight line between the two for a part of a frame. */
	for (channel = 0; channel < delay->channels; channel++) {
		ring = delay->ring + (size_t)channel * delay->length;
		if (fraction == 0.0) {
			output->samples[(size_t)channel * WEBAUDIO_QUANTUM + frame] = ring[later];
			continue;
		}
		sample = (double)ring[earlier] + ((double)ring[later] - (double)ring[earlier]) * (1.0 - fraction);
		output->samples[(size_t)channel * WEBAUDIO_QUANTUM + frame] = (float)sample;
	}
}

/* Copies a quantum of the ring from a frame on into the output. */
static void
delay_read_whole(
	const struct delay_node *delay,
	struct webaudio_bus *output,
	int64_t position)
{
	const float *ring;
	float *samples;
	uint32_t channel;
	uint32_t index;
	uint32_t first;

	/* The part up to the ring's end, then the part from its start. */
	index = delay_index(delay, position);
	first = delay->length - index;
	if (first > WEBAUDIO_QUANTUM)
		first = WEBAUDIO_QUANTUM;

	/* Each channel. */
	for (channel = 0; channel < delay->channels; channel++) {
		ring = delay->ring + (size_t)channel * delay->length;
		samples = output->samples + (size_t)channel * WEBAUDIO_QUANTUM;
		memcpy(samples, ring + index, (size_t)first * sizeof(float));
		memcpy(samples + first, ring, (size_t)(WEBAUDIO_QUANTUM - first) * sizeof(float));
	}
}

/* Makes the output one channel of silence. */
static void
delay_mute(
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
