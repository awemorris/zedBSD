/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wave shaper of Web Audio (effect.h): each sample x of the input becomes
 * the value of a curve of N points at the place v = (N - 1) / 2 * (x + 1),
 * with a straight line between two points and the first or the last point
 * outside them.  Without a curve the input goes on unchanged.
 *
 * With oversampling the curve is applied at 2 or 4 times the rate, so that
 * the harmonics it makes above half the rate are filtered away instead of
 * folding back: the rate is doubled, once or twice, through a half band
 * filter of 63 taps, and halved the same way after.  The filtered sound
 * comes 31 frames late at 2 times and 46.5 frames at 4 times, so a quantum
 * of silence after the input still gives the end of it, and the node lingers
 * for it.
 *
 * A curve whose middle is not 0 turns silence into that value: such a node
 * sounds on with no input, lingering while something takes its output.
 */

#include "webaudio/effect.h"
#include "webaudio/node.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Pi, to double precision. */
#define SHAPER_PI		3.14159265358979323846

/*
 * The half band filter has 63 taps: every other one is 0 but the middle one,
 * which is one half.  These are the others, at the even places.
 */
#define SHAPER_TAPS		32U

/* The samples at the even places the filter looks back over. */
#define SHAPER_BEHIND		(SHAPER_TAPS - 1U)

/* The samples at the odd places the filter looks back over when it halves the rate. */
#define SHAPER_ODD_BEHIND	16U

/* How far back the middle tap takes its sample when the filter doubles the rate. */
#define SHAPER_MIDDLE		15U

/* The doublings of the rate at the most (4 times). */
#define SHAPER_STAGES		2U

/* The most samples of a quantum a doubling takes, and gives half as many again. */
#define SHAPER_MOST		(2U * WEBAUDIO_QUANTUM)

/*
 * What one doubling of the rate, and the halving that answers it, keeps of
 * one channel from a quantum to the next.
 */
struct shaper_stage {
	float input[SHAPER_BEHIND];		/* the latest samples that came to be doubled */
	float even[SHAPER_BEHIND];		/* the latest at the even places, to be halved */
	float odd[SHAPER_ODD_BEHIND];		/* the latest at the odd places, to be halved */
};

/* What the oversampling keeps of one channel. */
struct shaper_channel {
	struct shaper_stage stages[SHAPER_STAGES];
};

/*
 * A wave shaper node: its own copy of the curve, the oversampling and what
 * the filters keep.  The curve and the memory of the channels live until they
 * are replaced or the node goes.
 */
struct shaper_node {
	struct webaudio_node node;
	float *curve;				/* NULL for none */
	uint32_t points;			/* of the curve */
	float rest;				/* what the curve makes of silence */
	unsigned times;				/* the rate the curve is applied at: 1, 2 or 4 times */
	uint32_t channels;			/* whose samples the filters keep */
	int tail;				/* the filters still hold sound that came in */
	struct shaper_channel *memory;		/* WEBAUDIO_CHANNELS_MAX channels, made with the first oversampling */
	float taps[SHAPER_TAPS];		/* the half band filter's taps at the even places */
};

static int shaper_open(struct webaudio_node *node);
static void shaper_close(struct webaudio_node *node);
static void shaper_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void shaper_pass(struct webaudio_node *node);
static void shaper_run(struct shaper_node *shaper, uint32_t channel, const float *input, float *output);
static void shaper_apply(const struct shaper_node *shaper, const float *input, float *output, uint32_t count);
static float shaper_value(const float *curve, uint32_t points, float sample);
static void shaper_double(const float *taps, struct shaper_stage *stage, const float *input, float *output, uint32_t count);
static void shaper_halve(const float *taps, struct shaper_stage *stage, const float *input, float *output, uint32_t count);
static void shaper_reshape(struct shaper_node *shaper, uint32_t channels);
static void shaper_forget(struct shaper_node *shaper);
static void shaper_mute(struct webaudio_node *node);

const struct webaudio_kind webaudio_kind_shaper = {
	"wave-shaper", 1, 1, sizeof(struct shaper_node), 0, shaper_open, shaper_close, shaper_process, NULL, 0, 0
};

/*
 * Gives a wave shaper a copy of a curve of at least 2 points, or takes its
 * curve away when curve is NULL.
 */
int
webaudio_shaper_set_curve(
	struct webaudio_node *node,
	const float *curve,
	uint32_t count)
{
	struct shaper_node *shaper;
	float *copy;
	float *old;
	uint32_t points;
	float rest;

	/* Only a wave shaper has a curve. */
	if (node->kind != &webaudio_kind_shaper)
		return EINVAL;

	/* Copies the curve before the graph is held, and finds what it makes of silence. */
	copy = NULL;
	points = 0;
	rest = 0.0f;
	if (curve != NULL) {
		/* A curve is at least a line. */
		if (count < 2U)
			return ERANGE;
		copy = calloc(count, sizeof(*copy));
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, curve, (size_t)count * sizeof(*copy));
		points = count;
		rest = shaper_value(copy, points, 0.0f);
	}

	/* The next quantum is shaped by it. */
	shaper = (struct shaper_node *)node;
	webaudio_graph_lock(node->graph);

	old = shaper->curve;
	shaper->curve = copy;
	shaper->points = points;
	shaper->rest = rest;

	/* Without a curve nothing is filtered, so nothing is left in the filters. */
	if (copy == NULL) {
		shaper_forget(shaper);
		shaper->tail = 0;
	}

	webaudio_graph_unlock(node->graph);

	free(old);

	/* Succeeded: the node has the curve. */
	return 0;
}

/*
 * Chooses how many times the rate a wave shaper applies its curve at: 1, 2
 * or 4.
 */
int
webaudio_shaper_set_oversample(
	struct webaudio_node *node,
	unsigned times)
{
	struct shaper_node *shaper;
	struct shaper_channel *memory;

	/* Only a wave shaper oversamples, by one of the three rates. */
	if (node->kind != &webaudio_kind_shaper)
		return EINVAL;
	if (times != 1U && times != 2U && times != 4U)
		return ERANGE;

	/* The filters' memory is made before the graph is held, since computing never allocates it. */
	memory = NULL;
	if (times > 1U) {
		memory = calloc(WEBAUDIO_CHANNELS_MAX, sizeof(*memory));
		if (memory == NULL)
			return ENOMEM;
	}

	/* The next quantum is shaped at the new rate, its filters starting from nothing. */
	shaper = (struct shaper_node *)node;
	webaudio_graph_lock(node->graph);

	if (shaper->memory == NULL) {
		shaper->memory = memory;
		memory = NULL;
	}
	if (times != shaper->times) {
		shaper->times = times;
		shaper_forget(shaper);
		shaper->tail = 0;
	}

	webaudio_graph_unlock(node->graph);

	/* A node that had its memory already keeps it. */
	free(memory);

	/* Succeeded: the node has the rate. */
	return 0;
}

/* A new wave shaper has no curve and no oversampling; the filter's taps are made once. */
static int
shaper_open(
	struct webaudio_node *node)
{
	struct shaper_node *shaper;
	double taps[SHAPER_TAPS];
	double offset;
	double window;
	double turn;
	double sum;
	uint32_t index;

	shaper = (struct shaper_node *)node;
	shaper->times = 1;
	shaper->channels = 1;

	/* The ideal low pass at a quarter of the doubled rate, under a Blackman window of 63 taps. */
	sum = 0.0;
	for (index = 0; index < SHAPER_TAPS; index++) {
		offset = 2.0 * (double)index - (double)SHAPER_BEHIND;
		turn = 2.0 * SHAPER_PI * (2.0 * (double)index + 1.0) / (double)(2U * SHAPER_TAPS);
		window = 0.42 - 0.5 * cos(turn) + 0.08 * cos(2.0 * turn);
		taps[index] = sin(SHAPER_PI * offset / 2.0) / (SHAPER_PI * offset) * window;
		sum += taps[index];
	}

	/* Scaled so that these taps add to one half, as the middle one does: a constant passes as it is. */
	for (index = 0; index < SHAPER_TAPS; index++)
		shaper->taps[index] = (float)(taps[index] * 0.5 / sum);

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Frees the curve and the filters' memory. */
static void
shaper_close(
	struct webaudio_node *node)
{
	struct shaper_node *shaper;

	shaper = (struct shaper_node *)node;
	free(shaper->curve);
	free(shaper->memory);
}

/* Shapes one quantum, and lingers while there is sound to give with no more input. */
static void
shaper_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	float silence[WEBAUDIO_QUANTUM];
	struct shaper_node *shaper;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	const float *samples;
	uint32_t channels;
	uint32_t channel;
	uint32_t index;
	int resting;
	int idle;
	int keep;
	int audible;
	int silent;
	int error;

	/* The shaping does not depend on the time. */
	(void)quantum;

	/* Without a curve the input goes on as it is. */
	shaper = (struct shaper_node *)node;
	if (shaper->curve == NULL) {
		shaper_pass(node);
		return;
	}

	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* A curve that makes something of silence sounds with nothing coming in. */
	resting = 0;
	if (shaper->rest != 0.0f)
		resting = 1;

	/* Silence, with empty filters and a curve that keeps it, needs no work. */
	idle = 0;
	if (input->silent && !shaper->tail && !resting)
		idle = 1;

	/* The input's channels; the end of a sound still in the filters keeps its own. */
	channels = input->channels;
	if (input->silent && shaper->tail)
		channels = shaper->channels;
	shaper_reshape(shaper, channels);

	/* An output that cannot be made is silence this quantum. */
	error = webaudio_bus_set(output, channels);
	if (error != 0) {
		shaper_mute(node);
		return;
	}

	/* Nothing to shape is silence out, and a node that lingered has given all it had. */
	if (idle) {
		shaper_forget(shaper);
		webaudio_bus_silence(output);
		if (node->lingering)
			webaudio_graph_finish(node);
		return;
	}

	/* Each channel through the curve, silence where the input has none. */
	memset(silence, 0, sizeof(silence));
	for (channel = 0; channel < channels; channel++) {
		samples = silence;
		if (!input->silent && channel < input->channels)
			samples = input->samples + (size_t)channel * WEBAUDIO_QUANTUM;
		shaper_run(shaper, channel, samples, output->samples + (size_t)channel * WEBAUDIO_QUANTUM);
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

	/* One quantum of silence is longer than the filters' delay, so only sound that came in this quantum is left in them. */
	shaper->tail = 0;
	if (!input->silent && shaper->times > 1U)
		shaper->tail = 1;

	/* Kept while a resting value is heard by something, or while the filters have the end of a sound to give. */
	keep = 0;
	if (resting && node->outputs[0].first != NULL)
		keep = 1;
	if (shaper->tail) {
		audible = webaudio_bus_audible(input);
		if (audible)
			keep = 1;
	}
	if (keep) {
		webaudio_graph_linger(node);
		return;
	}

	/* Nothing is left to give once the input stops. */
	if (node->lingering)
		webaudio_graph_finish(node);
}

/* Gives the input unchanged, as a node with no curve does. */
static void
shaper_pass(
	struct webaudio_node *node)
{
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	size_t samples;
	int error;

	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;

	/* Without a curve nothing sounds on after the input. */
	if (node->lingering)
		webaudio_graph_finish(node);

	/* An output that cannot be made is silence this quantum. */
	error = webaudio_bus_set(output, input->channels);
	if (error != 0) {
		shaper_mute(node);
		return;
	}

	/* Silence stays marked as silence. */
	if (input->silent) {
		webaudio_bus_silence(output);
		return;
	}

	/* Copies every channel. */
	samples = (size_t)input->channels * WEBAUDIO_QUANTUM;
	memcpy(output->samples, input->samples, samples * sizeof(float));
	output->silent = 0;
}

/* Shapes one quantum of one channel, at the rate or above it. */
static void
shaper_run(
	struct shaper_node *shaper,
	uint32_t channel,
	const float *input,
	float *output)
{
	float twice[SHAPER_MOST];
	float four[2U * SHAPER_MOST];
	struct shaper_stage *stages;

	/* At the rate itself each sample goes through the curve. */
	if (shaper->times == 1U) {
		shaper_apply(shaper, input, output, WEBAUDIO_QUANTUM);
		return;
	}

	/* Doubled once, shaped there and halved. */
	stages = shaper->memory[channel].stages;
	shaper_double(shaper->taps, &stages[0], input, twice, WEBAUDIO_QUANTUM);
	if (shaper->times == 2U) {
		shaper_apply(shaper, twice, twice, SHAPER_MOST);
		shaper_halve(shaper->taps, &stages[0], twice, output, WEBAUDIO_QUANTUM);
		return;
	}

	/* Doubled once more, shaped there and halved twice. */
	shaper_double(shaper->taps, &stages[1], twice, four, SHAPER_MOST);
	shaper_apply(shaper, four, four, 2U * SHAPER_MOST);
	shaper_halve(shaper->taps, &stages[1], four, twice, SHAPER_MOST);
	shaper_halve(shaper->taps, &stages[0], twice, output, WEBAUDIO_QUANTUM);
}

/* Puts samples through the curve; input and output may be the same array. */
static void
shaper_apply(
	const struct shaper_node *shaper,
	const float *input,
	float *output,
	uint32_t count)
{
	uint32_t index;

	/* Each sample by itself. */
	for (index = 0; index < count; index++)
		output[index] = shaper_value(shaper->curve, shaper->points, input[index]);
}

/* The curve's value at one sample; a sample that is no number takes the first point. */
static float
shaper_value(
	const float *curve,
	uint32_t points,
	float sample)
{
	double place;
	double part;
	uint32_t below;

	/* The place on the curve: -1 is its first point and 1 its last. */
	place = (double)(points - 1U) / 2.0 * ((double)sample + 1.0);

	/* Outside the curve the end holds. */
	if (!(place > 0.0))
		return curve[0];
	if (place >= (double)(points - 1U))
		return curve[points - 1U];

	/* A straight line between the two points around the place. */
	below = (uint32_t)place;
	part = place - (double)below;

	/* Reports the value on the line. */
	return (float)((1.0 - part) * (double)curve[below] + part * (double)curve[below + 1U]);
}

/* Doubles the rate of count samples (at most SHAPER_MOST) into twice as many. */
static void
shaper_double(
	const float *taps,
	struct shaper_stage *stage,
	const float *input,
	float *output,
	uint32_t count)
{
	float work[SHAPER_BEHIND + SHAPER_MOST];
	double sum;
	uint32_t frame;
	uint32_t tap;

	/* The samples kept and the new ones in one run. */
	memcpy(work, stage->input, sizeof(stage->input));
	memcpy(work + SHAPER_BEHIND, input, (size_t)count * sizeof(float));

	/*
	 * A 0 between every two samples, filtered and doubled: the even places
	 * take the filter's taps, the odd ones only its middle.
	 */
	for (frame = 0; frame < count; frame++) {
		sum = 0.0;
		for (tap = 0; tap < SHAPER_TAPS; tap++)
			sum += (double)taps[tap] * (double)work[SHAPER_BEHIND + frame - tap];
		output[2U * frame] = (float)(2.0 * sum);
		output[2U * frame + 1U] = work[SHAPER_BEHIND + frame - SHAPER_MIDDLE];
	}

	/* The latest samples for the next quantum. */
	memcpy(stage->input, work + count, sizeof(stage->input));
}

/* Halves the rate of 2 * count samples into count (at most SHAPER_MOST). */
static void
shaper_halve(
	const float *taps,
	struct shaper_stage *stage,
	const float *input,
	float *output,
	uint32_t count)
{
	float even[SHAPER_BEHIND + SHAPER_MOST];
	float odd[SHAPER_ODD_BEHIND + SHAPER_MOST];
	double sum;
	uint32_t frame;
	uint32_t tap;

	/* The samples kept and the new ones, those at even and at odd places apart. */
	memcpy(even, stage->even, sizeof(stage->even));
	memcpy(odd, stage->odd, sizeof(stage->odd));
	for (frame = 0; frame < count; frame++) {
		even[SHAPER_BEHIND + frame] = input[2U * frame];
		odd[SHAPER_ODD_BEHIND + frame] = input[2U * frame + 1U];
	}

	/* Every other sample of the filtered run. */
	for (frame = 0; frame < count; frame++) {
		sum = 0.5 * (double)odd[frame];
		for (tap = 0; tap < SHAPER_TAPS; tap++)
			sum += (double)taps[tap] * (double)even[SHAPER_BEHIND + frame - tap];
		output[frame] = (float)sum;
	}

	/* The latest samples for the next quantum. */
	memcpy(stage->even, even + count, sizeof(stage->even));
	memcpy(stage->odd, odd + count, sizeof(stage->odd));
}

/* Filters that many channels: the added ones, and those given up, start from nothing. */
static void
shaper_reshape(
	struct shaper_node *shaper,
	uint32_t channels)
{
	uint32_t low;
	uint32_t high;

	/* The channels between the old number and the new. */
	low = channels;
	high = shaper->channels;
	if (channels > shaper->channels) {
		low = shaper->channels;
		high = channels;
	}
	if (shaper->memory != NULL && high > low)
		memset(&shaper->memory[low], 0, (size_t)(high - low) * sizeof(shaper->memory[0]));
	shaper->channels = channels;
}

/* Empties the filters of every channel. */
static void
shaper_forget(
	struct shaper_node *shaper)
{
	/* A node that never oversampled keeps nothing. */
	if (shaper->memory == NULL)
		return;

	memset(shaper->memory, 0, (size_t)shaper->channels * sizeof(shaper->memory[0]));
}

/* Makes the output one channel of silence. */
static void
shaper_mute(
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
