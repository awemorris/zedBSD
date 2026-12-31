/*
 * Checks the Web Audio nodes that filter and measure what goes through them
 * (the biquad filter, the wave shaper and the analyser), linked alone.  Every
 * expected value is worked out here from the formulas and rules of the Web
 * Audio specification, from what a filter of its type must do (its gain at 0,
 * at the cutoff and at half the rate), from the harmonics a curve makes and
 * the delay of the oversampling's filters, or from the transform of a cosine
 * under a Blackman window.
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

/* The quanta that play the whole signal, and the frame from which its sound has settled. */
#define SIGNAL_QUANTA	(SIGNAL_FRAMES / WEBAUDIO_QUANTUM)
#define SETTLED_FRAME	256

/* The points of the curve that cubes its input. */
#define CUBE_POINTS	4097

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
static struct webaudio_node *analyser_new(struct webaudio_graph *graph, uint32_t size, double least, double most, double smoothing);
static void signal_cosine(uint32_t bin, uint32_t size);
static void check_analyser_passes(void);
static void check_analyser_wave(void);
static void check_analyser_spectrum(void);
static void check_analyser_values(void);
static void check_analyser_memory(void);
static struct webaudio_node *shaper_new(struct webaudio_graph *graph, const float *curve, uint32_t count, unsigned times);
static void signal_sine(int channel, double frequency, double amplitude);
static void render_signal(struct webaudio_graph *graph, float out[2][SIGNAL_FRAMES]);
static double sine_ratio(const float *out, double frequency, double amplitude, double delay);
static double amplitude_at(const float *out, double frequency);
static int holds(const float *samples, float value);
static void check_shaper_pass(void);
static void check_shaper_curve(void);
static void check_shaper_rest(void);
static void check_shaper_delay(void);
static void check_shaper_aliases(void);
static void check_shaper_tail(void);
static void check_shaper_stereo(void);
static void check_shaper_values(void);

/* A source of channels playing the signal from the graph's first frame. */
static const struct webaudio_kind emit_kind = {
	"test-signal", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, emit_process, NULL, 0, 0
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
	check_shaper_pass();
	check_shaper_curve();
	check_shaper_rest();
	check_shaper_delay();
	check_shaper_aliases();
	check_shaper_tail();
	check_shaper_stereo();
	check_shaper_values();
	check_analyser_passes();
	check_analyser_wave();
	check_analyser_spectrum();
	check_analyser_values();
	check_analyser_memory();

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
		if (loudest < 5.0e-8 && fabs(state.x1) < 5.0e-8 && fabs(state.x2) < 5.0e-8 && fabs(state.y1) < 5.0e-8 && fabs(state.y2) < 5.0e-8)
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

/* An analyser with these settings. */
static struct webaudio_node *
analyser_new(
	struct webaudio_graph *graph,
	uint32_t size,
	double least,
	double most,
	double smoothing)
{
	struct webaudio_node *node;
	struct webaudio_analysis analysis;
	int error;

	node = node_new(graph, &webaudio_kind_analyser);
	analysis.size = size;
	analysis.least = least;
	analysis.most = most;
	analysis.smoothing = smoothing;
	error = webaudio_analyser_set(node, &analysis);
	check(error == 0, "analyser settings");
	return node;
}

/* A cosine of amplitude 1 of exactly bin turns in size frames. */
static void
signal_cosine(
	uint32_t bin,
	uint32_t size)
{
	uint32_t frame;

	memset(signal, 0, sizeof(signal));
	for (frame = 0; frame < SIGNAL_FRAMES; frame++)
		signal[0][frame] = (float)cos(2.0 * TEST_PI * (double)bin * (double)frame / (double)size);
}

/* The input goes on unchanged, mixed down to be kept, heard or not; gaps are silence. */
static void
check_analyser_passes(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *analyser;
	float out[2][WEBAUDIO_QUANTUM];
	float kept[128];
	double worst;
	double difference;
	uint32_t frame;
	uint32_t count;
	int before;

	before = failures;
	signal_noise();

	/* Connected on to the destination, the input is given as it is. */
	graph = graph_new(2);
	source = source_new(graph, 2);
	analyser = analyser_new(graph, 128, -100.0, -30.0, 0.8);
	connect(source, analyser);
	connect(analyser, webaudio_graph_destination(graph));
	render(graph, out);
	worst = 0.0;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		difference = fabs((double)out[0][frame] - (double)signal[0][frame]) + fabs((double)out[1][frame] - (double)signal[1][frame]);
		if (difference > worst)
			worst = difference;
	}
	check(worst == 0.0, "the analyser gives its input");

	/* What it keeps is the two channels mixed to one by the speakers rule. */
	webaudio_analyser_wave(analyser, kept, 128);
	worst = 0.0;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		difference = fabs((double)kept[frame] - 0.5 * ((double)signal[0][frame] + (double)signal[1][frame]));
		if (difference > worst)
			worst = difference;
	}
	check(worst <= CLOSE, "stereo kept as mono");
	webaudio_graph_destroy(graph);

	/* Connected to nothing on its other side, it is computed all the same. */
	graph = graph_new(1);
	source = source_new(graph, 1);
	analyser = analyser_new(graph, 128, -100.0, -30.0, 0.8);
	connect(source, analyser);
	render(graph, out);
	render(graph, out);
	webaudio_analyser_wave(analyser, kept, 128);
	check(kept[0] == signal[0][128] && kept[127] == signal[0][255], "computed with nothing after it");

	/* With nothing into it, the frames since are silence. */
	(void)webaudio_disconnect(source, 0, analyser, 0);
	render(graph, out);
	webaudio_analyser_wave(analyser, kept, 128);
	worst = 0.0;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (kept[frame] != 0.0f)
			worst = 1.0;
	}
	check(worst == 0.0, "silence once nothing enters");

	/* Let go with nothing into it, it goes. */
	webaudio_node_release(analyser);
	webaudio_node_release(source);
	render(graph, out);
	count = webaudio_graph_count(graph);
	check(count == 1U, "a released analyser goes");
	webaudio_graph_destroy(graph);
	done("9 the analyser passes and listens", before);
}

/* The latest fftSize frames, the oldest first, as numbers and as bytes. */
static void
check_analyser_wave(
	void)
{
	static const float values[] = { -2.0f, -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, 2.0f };
	static const unsigned char bytes[] = { 0, 0, 64, 128, 192, 255, 255 };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *analyser;
	float out[2][WEBAUDIO_QUANTUM];
	float wave[300];
	unsigned char byte_wave[64];
	uint32_t frame;
	int right;
	int before;

	before = failures;
	signal_noise();
	graph = graph_new(1);
	source = source_new(graph, 1);
	analyser = analyser_new(graph, 256, -100.0, -30.0, 0.8);
	connect(source, analyser);
	render(graph, out);
	render(graph, out);
	render(graph, out);

	/* The frames 128 to 383, and nothing past the size. */
	for (frame = 0; frame < 300; frame++)
		wave[frame] = 9.0f;
	webaudio_analyser_wave(analyser, wave, 300);
	right = 1;
	for (frame = 0; frame < 256; frame++) {
		if (wave[frame] != signal[0][128 + frame])
			right = 0;
	}
	check(right, "the latest size frames");
	check(wave[256] == 9.0f && wave[299] == 9.0f, "a longer array keeps the rest");

	/* A short array takes the first of them. */
	wave[4] = 9.0f;
	webaudio_analyser_wave(analyser, wave, 4);
	check(wave[0] == signal[0][128] && wave[3] == signal[0][131] && wave[4] == 9.0f, "a short array");
	webaudio_graph_destroy(graph);

	/* Bytes are floor(128 * (1 + x)) held to 0 to 255; before the first frames, silence. */
	memset(signal, 0, sizeof(signal));
	for (frame = 0; frame < 7; frame++)
		signal[0][frame] = values[frame];
	graph = graph_new(1);
	source = source_new(graph, 1);
	analyser = analyser_new(graph, 32, -100.0, -30.0, 0.8);
	connect(source, analyser);
	webaudio_analyser_wave_bytes(analyser, byte_wave, 32);
	check(byte_wave[0] == 128 && byte_wave[31] == 128, "silence before the graph starts");
	signal[0][96] = values[0];
	signal[0][97] = values[1];
	signal[0][98] = values[2];
	signal[0][99] = values[3];
	signal[0][100] = values[4];
	signal[0][101] = values[5];
	signal[0][102] = values[6];
	render(graph, out);
	webaudio_analyser_wave_bytes(analyser, byte_wave, 32);
	right = 1;
	for (frame = 0; frame < 7; frame++) {
		if (byte_wave[frame] != bytes[frame])
			right = 0;
	}
	check(right, "the bytes of the wave");
	webaudio_graph_destroy(graph);
	done("10 the wave", before);
}

/*
 * The spectrum of a cosine of exactly bin turns in the window.  Under the
 * Blackman window 0.42 - 0.5 cos + 0.08 cos the transform over size has
 * 0.42 / 2 at the bin, 0.5 / 4 next to it, 0.08 / 4 two away and nothing
 * further.
 */
static void
check_analyser_spectrum(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *analyser;
	struct webaudio_analysis analysis;
	float out[2][WEBAUDIO_QUANTUM];
	float spectrum[128];
	float again[128];
	unsigned char byte_spectrum[128];
	uint32_t index;
	int quiet;
	int error;
	int before;

	before = failures;
	signal_cosine(16, 256);
	graph = graph_new(1);
	source = source_new(graph, 1);
	analyser = analyser_new(graph, 256, -100.0, 0.0, 0.0);
	connect(source, analyser);
	render(graph, out);
	render(graph, out);

	error = webaudio_analyser_spectrum(analyser, spectrum, 128);
	check(error == 0, "spectrum");
	check(fabs((double)spectrum[16] - decibels(0.21)) < 1.0e-3, "the bin");
	check(fabs((double)spectrum[15] - decibels(0.125)) < 1.0e-3, "the bin below");
	check(fabs((double)spectrum[17] - decibels(0.125)) < 1.0e-3, "the bin above");
	check(fabs((double)spectrum[14] - decibels(0.02)) < 1.0e-3, "two below");
	check(fabs((double)spectrum[18] - decibels(0.02)) < 1.0e-3, "two above");
	quiet = 1;
	for (index = 0; index < 128; index++) {
		if (index >= 14 && index <= 18)
			continue;
		if (spectrum[index] > -120.0f)
			quiet = 0;
	}
	check(quiet, "nothing further");

	/* Bytes: floor(255 / (most - least) * (Y - least)), here floor(2.55 * (Y + 100)). */
	error = webaudio_analyser_spectrum_bytes(analyser, byte_spectrum, 128);
	check(error == 0, "byte spectrum");
	check(byte_spectrum[16] == (unsigned char)floor(2.55 * (decibels(0.21) + 100.0)), "the byte of the bin");
	check(byte_spectrum[14] == (unsigned char)floor(2.55 * (decibels(0.02) + 100.0)), "the byte two below");
	check(byte_spectrum[64] == 0, "a byte far off");

	/* With -30 as the most, the bin is past the top byte. */
	analysis.size = 256;
	analysis.least = -100.0;
	analysis.most = -30.0;
	analysis.smoothing = 0.8;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == 0, "new settings");
	render(graph, out);
	error = webaudio_analyser_spectrum_bytes(analyser, byte_spectrum, 128);
	check(error == 0 && byte_spectrum[16] == 255, "held to 255");

	/* A new size starts the smoothing from 0: S = (1 - s) |X| and then (s (1 - s) + (1 - s)) |X|. */
	analysis.size = 512;
	error = webaudio_analyser_set(analyser, &analysis);
	analysis.size = 256;
	error |= webaudio_analyser_set(analyser, &analysis);
	check(error == 0, "sizes there and back");
	error = webaudio_analyser_spectrum(analyser, spectrum, 128);
	check(error == 0 && fabs((double)spectrum[16] - decibels(0.2 * 0.21)) < 1.0e-3, "the first smoothing");

	/* The same quantum again gives the same, not smoothed twice. */
	error = webaudio_analyser_spectrum(analyser, again, 128);
	check(error == 0 && again[16] == spectrum[16], "once a quantum");
	render(graph, out);
	error = webaudio_analyser_spectrum(analyser, spectrum, 128);
	check(error == 0 && fabs((double)spectrum[16] - decibels(0.36 * 0.21)) < 1.0e-3, "the second smoothing");

	/* A short array takes the first values. */
	spectrum[4] = 9.0f;
	error = webaudio_analyser_spectrum(analyser, spectrum, 4);
	check(error == 0 && spectrum[4] == 9.0f, "a short array of the spectrum");
	webaudio_graph_destroy(graph);
	done("11 the spectrum", before);
}

/* Silence, numbers past the finite and settings out of range. */
static void
check_analyser_values(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *analyser;
	struct webaudio_analysis analysis;
	float out[2][WEBAUDIO_QUANTUM];
	float spectrum[64];
	float wave[128];
	unsigned char byte_spectrum[64];
	unsigned char byte_wave[128];
	int error;
	int before;

	before = failures;

	/* Silence has sizes of 0: minus infinity, byte 0. */
	memset(signal, 0, sizeof(signal));
	graph = graph_new(1);
	analyser = analyser_new(graph, 128, -100.0, -30.0, 0.8);
	error = webaudio_analyser_spectrum(analyser, spectrum, 64);
	check(error == 0 && isinf(spectrum[0]) && spectrum[0] < 0.0f, "silence is minus infinity");
	error = webaudio_analyser_spectrum_bytes(analyser, byte_spectrum, 64);
	check(error == 0 && byte_spectrum[0] == 0, "silence is byte 0");

	/* An input that is not finite leaves a size of 0, and no byte out of range. */
	signal[0][3] = INFINITY;
	signal[0][4] = NAN;
	source = source_new(graph, 1);
	connect(source, analyser);
	render(graph, out);
	error = webaudio_analyser_spectrum(analyser, spectrum, 64);
	check(error == 0 && isinf(spectrum[1]) && spectrum[1] < 0.0f, "not finite is nothing");
	webaudio_analyser_wave(analyser, wave, 128);
	check(isinf(wave[3]) && isnan(wave[4]), "the wave as it was");
	webaudio_analyser_wave_bytes(analyser, byte_wave, 128);
	check(byte_wave[3] == 255 && byte_wave[4] == 0, "bytes of what is not finite");

	/* Settings out of range are refused and change nothing. */
	analysis.least = -100.0;
	analysis.most = -30.0;
	analysis.smoothing = 0.8;
	analysis.size = 100;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == ERANGE, "not a power of two");
	analysis.size = 16;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == ERANGE, "too small");
	analysis.size = 65536;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == ERANGE, "too large");
	analysis.size = 128;
	analysis.least = -30.0;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == ERANGE, "least not below most");
	analysis.least = -100.0;
	analysis.smoothing = 1.5;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == ERANGE, "smoothing above 1");
	analysis.smoothing = -0.1;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == ERANGE, "smoothing below 0");
	analysis.smoothing = 0.8;
	analysis.size = 32768;
	error = webaudio_analyser_set(analyser, &analysis);
	check(error == 0, "the largest size");
	error = webaudio_analyser_spectrum(analyser, spectrum, 64);
	check(error == 0, "the largest transform");

	/* Another kind of node has no analyser's calls. */
	error = webaudio_analyser_set(source, &analysis);
	check(error == EINVAL, "not an analyser");
	error = webaudio_analyser_spectrum(source, spectrum, 64);
	check(error == EINVAL, "no spectrum of another kind");
	webaudio_graph_destroy(graph);
	done("9 to 11 the values", before);
}

/* Without memory an analyser is not made, and a read gives nothing. */
static void
check_analyser_memory(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *analyser;
	struct webaudio_node *made;
	float spectrum[64];
	float wave[64];
	int allowed;
	int error;
	int before;

	before = failures;
	graph = graph_new(1);

	/* Each of the node's allocations in turn refused. */
	for (allowed = 0; allowed < 20; allowed++) {
		allocations_left = allowed;
		error = webaudio_node_create(graph, &webaudio_kind_analyser, &made);
		allocations_left = -1;
		if (error == 0)
			break;
		check(error == ENOMEM, "no memory for the analyser");
	}
	check(error == 0, "made once there is memory");
	webaudio_node_release(made);

	analyser = analyser_new(graph, 128, -100.0, -30.0, 0.8);
	spectrum[0] = 9.0f;
	wave[0] = 9.0f;
	allocations_left = 0;
	error = webaudio_analyser_spectrum(analyser, spectrum, 64);
	check(error == ENOMEM && spectrum[0] == 9.0f, "no memory for the spectrum");
	webaudio_analyser_wave(analyser, wave, 64);
	check(wave[0] == 9.0f, "no memory for the wave");
	allocations_left = 1;
	error = webaudio_analyser_spectrum(analyser, spectrum, 64);
	check(error == ENOMEM, "no memory for the imaginary half");
	allocations_left = -1;
	webaudio_graph_destroy(graph);
	done("the analyser's memory", before);
}

/* A wave shaper with this curve and oversampling. */
static struct webaudio_node *
shaper_new(
	struct webaudio_graph *graph,
	const float *curve,
	uint32_t count,
	unsigned times)
{
	struct webaudio_node *node;
	int error;

	node = node_new(graph, &webaudio_kind_shaper);
	error = webaudio_shaper_set_curve(node, curve, count);
	check(error == 0, "shaper curve");
	error = webaudio_shaper_set_oversample(node, times);
	check(error == 0, "shaper oversample");
	return node;
}

/* A sine from the start on one channel; the other is left as it is. */
static void
signal_sine(
	int channel,
	double frequency,
	double amplitude)
{
	uint32_t frame;

	for (frame = 0; frame < SIGNAL_FRAMES; frame++)
		signal[channel][frame] = (float)(amplitude * sin(2.0 * TEST_PI * frequency * (double)frame / RATE));
}

/* Renders the whole signal's length. */
static void
render_signal(
	struct webaudio_graph *graph,
	float out[2][SIGNAL_FRAMES])
{
	float quantum[2][WEBAUDIO_QUANTUM];
	uint32_t index;

	for (index = 0; index < SIGNAL_QUANTA; index++) {
		render(graph, quantum);
		memcpy(out[0] + index * WEBAUDIO_QUANTUM, quantum[0], sizeof(quantum[0]));
		memcpy(out[1] + index * WEBAUDIO_QUANTUM, quantum[1], sizeof(quantum[1]));
	}
}

/* The ratio in decibels of a sine, delayed by that many frames, to what differs from it, once settled. */
static double
sine_ratio(
	const float *out,
	double frequency,
	double amplitude,
	double delay)
{
	double wanted;
	double signal_power;
	double noise_power;
	uint32_t frame;

	signal_power = 0.0;
	noise_power = 0.0;
	for (frame = SETTLED_FRAME; frame < SIGNAL_FRAMES; frame++) {
		wanted = amplitude * sin(2.0 * TEST_PI * frequency * ((double)frame - delay) / RATE);
		signal_power += wanted * wanted;
		noise_power += ((double)out[frame] - wanted) * ((double)out[frame] - wanted);
	}
	return 10.0 * log10(signal_power / noise_power);
}

/* The size of one frequency in the settled output; the span holds whole periods of the test's frequencies. */
static double
amplitude_at(
	const float *out,
	double frequency)
{
	double along;
	double across;
	double angle;
	uint32_t frame;

	along = 0.0;
	across = 0.0;
	for (frame = SETTLED_FRAME; frame < SIGNAL_FRAMES; frame++) {
		angle = 2.0 * TEST_PI * frequency * (double)frame / RATE;
		along += (double)out[frame] * cos(angle);
		across += (double)out[frame] * sin(angle);
	}
	return 2.0 * hypot(along, across) / (double)(SIGNAL_FRAMES - SETTLED_FRAME);
}

/* Whether every sample of a quantum is a value, to 1e-6. */
static int
holds(
	const float *samples,
	float value)
{
	uint32_t frame;

	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (!(fabsf(samples[frame] - value) <= 1.0e-6f))
			return 0;
	}
	return 1;
}

/* With no curve the input goes on as it is, whatever the oversampling. */
static void
check_shaper_pass(
	void)
{
	static const float identity[2] = { -1.0f, 1.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	float out[2][WEBAUDIO_QUANTUM];
	int same;
	int error;
	int before;

	before = failures;
	signal_noise();
	graph = graph_new(2);
	source = source_new(graph, 2);
	shaper = shaper_new(graph, NULL, 0, 4);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	same = memcmp(out[0], signal[0], sizeof(out[0]));
	check(same == 0, "no curve passes the first channel");
	same = memcmp(out[1], signal[1], sizeof(out[1]));
	check(same == 0, "no curve passes the second channel");
	check(!webaudio_graph_active(graph), "nothing lingers without a curve");

	/* A curve taken away passes again, with no delay. */
	error = webaudio_shaper_set_curve(shaper, identity, 2);
	check(error == 0, "a curve");
	render(graph, out);
	error = webaudio_shaper_set_curve(shaper, NULL, 0);
	check(error == 0, "no curve again");
	render(graph, out);
	same = memcmp(out[0], signal[0] + 2 * WEBAUDIO_QUANTUM, sizeof(out[0]));
	check(same == 0, "passes after the curve is taken away");
	webaudio_graph_destroy(graph);
	done("6 no curve", before);
}

/* v = (N - 1) / 2 * (x + 1): straight lines between the points, the ends held. */
static void
check_shaper_curve(
	void)
{
	static const float inputs[8] = { -2.0f, -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, 2.0f, NAN };
	static const float wanted[8] = { -0.5f, -0.5f, -0.15f, 0.2f, 0.6f, 1.0f, 1.0f, -0.5f };
	float curve[3] = { -0.5f, 0.2f, 1.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t frame;
	int right;
	int before;

	before = failures;
	memset(signal, 0, sizeof(signal));
	memcpy(signal[0], inputs, sizeof(inputs));
	graph = graph_new(1);
	source = source_new(graph, 1);
	shaper = shaper_new(graph, curve, 3, 1);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));

	/* The node has its own copy: changing the array afterwards changes nothing. */
	curve[1] = 0.9f;
	render(graph, out);
	right = 1;
	for (frame = 0; frame < 8; frame++) {
		if (!(fabsf(out[0][frame] - wanted[frame]) <= 1.0e-6f))
			right = 0;
	}
	check(right, "the curve's lines and ends");
	check(fabsf(out[0][100] - 0.2f) <= 1.0e-6f, "silence takes the middle");
	webaudio_graph_destroy(graph);
	done("6 the curve", before);
}

/* A curve whose middle is not 0 sounds with nothing coming in, while something takes its output. */
static void
check_shaper_rest(
	void)
{
	static const float resting[3] = { -0.5f, 0.2f, 1.0f };
	static const float identity[2] = { -1.0f, 1.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t count;
	int error;
	int before;

	before = failures;

	/* The source and the owners go, and the value stays. */
	memset(signal, 0, sizeof(signal));
	graph = graph_new(1);
	source = source_new(graph, 1);
	shaper = shaper_new(graph, resting, 3, 1);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	check(holds(out[0], 0.2f), "the middle from a silent input");
	webaudio_node_release(shaper);
	(void)webaudio_disconnect(source, 0, shaper, 0);
	webaudio_node_release(source);
	render(graph, out);
	render(graph, out);
	check(holds(out[0], 0.2f), "the middle with nothing coming in");
	check(webaudio_graph_active(graph), "it sounds on");
	count = webaudio_graph_count(graph);
	check(count == 2U, "destination and shaper");
	webaudio_graph_destroy(graph);

	/* A curve that keeps silence, or none, ends it. */
	graph = graph_new(1);
	shaper = shaper_new(graph, resting, 3, 1);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	check(holds(out[0], 0.2f) && webaudio_graph_active(graph), "never fed, still sounding");
	error = webaudio_shaper_set_curve(shaper, identity, 2);
	check(error == 0, "a curve through 0");
	render(graph, out);
	check(holds(out[0], 0.0f) && !webaudio_graph_active(graph), "stops with a curve through 0");
	error = webaudio_shaper_set_curve(shaper, resting, 3);
	check(error == 0, "the resting curve again");
	render(graph, out);
	error = webaudio_shaper_set_curve(shaper, NULL, 0);
	check(error == 0, "no curve");
	render(graph, out);
	check(holds(out[0], 0.0f) && !webaudio_graph_active(graph), "stops with no curve");
	webaudio_graph_destroy(graph);

	/* With its output taken off and its owner gone, nothing is left of it. */
	graph = graph_new(1);
	shaper = shaper_new(graph, resting, 3, 2);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	render(graph, out);
	check(holds(out[0], 0.2f), "the middle when oversampled, once settled");
	(void)webaudio_disconnect(shaper, 0, webaudio_graph_destination(graph), 0);
	webaudio_node_release(shaper);
	render(graph, out);
	count = webaudio_graph_count(graph);
	check(count == 1U && !webaudio_graph_active(graph), "a resting shaper nobody hears goes");
	webaudio_graph_destroy(graph);
	done("7 the middle of the curve", before);
}

/*
 * A straight curve oversampled: a sine comes out as it went in, 31 frames late
 * at 2 times and 46.5 at 4 times, at least 60 dB above everything else.
 */
static void
check_shaper_delay(
	void)
{
	static const float identity[2] = { -1.0f, 1.0f };
	static const double frequencies[2] = { 1000.0, 10000.0 };
	static const unsigned times[2] = { 2, 4 };
	static const double delays[2] = { 31.0, 46.5 };
	static float out[2][SIGNAL_FRAMES];
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	double ratio;
	int rate;
	int tone;
	int before;

	before = failures;
	for (rate = 0; rate < 2; rate++) {
		for (tone = 0; tone < 2; tone++) {
			memset(signal, 0, sizeof(signal));
			signal_sine(0, frequencies[tone], 0.9);
			graph = graph_new(1);
			source = source_new(graph, 1);
			shaper = shaper_new(graph, identity, 2, times[rate]);
			connect(source, shaper);
			connect(shaper, webaudio_graph_destination(graph));
			render_signal(graph, out);
			ratio = sine_ratio(out[0], frequencies[tone], 0.9, delays[rate]);
			check(ratio >= 60.0, "an oversampled sine comes through");
			printf("  %u times, %.0f Hz: %.1f dB\n", times[rate], frequencies[tone], ratio);
			webaudio_graph_destroy(graph);
		}
	}
	done("8 oversampled sines", before);
}

/*
 * The cube of 0.9 sin at 10 kHz has a third harmonic of 0.9^3 / 4 at 30 kHz,
 * which folds to 18 kHz at the rate itself and is filtered away when the
 * curve is applied above it.
 */
static void
check_shaper_aliases(
	void)
{
	static const unsigned times[3] = { 1, 2, 4 };
	static float curve[CUBE_POINTS];
	static float out[2][SIGNAL_FRAMES];
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	double third;
	double folded;
	double x;
	uint32_t index;
	int rate;
	int before;

	before = failures;
	for (index = 0; index < CUBE_POINTS; index++) {
		x = 2.0 * (double)index / (double)(CUBE_POINTS - 1) - 1.0;
		curve[index] = (float)(x * x * x);
	}
	third = 0.9 * 0.9 * 0.9 / 4.0;

	for (rate = 0; rate < 3; rate++) {
		memset(signal, 0, sizeof(signal));
		signal_sine(0, 10000.0, 0.9);
		graph = graph_new(1);
		source = source_new(graph, 1);
		shaper = shaper_new(graph, curve, CUBE_POINTS, times[rate]);
		connect(source, shaper);
		connect(shaper, webaudio_graph_destination(graph));
		render_signal(graph, out);
		folded = amplitude_at(out[0], 18000.0);
		if (times[rate] == 1U) {
			check(fabs(folded - third) < 1.0e-3, "the harmonic folds at the rate itself");
		} else {
			check(folded < third / 1000.0, "the folded harmonic is filtered away");
		}
		printf("  %u times: 18 kHz at %g\n", times[rate], folded);
		webaudio_graph_destroy(graph);
	}
	done("8 oversampling against folding", before);
}

/*
 * An impulse through the oversampling comes out around 31 frames later with
 * the same shape on both sides; one at the end of a quantum is still given in
 * the next, after which the node is gone.
 */
static void
check_shaper_tail(
	void)
{
	static const float identity[2] = { -1.0f, 1.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	float out[2][WEBAUDIO_QUANTUM];
	double difference;
	double worst;
	uint32_t count;
	uint32_t offset;
	int before;

	before = failures;

	/* Twice the sum of the squares of an ideal half band's odd taps is one half, and the middle adds one half. */
	signal_impulse();
	graph = graph_new(1);
	source = source_new(graph, 1);
	shaper = shaper_new(graph, identity, 2, 2);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	check(out[0][31] > 0.9f && out[0][31] <= 1.0f, "the impulse 31 frames later");
	worst = 0.0;
	for (offset = 1; offset <= 31; offset++) {
		difference = fabs((double)out[0][31 - offset] - (double)out[0][31 + offset]);
		if (difference > worst)
			worst = difference;
	}
	check(worst <= 1.0e-6, "the same on both sides");
	webaudio_graph_destroy(graph);

	/* The owners let go after the quantum whose last frame is the impulse. */
	memset(signal, 0, sizeof(signal));
	signal[0][127] = 1.0f;
	graph = graph_new(1);
	source = source_new(graph, 1);
	shaper = shaper_new(graph, identity, 2, 2);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	webaudio_node_release(shaper);
	(void)webaudio_disconnect(source, 0, shaper, 0);
	webaudio_node_release(source);
	check(webaudio_graph_active(graph), "lingers for the end of the sound");
	render(graph, out);
	check(out[0][30] > 0.9f, "the end of the sound is given");
	check(!webaudio_graph_active(graph), "stops after it");
	count = webaudio_graph_count(graph);
	check(count == 1U, "the shaper is gone");
	webaudio_graph_destroy(graph);
	done("8 the oversampled tail", before);
}

/* Each channel has its own filters; a channel added starts from nothing. */
static void
check_shaper_stereo(
	void)
{
	static const float identity[2] = { -1.0f, 1.0f };
	static float out[2][SIGNAL_FRAMES];
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	float quantum[2][WEBAUDIO_QUANTUM];
	double first;
	double second;
	uint32_t frame;
	int before;

	before = failures;
	memset(signal, 0, sizeof(signal));
	signal_sine(0, 1000.0, 0.9);
	signal_sine(1, 3000.0, 0.5);
	graph = graph_new(2);
	source = source_new(graph, 2);
	shaper = shaper_new(graph, identity, 2, 2);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	render_signal(graph, out);
	first = sine_ratio(out[0], 1000.0, 0.9, 31.0);
	second = sine_ratio(out[1], 3000.0, 0.5, 31.0);
	check(first >= 60.0 && second >= 60.0, "each channel its own");
	webaudio_graph_destroy(graph);

	/* A constant 0.5 on both: the second channel, joining later, rises from 0. */
	memset(signal, 0, sizeof(signal));
	for (frame = 0; frame < SIGNAL_FRAMES; frame++) {
		signal[0][frame] = 0.5f;
		signal[1][frame] = 0.5f;
	}
	graph = graph_new(2);
	source = source_new(graph, 1);
	shaper = shaper_new(graph, identity, 2, 2);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, quantum);
	render(graph, quantum);
	check(fabsf(quantum[1][0] - 0.5f) <= 1.0e-3f, "mono given to both");
	source->channel_count = 2;
	render(graph, quantum);
	check(fabsf(quantum[0][0] - 0.5f) <= 1.0e-3f, "the first channel goes on");
	check(fabsf(quantum[1][0]) <= 1.0e-3f && fabsf(quantum[1][100] - 0.5f) <= 1.0e-3f, "the second from nothing");
	webaudio_graph_destroy(graph);
	done("8 the oversampled channels", before);
}

/* Silence with a curve through 0, values out of range, other kinds and no memory. */
static void
check_shaper_values(
	void)
{
	static const float identity[2] = { -1.0f, 1.0f };
	static const float halved[2] = { -0.5f, 0.5f };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *shaper;
	float out[2][WEBAUDIO_QUANTUM];
	int error;
	int before;

	before = failures;

	/* Nothing in, silence out and marked so, nothing kept running. */
	graph = graph_new(1);
	shaper = shaper_new(graph, identity, 2, 4);
	connect(shaper, webaudio_graph_destination(graph));
	render(graph, out);
	check(holds(out[0], 0.0f), "silence out");
	check(shaper->outputs[0].bus.silent, "marked silent");
	check(!webaudio_graph_active(graph), "nothing runs");
	webaudio_graph_destroy(graph);

	signal_noise();
	graph = graph_new(1);
	source = source_new(graph, 1);
	shaper = shaper_new(graph, identity, 2, 1);
	connect(source, shaper);
	connect(shaper, webaudio_graph_destination(graph));
	error = webaudio_shaper_set_curve(shaper, identity, 1);
	check(error == ERANGE, "a curve of one point");
	error = webaudio_shaper_set_oversample(shaper, 3);
	check(error == ERANGE, "3 times");
	error = webaudio_shaper_set_oversample(shaper, 0);
	check(error == ERANGE, "0 times");
	error = webaudio_shaper_set_curve(source, identity, 2);
	check(error == EINVAL, "no curve on another kind");
	error = webaudio_shaper_set_oversample(source, 2);
	check(error == EINVAL, "no oversampling on another kind");

	/* Without memory nothing changes. */
	allocations_left = 0;
	error = webaudio_shaper_set_curve(shaper, halved, 2);
	check(error == ENOMEM, "no memory for the curve");
	error = webaudio_shaper_set_oversample(shaper, 2);
	check(error == ENOMEM, "no memory for the filters");
	allocations_left = -1;
	render(graph, out);
	check(fabsf(out[0][0] - signal[0][0]) <= 1.0e-6f && fabsf(out[0][127] - signal[0][127]) <= 1.0e-6f, "the old curve at the old rate");
	webaudio_graph_destroy(graph);
	done("6 the shaper's values", before);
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
