/*
 * Checks the Web Audio nodes that filter and measure what goes through them
 * (the biquad filter), linked alone.  Every expected value is worked out here
 * from the formulas and rules of the Web Audio specification, or from what a
 * filter of its type must do (its gain at 0, at the cutoff and at half the
 * rate).
 *   browser-webaudio-filter-host-test         runs the checks
 *   browser-webaudio-filter-host-test bench   prints the time of many filters
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/effect.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "base/thread.h"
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

/* The frames of the input the signal source plays; after them it gives 0. */
#define SIGNAL_FRAMES	4096

/* How far an output may be from the reference computed in double. */
#define CLOSE		1.0e-5

/* The quanta a check of one type compares. */
#define TYPE_QUANTA	8

/* One second of quanta at RATE, and the filters of the timing. */
#define BENCH_QUANTA	375
#define BENCH_FILTERS	32

/* The coefficients of the reference filter, divided by a0. */
struct reference {
	double b0;
	double b1;
	double b2;
	double a1;
	double a2;
};

/* The samples the reference filter keeps: x[n-1], x[n-2], y[n-1], y[n-2]. */
struct reference_state {
	double x1;
	double x2;
	double y1;
	double y2;
};

/* What the signal source plays on each of its channels, and its channels (the node's channel count). */
static float signal[2][SIGNAL_FRAMES];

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
static void done(const char *what, int before);
static int allocation_allowed(void);
static void emit_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(uint32_t channels);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_node *source_new(struct webaudio_graph *graph, uint32_t channels);
static struct webaudio_node *biquad_new(struct webaudio_graph *graph, enum webaudio_filter type, float frequency, float quality, float gain);
static void connect(struct webaudio_node *from, struct webaudio_node *to);
static void write_param(struct webaudio_node *node, uint32_t index, float value);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static void signal_impulse(void);
static void signal_noise(void);
static double noise_next(uint32_t *seed);
static void reference_design(enum webaudio_filter type, double frequency, double quality, double gain, struct reference *reference);
static double reference_run(const struct reference *reference, struct reference_state *state, double input);
static double compare(struct webaudio_graph *graph, const struct reference *reference, struct reference_state *state, int channel, int quanta);
static double decibels(double value);
static void check_types(void);
static void check_type_change(void);
static void check_params(void);
static void check_ends(void);
static void check_tail(void);
static void check_response(void);
static void check_channels(void);
static void check_runaway(void);
static void check_silence(void);
static void check_memory(void);
static void response_at(struct webaudio_node *node, float frequency, float *magnitude, float *phase);
static void bench(void);

/* A source of channels playing the signal from the graph's first frame. */
static const struct webaudio_kind emit_kind = {
	"test-signal", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, emit_process, NULL, 0
};

/*
 * Runs every check, or the timing.
 */
int
main(
	int argc,
	char **argv)
{
	int error;
	int same;

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	/* The timing alone. */
	same = 1;
	if (argc > 1)
		same = strcmp(argv[1], "bench");
	if (same == 0) {
		bench();
		return 0;
	}

	check_types();
	check_type_change();
	check_params();
	check_ends();
	check_tail();
	check_response();
	check_channels();
	check_runaway();
	check_silence();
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

/* Records a failed check. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* Reports a group of checks, when none of it failed. */
static void
done(
	const char *what,
	int before)
{
	if (failures == before)
		printf("ok %s\n", what);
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

/* Gives the signal's frames of this quantum, on as many channels as the node has. */
static void
emit_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *output;
	uint32_t channel;
	uint32_t frame;
	uint64_t at;
	int error;

	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, node->channel_count);
	if (error != 0)
		return;
	for (channel = 0; channel < output->channels; channel++) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			at = quantum->frame + frame;
			output->samples[channel * WEBAUDIO_QUANTUM + frame] = 0.0f;
			if (at < SIGNAL_FRAMES)
				output->samples[channel * WEBAUDIO_QUANTUM + frame] = signal[channel % 2U][at];
		}
	}
	output->silent = 0;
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

/* A signal source of that many channels. */
static struct webaudio_node *
source_new(
	struct webaudio_graph *graph,
	uint32_t channels)
{
	struct webaudio_node *node;

	node = node_new(graph, &emit_kind);
	node->channel_count = channels;
	return node;
}

/* A biquad of a type with these values. */
static struct webaudio_node *
biquad_new(
	struct webaudio_graph *graph,
	enum webaudio_filter type,
	float frequency,
	float quality,
	float gain)
{
	struct webaudio_node *node;

	node = node_new(graph, &webaudio_kind_biquad);
	webaudio_biquad_set_type(node, type);
	write_param(node, 0, frequency);
	write_param(node, 2, quality);
	write_param(node, 3, gain);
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

/* Sets a parameter's value now. */
static void
write_param(
	struct webaudio_node *node,
	uint32_t index,
	float value)
{
	int error;

	error = webaudio_param_write(webaudio_node_param(node, index), value);
	check(error == 0, "param write");
}

/* Computes a quantum into up to two channels. */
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

/* A single 1 at the start on the first channel, 0.5 on the second. */
static void
signal_impulse(
	void)
{
	memset(signal, 0, sizeof(signal));
	signal[0][0] = 1.0f;
	signal[1][0] = 0.5f;
}

/* Noise from -1 to 1 on both channels, the same every run. */
static void
signal_noise(
	void)
{
	uint32_t seed;
	uint32_t frame;

	seed = 12345U;
	for (frame = 0; frame < SIGNAL_FRAMES; frame++) {
		signal[0][frame] = (float)noise_next(&seed);
		signal[1][frame] = (float)noise_next(&seed);
	}
}

/* The next value of a linear congruential generator, from -1 to 1. */
static double
noise_next(
	uint32_t *seed)
{
	*seed = *seed * 1103515245U + 12345U;
	return (double)((*seed >> 8) & 0xffffU) / 32768.0 - 1.0;
}

/* The specification's coefficients, worked out as the specification writes them. */
static void
reference_design(
	enum webaudio_filter type,
	double frequency,
	double quality,
	double gain,
	struct reference *reference)
{
	double w0;
	double amp;
	double cw;
	double sw;
	double alpha_q;
	double alpha_db;
	double alpha_s;
	double root;
	double b0;
	double b1;
	double b2;
	double a0;
	double a1;
	double a2;

	w0 = 2.0 * TEST_PI * frequency / RATE;
	amp = pow(10.0, gain / 40.0);
	cw = cos(w0);
	sw = sin(w0);
	alpha_q = sw / (2.0 * quality);
	alpha_db = sw / (2.0 * pow(10.0, quality / 20.0));
	alpha_s = sw / 2.0 * sqrt((amp + 1.0 / amp) * (1.0 / 1.0 - 1.0) + 2.0);
	root = 2.0 * alpha_s * sqrt(amp);
	b0 = b1 = b2 = a0 = a1 = a2 = 0.0;

	switch (type) {
	case WEBAUDIO_LOWPASS:
		b0 = (1.0 - cw) / 2.0;
		b1 = 1.0 - cw;
		b2 = (1.0 - cw) / 2.0;
		a0 = 1.0 + alpha_db;
		a1 = -2.0 * cw;
		a2 = 1.0 - alpha_db;
		break;
	case WEBAUDIO_HIGHPASS:
		b0 = (1.0 + cw) / 2.0;
		b1 = -(1.0 + cw);
		b2 = (1.0 + cw) / 2.0;
		a0 = 1.0 + alpha_db;
		a1 = -2.0 * cw;
		a2 = 1.0 - alpha_db;
		break;
	case WEBAUDIO_BANDPASS:
		b0 = alpha_q;
		b2 = -alpha_q;
		a0 = 1.0 + alpha_q;
		a1 = -2.0 * cw;
		a2 = 1.0 - alpha_q;
		break;
	case WEBAUDIO_NOTCH:
		b0 = 1.0;
		b1 = -2.0 * cw;
		b2 = 1.0;
		a0 = 1.0 + alpha_q;
		a1 = -2.0 * cw;
		a2 = 1.0 - alpha_q;
		break;
	case WEBAUDIO_ALLPASS:
		b0 = 1.0 - alpha_q;
		b1 = -2.0 * cw;
		b2 = 1.0 + alpha_q;
		a0 = 1.0 + alpha_q;
		a1 = -2.0 * cw;
		a2 = 1.0 - alpha_q;
		break;
	case WEBAUDIO_PEAKING:
		b0 = 1.0 + alpha_q * amp;
		b1 = -2.0 * cw;
		b2 = 1.0 - alpha_q * amp;
		a0 = 1.0 + alpha_q / amp;
		a1 = -2.0 * cw;
		a2 = 1.0 - alpha_q / amp;
		break;
	case WEBAUDIO_LOWSHELF:
		b0 = amp * ((amp + 1.0) - (amp - 1.0) * cw + root);
		b1 = 2.0 * amp * ((amp - 1.0) - (amp + 1.0) * cw);
		b2 = amp * ((amp + 1.0) - (amp - 1.0) * cw - root);
		a0 = (amp + 1.0) + (amp - 1.0) * cw + root;
		a1 = -2.0 * ((amp - 1.0) + (amp + 1.0) * cw);
		a2 = (amp + 1.0) + (amp - 1.0) * cw - root;
		break;
	case WEBAUDIO_HIGHSHELF:
		b0 = amp * ((amp + 1.0) + (amp - 1.0) * cw + root);
		b1 = -2.0 * amp * ((amp - 1.0) + (amp + 1.0) * cw);
		b2 = amp * ((amp + 1.0) + (amp - 1.0) * cw - root);
		a0 = (amp + 1.0) - (amp - 1.0) * cw + root;
		a1 = 2.0 * ((amp - 1.0) - (amp + 1.0) * cw);
		a2 = (amp + 1.0) - (amp - 1.0) * cw - root;
		break;
	}

	reference->b0 = b0 / a0;
	reference->b1 = b1 / a0;
	reference->b2 = b2 / a0;
	reference->a1 = a1 / a0;
	reference->a2 = a2 / a0;
}

/* One frame of the reference filter. */
static double
reference_run(
	const struct reference *reference,
	struct reference_state *state,
	double input)
{
	double output;

	output = reference->b0 * input + reference->b1 * state->x1 + reference->b2 * state->x2 -
	    reference->a1 * state->y1 - reference->a2 * state->y2;
	state->x2 = state->x1;
	state->x1 = input;
	state->y2 = state->y1;
	state->y1 = output;
	return output;
}

/* Renders quanta and gives the largest difference of one channel from the reference. */
static double
compare(
	struct webaudio_graph *graph,
	const struct reference *reference,
	struct reference_state *state,
	int channel,
	int quanta)
{
	float out[2][WEBAUDIO_QUANTUM];
	uint64_t at;
	double wanted;
	double input;
	double worst;
	double difference;
	int quantum;
	uint32_t frame;

	worst = 0.0;
	for (quantum = 0; quantum < quanta; quantum++) {
		at = webaudio_graph_frame(graph);
		render(graph, out);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			input = 0.0;
			if (at + frame < SIGNAL_FRAMES)
				input = (double)signal[channel][at + frame];
			wanted = reference_run(reference, state, input);
			difference = fabs((double)out[channel][frame] - wanted);
			if (!(difference <= worst))
				worst = difference;
		}
	}
	return worst;
}

/* A size in decibels. */
static double
decibels(
	double value)
{
	return 20.0 * log10(value);
}

/* The eight types, on an impulse and on noise, against the equation in double. */
static void
check_types(
	void)
{
	static const enum webaudio_filter types[] = {
		WEBAUDIO_LOWPASS, WEBAUDIO_HIGHPASS, WEBAUDIO_BANDPASS, WEBAUDIO_LOWSHELF,
		WEBAUDIO_HIGHSHELF, WEBAUDIO_PEAKING, WEBAUDIO_NOTCH, WEBAUDIO_ALLPASS
	};
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	struct reference reference;
	struct reference_state state;
	double worst;
	int index;
	int noise;
	int before;

	before = failures;
	for (index = 0; index < 8; index++) {
		for (noise = 0; noise < 2; noise++) {
			if (noise) {
				signal_noise();
			} else {
				signal_impulse();
			}
			graph = graph_new(1);
			source = source_new(graph, 1);
			biquad = biquad_new(graph, types[index], 1000.0f, 3.0f, 9.0f);
			connect(source, biquad);
			connect(biquad, webaudio_graph_destination(graph));
			reference_design(types[index], 1000.0, 3.0, 9.0, &reference);
			memset(&state, 0, sizeof(state));
			worst = compare(graph, &reference, &state, 0, TYPE_QUANTA);
			check(worst <= CLOSE, "type follows the difference equation");
			if (!(worst <= CLOSE))
				printf("  type %d noise %d off by %g\n", index, noise, worst);
			webaudio_graph_destroy(graph);
		}
	}
	done("1 the eight types", before);
}

/* Another type while sounding: the samples kept go on. */
static void
check_type_change(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	struct reference reference;
	struct reference_state state;
	double worst;
	int before;

	before = failures;
	signal_noise();
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 2000.0f, 1.0f, 0.0f);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));

	memset(&state, 0, sizeof(state));
	reference_design(WEBAUDIO_LOWPASS, 2000.0, 1.0, 0.0, &reference);
	worst = compare(graph, &reference, &state, 0, 3);
	check(worst <= CLOSE, "before the change");

	webaudio_biquad_set_type(biquad, WEBAUDIO_HIGHPASS);
	reference_design(WEBAUDIO_HIGHPASS, 2000.0, 1.0, 0.0, &reference);
	worst = compare(graph, &reference, &state, 0, 3);
	check(worst <= CLOSE, "after the change, from the samples kept");

	webaudio_graph_destroy(graph);
	done("1 a type changed while sounding", before);
}

/* The parameters: defaults, detune, and values that change frame by frame. */
static void
check_params(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	struct webaudio_param *param;
	float out[2][WEBAUDIO_QUANTUM];
	struct reference reference;
	struct reference_state state;
	double frequency;
	double gain;
	double time;
	double end;
	double wanted;
	double worst;
	double difference;
	uint64_t at;
	int quantum;
	int error;
	uint32_t frame;
	int before;

	before = failures;

	/* The defaults: a lowpass at 350 Hz, Q 1, gain 0. */
	signal_noise();
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = node_new(graph, &webaudio_kind_biquad);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	check(webaudio_param_read(webaudio_node_param(biquad, 0)) == 350.0f, "frequency is 350");
	check(webaudio_param_read(webaudio_node_param(biquad, 1)) == 0.0f, "detune is 0");
	check(webaudio_param_read(webaudio_node_param(biquad, 2)) == 1.0f, "Q is 1");
	check(webaudio_param_read(webaudio_node_param(biquad, 3)) == 0.0f, "gain is 0");
	reference_design(WEBAUDIO_LOWPASS, 350.0, 1.0, 0.0, &reference);
	memset(&state, 0, sizeof(state));
	worst = compare(graph, &reference, &state, 0, 4);
	check(worst <= CLOSE, "the default filter");
	webaudio_graph_destroy(graph);

	/* 500 Hz an octave up is 1000 Hz. */
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 500.0f, 1.0f, 0.0f);
	write_param(biquad, 1, 1200.0f);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	reference_design(WEBAUDIO_LOWPASS, 1000.0, 1.0, 0.0, &reference);
	memset(&state, 0, sizeof(state));
	worst = compare(graph, &reference, &state, 0, 4);
	check(worst <= CLOSE, "detune of 1200 cents");
	webaudio_graph_destroy(graph);

	/* A frequency and a gain that ramp, each frame its own coefficients. */
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, WEBAUDIO_PEAKING, 200.0f, 2.0f, 0.0f);
	end = 4.0 * WEBAUDIO_QUANTUM / RATE;
	param = webaudio_node_param(biquad, 0);
	error = webaudio_param_set(param, 200.0f, 0.0);
	check(error == 0, "schedule the start");
	error = webaudio_param_linear(param, 8000.0f, end);
	check(error == 0, "schedule the ramp");
	param = webaudio_node_param(biquad, 3);
	error = webaudio_param_set(param, 0.0f, 0.0);
	check(error == 0, "schedule the gain");
	error = webaudio_param_linear(param, 18.0f, end);
	check(error == 0, "schedule the gain ramp");
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	memset(&state, 0, sizeof(state));
	worst = 0.0;
	for (quantum = 0; quantum < 6; quantum++) {
		at = webaudio_graph_frame(graph);
		render(graph, out);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			time = (double)(at + frame) / RATE;
			frequency = 8000.0;
			gain = 18.0;
			if (time < end) {
				frequency = 200.0 + (8000.0 - 200.0) * time / end;
				gain = 18.0 * time / end;
			}
			reference_design(WEBAUDIO_PEAKING, (double)(float)frequency, 2.0, (double)(float)gain, &reference);
			wanted = reference_run(&reference, &state, (double)signal[0][at + frame]);
			difference = fabs((double)out[0][frame] - wanted);
			if (difference > worst)
				worst = difference;
		}
	}
	check(worst <= 1.0e-3, "ramping parameters, frame by frame");
	if (!(worst <= 1.0e-3))
		printf("  off by %g\n", worst);
	webaudio_graph_destroy(graph);
	done("2 the parameters", before);
}

/* Renders noise through a filter and checks the output is the input times a factor. */
static void
check_factor(
	enum webaudio_filter type,
	float frequency,
	float detune,
	float quality,
	float gain,
	double factor,
	const char *what)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	float out[2][WEBAUDIO_QUANTUM];
	double worst;
	double difference;
	uint32_t frame;

	signal_noise();
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, type, frequency, quality, gain);
	write_param(biquad, 1, detune);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	render(graph, out);
	worst = 0.0;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		difference = fabs((double)out[0][frame] - factor * (double)signal[0][frame]);
		if (!(difference <= worst))
			worst = difference;
	}
	check(worst <= CLOSE, what);
	webaudio_graph_destroy(graph);
}

/* A frequency at either end, one past it, and a Q of 0 or less. */
static void
check_ends(
	void)
{
	double boost;
	float nyquist;
	int before;

	before = failures;
	nyquist = (float)(RATE / 2.0);

	/* A2 is the square of 10^(gain/40). */
	boost = pow(10.0, 12.0 / 20.0);

	check_factor(WEBAUDIO_LOWPASS, 0.0f, 0.0f, 1.0f, 12.0f, 0.0, "lowpass at 0");
	check_factor(WEBAUDIO_LOWPASS, nyquist, 0.0f, 1.0f, 12.0f, 1.0, "lowpass at half the rate");
	check_factor(WEBAUDIO_HIGHPASS, 0.0f, 0.0f, 1.0f, 12.0f, 1.0, "highpass at 0");
	check_factor(WEBAUDIO_HIGHPASS, nyquist, 0.0f, 1.0f, 12.0f, 0.0, "highpass at half the rate");
	check_factor(WEBAUDIO_BANDPASS, 0.0f, 0.0f, 1.0f, 12.0f, 0.0, "bandpass at 0");
	check_factor(WEBAUDIO_BANDPASS, nyquist, 0.0f, 1.0f, 12.0f, 0.0, "bandpass at half the rate");
	check_factor(WEBAUDIO_NOTCH, 0.0f, 0.0f, 1.0f, 12.0f, 1.0, "notch at 0");
	check_factor(WEBAUDIO_NOTCH, nyquist, 0.0f, 1.0f, 12.0f, 1.0, "notch at half the rate");
	check_factor(WEBAUDIO_ALLPASS, 0.0f, 0.0f, 1.0f, 12.0f, 1.0, "allpass at 0");
	check_factor(WEBAUDIO_ALLPASS, nyquist, 0.0f, 1.0f, 12.0f, 1.0, "allpass at half the rate");
	check_factor(WEBAUDIO_PEAKING, 0.0f, 0.0f, 1.0f, 12.0f, 1.0, "peaking at 0");
	check_factor(WEBAUDIO_PEAKING, nyquist, 0.0f, 1.0f, 12.0f, 1.0, "peaking at half the rate");
	check_factor(WEBAUDIO_LOWSHELF, 0.0f, 0.0f, 1.0f, 12.0f, 1.0, "lowshelf at 0");
	check_factor(WEBAUDIO_LOWSHELF, nyquist, 0.0f, 1.0f, 12.0f, boost, "lowshelf at half the rate");
	check_factor(WEBAUDIO_HIGHSHELF, 0.0f, 0.0f, 1.0f, 12.0f, boost, "highshelf at 0");
	check_factor(WEBAUDIO_HIGHSHELF, nyquist, 0.0f, 1.0f, 12.0f, 1.0, "highshelf at half the rate");

	/* Past half the rate, by its value or by detune, is held to it. */
	check_factor(WEBAUDIO_LOWPASS, 1.0e9f, 0.0f, 1.0f, 0.0f, 1.0, "a frequency past half the rate");
	check_factor(WEBAUDIO_LOWPASS, 20000.0f, 1200.0f, 1.0f, 0.0f, 1.0, "detune past half the rate");
	check_factor(WEBAUDIO_HIGHPASS, 100.0f, -153600.0f, 1.0f, 0.0f, 1.0, "detune down to 0");

	/* A ratio Q of 0 or less. */
	check_factor(WEBAUDIO_BANDPASS, 1000.0f, 0.0f, 0.0f, 12.0f, 1.0, "bandpass, Q 0");
	check_factor(WEBAUDIO_NOTCH, 1000.0f, 0.0f, 0.0f, 12.0f, 0.0, "notch, Q 0");
	check_factor(WEBAUDIO_ALLPASS, 1000.0f, 0.0f, -1.0f, 12.0f, -1.0, "allpass, Q below 0");
	check_factor(WEBAUDIO_PEAKING, 1000.0f, 0.0f, 0.0f, 12.0f, boost, "peaking, Q 0");
	done("3 the ends", before);
}

/* A filter rings after its input is gone, until all it keeps is below the audible. */
static void
check_tail(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	float out[2][WEBAUDIO_QUANTUM];
	struct reference reference;
	struct reference_state state;
	double wanted;
	double loudest;
	double worst;
	double difference;
	int quanta;
	int expected;
	uint32_t frame;
	uint32_t count;
	int before;

	before = failures;
	signal_impulse();

	/* The quanta, after the impulse's, until what the equation keeps and gives is silent. */
	reference_design(WEBAUDIO_LOWPASS, 1000.0, 20.0, 0.0, &reference);
	memset(&state, 0, sizeof(state));
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		(void)reference_run(&reference, &state, (double)signal[0][frame]);
	for (expected = 1; expected < 10000; expected++) {
		loudest = 0.0;
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			wanted = reference_run(&reference, &state, 0.0);
			if (fabs(wanted) > loudest)
				loudest = fabs(wanted);
		}
		if (loudest < 1.0e-6 && fabs(state.x1) < 1.0e-6 && fabs(state.x2) < 1.0e-6 && fabs(state.y1) < 1.0e-6 && fabs(state.y2) < 1.0e-6)
			break;
	}
	check(expected > 5 && expected < 10000, "the tail is long enough to see");

	/* The source goes after the impulse and the owner lets the filter go. */
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 1000.0f, 20.0f, 0.0f);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	webaudio_node_release(biquad);
	render(graph, out);
	count = webaudio_graph_count(graph);
	check(count == 3U, "destination, source and filter");
	webaudio_disconnect(source, 0, biquad, 0);
	webaudio_node_release(source);
	check(webaudio_graph_active(graph), "the filter rings");

	/* It sounds as the equation does while it rings, and goes after the last of it. */
	memset(&state, 0, sizeof(state));
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		(void)reference_run(&reference, &state, (double)signal[0][frame]);
	worst = 0.0;
	for (quanta = 1; quanta <= expected; quanta++) {
		render(graph, out);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			wanted = reference_run(&reference, &state, 0.0);
			difference = fabs((double)out[0][frame] - wanted);
			if (difference > worst)
				worst = difference;
		}
		if (quanta < expected)
			check(webaudio_graph_active(graph), "rings until silent");
	}
	check(worst <= CLOSE, "the tail follows the equation");
	check(!webaudio_graph_active(graph), "stops once silent");
	count = webaudio_graph_count(graph);
	check(count == 1U, "the filter is gone");
	webaudio_graph_destroy(graph);
	done("4 the tail", before);
}

/* The response at one frequency. */
static void
response_at(
	struct webaudio_node *node,
	float frequency,
	float *magnitude,
	float *phase)
{
	webaudio_biquad_response(node, &frequency, magnitude, phase, 1);
}

/* The magnitude and phase, against what each type does at 0, at its cutoff and at half the rate. */
static void
check_response(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *biquad;
	float frequencies[5] = { 0.0f, 1000.0f, 24000.0f, -1.0f, 24001.0f };
	float magnitude[5];
	float phase[5];
	float one_magnitude;
	float one_phase;
	uint32_t index;
	int before;

	before = failures;
	graph = graph_new(1);

	/* A lowpass: 1 at 0, Q (in decibels) at the cutoff, 0 at half the rate; NaN outside. */
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 1000.0f, 6.0f, 0.0f);
	webaudio_biquad_response(biquad, frequencies, magnitude, phase, 5);
	check(fabs((double)magnitude[0] - 1.0) < 1.0e-5, "lowpass at 0");
	check(fabs(decibels((double)magnitude[1]) - 6.0) < 1.0e-3, "lowpass Q at the cutoff");
	check(magnitude[2] < 1.0e-6f, "lowpass at half the rate");
	check(isnan(magnitude[3]) && isnan(phase[3]), "below 0 is NaN");
	check(isnan(magnitude[4]) && isnan(phase[4]), "above half the rate is NaN");

	/* A highpass is the same mirrored. */
	webaudio_biquad_set_type(biquad, WEBAUDIO_HIGHPASS);
	webaudio_biquad_response(biquad, frequencies, magnitude, phase, 3);
	check(magnitude[0] < 1.0e-6f, "highpass at 0");
	check(fabs(decibels((double)magnitude[1]) - 6.0) < 1.0e-3, "highpass Q at the cutoff");
	check(fabs((double)magnitude[2] - 1.0) < 1.0e-5, "highpass at half the rate");

	/* A bandpass passes its centre whole, a notch removes it. */
	webaudio_biquad_set_type(biquad, WEBAUDIO_BANDPASS);
	response_at(biquad, 1000.0f, &one_magnitude, &one_phase);
	check(fabs((double)one_magnitude - 1.0) < 1.0e-5, "bandpass at the centre");
	webaudio_biquad_set_type(biquad, WEBAUDIO_NOTCH);
	response_at(biquad, 1000.0f, &one_magnitude, &one_phase);
	check(one_magnitude < 1.0e-6f, "notch at the centre");
	response_at(biquad, 0.0f, &one_magnitude, &one_phase);
	check(fabs((double)one_magnitude - 1.0) < 1.0e-5, "notch at 0");

	/* An allpass keeps every size and turns its centre half way round. */
	webaudio_biquad_set_type(biquad, WEBAUDIO_ALLPASS);
	for (index = 0; index < 3; index++) {
		response_at(biquad, 100.0f * (float)(index * index * 7U + 1U), &one_magnitude, &one_phase);
		check(fabs((double)one_magnitude - 1.0) < 1.0e-5, "allpass size");
	}
	response_at(biquad, 1000.0f, &one_magnitude, &one_phase);
	check(fabs(fabs((double)one_phase) - TEST_PI) < 1.0e-3, "allpass phase at the centre");

	/* A peaking filter lifts its centre by its gain and leaves the ends. */
	write_param(biquad, 3, 12.0f);
	webaudio_biquad_set_type(biquad, WEBAUDIO_PEAKING);
	webaudio_biquad_response(biquad, frequencies, magnitude, phase, 3);
	check(fabs((double)magnitude[0] - 1.0) < 1.0e-5, "peaking at 0");
	check(fabs(decibels((double)magnitude[1]) - 12.0) < 1.0e-3, "peaking at the centre");
	check(fabs((double)magnitude[2] - 1.0) < 1.0e-5, "peaking at half the rate");

	/* A lowshelf lifts below the cutoff by its gain, half of it at the cutoff. */
	webaudio_biquad_set_type(biquad, WEBAUDIO_LOWSHELF);
	webaudio_biquad_response(biquad, frequencies, magnitude, phase, 3);
	check(fabs(decibels((double)magnitude[0]) - 12.0) < 1.0e-3, "lowshelf at 0");
	check(fabs(decibels((double)magnitude[1]) - 6.0) < 1.0e-3, "lowshelf at the cutoff");
	check(fabs((double)magnitude[2] - 1.0) < 1.0e-5, "lowshelf at half the rate");

	/* A highshelf the other way round, here cutting. */
	write_param(biquad, 3, -9.0f);
	webaudio_biquad_set_type(biquad, WEBAUDIO_HIGHSHELF);
	webaudio_biquad_response(biquad, frequencies, magnitude, phase, 3);
	check(fabs((double)magnitude[0] - 1.0) < 1.0e-5, "highshelf at 0");
	check(fabs(decibels((double)magnitude[1]) + 4.5) < 1.0e-3, "highshelf at the cutoff");
	check(fabs(decibels((double)magnitude[2]) + 9.0) < 1.0e-3, "highshelf at half the rate");

	webaudio_graph_destroy(graph);
	done("5 the response", before);
}

/* Added channels start from nothing; the others go on. */
static void
check_channels(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	float out[2][WEBAUDIO_QUANTUM];
	struct reference reference;
	struct reference_state first;
	struct reference_state second;
	double wanted;
	double worst;
	double difference;
	uint64_t at;
	int quantum;
	uint32_t frame;
	int before;

	before = failures;
	signal_noise();
	reference_design(WEBAUDIO_LOWPASS, 3000.0, 1.0, 0.0, &reference);
	graph = graph_new(2);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 3000.0f, 1.0f, 0.0f);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	memset(&first, 0, sizeof(first));
	memset(&second, 0, sizeof(second));
	worst = 0.0;
	for (quantum = 0; quantum < 4; quantum++) {
		/* The second channel joins at the third quantum. */
		if (quantum == 2)
			source->channel_count = 2;
		at = webaudio_graph_frame(graph);
		render(graph, out);
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			wanted = reference_run(&reference, &first, (double)signal[0][at + frame]);
			difference = fabs((double)out[0][frame] - wanted);
			if (difference > worst)
				worst = difference;
			if (quantum < 2)
				continue;
			wanted = reference_run(&reference, &second, (double)signal[1][at + frame]);
			difference = fabs((double)out[1][frame] - wanted);
			if (difference > worst)
				worst = difference;
		}
	}
	check(worst <= CLOSE, "channels added and kept");
	webaudio_graph_destroy(graph);
	done("1 the channels", before);
}

/* A filter given a number that is not finite starts again from nothing. */
static void
check_runaway(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	float out[2][WEBAUDIO_QUANTUM];
	struct reference reference;
	struct reference_state state;
	double worst;
	int before;

	before = failures;
	signal_noise();
	signal[0][10] = INFINITY;
	reference_design(WEBAUDIO_LOWPASS, 1000.0, 1.0, 0.0, &reference);
	graph = graph_new(1);
	source = source_new(graph, 1);
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 1000.0f, 1.0f, 0.0f);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	render(graph, out);
	memset(&state, 0, sizeof(state));
	worst = compare(graph, &reference, &state, 0, 3);
	check(worst <= CLOSE, "from nothing after it ran away");
	webaudio_graph_destroy(graph);
	done("the run away filter", before);
}

/* A filter nothing comes into is silent and works out nothing, its parameters moving on. */
static void
check_silence(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *biquad;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t frame;
	int silent;
	int error;
	int before;

	before = failures;
	graph = graph_new(1);
	biquad = node_new(graph, &webaudio_kind_biquad);
	error = webaudio_param_linear(webaudio_node_param(biquad, 0), 1000.0f, 1.0);
	check(error == 0, "schedule");
	connect(biquad, webaudio_graph_destination(graph));
	render(graph, out);
	render(graph, out);
	silent = 1;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (out[0][frame] != 0.0f)
			silent = 0;
	}
	check(silent, "silence out");
	check(biquad->outputs[0].bus.silent, "marked silent");
	check(!webaudio_graph_active(graph), "nothing runs");
	check(biquad->params[0].computed == 2U * WEBAUDIO_QUANTUM, "the parameters moved on");
	webaudio_graph_destroy(graph);
	done("12 silence", before);
}

/* A filter whose output cannot grow is silent for the quantum. */
static void
check_memory(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	struct webaudio_node *made;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t frame;
	int silent;
	int error;
	int before;

	before = failures;

	/* A node that cannot be made. */
	graph = graph_new(2);
	allocations_left = 0;
	error = webaudio_node_create(graph, &webaudio_kind_biquad, &made);
	allocations_left = -1;
	check(error == ENOMEM, "no memory for the node");

	/* The second channel's room cannot be made: silence, then sound once it can. */
	signal_noise();
	source = source_new(graph, 2);
	biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 1000.0f, 1.0f, 0.0f);
	connect(source, biquad);
	connect(biquad, webaudio_graph_destination(graph));
	webaudio_bus_set(&source->outputs[0].bus, 2);
	webaudio_bus_set(&biquad->inputs[0].bus, 2);
	allocations_left = 0;
	render(graph, out);
	allocations_left = -1;
	silent = 1;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (out[1][frame] != 0.0f)
			silent = 0;
	}
	check(silent, "silence without memory");
	render(graph, out);
	silent = 1;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (out[1][frame] != 0.0f)
			silent = 0;
	}
	check(!silent, "sound once there is memory");
	webaudio_graph_destroy(graph);
	done("the memory", before);
}

/* Prints the time of one second of many filters, with held and with moving values. */
static void
bench(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *biquad;
	float out[2][WEBAUDIO_QUANTUM];
	struct timespec start;
	struct timespec finish;
	double milliseconds;
	int moving;
	int index;
	int quantum;

	signal_noise();
	for (moving = 0; moving < 2; moving++) {
		graph = graph_new(2);
		source = source_new(graph, 2);
		for (index = 0; index < BENCH_FILTERS; index++) {
			biquad = biquad_new(graph, WEBAUDIO_LOWPASS, 1000.0f, 1.0f, 0.0f);
			connect(source, biquad);
			connect(biquad, webaudio_graph_destination(graph));
			if (moving)
				(void)webaudio_param_linear(webaudio_node_param(biquad, 0), 4000.0f, 1.0);
		}
		clock_gettime(CLOCK_MONOTONIC, &start);
		for (quantum = 0; quantum < BENCH_QUANTA; quantum++)
			render(graph, out);
		clock_gettime(CLOCK_MONOTONIC, &finish);
		milliseconds = (double)(finish.tv_sec - start.tv_sec) * 1000.0 + (double)(finish.tv_nsec - start.tv_nsec) / 1.0e6;
		printf("bench: %d stereo biquads, %s values, 1 s of sound: %.2f ms\n", BENCH_FILTERS, moving ? "a-rate" : "constant", milliseconds);
		webaudio_graph_destroy(graph);
	}
}
