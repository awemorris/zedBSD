/*
 * Checks the Web Audio graph (webaudio/graph.c, webaudio/bus.c) linked
 * alone: the nodes, their connections, the order of the computation, the
 * mixing of channels, the lifetime of nodes, failed allocations and two
 * threads using one graph.  Every expected value is worked out by hand from
 * the rules of the Web Audio specification.
 *   browser-webaudio-graph-host-test [threads]
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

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

/* The square root of one half, the weight of the centre channel. */
#define HALF_ROOT	0.70710678118654752f

/* The rate every graph of the test runs at. */
#define RATE		48000.0

/* The nodes of the long chain and of the wide input. */
#define MANY		10000

/* The rounds of the thread check. */
#define ROUNDS		10000

/*
 * The allocations of graph.c and bus.c left to succeed before the next
 * fails; -1 lets every one succeed.  Set by the memory check only.
 */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* The process and close calls of the probe kinds, counted for the checks. */
static int probe_processed;
static int probe_closed;
static uint32_t probe_channels;
static int probe_silent;

/* What the probe kind saw of each processed node, in order. */
static int probe_order[16];
static int probe_order_count;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static void check(int ok, const char *what);
static int allocation_allowed(void);
static void probe_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void probe_close(struct webaudio_node *node);
static void delay_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void emit_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(uint32_t channels);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static void set_value(struct webaudio_node *node, float value);
static double seconds_ahead(struct webaudio_graph *graph, uint32_t quanta);
static struct webaudio_node *constant_new(struct webaudio_graph *graph, float value);
static struct webaudio_node *gain_new(struct webaudio_graph *graph, float value);
static struct webaudio_node *emit_new(struct webaudio_graph *graph, uint32_t channels);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static int all_are(const float *samples, float value);
static void check_example(void);
static void check_connect_twice(void);
static void check_sum(void);
static void check_counts(void);
static void check_speakers(void);
static void check_mix_pair(uint32_t from_count, uint32_t to_count, enum webaudio_interpretation how, const char *what);
static void mix_expected(const float *in, uint32_t from_count, float *out, uint32_t to_count, enum webaudio_interpretation how);
static void check_discrete(void);
static void check_order(void);
static void check_cycles(void);
static void check_silence(void);
static void check_lifetime(void);
static void check_loops(void);
static void check_disconnect(void);
static void check_errors(void);
static void check_constant(void);
static void check_muted_source(void);
static void check_memory(void);
static void check_many(void);
static void check_destination(void);
static void check_threads(void);
static void thread_render(void *argument);

/* A node that passes its input on and records what it saw. */
static const struct webaudio_kind probe_kind = {
	"probe", 1, 1, sizeof(struct webaudio_node), 0, NULL, probe_close, probe_process, NULL, 0, 0
};

/* A node that passes its input on and lets a cycle go through it. */
static const struct webaudio_kind delay_kind = {
	"test-delay", 1, 1, sizeof(struct webaudio_node), 1, NULL, NULL, delay_process, NULL, 0, 0
};

/* A source of channels carrying 1, 2, 3 ... (as many as channel_count). */
static const struct webaudio_kind emit_kind = {
	"test-emit", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, emit_process, NULL, 0, 0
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

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	/* The thread check is built with a sanitizer of its own. */
	if (argc > 1 && strcmp(argv[1], "threads") == 0) {
		check_threads();
	} else {
		check_example();
		check_connect_twice();
		check_sum();
		check_counts();
		check_speakers();
		check_discrete();
		check_order();
		check_cycles();
		check_silence();
		check_lifetime();
		check_loops();
		check_disconnect();
		check_errors();
		check_constant();
		check_muted_source();
		check_memory();
		check_many();
		check_destination();
	}

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for graph.c and bus.c unless the check asked for a failure. */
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

/* Allocates zeroed memory for graph.c and bus.c unless a failure was asked. */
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

/* Grows memory for graph.c and bus.c unless a failure was asked. */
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

/* Copies the input to the output and records it. */
static void
probe_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *in;
	struct webaudio_bus *out;
	int error;

	(void)quantum;

	in = &node->inputs[0].bus;
	out = &node->outputs[0].bus;
	probe_processed++;
	probe_channels = in->channels;
	probe_silent = in->silent;
	if (probe_order_count < 16) {
		probe_order[probe_order_count] = (int)node->channel_count;
		probe_order_count++;
	}

	error = webaudio_bus_set(out, in->channels);
	if (error != 0)
		return;
	webaudio_bus_silence(out);
	webaudio_bus_add(out, in, WEBAUDIO_DISCRETE);
}

/* Counts the nodes closed. */
static void
probe_close(
	struct webaudio_node *node)
{
	(void)node;
	probe_closed++;
}

/* Copies the input to the output. */
static void
delay_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *in;
	struct webaudio_bus *out;
	int error;

	(void)quantum;

	in = &node->inputs[0].bus;
	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, in->channels);
	if (error != 0)
		return;
	webaudio_bus_silence(out);
	webaudio_bus_add(out, in, WEBAUDIO_DISCRETE);
}

/* Puts 1 on the first channel, 2 on the second, and so on. */
static void
emit_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *out;
	uint32_t channel;
	uint32_t frame;
	int error;

	(void)quantum;

	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, node->channel_count);
	if (error != 0)
		return;
	for (channel = 0; channel < out->channels; channel++) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
			out->samples[channel * WEBAUDIO_QUANTUM + frame] = (float)(channel + 1);
	}
	out->silent = 0;
}

/* Makes a graph, ending the test where that fails. */
static struct webaudio_graph *
graph_new(
	uint32_t channels)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(RATE, channels, &graph);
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

/* Sets the one parameter of a gain or a constant source from now on. */
static void
set_value(
	struct webaudio_node *node,
	float value)
{
	int error;

	error = webaudio_param_write(webaudio_node_param(node, 0), value);
	if (error != 0) {
		printf("FAIL param write %d\n", error);
		exit(1);
	}
}

/* The time so many quanta from now. */
static double
seconds_ahead(
	struct webaudio_graph *graph,
	uint32_t quanta)
{
	uint64_t frame;

	frame = webaudio_graph_frame(graph) + (uint64_t)quanta * WEBAUDIO_QUANTUM;
	return (double)frame / RATE;
}

/* A running constant source of one value. */
static struct webaudio_node *
constant_new(
	struct webaudio_graph *graph,
	float value)
{
	struct webaudio_node *node;

	node = node_new(graph, &webaudio_kind_constant);
	set_value(node, value);
	(void)webaudio_source_start(node, 0.0);
	return node;
}

/* A gain of one value. */
static struct webaudio_node *
gain_new(
	struct webaudio_graph *graph,
	float value)
{
	struct webaudio_node *node;

	node = node_new(graph, &webaudio_kind_gain);
	set_value(node, value);
	return node;
}

/* A test source of so many channels. */
static struct webaudio_node *
emit_new(
	struct webaudio_graph *graph,
	uint32_t channels)
{
	struct webaudio_node *node;

	node = node_new(graph, &emit_kind);
	(void)webaudio_node_set_channels(node, channels, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	return node;
}

/* Renders one quantum of a stereo graph. */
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

/* Tells whether every sample of a quantum is value. */
static int
all_are(
	const float *samples,
	float value)
{
	uint32_t frame;

	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (samples[frame] != value)
			return 0;
	}
	return 1;
}

/* The example: a constant of 1 through a gain of 0.5 into a stereo destination. */
static void
check_example(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *half;
	float out[2][WEBAUDIO_QUANTUM];
	int error_a;
	int error_b;

	graph = graph_new(2);
	source = constant_new(graph, 1.0f);
	half = gain_new(graph, 0.5f);
	error_a = webaudio_connect(source, 0, half, 0);
	error_b = webaudio_connect(half, 0, webaudio_graph_destination(graph), 0);
	check(error_a == 0 && error_b == 0, "example: connect");
	render(graph, out);
	check(all_are(out[0], 0.5f) && all_are(out[1], 0.5f), "example: 0.5 on both channels");
	check(webaudio_graph_frame(graph) == WEBAUDIO_QUANTUM, "example: one quantum of frames");
	render(graph, out);
	check(all_are(out[0], 0.5f) && webaudio_graph_frame(graph) == 2 * WEBAUDIO_QUANTUM, "example: the next quantum");
	webaudio_graph_destroy(graph);
}

/*
 * The destination mixed to one channel, by its own count or by the count of
 * what comes in, still gives both of the graph's channels, and it has an
 * output of its own.
 */
static void
check_destination(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *destination;
	struct webaudio_node *source;
	struct webaudio_node *taker;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	graph = graph_new(2);
	destination = webaudio_graph_destination(graph);
	source = constant_new(graph, 0.5f);
	error = webaudio_connect(source, 0, destination, 0);
	check(error == 0, "destination: connect");

	/* One channel of its own. */
	error = webaudio_node_set_channels(destination, 1, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_SPEAKERS);
	check(error == 0, "destination: one channel");
	render(graph, out);
	check(all_are(out[0], 0.5f) && all_are(out[1], 0.5f), "destination: one channel is heard on both");

	/* As many channels as come in, here one. */
	error = webaudio_node_set_channels(destination, 2, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
	check(error == 0, "destination: channels of what comes in");
	render(graph, out);
	check(all_are(out[0], 0.5f) && all_are(out[1], 0.5f), "destination: a mono source is heard on both");

	/* Its output goes to another node. */
	taker = gain_new(graph, 1.0f);
	error = webaudio_connect(destination, 0, taker, 0);
	check(error == 0, "destination: its output connects");
	error = webaudio_connect(destination, 1, taker, 0);
	check(error == ERANGE, "destination: it has one output");
	render(graph, out);
	check(all_are(out[0], 0.5f) && all_are(out[1], 0.5f), "destination: and is still heard");
	webaudio_graph_destroy(graph);
}

/* Row 1: the same connection made twice is one. */
static void
check_connect_twice(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	float out[2][WEBAUDIO_QUANTUM];
	int first;
	int second;

	graph = graph_new(2);
	source = constant_new(graph, 1.0f);
	first = webaudio_connect(source, 0, webaudio_graph_destination(graph), 0);
	second = webaudio_connect(source, 0, webaudio_graph_destination(graph), 0);
	check(first == 0 && second == 0, "1: connecting twice succeeds");
	render(graph, out);
	check(all_are(out[0], 1.0f), "1: and is one connection");
	webaudio_graph_destroy(graph);
}

/* Row 2: several outputs into one input are added. */
static void
check_sum(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *first;
	struct webaudio_node *second;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	first = constant_new(graph, 0.25f);
	second = constant_new(graph, 0.5f);
	(void)webaudio_connect(first, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_connect(second, 0, webaudio_graph_destination(graph), 0);
	render(graph, out);
	check(all_are(out[0], 0.75f) && all_are(out[1], 0.75f), "2: two sources are added");
	webaudio_graph_destroy(graph);
}

/* Rows 3 to 5: the number of channels of an input. */
static void
check_counts(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *probe;
	struct webaudio_node *two;
	struct webaudio_node *six;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	probe = node_new(graph, &probe_kind);
	(void)webaudio_connect(probe, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_node_set_channels(probe, 2, WEBAUDIO_COUNT_MAX, WEBAUDIO_DISCRETE);
	render(graph, out);
	check(probe_channels == 1, "3: max with nothing connected is 1");

	two = emit_new(graph, 2);
	six = emit_new(graph, 6);
	(void)webaudio_connect(two, 0, probe, 0);
	render(graph, out);
	check(probe_channels == 2, "3: max with a stereo source is 2");
	(void)webaudio_connect(six, 0, probe, 0);
	render(graph, out);
	check(probe_channels == 6, "3: max with 2 and 6 is 6");

	(void)webaudio_node_set_channels(probe, 4, WEBAUDIO_COUNT_CLAMPED_MAX, WEBAUDIO_DISCRETE);
	render(graph, out);
	check(probe_channels == 4, "4: clamped-max holds 6 to 4");
	(void)webaudio_disconnect(six, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
	render(graph, out);
	check(probe_channels == 2, "4: clamped-max below the count is the max");

	(void)webaudio_node_set_channels(probe, 8, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	render(graph, out);
	check(probe_channels == 8, "5: explicit is the channel count");
	(void)webaudio_disconnect(two, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
	render(graph, out);
	check(probe_channels == 8, "5: explicit with nothing connected");
	webaudio_graph_destroy(graph);
}

/* The speakers rules of the specification, written as sums of the inputs. */
static void
mix_expected(
	const float *in,
	uint32_t from_count,
	float *out,
	uint32_t to_count,
	enum webaudio_interpretation how)
{
	uint32_t channel;
	int speakers;

	for (channel = 0; channel < to_count; channel++)
		out[channel] = 0.0f;

	speakers = 0;
	if (how == WEBAUDIO_SPEAKERS) {
		if (from_count == 1 && (to_count == 2 || to_count == 4)) {
			out[0] = in[0];
			out[1] = in[0];
			speakers = 1;
		} else if (from_count == 1 && to_count == 6) {
			out[2] = in[0];
			speakers = 1;
		} else if (from_count == 2 && (to_count == 4 || to_count == 6)) {
			out[0] = in[0];
			out[1] = in[1];
			speakers = 1;
		} else if (from_count == 4 && to_count == 6) {
			out[0] = in[0];
			out[1] = in[1];
			out[4] = in[2];
			out[5] = in[3];
			speakers = 1;
		} else if (from_count == 2 && to_count == 1) {
			out[0] = 0.5f * (in[0] + in[1]);
			speakers = 1;
		} else if (from_count == 4 && to_count == 1) {
			out[0] = 0.25f * (in[0] + in[1] + in[2] + in[3]);
			speakers = 1;
		} else if (from_count == 4 && to_count == 2) {
			out[0] = 0.5f * (in[0] + in[2]);
			out[1] = 0.5f * (in[1] + in[3]);
			speakers = 1;
		} else if (from_count == 6 && to_count == 1) {
			out[0] = HALF_ROOT * (in[0] + in[1]) + in[2] + 0.5f * (in[4] + in[5]);
			speakers = 1;
		} else if (from_count == 6 && to_count == 2) {
			out[0] = in[0] + HALF_ROOT * (in[2] + in[4]);
			out[1] = in[1] + HALF_ROOT * (in[2] + in[5]);
			speakers = 1;
		} else if (from_count == 6 && to_count == 4) {
			out[0] = in[0] + HALF_ROOT * in[2];
			out[1] = in[1] + HALF_ROOT * in[2];
			out[2] = in[4];
			out[3] = in[5];
			speakers = 1;
		}
	}

	/* Everything else copies channel by channel. */
	if (!speakers) {
		for (channel = 0; channel < to_count && channel < from_count; channel++)
			out[channel] = in[channel];
	}
}

/* Checks one mix of buses against the rules. */
static void
check_mix_pair(
	uint32_t from_count,
	uint32_t to_count,
	enum webaudio_interpretation how,
	const char *what)
{
	struct webaudio_bus from;
	struct webaudio_bus to;
	float in[WEBAUDIO_CHANNELS_MAX];
	float out[WEBAUDIO_CHANNELS_MAX];
	uint32_t channel;
	uint32_t frame;
	int ok;
	float given;
	float difference;

	memset(&from, 0, sizeof(from));
	memset(&to, 0, sizeof(to));
	(void)webaudio_bus_set(&from, from_count);
	(void)webaudio_bus_set(&to, to_count);
	webaudio_bus_silence(&to);
	for (channel = 0; channel < from_count; channel++) {
		in[channel] = (float)(channel + 1) * 0.125f;
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
			from.samples[channel * WEBAUDIO_QUANTUM + frame] = in[channel];
	}
	from.silent = 0;
	webaudio_bus_add(&to, &from, how);

	mix_expected(in, from_count, out, to_count, how);
	ok = 1;
	for (channel = 0; channel < to_count; channel++) {
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
			given = to.samples[channel * WEBAUDIO_QUANTUM + frame];
			difference = fabsf(given - out[channel]);
			if (difference > 1e-6f)
				ok = 0;
		}
	}
	if (to.silent)
		ok = 0;
	check(ok, what);
	webaudio_bus_release(&from);
	webaudio_bus_release(&to);
}

/* Row 6: every speakers pair of 1, 2, 4 and 6 channels. */
static void
check_speakers(
	void)
{
	static const uint32_t counts[] = { 1, 2, 4, 6 };
	char what[64];
	uint32_t from;
	uint32_t to;

	for (from = 0; from < 4; from++) {
		for (to = 0; to < 4; to++) {
			(void)snprintf(what, sizeof(what), "6: speakers %u to %u", counts[from], counts[to]);
			check_mix_pair(counts[from], counts[to], WEBAUDIO_SPEAKERS, what);
		}
	}
	check_mix_pair(3, 2, WEBAUDIO_SPEAKERS, "6: speakers 3 to 2 is discrete");
	check_mix_pair(2, 8, WEBAUDIO_SPEAKERS, "6: speakers 2 to 8 is discrete");
}

/* Row 7: discrete copies channels of the same number. */
static void
check_discrete(
	void)
{
	check_mix_pair(1, 4, WEBAUDIO_DISCRETE, "7: discrete 1 to 4 fills zeros");
	check_mix_pair(6, 2, WEBAUDIO_DISCRETE, "7: discrete 6 to 2 drops the rest");
	check_mix_pair(2, 1, WEBAUDIO_DISCRETE, "7: discrete 2 to 1");
	check_mix_pair(4, 4, WEBAUDIO_DISCRETE, "7: discrete 4 to 4");
}

/* Row 8: inputs are computed first, and each node once a quantum. */
static void
check_order(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *first;
	struct webaudio_node *second;
	struct webaudio_node *join;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = constant_new(graph, 0.25f);
	first = node_new(graph, &probe_kind);
	second = node_new(graph, &probe_kind);
	join = node_new(graph, &probe_kind);
	(void)webaudio_node_set_channels(first, 3, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
	(void)webaudio_node_set_channels(second, 4, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
	(void)webaudio_node_set_channels(join, 5, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
	(void)webaudio_connect(join, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_connect(first, 0, join, 0);
	(void)webaudio_connect(second, 0, join, 0);
	(void)webaudio_connect(source, 0, first, 0);
	(void)webaudio_connect(source, 0, second, 0);

	probe_processed = 0;
	probe_order_count = 0;
	render(graph, out);
	check(probe_processed == 3, "8: each node once a quantum");
	check(probe_order_count == 3 && probe_order[2] == 5, "8: the joining node after both inputs");
	check(all_are(out[0], 0.5f), "8: the diamond sums to 0.5");
	webaudio_graph_destroy(graph);
}

/* Row 9: a cycle without a delay is silent; one with a delay is not. */
static void
check_cycles(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *a;
	struct webaudio_node *b;
	struct webaudio_node *c;
	struct webaudio_node *tail;
	struct webaudio_node *delay;
	float out[2][WEBAUDIO_QUANTUM];

	/* Two cycles that share a node, and a node after them. */
	graph = graph_new(2);
	source = constant_new(graph, 1.0f);
	a = gain_new(graph, 1.0f);
	b = gain_new(graph, 1.0f);
	c = gain_new(graph, 1.0f);
	tail = gain_new(graph, 1.0f);
	(void)webaudio_connect(source, 0, a, 0);
	(void)webaudio_connect(a, 0, b, 0);
	(void)webaudio_connect(b, 0, a, 0);
	(void)webaudio_connect(b, 0, c, 0);
	(void)webaudio_connect(c, 0, a, 0);
	(void)webaudio_connect(c, 0, tail, 0);
	(void)webaudio_connect(tail, 0, webaudio_graph_destination(graph), 0);
	render(graph, out);
	check(all_are(out[0], 0.0f) && all_are(out[1], 0.0f), "9: a cycle without a delay is silent");
	check(a->muted && b->muted && c->muted && !tail->muted, "9: every node of the cycles is muted, no other");
	render(graph, out);
	check(all_are(out[0], 0.0f), "9: and stays silent");

	/* Breaking the cycles lets the source through again. */
	(void)webaudio_disconnect(b, 0, a, 0);
	(void)webaudio_disconnect(c, 0, a, 0);
	render(graph, out);
	check(all_are(out[0], 1.0f) && !a->muted && !b->muted && !c->muted, "9: a broken cycle sounds again");

	/* A node connected to itself. */
	(void)webaudio_connect(a, 0, a, 0);
	render(graph, out);
	check(a->muted && all_are(out[0], 0.0f), "9: a node on itself is muted");
	webaudio_graph_destroy(graph);

	/* A cycle through a delay: source -> a -> delay -> a, and delay -> destination. */
	graph = graph_new(2);
	source = constant_new(graph, 1.0f);
	a = gain_new(graph, 1.0f);
	delay = node_new(graph, &delay_kind);
	(void)webaudio_connect(source, 0, a, 0);
	(void)webaudio_connect(a, 0, delay, 0);
	(void)webaudio_connect(delay, 0, a, 0);
	(void)webaudio_connect(delay, 0, webaudio_graph_destination(graph), 0);
	render(graph, out);
	check(!a->muted && !delay->muted, "9: a cycle with a delay is not muted");
	render(graph, out);
	render(graph, out);
	check(out[0][0] > 0.0f, "9: the signal goes round the cycle");
	webaudio_graph_destroy(graph);
}

/* Row 10: silence is marked on a gain and on the destination. */
static void
check_silence(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *gain;
	struct webaudio_node *probe;
	struct webaudio_node *source;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	gain = gain_new(graph, 1.0f);
	probe = node_new(graph, &probe_kind);
	(void)webaudio_connect(gain, 0, probe, 0);
	(void)webaudio_connect(probe, 0, webaudio_graph_destination(graph), 0);
	render(graph, out);
	check(probe_silent && gain->outputs[0].bus.silent, "10: a gain of nothing is silent");
	check(webaudio_graph_destination(graph)->inputs[0].bus.silent, "10: and the destination is");

	source = constant_new(graph, 0.0f);
	(void)webaudio_connect(source, 0, gain, 0);
	render(graph, out);
	check(gain->outputs[0].bus.silent && all_are(out[0], 0.0f), "10: silent inputs give a silent output");

	set_value(source, 1.0f);
	set_value(gain, 0.0f);
	render(graph, out);
	check(gain->outputs[0].bus.silent && probe_silent, "10: a gain of 0 is silent");
	webaudio_graph_destroy(graph);
}

/* Row 11: a released node lives while a connection enters it or it runs. */
static void
check_lifetime(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *first;
	struct webaudio_node *second;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = node_new(graph, &emit_kind);
	first = node_new(graph, &probe_kind);
	second = node_new(graph, &probe_kind);
	(void)webaudio_connect(source, 0, first, 0);
	(void)webaudio_connect(first, 0, second, 0);
	(void)webaudio_connect(second, 0, webaudio_graph_destination(graph), 0);
	probe_closed = 0;

	/* Held by nothing, but each has an input. */
	webaudio_node_release(first);
	webaudio_node_release(second);
	render(graph, out);
	check(probe_closed == 0, "11: a connected node outlives its release");

	/* The source goes: the chain goes with it, to the destination. */
	webaudio_node_release(source);
	check(probe_closed == 2, "11: the chain goes when the source does");
	render(graph, out);
	check(all_are(out[0], 0.0f), "11: and the destination is silent");

	/* A running source is kept until it stops. */
	first = node_new(graph, &probe_kind);
	source = constant_new(graph, 1.0f);
	(void)webaudio_connect(source, 0, first, 0);
	(void)webaudio_source_stop(source, seconds_ahead(graph, 2));
	webaudio_node_release(first);
	webaudio_node_release(source);
	probe_closed = 0;
	probe_processed = 0;
	render(graph, out);
	check(probe_closed == 0 && probe_processed == 0, "11: a running source is kept (nothing hears its node)");
	render(graph, out);
	check(probe_closed == 1, "11: and goes with its node when it stops");

	/* Releasing the destination does nothing. */
	webaudio_node_release(webaudio_graph_destination(graph));
	render(graph, out);
	check(all_are(out[0], 0.0f), "11: the destination stays");
	webaudio_graph_destroy(graph);
}

/* Released nodes that only feed each other go; those a source or an owner feeds stay. */
static void
check_loops(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_node *delay;
	struct webaudio_node *other;
	float out[2][WEBAUDIO_QUANTUM];
	int index;

	/* Two gains on each other, released. */
	graph = graph_new(2);
	gain = gain_new(graph, 1.0f);
	other = gain_new(graph, 1.0f);
	(void)webaudio_connect(gain, 0, other, 0);
	(void)webaudio_connect(other, 0, gain, 0);
	check(webaudio_graph_count(graph) == 3, "loop: two nodes and the destination");
	webaudio_node_release(gain);
	webaudio_node_release(other);
	render(graph, out);
	check(webaudio_graph_count(graph) == 1, "loop: a released loop goes");

	/* A feedback loop through a delay, fed by a running source and heard. */
	source = constant_new(graph, 1.0f);
	gain = gain_new(graph, 0.5f);
	delay = node_new(graph, &delay_kind);
	(void)webaudio_connect(source, 0, gain, 0);
	(void)webaudio_connect(gain, 0, delay, 0);
	(void)webaudio_connect(delay, 0, gain, 0);
	(void)webaudio_connect(delay, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_source_stop(source, seconds_ahead(graph, 3));
	webaudio_node_release(source);
	webaudio_node_release(gain);
	webaudio_node_release(delay);
	render(graph, out);
	render(graph, out);
	check(webaudio_graph_count(graph) == 4, "loop: kept while its source runs");
	check(out[0][0] > 0.0f, "loop: and heard");
	render(graph, out);
	render(graph, out);
	check(webaudio_graph_count(graph) == 1 && all_are(out[0], 0.0f), "loop: gone once the source stops");

	/* A held node keeps the loop that feeds it only while it is fed from there. */
	gain = gain_new(graph, 1.0f);
	other = gain_new(graph, 1.0f);
	delay = node_new(graph, &delay_kind);
	(void)webaudio_connect(gain, 0, other, 0);
	(void)webaudio_connect(other, 0, gain, 0);
	(void)webaudio_connect(other, 0, delay, 0);
	webaudio_node_release(gain);
	webaudio_node_release(other);
	render(graph, out);
	check(webaudio_graph_count(graph) == 2, "loop: the loop goes, the held node it fed stays");
	webaudio_node_release(delay);
	check(webaudio_graph_count(graph) == 1, "loop: and goes when released");

	/* Loops made without computing do not pile up. */
	for (index = 0; index < MANY; index++) {
		gain = gain_new(graph, 1.0f);
		(void)webaudio_connect(gain, 0, gain, 0);
		webaudio_node_release(gain);
	}
	check(webaudio_graph_count(graph) < 100, "loop: released loops go before the arrays grow");
	webaudio_graph_destroy(graph);
}

/* Row 12: the forms of disconnect. */
static void
check_disconnect(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *one;
	struct webaudio_node *two;
	struct webaudio_node *destination;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	graph = graph_new(2);
	destination = webaudio_graph_destination(graph);
	source = constant_new(graph, 1.0f);
	one = gain_new(graph, 0.25f);
	two = gain_new(graph, 0.5f);
	(void)webaudio_connect(one, 0, destination, 0);
	(void)webaudio_connect(two, 0, destination, 0);

	(void)webaudio_connect(source, 0, one, 0);
	(void)webaudio_connect(source, 0, two, 0);
	error = webaudio_disconnect(source, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
	render(graph, out);
	check(error == 0 && all_are(out[0], 0.0f), "12: disconnect everything");
	error = webaudio_disconnect(source, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
	check(error == ENOENT, "12: nothing to disconnect is ENOENT");

	(void)webaudio_connect(source, 0, one, 0);
	(void)webaudio_connect(source, 0, two, 0);
	error = webaudio_disconnect(source, 0, NULL, WEBAUDIO_ALL);
	render(graph, out);
	check(error == 0 && all_are(out[0], 0.0f), "12: disconnect one output");

	(void)webaudio_connect(source, 0, one, 0);
	(void)webaudio_connect(source, 0, two, 0);
	error = webaudio_disconnect(source, WEBAUDIO_ALL, one, WEBAUDIO_ALL);
	render(graph, out);
	check(error == 0 && all_are(out[0], 0.5f), "12: disconnect one node");

	(void)webaudio_connect(source, 0, one, 0);
	error = webaudio_disconnect(source, 0, two, WEBAUDIO_ALL);
	render(graph, out);
	check(error == 0 && all_are(out[0], 0.25f), "12: disconnect an output from a node");

	(void)webaudio_connect(source, 0, two, 0);
	error = webaudio_disconnect(source, 0, one, 0);
	render(graph, out);
	check(error == 0 && all_are(out[0], 0.5f), "12: disconnect an output from an input");
	error = webaudio_disconnect(source, 0, one, 0);
	check(error == ENOENT, "12: no such connection is ENOENT");
	error = webaudio_disconnect(source, WEBAUDIO_ALL, one, WEBAUDIO_ALL);
	check(error == ENOENT, "12: no such node is ENOENT");
	webaudio_graph_destroy(graph);
}

/* Row 13: nodes of two graphs and numbers out of range are refused. */
static void
check_errors(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_graph *other;
	struct webaudio_node *mine;
	struct webaudio_node *theirs;
	struct webaudio_graph *bad;
	int error;

	graph = graph_new(2);
	other = graph_new(2);
	mine = gain_new(graph, 1.0f);
	theirs = gain_new(other, 1.0f);
	error = webaudio_connect(mine, 0, theirs, 0);
	check(error == EINVAL, "13: two graphs are EINVAL");
	error = webaudio_disconnect(mine, WEBAUDIO_ALL, theirs, WEBAUDIO_ALL);
	check(error == EINVAL, "13: disconnecting across graphs is EINVAL");
	error = webaudio_connect(mine, 1, webaudio_graph_destination(graph), 0);
	check(error == ERANGE, "13: an output out of range is ERANGE");
	error = webaudio_connect(mine, 0, webaudio_graph_destination(graph), 1);
	check(error == ERANGE, "13: an input out of range is ERANGE");
	error = webaudio_disconnect(mine, 3, NULL, WEBAUDIO_ALL);
	check(error == ERANGE, "13: disconnecting an output out of range is ERANGE");
	error = webaudio_disconnect(mine, 0, webaudio_graph_destination(graph), 7);
	check(error == ERANGE, "13: disconnecting an input out of range is ERANGE");
	error = webaudio_node_set_channels(mine, 0, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
	check(error == ERANGE, "13: a channel count of 0 is ERANGE");
	error = webaudio_node_set_channels(mine, WEBAUDIO_CHANNELS_MAX + 1, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
	check(error == ERANGE, "13: too many channels is ERANGE");
	error = webaudio_graph_create(RATE, 0, &bad);
	check(error != 0, "13: a graph of no channels is refused");
	webaudio_graph_destroy(graph);
	webaudio_graph_destroy(other);
}

/* Row 14: a constant source is silent unless it runs. */
static void
check_constant(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = node_new(graph, &webaudio_kind_constant);
	(void)webaudio_connect(source, 0, webaudio_graph_destination(graph), 0);
	render(graph, out);
	check(all_are(out[0], 0.0f), "14: not started, silent");
	(void)webaudio_source_start(source, 0.0);
	render(graph, out);
	check(all_are(out[0], 1.0f), "14: started, its default value 1");
	(void)webaudio_source_stop(source, 0.0);
	render(graph, out);
	check(all_are(out[0], 0.0f), "14: stopped, silent");
	webaudio_graph_destroy(graph);
}

/* Row 17: a source on a cycle without a delay is silent but keeps its time. */
static void
check_muted_source(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *a;
	struct webaudio_node *b;
	struct webaudio_node *ended;
	float out[2][WEBAUDIO_QUANTUM];
	int silent;
	int waiting;
	uint32_t quantum;

	/* source -> a -> b -> a, and b back into the source's parameter. */
	graph = graph_new(2);
	source = node_new(graph, &webaudio_kind_constant);
	a = gain_new(graph, 1.0f);
	b = gain_new(graph, 1.0f);
	source->tag = 7;
	(void)webaudio_connect(source, 0, a, 0);
	(void)webaudio_connect(a, 0, b, 0);
	(void)webaudio_connect(b, 0, a, 0);
	(void)webaudio_param_connect(b, 0, webaudio_node_param(source, 0));
	(void)webaudio_connect(b, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_source_start(source, 0.0);
	(void)webaudio_source_stop(source, 0.01);

	/* The stop at frame 480 falls in the fourth quantum. */
	silent = 1;
	waiting = 0;
	for (quantum = 0; quantum < 3; quantum++) {
		render(graph, out);
		if (!all_are(out[0], 0.0f) || !all_are(out[1], 0.0f))
			silent = 0;
		waiting += webaudio_graph_has_ended(graph);
	}
	check(source->muted && silent && waiting == 0, "17: a source on a cycle is silent and sounds until its stop");
	render(graph, out);
	waiting = webaudio_graph_has_ended(graph);
	ended = webaudio_graph_ended(graph);
	check(waiting == 1 && ended == source && ended->tag == 7 && all_are(out[0], 0.0f), "17: it ends at its stop, and is told of");
	waiting = webaudio_graph_has_ended(graph);
	check(waiting == 0 && webaudio_graph_ended(graph) == NULL, "17: once");

	webaudio_graph_destroy(graph);

	/* The same loop with nothing holding it: it goes when the source ends. */
	graph = graph_new(2);
	source = node_new(graph, &webaudio_kind_constant);
	a = gain_new(graph, 1.0f);
	b = gain_new(graph, 1.0f);
	(void)webaudio_connect(source, 0, a, 0);
	(void)webaudio_connect(a, 0, b, 0);
	(void)webaudio_connect(b, 0, a, 0);
	(void)webaudio_param_connect(b, 0, webaudio_node_param(source, 0));
	(void)webaudio_source_start(source, 0.0);
	(void)webaudio_source_stop(source, 0.01);
	webaudio_node_release(source);
	webaudio_node_release(a);
	webaudio_node_release(b);
	for (quantum = 0; quantum < 3; quantum++)
		render(graph, out);
	check(webaudio_graph_count(graph) == 4, "17: a running source on a loop is kept");
	render(graph, out);
	render(graph, out);
	check(webaudio_graph_count(graph) == 1, "17: and the loop goes when it has ended");
	webaudio_graph_destroy(graph);
}

/* Row 15: a failed allocation leaves the graph as it was, or silences one node. */
static void
check_memory(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *probe;
	struct webaudio_node *made;
	struct webaudio_node *wide;
	float out[2][WEBAUDIO_QUANTUM];
	int error;
	int at;
	int refused;
	int created;

	/* Every allocation of a graph, then every one of a node, fails in turn. */
	refused = 0;
	created = 0;
	for (at = 0; at < 64; at++) {
		allocations_left = at;
		error = webaudio_graph_create(RATE, 2, &graph);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			webaudio_graph_destroy(graph);
			created++;
		}
	}
	check(refused > 0 && created > 0 && refused + created == 64, "15: a graph is made whole or ENOMEM");

	graph = graph_new(2);
	refused = 0;
	created = 0;
	for (at = 0; at < 32; at++) {
		allocations_left = at;
		error = webaudio_node_create(graph, &webaudio_kind_gain, &made);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
		}
	}
	check(refused > 0 && created > 0 && refused + created == 32, "15: a node is made whole or ENOMEM");

	source = constant_new(graph, 1.0f);
	allocations_left = 0;
	error = webaudio_connect(source, 0, webaudio_graph_destination(graph), 0);
	allocations_left = -1;
	check(error == ENOMEM, "15: a connection that cannot be made is ENOMEM");
	render(graph, out);
	check(all_are(out[0], 0.0f), "15: and left no connection");

	/* A bus that cannot grow silences its node, not the graph. */
	probe = node_new(graph, &probe_kind);
	wide = emit_new(graph, 6);
	(void)webaudio_connect(source, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_connect(wide, 0, probe, 0);
	(void)webaudio_connect(probe, 0, webaudio_graph_destination(graph), 0);
	allocations_left = 0;
	render(graph, out);
	allocations_left = -1;
	check(all_are(out[0], 1.0f), "15: a node without its bus is silent, the rest sounds");
	render(graph, out);
	check(!all_are(out[0], 1.0f), "15: and sounds once it has one");
	webaudio_graph_destroy(graph);
}

/* A chain of 10000 gains, and 10000 sources into one input. */
static void
check_many(
	void)
{
	static struct webaudio_node *nodes[MANY];
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *join;
	float out[2][WEBAUDIO_QUANTUM];
	int index;
	int error;

	graph = graph_new(2);
	source = constant_new(graph, 1.0f);
	for (index = 0; index < MANY; index++)
		nodes[index] = gain_new(graph, index == MANY / 2 ? 0.5f : 1.0f);
	error = webaudio_connect(source, 0, nodes[0], 0);
	for (index = 1; index < MANY; index++) {
		if (error == 0)
			error = webaudio_connect(nodes[index - 1], 0, nodes[index], 0);
	}
	if (error == 0)
		error = webaudio_connect(nodes[MANY - 1], 0, webaudio_graph_destination(graph), 0);
	render(graph, out);
	check(error == 0 && all_are(out[0], 0.5f), "many: a chain of 10000 gains");

	/* Releasing the whole chain takes it down from the source, without recursion. */
	for (index = 0; index < MANY; index++)
		webaudio_node_release(nodes[index]);
	(void)webaudio_source_stop(source, 0.0);
	webaudio_node_release(source);
	render(graph, out);
	check(all_are(out[0], 0.0f), "many: the released chain goes with its source");

	join = gain_new(graph, 1.0f);
	error = webaudio_connect(join, 0, webaudio_graph_destination(graph), 0);
	for (index = 0; index < MANY; index++) {
		nodes[index] = constant_new(graph, 1.0f);
		if (error == 0)
			error = webaudio_connect(nodes[index], 0, join, 0);
	}
	render(graph, out);
	check(error == 0 && all_are(out[0], 10000.0f), "many: 10000 sources into one input");
	webaudio_graph_destroy(graph);
}

/* The thread that renders until told to stop. */
struct thread_work {
	struct webaudio_graph *graph;
	int stop;
};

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

/* Row 16: one thread renders while another makes, connects and releases. */
static void
check_threads(
	void)
{
	struct thread_work work;
	struct wb_thread thread;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	int round;
	int error;
	int failed;

	work.graph = graph_new(2);
	work.stop = 0;
	error = wb_thread_start("render", 256U * 1024U, thread_render, &work, &thread);
	check(error == 0, "16: the render thread starts");

	failed = 0;
	for (round = 0; round < ROUNDS; round++) {
		source = constant_new(work.graph, 0.001f);
		gain = gain_new(work.graph, 0.5f);
		error = webaudio_connect(source, 0, gain, 0);
		if (error != 0)
			failed++;
		error = webaudio_connect(gain, 0, webaudio_graph_destination(work.graph), 0);
		if (error != 0)
			failed++;
		set_value(gain, 0.25f);
		(void)webaudio_node_set_channels(gain, 2, WEBAUDIO_COUNT_MAX, WEBAUDIO_SPEAKERS);
		if ((round % 3) == 0)
			(void)webaudio_disconnect(gain, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
		(void)webaudio_graph_frame(work.graph);
		webaudio_node_release(gain);
		(void)webaudio_source_stop(source, 0.0);
		webaudio_node_release(source);
	}
	check(failed == 0, "16: 10000 rounds of changes while computing");

	portable_atomic_store(&work.stop, 1, PORTABLE_RELEASE);
	wb_thread_join(&thread);
	webaudio_graph_destroy(work.graph);
}
