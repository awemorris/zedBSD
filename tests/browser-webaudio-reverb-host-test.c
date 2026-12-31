/*
 * Checks the Web Audio convolver and IIR filter nodes, linked alone over the
 * graph.  Every expected value is worked out here from the Web Audio
 * specification: the convolver from the normalization of an impulse response
 * (section 1.17.2) and the channel rules of its response, the IIR filter from
 * the difference equation a0 y[n] = sum b[k] x[n-k] - sum a[k] y[n-k], from
 * the biquad's formulas and from its transfer function.
 *   browser-webaudio-reverb-host-test           runs the checks
 *   browser-webaudio-reverb-host-test threads   the two thread check alone
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/effect.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The rate every graph of the test runs at. */
#define RATE		48000.0

/* Pi, to double precision. */
#define TEST_PI		3.14159265358979323846

/* The replacements of the two thread check. */
#define ROUNDS		100

/* The frames of the half second response of the example. */
#define EXAMPLE_FRAMES	24000

/* What the probe saw of its input in the last quantum. */
struct probe_node {
	struct webaudio_node node;
	uint32_t channels;
	int silent;
};

/*
 * The allocations left to succeed before the next fails; -1 lets every one
 * succeed.  Set by the memory check only.
 */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* The generator of the noise, the same every run. */
static uint32_t random_state = 1;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static void check(int ok, const char *what);
static int allocation_allowed(void);
static float random_sample(void);
static void probe_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(uint32_t channels);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_buffer *buffer_new(double rate, uint32_t channels, uint32_t length);
static void buffer_fill(struct webaudio_buffer *buffer, uint32_t channel, float value);
static struct webaudio_node *source_new(struct webaudio_graph *graph, struct webaudio_buffer *buffer, double when);
static struct webaudio_node *impulse_new(struct webaudio_graph *graph, uint32_t channels, double when);
static struct webaudio_node *iir_new(struct webaudio_graph *graph, const double *forward, uint32_t forward_count, const double *back, uint32_t back_count);
static struct webaudio_node *convolver_new(struct webaudio_graph *graph, const struct webaudio_buffer *response, int normalize);
static void connect(struct webaudio_node *from, struct webaudio_node *to);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static void render_many(struct webaudio_graph *graph, uint32_t quanta, float *left, float *right);
static int near(double got, double wanted, double limit);
static int all_zero(const float *samples, uint32_t count);
static int all_within(const float *samples, double limit);
static void check_absent(void);
static void check_channel_counts(void);
static void check_normalization(void);
static void check_refusals(void);
static void check_example(void);
static void check_replace(void);
static void check_replace_tail(void);
static void check_iir_errors(void);
static void check_iir_equation(void);
static void check_iir_biquad(void);
static void check_iir_tail(void);
static void check_iir_channels(void);
static void check_iir_runaway(void);
static void check_iir_response(void);
static void check_threads(void);

/* A node that passes its input and notes its channels and whether it sounded. */
static const struct webaudio_kind probe_kind = {
	"test-probe", 1, 1, sizeof(struct probe_node), 0, NULL, NULL, probe_process, NULL, 0, 0
};

/*
 * Runs every check, or the thread check alone with the argument "threads".
 */
int
main(
	int argc,
	char **argv)
{
	int error;
	int threads;

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	/* The thread check is built with a sanitizer of its own. */
	threads = 1;
	if (argc > 1)
		threads = strcmp(argv[1], "threads");
	if (threads == 0) {
		check_threads();
	} else {
		check_absent();
		check_channel_counts();
		check_normalization();
		check_refusals();
		check_example();
		check_replace();
		check_replace_tail();
		check_iir_errors();
		check_iir_equation();
		check_iir_biquad();
		check_iir_tail();
		check_iir_channels();
		check_iir_runaway();
		check_iir_response();
	}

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

/* Counts down the allocations allowed. */
static int
allocation_allowed(
	void)
{
	if (allocations_left < 0)
		return 1;
	if (allocations_left == 0)
		return 0;
	allocations_left--;
	return 1;
}

/* A sample from -1 to 1. */
static float
random_sample(
	void)
{
	random_state = random_state * 1103515245U + 12345U;
	return (float)((random_state >> 8) & 0xffffU) / 32768.0f - 1.0f;
}

/* Notes the input's channels and passes it on. */
static void
probe_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct probe_node *probe;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	int error;

	(void)quantum;
	probe = (struct probe_node *)node;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;
	probe->channels = input->channels;
	probe->silent = input->silent;
	error = webaudio_bus_set(output, input->channels);
	if (error != 0)
		return;
	memcpy(output->samples, input->samples, (size_t)input->channels * WEBAUDIO_QUANTUM * sizeof(float));
	output->silent = input->silent;
}

/* A graph at RATE. */
static struct webaudio_graph *
graph_new(
	uint32_t channels)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(RATE, channels, &graph);
	if (error != 0) {
		printf("FAIL graph (%d)\n", error);
		exit(1);
	}
	return graph;
}

/* A node, or the end of the test. */
static struct webaudio_node *
node_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_create(graph, kind, &node);
	if (error != 0) {
		printf("FAIL node %s (%d)\n", kind->name, error);
		exit(1);
	}
	return node;
}

/* A buffer of silence, or the end of the test. */
static struct webaudio_buffer *
buffer_new(
	double rate,
	uint32_t channels,
	uint32_t length)
{
	struct webaudio_buffer *buffer;
	int error;

	error = webaudio_buffer_create(rate, channels, length, &buffer);
	if (error != 0) {
		printf("FAIL buffer (%d)\n", error);
		exit(1);
	}
	return buffer;
}

/* Sets every sample of a channel of a buffer to a value. */
static void
buffer_fill(
	struct webaudio_buffer *buffer,
	uint32_t channel,
	float value)
{
	uint32_t frame;

	for (frame = 0; frame < buffer->length; frame++)
		buffer->samples[channel][frame] = value;
}

/* A buffer source of a buffer, started at a time; the node takes the buffer and the caller lets it go. */
static struct webaudio_node *
source_new(
	struct webaudio_graph *graph,
	struct webaudio_buffer *buffer,
	double when)
{
	struct webaudio_node *node;
	int error;

	node = node_new(graph, &webaudio_kind_buffer_source);
	webaudio_source_set_buffer(node, buffer);
	webaudio_buffer_release(buffer);
	error = webaudio_source_start(node, when);
	check(error == 0, "source start");
	return node;
}

/* A source of one frame of 1 on every channel, at a time. */
static struct webaudio_node *
impulse_new(
	struct webaudio_graph *graph,
	uint32_t channels,
	double when)
{
	struct webaudio_buffer *buffer;
	uint32_t channel;

	buffer = buffer_new(RATE, channels, 1);
	for (channel = 0; channel < channels; channel++)
		buffer->samples[channel][0] = 1.0f;
	return source_new(graph, buffer, when);
}

/* An IIR filter with these coefficients. */
static struct webaudio_node *
iir_new(
	struct webaudio_graph *graph,
	const double *forward,
	uint32_t forward_count,
	const double *back,
	uint32_t back_count)
{
	struct webaudio_coefficients coefficients;
	struct webaudio_node *node;
	int error;

	coefficients.forward = forward;
	coefficients.forward_count = forward_count;
	coefficients.back = back;
	coefficients.back_count = back_count;
	error = webaudio_node_make(graph, &webaudio_kind_iir, 0, 0, &coefficients, &node);
	if (error != 0) {
		printf("FAIL iir node (%d)\n", error);
		exit(1);
	}
	return node;
}

/* A convolver with a response, or none for NULL. */
static struct webaudio_node *
convolver_new(
	struct webaudio_graph *graph,
	const struct webaudio_buffer *response,
	int normalize)
{
	struct webaudio_node *node;
	int error;

	node = node_new(graph, &webaudio_kind_convolver);
	if (response != NULL) {
		error = webaudio_convolver_set(node, response, normalize);
		check(error == 0, "convolver set");
	}
	return node;
}

/* Connects the first output to the first input. */
static void
connect(
	struct webaudio_node *from,
	struct webaudio_node *to)
{
	int error;

	error = webaudio_connect(from, 0, to, 0);
	check(error == 0, "connect");
}

/* Computes a quantum into two channels. */
static void
render(
	struct webaudio_graph *graph,
	float out[2][WEBAUDIO_QUANTUM])
{
	float *channels[2];

	channels[0] = out[0];
	channels[1] = out[1];
	webaudio_graph_render(graph, channels);
}

/* Computes quanta one after another into two long arrays. */
static void
render_many(
	struct webaudio_graph *graph,
	uint32_t quanta,
	float *left,
	float *right)
{
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t quantum;

	for (quantum = 0; quantum < quanta; quantum++) {
		render(graph, out);
		memcpy(left + (size_t)quantum * WEBAUDIO_QUANTUM, out[0], sizeof(out[0]));
		memcpy(right + (size_t)quantum * WEBAUDIO_QUANTUM, out[1], sizeof(out[1]));
	}
}

/* Whether a value is within a limit of another. */
static int
near(
	double got,
	double wanted,
	double limit)
{
	return fabs(got - wanted) <= limit;
}

/* Whether every sample is 0. */
static int
all_zero(
	const float *samples,
	uint32_t count)
{
	uint32_t index;

	for (index = 0; index < count; index++) {
		if (samples[index] != 0.0f)
			return 0;
	}
	return 1;
}

/* Whether every sample of a quantum is within a limit of 0. */
static int
all_within(
	const float *samples,
	double limit)
{
	uint32_t index;

	for (index = 0; index < WEBAUDIO_QUANTUM; index++) {
		if (fabs((double)samples[index]) > limit)
			return 0;
	}
	return 1;
}

/* With no response (never set, or set to none) a convolver gives one channel of silence and keeps nothing. */
static void
check_absent(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *probe;
	struct webaudio_node *source;
	struct webaudio_buffer *response;
	float out[2][WEBAUDIO_QUANTUM];
	int round;
	int error;

	for (round = 0; round < 2; round++) {
		graph = graph_new(2);
		convolver = node_new(graph, &webaudio_kind_convolver);
		if (round == 1) {
			response = buffer_new(RATE, 1, 100);
			buffer_fill(response, 0, 1.0f);
			error = webaudio_convolver_set(convolver, response, 0);
			check(error == 0, "1: set");
			error = webaudio_convolver_set(convolver, NULL, 0);
			check(error == 0, "1: set to none");
			webaudio_buffer_release(response);
		}
		probe = node_new(graph, &probe_kind);
		source = impulse_new(graph, 2, 0.0);
		connect(source, convolver);
		connect(convolver, probe);
		connect(probe, webaudio_graph_destination(graph));
		render(graph, out);
		check(((struct probe_node *)probe)->channels == 1 && all_zero(out[0], WEBAUDIO_QUANTUM) && all_zero(out[1], WEBAUDIO_QUANTUM),
		    "1: no response gives one channel of silence");
		webaudio_node_release(source);
		render(graph, out);
		check(webaudio_graph_count(graph) == 3, "1: nothing lingers");
		webaudio_graph_destroy(graph);
	}
}

/* The output's channels by the response's channels, the input's and the interpretation. */
static void
check_channel_counts(
	void)
{
	static const struct {
		uint32_t response;
		uint32_t input;
		int discrete;
		uint32_t wanted;
		const char *what;
	} cases[] = {
		{ 1, 1, 0, 1, "2: mono response, mono input: one channel" },
		{ 1, 2, 0, 2, "2: mono response, stereo input: two" },
		{ 2, 1, 0, 2, "2: stereo response, mono input: two" },
		{ 4, 1, 0, 2, "2: four channel response, mono input: two" },
		{ 1, 1, 1, 2, "2: mono response, mono input read discrete: two" }
	};
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *probe;
	struct webaudio_node *source;
	struct webaudio_buffer *response;
	struct webaudio_buffer *buffer;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t index;
	uint32_t channel;
	int error;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		graph = graph_new(2);
		response = buffer_new(RATE, cases[index].response, 64);
		for (channel = 0; channel < cases[index].response; channel++)
			buffer_fill(response, channel, 1.0f);
		convolver = convolver_new(graph, response, 0);
		webaudio_buffer_release(response);
		if (cases[index].discrete) {
			error = webaudio_node_set_channels(convolver, 2, WEBAUDIO_COUNT_CLAMPED_MAX, WEBAUDIO_DISCRETE);
			check(error == 0, "2: discrete");
		}

		/* The source starts at the second quantum, so the first one has no sound. */
		probe = node_new(graph, &probe_kind);
		buffer = buffer_new(RATE, cases[index].input, 1024);
		for (channel = 0; channel < cases[index].input; channel++)
			buffer_fill(buffer, channel, 1.0f);
		source = source_new(graph, buffer, (double)WEBAUDIO_QUANTUM / RATE);
		connect(source, convolver);
		connect(convolver, probe);
		connect(probe, webaudio_graph_destination(graph));
		render(graph, out);
		check(((struct probe_node *)probe)->channels == 1 && all_zero(out[0], WEBAUDIO_QUANTUM),
		    "2: no sound is one channel of silence");
		render(graph, out);
		check(((struct probe_node *)probe)->channels == cases[index].wanted, cases[index].what);

		/*
		 * A discrete mono input is silent on the right, so a mono response
		 * gives silence there, but for the rounding of one transform of
		 * both sides.
		 */
		if (cases[index].discrete)
			check(near(out[0][127], 64.0, 1.0e-4) && all_within(out[1], 1.0e-5), "2: discrete keeps the right silent");
		webaudio_graph_destroy(graph);
	}
}

/* The output of one impulse is the response times the scale of the specification's normalization. */
static void
check_normalization(
	void)
{
	/*
	 * GainCalibration 0.00125 over the power, times 44100 over the buffer's
	 * rate, and half again for four channels; the power is at least
	 * 0.000125.
	 */
	static const struct {
		uint32_t channels;
		float value[4];
		double rate;
		int normalize;
		double scale;
		const char *what;
	} cases[] = {
		{ 1, { 0.5f }, 48000.0, 1, 0.00125 / 0.5 * 0.91875, "3: one channel normalized" },
		{ 2, { 0.3f, 0.4f }, 48000.0, 1, 0.00125 / 0.35355339059327379 * 0.91875, "3: two channels share a power" },
		{ 1, { 1.0e-6f }, 48000.0, 1, 0.00125 / 0.000125 * 0.91875, "3: the least power" },
		{ 4, { 0.1f, 0.2f, 0.3f, 0.4f }, 48000.0, 1, 0.00125 / 0.27386127875258304 * 0.91875 * 0.5, "3: four channels halve" },
		{ 1, { 0.5f }, 44100.0, 1, 0.00125 / 0.5, "3: the buffer's rate" },
		{ 1, { 0.5f }, 48000.0, 0, 1.0, "3: not normalized" },
		{ 4, { 0.1f, 0.2f, 0.3f, 0.4f }, 48000.0, 0, 1.0, "3: four channels not normalized" }
	};
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *source;
	struct webaudio_buffer *response;
	float left[2 * WEBAUDIO_QUANTUM];
	float right[2 * WEBAUDIO_QUANTUM];
	double wanted_left;
	double wanted_right;
	double first;
	double second;
	uint32_t index;
	uint32_t channel;
	uint32_t frame;
	int good;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		graph = graph_new(2);
		response = buffer_new(cases[index].rate, cases[index].channels, 100);
		for (channel = 0; channel < cases[index].channels; channel++)
			buffer_fill(response, channel, cases[index].value[channel]);
		convolver = convolver_new(graph, response, cases[index].normalize);
		webaudio_buffer_release(response);
		source = impulse_new(graph, 1, 0.0);
		connect(source, convolver);
		connect(convolver, webaudio_graph_destination(graph));
		render_many(graph, 2, left, right);

		/* Left and right of the response: one channel for both, four by the paths 0+2 and 1+3. */
		first = (double)cases[index].value[0];
		second = first;
		if (cases[index].channels == 2)
			second = (double)cases[index].value[1];
		if (cases[index].channels == 4) {
			first = (double)cases[index].value[0] + (double)cases[index].value[2];
			second = (double)cases[index].value[1] + (double)cases[index].value[3];
		}
		wanted_left = first * cases[index].scale;
		wanted_right = second * cases[index].scale;
		good = 1;
		for (frame = 0; frame < 100; frame++) {
			if (!near(left[frame], wanted_left, fabs(wanted_left) * 1.0e-4))
				good = 0;
			if (!near(right[frame], wanted_right, fabs(wanted_right) * 1.0e-4))
				good = 0;
		}
		for (frame = 100; frame < 2 * WEBAUDIO_QUANTUM; frame++) {
			if (!near(left[frame], 0.0, fabs(wanted_left) * 1.0e-4))
				good = 0;
		}
		check(good, cases[index].what);
		webaudio_graph_destroy(graph);
	}
}

/* A response of another number of channels, or of no frame, is refused and the old one stays. */
static void
check_refusals(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *gain;
	struct webaudio_node *source;
	struct webaudio_buffer *good;
	struct webaudio_buffer *bad;
	float out[2][WEBAUDIO_QUANTUM];
	int allowed;
	int refused;
	int error;

	graph = graph_new(2);
	good = buffer_new(RATE, 1, 100);
	buffer_fill(good, 0, 0.25f);
	convolver = convolver_new(graph, good, 0);
	bad = buffer_new(RATE, 3, 100);
	error = webaudio_convolver_set(convolver, bad, 0);
	check(error == EINVAL, "5: three channels are refused");
	webaudio_buffer_release(bad);
	bad = buffer_new(RATE, 1, 0);
	error = webaudio_convolver_set(convolver, bad, 0);
	check(error == EINVAL, "5: no frame is refused");
	webaudio_buffer_release(bad);
	gain = node_new(graph, &webaudio_kind_gain);
	error = webaudio_convolver_set(gain, good, 0);
	check(error == EINVAL, "5: another kind is refused");

	/* Every allocation a set makes fails once; the old response goes on. */
	bad = buffer_new(RATE, 4, 20000);
	refused = 0;
	for (allowed = 0; ; allowed++) {
		allocations_left = allowed;
		error = webaudio_convolver_set(convolver, bad, 0);
		allocations_left = -1;
		if (error == 0)
			break;
		if (error != ENOMEM)
			break;
		refused++;
	}
	check(error == 0 && refused > 4, "5: every failed allocation gives ENOMEM");
	webaudio_buffer_release(bad);

	/* The response that was set last works after a refusal: set the small one again and refuse the big one. */
	error = webaudio_convolver_set(convolver, good, 0);
	check(error == 0, "5: set again");
	bad = buffer_new(RATE, 4, 20000);
	allocations_left = 3;
	error = webaudio_convolver_set(convolver, bad, 0);
	allocations_left = -1;
	check(error == ENOMEM, "5: refused");
	source = impulse_new(graph, 1, 0.0);
	connect(source, convolver);
	connect(convolver, webaudio_graph_destination(graph));
	render(graph, out);
	check(near(out[0][0], 0.25, 1.0e-6) && near(out[0][99], 0.25, 1.0e-6) && near(out[0][100], 0.0, 1.0e-6),
	    "5: the old response stays");
	webaudio_buffer_release(bad);
	webaudio_buffer_release(good);
	webaudio_graph_destroy(graph);
}

/*
 * A half second response of two channels and one frame of 1: the response
 * comes out, times the normalization, after the source and the handle are
 * gone, and then the node goes.
 */
static void
check_example(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *source;
	struct webaudio_buffer *response;
	static float samples[2][EXAMPLE_FRAMES];
	static float left[EXAMPLE_FRAMES + 128];
	static float right[EXAMPLE_FRAMES + 128];
	float out[2][WEBAUDIO_QUANTUM];
	double power;
	double scale;
	uint32_t quanta;
	uint32_t channel;
	uint32_t frame;
	uint32_t index;
	int good;

	graph = graph_new(2);
	response = buffer_new(RATE, 2, EXAMPLE_FRAMES);
	power = 0.0;
	for (channel = 0; channel < 2; channel++) {
		for (frame = 0; frame < EXAMPLE_FRAMES; frame++) {
			samples[channel][frame] = random_sample();
			response->samples[channel][frame] = samples[channel][frame];
			power += (double)samples[channel][frame] * (double)samples[channel][frame];
		}
	}
	scale = 0.00125 / sqrt(power / (2.0 * EXAMPLE_FRAMES)) * 44100.0 / RATE;
	convolver = convolver_new(graph, response, 1);
	webaudio_buffer_release(response);
	source = impulse_new(graph, 1, 0.0);
	connect(source, convolver);
	connect(convolver, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(convolver);
	quanta = (EXAMPLE_FRAMES + 127) / 128;
	render_many(graph, quanta, left, right);
	good = 1;
	for (index = 0; index < EXAMPLE_FRAMES; index++) {
		if (!near(left[index], (double)samples[0][index] * scale, scale * 2.0e-5))
			good = 0;
		if (!near(right[index], (double)samples[1][index] * scale, scale * 2.0e-5))
			good = 0;
	}
	check(good, "6: the response comes out after its source and handle are gone");
	check(webaudio_graph_count(graph) == 2, "6: the node lives while the response sounds");

	/* Past the response and the two longest blocks the node is gone. */
	for (index = 0; index < 32768 / 128; index++)
		render(graph, out);
	check(webaudio_graph_count(graph) == 1, "6: the node goes after its tail");
	check(all_zero(out[0], WEBAUDIO_QUANTUM) && all_zero(out[1], WEBAUDIO_QUANTUM), "6: silence after");
	webaudio_graph_destroy(graph);
}

/* A new response is used from the next quantum, and what was sounding is gone. */
static void
check_replace(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *source;
	struct webaudio_buffer *first;
	struct webaudio_buffer *second;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	graph = graph_new(2);
	first = buffer_new(RATE, 1, 4800);
	buffer_fill(first, 0, 1.0f);
	second = buffer_new(RATE, 1, 4800);
	buffer_fill(second, 0, 0.5f);
	convolver = convolver_new(graph, first, 0);
	source = impulse_new(graph, 1, 0.0);
	connect(source, convolver);
	connect(convolver, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	render(graph, out);
	render(graph, out);
	check(near(out[0][0], 1.0, 1.0e-6), "4: the first response sounds");
	error = webaudio_convolver_set(convolver, second, 0);
	check(error == 0, "4: set while sounding");
	webaudio_node_release(convolver);
	render(graph, out);
	check(all_zero(out[0], WEBAUDIO_QUANTUM), "4: the old sound is dropped");
	render(graph, out);
	check(webaudio_graph_count(graph) == 1, "4: the node goes");
	webaudio_buffer_release(first);
	webaudio_buffer_release(second);
	webaudio_graph_destroy(graph);
}

/* A new sound in the quantum after a replacement rings on to its end through the new response. */
static void
check_replace_tail(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *convolver;
	struct webaudio_node *source;
	struct webaudio_buffer *first;
	struct webaudio_buffer *second;
	static float left[16 * WEBAUDIO_QUANTUM];
	static float right[16 * WEBAUDIO_QUANTUM];
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t frame;
	int error;
	int good;

	graph = graph_new(2);
	first = buffer_new(RATE, 1, 4800);
	buffer_fill(first, 0, 1.0f);
	second = buffer_new(RATE, 1, 1000);
	buffer_fill(second, 0, 0.5f);
	convolver = convolver_new(graph, first, 0);
	source = impulse_new(graph, 1, 0.0);
	connect(source, convolver);
	connect(convolver, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	render(graph, out);
	render(graph, out);

	/* The next sound begins with the next quantum, in a source and a convolver nobody holds. */
	source = impulse_new(graph, 1, (double)(2 * WEBAUDIO_QUANTUM) / RATE);
	connect(source, convolver);
	webaudio_node_release(source);
	error = webaudio_convolver_set(convolver, second, 0);
	check(error == 0, "4: set");
	webaudio_node_release(convolver);
	render_many(graph, 16, left, right);
	good = 1;
	for (frame = 0; frame < 16 * WEBAUDIO_QUANTUM; frame++) {
		if (!near(left[frame], frame < 1000 ? 0.5 : 0.0, 1.0e-5))
			good = 0;
	}
	check(good, "4: the new sound keeps its whole tail");
	webaudio_buffer_release(first);
	webaudio_buffer_release(second);
	webaudio_graph_destroy(graph);
}

/* The coefficients that cannot make a filter are refused at the making. */
static void
check_iir_errors(
	void)
{
	static const double one[] = { 1.0 };
	static const double many[21] = { 1.0 };
	static const double zeros[] = { 0.0, 0.0 };
	static const double zero_first[] = { 0.0, 1.0 };
	const double not_a_number[] = { NAN };
	const double infinite[] = { INFINITY };
	const struct {
		struct webaudio_coefficients coefficients;
		const char *what;
	} cases[] = {
		{ { one, one, 0, 1 }, "8: no forward coefficient" },
		{ { one, one, 1, 0 }, "8: no back coefficient" },
		{ { many, one, 21, 1 }, "8: 21 forward" },
		{ { one, many, 1, 21 }, "8: 21 back" },
		{ { zeros, one, 2, 1 }, "8: every forward 0" },
		{ { one, zero_first, 1, 2 }, "8: a0 of 0" },
		{ { not_a_number, one, 1, 1 }, "8: a forward NaN" },
		{ { one, not_a_number, 1, 1 }, "8: a back NaN" },
		{ { infinite, one, 1, 1 }, "8: a forward infinity" },
		{ { one, infinite, 1, 1 }, "8: a back infinity" }
	};
	struct webaudio_graph *graph;
	struct webaudio_node *node;
	uint32_t index;
	int error;

	graph = graph_new(2);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		error = webaudio_node_make(graph, &webaudio_kind_iir, 0, 0, &cases[index].coefficients, &node);
		check(error == EINVAL, cases[index].what);
		if (error == 0)
			webaudio_node_release(node);
	}
	error = webaudio_node_make(graph, &webaudio_kind_iir, 0, 0, NULL, &node);
	check(error == EINVAL, "8: no coefficients");
	if (error == 0)
		webaudio_node_release(node);
	check(webaudio_graph_count(graph) == 1, "8: nothing was made");
	webaudio_graph_destroy(graph);
}

/* The equation, worked out in double without dividing by a0 first, for noise on two channels. */
static void
check_iir_equation(
	void)
{
	static double long_forward[20];
	static double long_back[20];
	static const double short_forward[] = { 0.2, -0.1, 0.05, 0.3 };
	static const double short_back[] = { 2.0, -0.6, 0.2 };
	static const struct {
		const double *forward;
		const double *back;
		uint32_t forward_count;
		uint32_t back_count;
		const char *what;
	} cases[] = {
		{ short_forward, short_back, 4, 3, "7: 4 and 3 coefficients, a0 of 2" },
		{ long_forward, long_back, 20, 20, "7: 20 and 20 coefficients" }
	};
	static float input[2][1024];
	static float left[1024];
	static float right[1024];
	static double wanted[2][1024];
	struct webaudio_graph *graph;
	struct webaudio_node *filter;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	double sum;
	uint32_t index;
	uint32_t channel;
	uint32_t frame;
	uint32_t k;
	int good;

	for (k = 0; k < 20; k++) {
		long_forward[k] = 0.1 / (double)(k + 1U);
		long_back[k] = (k % 2U == 0U ? 0.02 : -0.02);
	}
	long_back[0] = 1.0;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		graph = graph_new(2);
		buffer = buffer_new(RATE, 2, 1024);
		for (channel = 0; channel < 2; channel++) {
			for (frame = 0; frame < 1024; frame++) {
				input[channel][frame] = random_sample();
				buffer->samples[channel][frame] = input[channel][frame];
			}
		}
		for (channel = 0; channel < 2; channel++) {
			for (frame = 0; frame < 1024; frame++) {
				sum = 0.0;
				for (k = 0; k < cases[index].forward_count && k <= frame; k++)
					sum += cases[index].forward[k] * (double)input[channel][frame - k];
				for (k = 1; k < cases[index].back_count && k <= frame; k++)
					sum -= cases[index].back[k] * wanted[channel][frame - k];
				wanted[channel][frame] = sum / cases[index].back[0];
			}
		}
		filter = iir_new(graph, cases[index].forward, cases[index].forward_count, cases[index].back, cases[index].back_count);
		source = source_new(graph, buffer, 0.0);
		connect(source, filter);
		connect(filter, webaudio_graph_destination(graph));
		render_many(graph, 8, left, right);
		good = 1;
		for (frame = 0; frame < 1024; frame++) {
			if (!near(left[frame], wanted[0][frame], 1.0e-6))
				good = 0;
			if (!near(right[frame], wanted[1][frame], 1.0e-6))
				good = 0;
		}
		check(good, cases[index].what);
		webaudio_graph_destroy(graph);
	}
}

/* A second order IIR with a biquad's lowpass coefficients gives the biquad's output. */
static void
check_iir_biquad(
	void)
{
	static float left[1024];
	static float right[1024];
	static float other_left[1024];
	static float other_right[1024];
	struct webaudio_graph *graphs[2];
	struct webaudio_node *filter;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	double forward[3];
	double back[3];
	double angle;
	double alpha;
	uint32_t index;
	uint32_t frame;
	uint32_t seed;
	int error;
	int good;

	/* The specification's lowpass at 1000 Hz with a Q of 3 decibels. */
	angle = 2.0 * TEST_PI * 1000.0 / RATE;
	alpha = sin(angle) / (2.0 * pow(10.0, 3.0 / 20.0));
	forward[0] = (1.0 - cos(angle)) / 2.0;
	forward[1] = 1.0 - cos(angle);
	forward[2] = (1.0 - cos(angle)) / 2.0;
	back[0] = 1.0 + alpha;
	back[1] = -2.0 * cos(angle);
	back[2] = 1.0 - alpha;

	seed = random_state;
	for (index = 0; index < 2; index++) {
		graphs[index] = graph_new(2);
		random_state = seed;
		buffer = buffer_new(RATE, 1, 1024);
		for (frame = 0; frame < 1024; frame++)
			buffer->samples[0][frame] = random_sample();
		if (index == 0) {
			filter = iir_new(graphs[index], forward, 3, back, 3);
		} else {
			filter = node_new(graphs[index], &webaudio_kind_biquad);
			error = webaudio_param_write(webaudio_node_param(filter, 0), 1000.0f);
			check(error == 0, "frequency");
			error = webaudio_param_write(webaudio_node_param(filter, 2), 3.0f);
			check(error == 0, "Q");
		}
		source = source_new(graphs[index], buffer, 0.0);
		connect(source, filter);
		connect(filter, webaudio_graph_destination(graphs[index]));
	}
	render_many(graphs[0], 8, left, right);
	render_many(graphs[1], 8, other_left, other_right);
	good = 1;
	for (frame = 0; frame < 1024; frame++) {
		if (!near(left[frame], other_left[frame], 1.0e-6))
			good = 0;
	}
	check(good, "7: a second order IIR is the biquad of its coefficients");
	webaudio_graph_destroy(graphs[0]);
	webaudio_graph_destroy(graphs[1]);
}

/*
 * A one pole filter rings until the samples it keeps are below 1e-10: with a
 * factor of 0.99 that is after frame 2291, so the node goes after its 19th
 * quantum (frames 2304 to 2431).
 */
static void
check_iir_tail(
	void)
{
	static const double forward[] = { 1.0 };
	static const double back[] = { 1.0, -0.99 };
	static float left[19 * WEBAUDIO_QUANTUM];
	static float right[19 * WEBAUDIO_QUANTUM];
	struct webaudio_graph *graph;
	struct webaudio_node *filter;
	struct webaudio_node *source;
	double wanted;
	uint32_t frame;
	int good;

	graph = graph_new(2);
	filter = iir_new(graph, forward, 1, back, 2);
	source = impulse_new(graph, 1, 0.0);
	connect(source, filter);
	connect(filter, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(filter);
	render_many(graph, 18, left, right);
	check(webaudio_graph_count(graph) == 2, "9: the filter rings after its source and handle are gone");
	render_many(graph, 1, left + 18 * WEBAUDIO_QUANTUM, right + 18 * WEBAUDIO_QUANTUM);
	check(webaudio_graph_count(graph) == 1, "9: and goes when what it keeps is below 1e-10");
	wanted = 1.0;
	good = 1;
	for (frame = 0; frame < 19 * WEBAUDIO_QUANTUM; frame++) {
		if (!near(left[frame], wanted, wanted * 1.0e-6 + 1.0e-13))
			good = 0;
		wanted *= 0.99;
	}
	check(good, "9: the tail is 0.99 to the power of the frame");
	webaudio_graph_destroy(graph);
}

/*
 * The channels of the output follow the input's: an added one starts from
 * nothing, and a silent input keeps the last number while the filter rings.
 */
static void
check_iir_channels(
	void)
{
	/* An integrator: what it has heard stays. */
	static const double forward[] = { 1.0 };
	static const double back[] = { 1.0, -1.0 };
	struct webaudio_graph *graph;
	struct webaudio_node *filter;
	struct webaudio_node *probe;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	float out[2][WEBAUDIO_QUANTUM];
	struct probe_node *seen;

	graph = graph_new(2);
	filter = iir_new(graph, forward, 1, back, 2);
	probe = node_new(graph, &probe_kind);
	seen = (struct probe_node *)probe;
	source = impulse_new(graph, 1, 0.0);
	connect(source, filter);
	connect(filter, probe);
	connect(probe, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	render(graph, out);
	check(seen->channels == 1 && near(out[0][127], 1.0, 1.0e-6), "7: a mono input gives one channel");

	/* The input's one silent channel leaves one channel. */
	render(graph, out);
	check(seen->channels == 1 && near(out[0][0], 1.0, 1.0e-6), "9: the ringing of one channel stays one");

	/* A stereo source of zeros adds a channel that starts from nothing. */
	buffer = buffer_new(RATE, 2, 256);
	source = source_new(graph, buffer, 0.0);
	connect(source, filter);
	webaudio_node_release(source);
	render(graph, out);
	check(seen->channels == 2 && near(out[0][0], 1.0, 1.0e-6) && near(out[1][0], 0.0, 1.0e-6),
	    "7: an added channel starts from 0");
	render(graph, out);
	render(graph, out);
	check(seen->channels == 2 && near(out[0][0], 1.0, 1.0e-6), "7: silent input keeps the last number of channels");

	/* A mono input gives the second channel up. */
	buffer = buffer_new(RATE, 1, 128);
	source = source_new(graph, buffer, 0.0);
	connect(source, filter);
	webaudio_node_release(source);
	render(graph, out);
	check(seen->channels == 1 && near(out[0][0], 1.0, 1.0e-6), "7: fewer channels drop the others");
	webaudio_graph_destroy(graph);
}

/* A filter whose answer is not finite starts again from nothing and gives 0 from that frame. */
static void
check_iir_runaway(
	void)
{
	static const double one[] = { 1.0 };
	static const double unstable[] = { 1.0, -1.0e30 };
	static const double integrator[] = { 1.0, -1.0 };
	struct webaudio_graph *graph;
	struct webaudio_node *filter;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t frame;
	int good;

	graph = graph_new(2);
	filter = iir_new(graph, one, 1, unstable, 2);
	source = impulse_new(graph, 1, 0.0);
	connect(source, filter);
	connect(filter, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(filter);
	render(graph, out);
	good = 1;
	for (frame = 2; frame < WEBAUDIO_QUANTUM; frame++) {
		if (out[0][frame] != 0.0f)
			good = 0;
	}
	check(near(out[0][0], 1.0, 1.0e-6) && near(out[0][1], 1.0e30, 1.0e24) && good, "10: past what can be kept, zeros");
	render(graph, out);
	check(all_zero(out[0], WEBAUDIO_QUANTUM) && webaudio_graph_count(graph) == 1, "10: nothing is left to ring");
	webaudio_graph_destroy(graph);

	/* A NaN on the second channel: only that channel starts again. */
	graph = graph_new(2);
	filter = iir_new(graph, one, 1, integrator, 2);
	buffer = buffer_new(RATE, 2, 256);
	buffer->samples[0][0] = 1.0f;
	buffer->samples[1][0] = 1.0f;
	buffer->samples[1][5] = NAN;
	buffer->samples[1][130] = 1.0f;
	source = source_new(graph, buffer, 0.0);
	connect(source, filter);
	connect(filter, webaudio_graph_destination(graph));
	render(graph, out);
	check(near(out[0][127], 1.0, 1.0e-6) && near(out[1][4], 1.0, 1.0e-6) && out[1][5] == 0.0f && out[1][127] == 0.0f,
	    "10: the channel with the NaN gives zeros from there");
	render(graph, out);
	check(near(out[0][0], 1.0, 1.0e-6) && out[1][1] == 0.0f && near(out[1][2], 1.0, 1.0e-6) && near(out[1][127], 1.0, 1.0e-6),
	    "10: and starts again from nothing");
	webaudio_graph_destroy(graph);
}

/* The response of a filter at frequencies whose values follow from H(z) by hand. */
static void
check_iir_response(
	void)
{
	static const double one[] = { 1.0 };
	static const double pole[] = { 2.0, -1.0 };
	static const double delay[] = { 0.0, 1.0 };
	static const float frequency[] = { 0.0f, 12000.0f, 24000.0f, -1.0f, 24001.0f, NAN };
	float magnitude[6];
	float phase[6];
	struct webaudio_graph *graph;
	struct webaudio_node *filter;
	int good;
	uint32_t index;

	/* H(z) = 1 / (2 - z^-1): a0 of 2. */
	graph = graph_new(2);
	filter = iir_new(graph, one, 1, pole, 2);
	webaudio_iir_response(filter, frequency, magnitude, phase, 6);
	check(near(magnitude[0], 1.0, 1.0e-6) && near(phase[0], 0.0, 1.0e-6), "11: at 0, H = 1");
	check(near(magnitude[1], 0.44721359549995793, 1.0e-6) && near(phase[1], -0.46364760900080612, 1.0e-6), "11: at a quarter of the rate");
	check(near(magnitude[2], 1.0 / 3.0, 1.0e-6) && near(phase[2], 0.0, 1.0e-6), "11: at half the rate");
	good = 1;
	for (index = 3; index < 6; index++) {
		if (!isnan(magnitude[index]) || !isnan(phase[index]))
			good = 0;
	}
	check(good, "11: outside 0 to half the rate is NaN");

	/* A delay of a frame: size 1, turned back by the angle of the frequency. */
	webaudio_node_release(filter);
	filter = iir_new(graph, delay, 2, one, 1);
	webaudio_iir_response(filter, frequency, magnitude, phase, 2);
	check(near(magnitude[1], 1.0, 1.0e-6) && near(phase[1], -TEST_PI / 2.0, 1.0e-6), "11: a delay turns the phase");
	webaudio_graph_destroy(graph);
}

/* The thread that renders until told to stop. */
struct thread_work {
	struct webaudio_graph *graph;
	int stop;
};

static void thread_render(void *argument);

/* Renders quantum after quantum. */
static void
thread_render(
	void *argument)
{
	struct thread_work *work;
	float out[2][WEBAUDIO_QUANTUM];
	struct timespec pause;
	int stop;

	/* The pause between quanta leaves the lock free for the other thread. */
	work = argument;
	pause.tv_sec = 0;
	pause.tv_nsec = 20000;
	for (;;) {
		render(work->graph, out);
		(void)nanosleep(&pause, NULL);
		stop = portable_atomic_load(&work->stop, PORTABLE_ACQUIRE);
		if (stop)
			break;
	}
}

/* One thread computes while another replaces the response a hundred times. */
static void
check_threads(
	void)
{
	static const uint32_t channels[] = { 1, 2, 4 };
	static const uint32_t lengths[] = { 100, 3000, 20000 };
	struct thread_work work;
	struct wb_thread thread;
	struct webaudio_node *convolver;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	struct webaudio_buffer *response;
	uint32_t channel;
	int round;
	int error;
	int failed;

	work.graph = graph_new(2);
	work.stop = 0;
	convolver = node_new(work.graph, &webaudio_kind_convolver);
	buffer = buffer_new(RATE, 2, 96000);
	for (channel = 0; channel < 2; channel++)
		buffer_fill(buffer, channel, 0.25f);
	source = source_new(work.graph, buffer, 0.0);
	connect(source, convolver);
	connect(convolver, webaudio_graph_destination(work.graph));
	error = wb_thread_start("render", 256U * 1024U, thread_render, &work, &thread);
	check(error == 0, "4: the render thread starts");

	failed = 0;
	for (round = 0; round < ROUNDS; round++) {
		response = NULL;
		if (round % 10 != 9) {
			response = buffer_new(RATE, channels[round % 3], lengths[(round / 3) % 3]);
			buffer_fill(response, 0, 0.001f);
		}
		error = webaudio_convolver_set(convolver, response, round % 2);
		if (error != 0)
			failed++;
		webaudio_buffer_release(response);
	}
	check(failed == 0, "4: 100 replacements while computing");

	portable_atomic_store(&work.stop, 1, PORTABLE_RELEASE);
	wb_thread_join(&thread);
	webaudio_graph_destroy(work.graph);
}
