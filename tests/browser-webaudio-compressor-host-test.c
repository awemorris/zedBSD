/*
 * Checks the Web Audio dynamics compressor, linked alone.  The expected
 * values come from a second implementation written here in double precision
 * from the formulas of the curve, the detector and the gain, and from
 * properties the curve must have (continuous, monotonic, the slopes at both
 * sides of the knee).
 *   browser-webaudio-compressor-host-test
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/effect.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rate most graphs of the test run at. */
#define RATE		48000.0

/* The frames the sound is late by at that rate: 6 milliseconds. */
#define LATE		288

/* The frames of the longest delay the model keeps. */
#define MODEL_ROOM	2048

/* Pi, to double precision. */
#define TEST_PI		3.14159265358979323846

/* A sample as loud as this in any channel is heard. */
#define TEST_AUDIBLE	1.0e-6

/*
 * The compressor as the test works it out: the settings, the detector and
 * the gain it has reached, and the sound it holds back.
 */
struct model {
	double rate;
	double threshold;
	double knee;
	double ratio;
	double attack;
	double release;
	double detector;
	double gain;
	uint32_t length;
	uint32_t position;
	uint32_t channels;
	double ring[2][MODEL_ROOM];
};

/* What the source plays at each frame of each channel. */
static float (*signal_of)(uint32_t channel, uint64_t frame);

/* The values the signals use. */
static float signal_level;
static float signal_other;
static uint64_t signal_end;
static uint64_t signal_bad;
static float signal_bad_value;

/* What the probe saw of its input last. */
static uint32_t probe_channels;
static float probe_samples[2][WEBAUDIO_QUANTUM];

/*
 * The allocations of the graph and the nodes left to succeed before the next
 * fails; -1 lets every one succeed.  Set by the memory check only.
 */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static void check(int ok, const char *what);
static int allocation_allowed(void);
static void play_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void probe_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static float signal_tone(uint32_t channel, uint64_t frame);
static float signal_steady(uint32_t channel, uint64_t frame);
static float signal_impulse(uint32_t channel, uint64_t frame);
static float signal_step(uint32_t channel, uint64_t frame);
static float signal_broken(uint32_t channel, uint64_t frame);
static struct webaudio_graph *graph_new(double rate);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static void connect(struct webaudio_node *from, struct webaudio_node *to);
static struct webaudio_node *chain_new(struct webaudio_graph *graph, uint32_t channels, struct webaudio_node **source);
static void setting(struct webaudio_node *node, struct model *model, uint32_t index, float value);
static void model_reset(struct model *model, double rate);
static double model_curve(const struct model *model, double level);
static double model_makeup(const struct model *model);
static void model_frame(struct model *model, const double *in, double *out);
static void model_reshape(struct model *model, uint32_t channels);
static int run(struct webaudio_graph *graph, struct webaudio_node *compressor, struct model *model, uint32_t channels, uint32_t quanta);
static float render(struct webaudio_graph *graph);
static void check_params(void);
static void check_late(void);
static void check_example(void);
static void check_channels(void);
static void check_quiet_and_ratio(void);
static void check_curve(void);
static void check_quick(void);
static void check_changes(void);
static void check_tail(float release);
static void check_bad(float value);
static void check_memory(void);
static double curve_measured(float level_db, float threshold, float knee, float ratio);

/* A source playing the test's signal into the channels it is set to. */
static const struct webaudio_kind play_kind = {
	"test-play", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, play_process, NULL, 0, 0
};

/* A node that records what reaches it and passes it on. */
static const struct webaudio_kind probe_kind = {
	"test-probe", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, probe_process, NULL, 0, 0
};

/*
 * Runs every check.
 */
int
main(
	void)
{
	int error;

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	check_params();
	check_late();
	check_example();
	check_channels();
	check_quiet_and_ratio();
	check_curve();
	check_quick();
	check_changes();
	check_tail(0.25f);
	check_tail(0.0f);
	check_bad(NAN);
	check_bad(INFINITY);
	check_memory();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for the graph unless the check asked for a failure. */
void *
webaudio_test_malloc(
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return malloc(size);
}

/* Allocates zeroed memory for the graph unless a failure was asked. */
void *
webaudio_test_calloc(
	size_t count,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return calloc(count, size);
}

/* Grows memory for the graph unless a failure was asked. */
void *
webaudio_test_realloc(
	void *pointer,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return realloc(pointer, size);
}

/* Counts down to the failing allocation. */
static int
allocation_allowed(
	void)
{
	/* No failure was asked. */
	if (allocations_left < 0)
		return 1;

	/* The one that fails, and every one after it. */
	if (allocations_left == 0)
		return 0;

	allocations_left--;
	return 1;
}

/* Prints one check and counts a failure. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Plays the signal, marking a quantum of zeros silent. */
static void
play_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *out;
	uint32_t channel;
	uint32_t frame;
	float sample;
	int silent;
	int error;

	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, node->channel_count);
	if (error != 0)
		return;
	silent = 1;
	for (channel = 0; channel < out->channels; channel++) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			sample = signal_of(channel, quantum->frame + frame);
			out->samples[channel * WEBAUDIO_QUANTUM + frame] = sample;
			if (sample != 0.0f)
				silent = 0;
		}
	}
	out->silent = silent;
}

/* Records the input and copies it on. */
static void
probe_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *in;
	struct webaudio_bus *out;
	uint32_t channel;
	int error;

	(void)quantum;

	in = &node->inputs[0].bus;
	out = &node->outputs[0].bus;
	probe_channels = in->channels;
	for (channel = 0; channel < 2U; channel++) {
		if (channel < in->channels)
			memcpy(probe_samples[channel], in->samples + channel * WEBAUDIO_QUANTUM, sizeof(probe_samples[channel]));
		else
			memset(probe_samples[channel], 0, sizeof(probe_samples[channel]));
	}
	error = webaudio_bus_set(out, in->channels);
	if (error != 0)
		return;
	webaudio_bus_silence(out);
	webaudio_bus_add(out, in, WEBAUDIO_DISCRETE);
}

/* A 440 Hz tone of signal_level until signal_end. */
static float
signal_tone(
	uint32_t channel,
	uint64_t frame)
{
	(void)channel;

	if (frame >= signal_end)
		return 0.0f;
	return (float)((double)signal_level * sin(2.0 * TEST_PI * 440.0 * (double)frame / RATE));
}

/* A level that holds: signal_level on the left, signal_other on the right. */
static float
signal_steady(
	uint32_t channel,
	uint64_t frame)
{
	(void)frame;

	if (channel == 0)
		return signal_level;
	return signal_other;
}

/* One sample of signal_level at frame 0. */
static float
signal_impulse(
	uint32_t channel,
	uint64_t frame)
{
	(void)channel;

	if (frame == 0)
		return signal_level;
	return 0.0f;
}

/* signal_level until signal_end, signal_other after. */
static float
signal_step(
	uint32_t channel,
	uint64_t frame)
{
	(void)channel;

	if (frame < signal_end)
		return signal_level;
	return signal_other;
}

/* A level with one sample that is no number at signal_bad. */
static float
signal_broken(
	uint32_t channel,
	uint64_t frame)
{
	(void)channel;

	if (frame == signal_bad)
		return signal_bad_value;
	return signal_level;
}

/* Makes a stereo graph, ending the test where that fails. */
static struct webaudio_graph *
graph_new(
	double rate)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(rate, 2, &graph);
	if (error != 0) {
		printf("FAIL graph create %d\n", error);
		exit(1);
	}
	return graph;
}

/* Makes a node, ending the test where that fails. */
static struct webaudio_node *
node_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_create(graph, kind, &node);
	if (error != 0) {
		printf("FAIL node create %d\n", error);
		exit(1);
	}
	return node;
}

/* Connects the first output of a node to the first input of another. */
static void
connect(
	struct webaudio_node *from,
	struct webaudio_node *to)
{
	int error;

	error = webaudio_connect(from, 0, to, 0);
	if (error != 0) {
		printf("FAIL connect %d\n", error);
		exit(1);
	}
}

/* Builds player, compressor, probe and destination; gives the compressor and the player. */
static struct webaudio_node *
chain_new(
	struct webaudio_graph *graph,
	uint32_t channels,
	struct webaudio_node **source)
{
	struct webaudio_node *compressor;
	struct webaudio_node *probe;

	*source = node_new(graph, &play_kind);
	(void)webaudio_node_set_channels(*source, channels, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	compressor = node_new(graph, &webaudio_kind_compressor);
	probe = node_new(graph, &probe_kind);
	connect(*source, compressor);
	connect(compressor, probe);
	connect(probe, webaudio_graph_destination(graph));
	return compressor;
}

/* Sets one parameter of the node and of the model alike. */
static void
setting(
	struct webaudio_node *node,
	struct model *model,
	uint32_t index,
	float value)
{
	int error;

	error = webaudio_param_write(webaudio_node_param(node, index), value);
	if (error != 0) {
		printf("FAIL param write %d\n", error);
		exit(1);
	}
	if (index == 0)
		model->threshold = (double)value;
	if (index == 1)
		model->knee = (double)value;
	if (index == 2)
		model->ratio = (double)value;
	if (index == 3)
		model->attack = (double)value;
	if (index == 4)
		model->release = (double)value;
}

/* The model at its defaults, holding nothing. */
static void
model_reset(
	struct model *model,
	double rate)
{
	memset(model, 0, sizeof(*model));
	model->rate = rate;
	model->threshold = -24.0;
	model->knee = 30.0;
	model->ratio = 12.0;
	model->attack = (double)0.003f;
	model->release = 0.25;
	model->detector = 1.0;
	model->gain = 1.0;
	model->length = (uint32_t)floor(0.006 * rate + 0.5);
	model->channels = 1;
}

/* The curve in decibels: unchanged, then the quadratic knee, then the slope 1/ratio. */
static double
model_curve(
	const struct model *model,
	double level)
{
	double t;
	double w;
	double slope;

	t = model->threshold;
	w = model->knee;
	slope = 1.0 / model->ratio - 1.0;
	if (level <= t)
		return level;
	if (level < t + w)
		return level + slope * (level - t) * (level - t) / (2.0 * w);
	return t + w + slope * w / 2.0 + (level - t - w) / model->ratio;
}

/* The makeup gain: the gain at 0 decibels, inverted, to the power 0.6. */
static double
model_makeup(
	const struct model *model)
{
	double at_full;

	at_full = pow(10.0, model_curve(model, 0.0) / 20.0);
	return pow(1.0 / at_full, 0.6);
}

/* One frame: the detector, the gain, then the late sound times gain and makeup. */
static void
model_frame(
	struct model *model,
	const double *in,
	double *out)
{
	double loudest;
	double level;
	double shaped;
	double makeup;
	double magnitude;
	uint32_t channel;

	loudest = 0.0;
	for (channel = 0; channel < model->channels; channel++) {
		magnitude = fabs(in[channel]);
		if (magnitude > loudest)
			loudest = magnitude;
	}
	shaped = 1.0;
	if (loudest > 0.0) {
		level = 20.0 * log10(loudest);
		shaped = pow(10.0, (model_curve(model, level) - level) / 20.0);
	}

	if (shaped < model->detector)
		model->detector = shaped;
	else
		model->detector += (shaped - model->detector) * (1.0 - exp(-1.0 / (0.01 * model->rate)));
	if (model->detector > 1.0)
		model->detector = 1.0;

	if (model->detector < model->gain) {
		if (model->attack == 0.0)
			model->gain = model->detector;
		else
			model->gain += (model->detector - model->gain) * (1.0 - pow(10.0, -0.5 / (model->attack * model->rate)));
	} else {
		if (model->release == 0.0)
			model->gain = model->detector;
		else
			model->gain = fmin(model->gain * pow(10.0, 0.5 / (model->release * model->rate)), model->detector);
	}
	model->gain = fmin(model->gain, 1.0);

	makeup = model_makeup(model);
	for (channel = 0; channel < model->channels; channel++) {
		out[channel] = model->ring[channel][model->position] * model->gain * makeup;
		model->ring[channel][model->position] = in[channel];
	}
	model->position = (model->position + 1U) % model->length;
}

/* Mixes what the model holds into another number of channels by the speakers rules. */
static void
model_reshape(
	struct model *model,
	uint32_t channels)
{
	uint32_t frame;

	if (channels == model->channels)
		return;
	for (frame = 0; frame < model->length; frame++) {
		if (channels == 2U)
			model->ring[1][frame] = model->ring[0][frame];
		else
			model->ring[0][frame] = 0.5 * (model->ring[0][frame] + model->ring[1][frame]);
	}
	model->channels = channels;
}

/* Renders quanta and compares every sample and the reduction with the model; 1 when all agree. */
static int
run(
	struct webaudio_graph *graph,
	struct webaudio_node *compressor,
	struct model *model,
	uint32_t channels,
	uint32_t quanta)
{
	double in[2];
	double out[2];
	double wanted;
	double off;
	uint64_t start;
	uint32_t quantum;
	uint32_t frame;
	uint32_t channel;
	float reduction;
	int same;

	same = 1;
	model_reshape(model, channels);
	for (quantum = 0; quantum < quanta; quantum++) {
		start = webaudio_graph_frame(graph);
		(void)render(graph);
		if (probe_channels != channels)
			same = 0;
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			for (channel = 0; channel < channels; channel++)
				in[channel] = (double)signal_of(channel, start + frame);
			model_frame(model, in, out);
			for (channel = 0; channel < channels; channel++) {
				wanted = out[channel];
				off = fabs((double)probe_samples[channel][frame] - wanted);
				if (!(off <= 1.0e-6 + 1.0e-6 * fabs(wanted)))
					same = 0;
			}
		}
		reduction = webaudio_compressor_reduction(compressor);
		off = fabs((double)reduction - 20.0 * log10(model->gain));
		if (!(off <= 1.0e-4))
			same = 0;
	}
	return same;
}

/* Renders one quantum and gives the loudest sample the probe saw. */
static float
render(
	struct webaudio_graph *graph)
{
	float left[WEBAUDIO_QUANTUM];
	float right[WEBAUDIO_QUANTUM];
	float *channels[2];
	float loudest;
	float magnitude;
	uint32_t channel;
	uint32_t frame;

	channels[0] = left;
	channels[1] = right;
	webaudio_graph_render(graph, channels);
	loudest = 0.0f;
	for (channel = 0; channel < 2U; channel++) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			magnitude = fabsf(probe_samples[channel][frame]);
			if (magnitude > loudest)
				loudest = magnitude;
		}
	}
	return loudest;
}

/* The five parameters in order, their ranges, and one value a quantum. */
static void
check_params(
	void)
{
	static const char *const names[] = { "threshold", "knee", "ratio", "attack", "release" };
	static const float values[] = { -24.0f, 30.0f, 12.0f, 0.003f, 0.25f };
	static const float least[] = { -100.0f, 0.0f, 1.0f, 0.0f, 0.0f };
	static const float most[] = { 0.0f, 40.0f, 20.0f, 1.0f, 1.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	const struct webaudio_param_info *info;
	uint32_t index;
	int ok;
	int difference;

	graph = graph_new(RATE);
	compressor = node_new(graph, &webaudio_kind_compressor);
	ok = 1;
	for (index = 0; index < 5U; index++) {
		info = webaudio_node_param(compressor, index)->info;
		difference = strcmp(info->name, names[index]);
		if (difference != 0)
			ok = 0;
		if (info->value != values[index] || info->least != least[index] || info->most != most[index])
			ok = 0;
		if (info->each_frame != 0)
			ok = 0;
	}
	check(ok, "1: five parameters with their ranges, one value a quantum");
	check(compressor->channel_count == 2 && compressor->count_mode == WEBAUDIO_COUNT_CLAMPED_MAX, "1: two channels at most");
	check(webaudio_compressor_reduction(compressor) == 0.0f, "7: no sound, no reduction");
	webaudio_graph_destroy(graph);
}

/* An impulse comes out 6 milliseconds late, times the makeup gain. */
static void
check_late(
	void)
{
	static const double rates[] = { 48000.0, 44100.0 };
	static const uint32_t lates[] = { 288, 265 };
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	double wanted;
	double off;
	uint32_t which;
	uint32_t quantum;
	uint32_t frame;
	uint32_t at;
	float sample;
	int ok;

	signal_of = signal_impulse;
	signal_level = 0.01f;
	for (which = 0; which < 2U; which++) {
		graph = graph_new(rates[which]);
		compressor = chain_new(graph, 1, &source);
		model_reset(&model, rates[which]);
		wanted = (double)0.01f * model_makeup(&model);
		ok = 1;
		for (quantum = 0; quantum < 4U; quantum++) {
			(void)render(graph);
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
				at = quantum * WEBAUDIO_QUANTUM + frame;
				sample = probe_samples[0][frame];
				if (at == lates[which]) {
					off = fabs((double)sample - wanted);
					if (!(off <= 1.0e-7))
						ok = 0;
				} else if (sample != 0.0f) {
					ok = 0;
				}
			}
		}
		check(ok, "2: the sound is 6 ms late, a quiet one by makeup alone");
		check(webaudio_compressor_reduction(compressor) == 0.0f, "4: below the threshold nothing is reduced");
		webaudio_graph_destroy(graph);
	}
}

/* A second of a full 440 Hz tone: the level settles, then the source stops. */
static void
check_example(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	float loudest;
	float low;
	float high;
	float first;
	float reduction;
	float least;
	float most;
	uint32_t quantum;
	int same;

	signal_of = signal_tone;
	signal_level = 1.0f;
	signal_end = 48000;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	same = run(graph, compressor, &model, 1, 75);
	check(same, "example: the start agrees with the model");

	/* After 0.2 s the peaks of each 4 quanta and the reduction hold. */
	low = 1.0e9f;
	high = 0.0f;
	least = 0.0f;
	most = -1.0e9f;
	loudest = 0.0f;
	same = 1;
	for (quantum = 75; quantum < 375U; quantum++) {
		first = render(graph);
		if (first > loudest)
			loudest = first;
		reduction = webaudio_compressor_reduction(compressor);
		if (reduction < least)
			least = reduction;
		if (reduction > most)
			most = reduction;
		if (quantum % 4U == 2U) {
			if (quantum > 75U && loudest < low)
				low = loudest;
			if (quantum > 75U && loudest > high)
				high = loudest;
			loudest = 0.0f;
		}
	}
	check(low > 0.0f && high / low < 1.02f, "example: the amplitude holds");
	check(most < -1.0f && most - least < 0.5f, "example: the reduction is negative and holds");

	/* The source stops at frame 48000: nothing after 6 ms more. */
	for (quantum = 0; quantum < 3U; quantum++)
		(void)render(graph);
	check(render(graph) == 0.0f, "example: silent 6 ms after the source stops");
	for (quantum = 0; quantum < 300U; quantum++)
		(void)render(graph);
	check(webaudio_compressor_reduction(compressor) == 0.0f, "example: the reduction is 0 again");
	webaudio_graph_destroy(graph);
}

/* One or two channels go out as they came, scaled alike; a change of the number carries the held sound over. */
static void
check_channels(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	int same;

	signal_of = signal_steady;
	signal_level = 0.8f;
	signal_other = 0.2f;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 2, &source);
	model_reset(&model, RATE);
	same = run(graph, compressor, &model, 2, 10);
	check(same, "3: two channels, the gain set by the louder");
	check(fabsf(probe_samples[0][0] / probe_samples[1][0] - 4.0f) < 1.0e-4f, "3: the same gain on both");
	(void)webaudio_node_set_channels(source, 1, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	same = run(graph, compressor, &model, 1, 10);
	check(same, "3: two to one, the held sound mixed down");
	(void)webaudio_node_set_channels(source, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	same = run(graph, compressor, &model, 2, 10);
	check(same, "3: one to two, the held sound copied");
	webaudio_graph_destroy(graph);
}

/* Below the threshold only makeup; a ratio of 1 is a delay and nothing more. */
static void
check_quiet_and_ratio(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	uint32_t quantum;
	uint32_t frame;
	uint64_t at;
	float wanted;
	int same;

	signal_of = signal_tone;
	signal_level = 0.01f;
	signal_end = UINT64_MAX;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	same = run(graph, compressor, &model, 1, 20);
	check(same, "4: a quiet tone agrees with the model");
	check(webaudio_compressor_reduction(compressor) == 0.0f, "4: and is not reduced");
	webaudio_graph_destroy(graph);

	signal_level = 1.0f;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	setting(compressor, &model, 2, 1.0f);
	same = 1;
	for (quantum = 0; quantum < 20U; quantum++) {
		(void)render(graph);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			at = (uint64_t)quantum * WEBAUDIO_QUANTUM + frame;
			wanted = 0.0f;
			if (at >= LATE)
				wanted = signal_tone(0, at - LATE);
			if (probe_samples[0][frame] != wanted)
				same = 0;
		}
	}
	check(same, "5: ratio 1 only delays");
	check(webaudio_compressor_reduction(compressor) == 0.0f, "5: and reduces nothing");
	webaudio_graph_destroy(graph);
}

/* The output level in decibels for a held input level, measured through the node. */
static double
curve_measured(
	float level_db,
	float threshold,
	float knee,
	float ratio)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	double out;
	uint32_t quantum;

	signal_of = signal_steady;
	signal_level = (float)pow(10.0, (double)level_db / 20.0);
	signal_other = signal_level;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	setting(compressor, &model, 0, threshold);
	setting(compressor, &model, 1, knee);
	setting(compressor, &model, 2, ratio);
	setting(compressor, &model, 3, 0.0f);
	setting(compressor, &model, 4, 0.0f);
	for (quantum = 0; quantum < 4U; quantum++)
		(void)render(graph);
	out = (double)probe_samples[0][WEBAUDIO_QUANTUM - 1] / model_makeup(&model);
	webaudio_graph_destroy(graph);
	return 20.0 * log10(out);
}

/* The curve is continuous, rises, keeps the level below the threshold and follows 1/ratio above the knee. */
static void
check_curve(
	void)
{
	static const float sets[][3] = { { -24.0f, 30.0f, 12.0f }, { -40.0f, 12.0f, 4.0f }, { -30.0f, 0.0f, 2.0f } };
	struct model model;
	double level;
	double measured;
	double previous;
	double step;
	double off;
	uint32_t which;
	int agrees;
	int rises;
	int steps;

	for (which = 0; which < 3U; which++) {
		model_reset(&model, RATE);
		model.threshold = (double)sets[which][0];
		model.knee = (double)sets[which][1];
		model.ratio = (double)sets[which][2];
		agrees = 1;
		rises = 1;
		steps = 1;
		previous = -1.0e9;
		for (level = -60.0; level <= 0.0; level += 0.5) {
			measured = curve_measured((float)level, sets[which][0], sets[which][1], sets[which][2]);
			off = fabs(measured - model_curve(&model, level));
			if (!(off <= 1.0e-3))
				agrees = 0;
			if (previous > -1.0e8) {
				step = measured - previous;
				if (step < 0.0)
					rises = 0;
				if (step > 0.5 + 1.0e-3)
					steps = 0;
			}
			previous = measured;
		}
		check(agrees, "4, 6: the curve agrees with the formulas");
		check(rises && steps, "curve: continuous and monotonic");
	}

	/* The slopes on both sides of a knee. */
	measured = curve_measured(-50.0f, -40.0f, 12.0f, 4.0f) - curve_measured(-55.0f, -40.0f, 12.0f, 4.0f);
	check(fabs(measured - 5.0) < 1.0e-3, "curve: slope 1 below the threshold");
	measured = curve_measured(-10.0f, -40.0f, 12.0f, 4.0f) - curve_measured(-18.0f, -40.0f, 12.0f, 4.0f);
	check(fabs(measured - 2.0) < 1.0e-3, "curve: slope 1/ratio above the knee");
	measured = curve_measured(-18.0f, -30.0f, 0.0f, 2.0f);
	check(fabs(measured + 24.0) < 1.0e-3, "6: knee 0 bends at the threshold");
}

/* Attack 0 and release 0 follow the detector at once. */
static void
check_quick(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	double full;
	int same;

	signal_of = signal_step;
	signal_level = 1.0f;
	signal_other = 0.01f;
	signal_end = 4 * WEBAUDIO_QUANTUM;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	setting(compressor, &model, 3, 0.0f);
	setting(compressor, &model, 4, 0.0f);
	same = run(graph, compressor, &model, 1, 1);
	full = model_curve(&model, 0.0);
	check(fabs((double)webaudio_compressor_reduction(compressor) - full) < 1.0e-4, "8: attack 0 takes the gain at once, 7: without makeup");
	if (same)
		same = run(graph, compressor, &model, 1, 20);
	check(same, "8: release 0 follows the detector");
	webaudio_graph_destroy(graph);
}

/* Settings changed while sounding are taken from the next quantum on. */
static void
check_changes(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	int same;

	signal_of = signal_tone;
	signal_level = 0.7f;
	signal_end = UINT64_MAX;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	same = run(graph, compressor, &model, 1, 10);
	setting(compressor, &model, 0, -50.0f);
	setting(compressor, &model, 1, 0.0f);
	if (same)
		same = run(graph, compressor, &model, 1, 10);
	setting(compressor, &model, 2, 3.0f);
	setting(compressor, &model, 3, 0.01f);
	setting(compressor, &model, 4, 0.05f);
	if (same)
		same = run(graph, compressor, &model, 1, 30);
	check(same, "changes: new settings from the next quantum");
	webaudio_graph_destroy(graph);
}

/* The node lingers until the held sound is out and the gain is back to 1, then goes. */
static void
check_tail(
	float release)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	double in;
	double out;
	double short_of;
	float after[2][WEBAUDIO_QUANTUM];
	float *channels[2];
	uint32_t quantum;
	uint32_t frame;
	uint32_t wanted;
	uint32_t gone;
	uint32_t quiet;
	uint32_t count;
	int error;
	int silent;

	graph = graph_new(RATE);
	source = node_new(graph, &webaudio_kind_constant);
	compressor = node_new(graph, &webaudio_kind_compressor);
	connect(source, compressor);
	connect(compressor, webaudio_graph_destination(graph));
	model_reset(&model, RATE);
	setting(compressor, &model, 4, release);
	error = webaudio_source_start(source, 0.0);
	if (error == 0)
		error = webaudio_source_stop(source, (double)(10 * WEBAUDIO_QUANTUM) / RATE);
	check(error == 0, "9: the source starts");
	webaudio_node_release(source);
	webaudio_node_release(compressor);

	/* The model finds the quantum after which nothing is left. */
	wanted = 0;
	quiet = LATE;
	for (quantum = 0; quantum < 2000U; quantum++) {
		in = 0.0;
		if (quantum < 10U)
			in = 1.0;
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
			model_frame(&model, &in, &out);
		if (in != 0.0)
			quiet = 0;
		else
			quiet += WEBAUDIO_QUANTUM;
		short_of = 1.0 - model.gain;
		if (quiet >= LATE && short_of < 1.0e-4) {
			wanted = quantum;
			break;
		}
	}

	gone = 0;
	for (quantum = 0; quantum < 2000U; quantum++) {
		(void)render(graph);
		count = webaudio_graph_count(graph);
		if (count == 1U) {
			gone = quantum;
			break;
		}
	}
	check(wanted > 10U && gone == wanted, "9: it goes when the held sound is out and the gain is back");
	channels[0] = after[0];
	channels[1] = after[1];
	webaudio_graph_render(graph, channels);
	silent = 1;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (after[0][frame] != 0.0f || after[1][frame] != 0.0f)
			silent = 0;
	}
	check(silent, "9: then silence");
	webaudio_graph_destroy(graph);
}

/* A sample that is no number empties the node: that quantum is silence, the next starts fresh. */
static void
check_bad(
	float value)
{
	struct webaudio_graph *graph;
	struct webaudio_node *compressor;
	struct webaudio_node *source;
	struct model model;
	float loudest;
	int same;

	signal_of = signal_broken;
	signal_level = 1.0f;
	signal_bad = 5 * WEBAUDIO_QUANTUM + 7;
	signal_bad_value = value;
	graph = graph_new(RATE);
	compressor = chain_new(graph, 1, &source);
	model_reset(&model, RATE);
	same = run(graph, compressor, &model, 1, 5);
	check(same, "10: before the bad sample");
	loudest = render(graph);
	check(loudest == 0.0f, "10: that quantum is silence");
	check(webaudio_compressor_reduction(compressor) == 0.0f, "10: and nothing is reduced");
	model_reset(&model, RATE);
	same = run(graph, compressor, &model, 1, 10);
	check(same, "10: then as new");
	webaudio_graph_destroy(graph);
}

/* A node is made whole or not at all. */
static void
check_memory(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *made;
	int error;
	int at;
	int refused;
	int created;

	graph = graph_new(RATE);
	refused = 0;
	created = 0;
	for (at = 0; at < 32; at++) {
		allocations_left = at;
		error = webaudio_node_make(graph, &webaudio_kind_compressor, 0, 0, NULL, &made);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
			webaudio_node_release(made);
		}
	}
	check(refused > 0 && created > 0 && refused + created == 32, "memory: a node is made whole or ENOMEM");
	check(webaudio_graph_count(graph) == 1, "memory: and leaves nothing");
	webaudio_graph_destroy(graph);
}
