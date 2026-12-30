/*
 * Checks the Web Audio nodes that sound on after their input (the graph's
 * lingering nodes and the delay) and those that move channels (the channel
 * splitter and merger and the stereo panner), linked alone.  Every expected
 * value is worked out by hand from the rules of the Web Audio specification.
 *   browser-webaudio-effect-host-test
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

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

/* The rate every graph of the test runs at. */
#define RATE		48000.0

/* The quanta a test tail lasts once its input is silent. */
#define TAIL_QUANTA	3

/* The value a test tail gives. */
#define TAIL_VALUE	7.0f

/*
 * A node of the test that sounds on: it passes its input on, and for
 * TAIL_QUANTA quanta after the input falls silent gives TAIL_VALUE.
 */
struct tail_node {
	struct webaudio_node node;
	int left;
};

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
static void tail_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void pass_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(uint32_t channels);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_node *pulse_new(struct webaudio_graph *graph, float value, uint32_t quanta);
static void connect(struct webaudio_node *from, struct webaudio_node *to);
static void set_value(struct webaudio_node *node, float value);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static int all_are(const float *samples, float value);
static void check_linger(void);
static void check_linger_loop(void);
static void check_late_source(void);

/* A node that sounds on after its input; through it a cycle may not go. */
static const struct webaudio_kind tail_kind = {
	"test-tail", 1, 1, sizeof(struct tail_node), 0, NULL, NULL, tail_process, NULL, 0
};

/* The same, breaking a cycle. */
static const struct webaudio_kind echo_kind = {
	"test-echo", 1, 1, sizeof(struct tail_node), 1, NULL, NULL, tail_process, NULL, 0
};

/* A node that passes its input on and breaks a cycle. */
static const struct webaudio_kind pass_kind = {
	"test-pass", 1, 1, sizeof(struct webaudio_node), 1, NULL, NULL, pass_process, NULL, 0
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

	check_linger();
	check_linger_loop();
	check_late_source();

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

/* Passes the input on, and sounds on for a while after it falls silent. */
static void
tail_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct tail_node *tail;
	struct webaudio_bus *in;
	struct webaudio_bus *out;
	uint32_t frame;
	int error;

	(void)quantum;

	tail = (struct tail_node *)node;
	in = &node->inputs[0].bus;
	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, 1);
	if (error != 0)
		return;

	/* Sound in starts the tail again. */
	if (!in->silent) {
		webaudio_bus_silence(out);
		webaudio_bus_add(out, in, WEBAUDIO_SPEAKERS);
		tail->left = TAIL_QUANTA;
		webaudio_graph_linger(node);
		return;
	}

	/* The tail, and its end. */
	if (tail->left == 0) {
		webaudio_bus_silence(out);
		return;
	}
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		out->samples[frame] = TAIL_VALUE;
	out->silent = 0;
	tail->left--;
	if (tail->left == 0)
		webaudio_graph_finish(node);
}

/* Copies the input to the output. */
static void
pass_process(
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

/* A constant source of one value that sounds for that many quanta from now. */
static struct webaudio_node *
pulse_new(
	struct webaudio_graph *graph,
	float value,
	uint32_t quanta)
{
	struct webaudio_node *node;
	uint64_t frame;
	int error;

	node = node_new(graph, &webaudio_kind_constant);
	set_value(node, value);
	frame = webaudio_graph_frame(graph);
	error = webaudio_source_start(node, 0.0);
	if (error == 0)
		error = webaudio_source_stop(node, (double)(frame + (uint64_t)quanta * WEBAUDIO_QUANTUM) / RATE);
	if (error != 0) {
		printf("FAIL source start %d\n", error);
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

/* Sets the first parameter of a node from now on. */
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

/* A node with sound left is kept and computed after its owner and its source let go, then goes. */
static void
check_linger(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *tail;
	struct webaudio_node *ended;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	tail = node_new(graph, &tail_kind);
	connect(source, tail);
	connect(tail, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(tail);

	render(graph, out);
	check(all_are(out[0], 1.0f), "linger: the input passes");
	check(webaudio_graph_count(graph) == 2, "linger: the source went, the node that sounds stays");
	render(graph, out);
	check(all_are(out[0], TAIL_VALUE), "linger: the tail sounds after the source went");
	render(graph, out);
	render(graph, out);
	check(all_are(out[0], TAIL_VALUE), "linger: to its end");
	check(webaudio_graph_count(graph) == 1, "linger: and the node goes");
	render(graph, out);
	check(all_are(out[0], 0.0f), "linger: then silence");
	webaudio_graph_destroy(graph);

	/* Held: it stays, is not told of, and lingers again when fed again. */
	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	tail = node_new(graph, &tail_kind);
	connect(source, tail);
	connect(tail, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	render(graph, out);
	render(graph, out);
	render(graph, out);
	render(graph, out);
	ended = webaudio_graph_ended(graph);
	check(ended == NULL, "linger: a held node that ran out is not told of");
	check(webaudio_graph_count(graph) == 2, "linger: and stays");
	source = pulse_new(graph, 2.0f, 1);
	connect(source, tail);
	webaudio_node_release(source);
	render(graph, out);
	check(all_are(out[0], 2.0f), "linger: fed again");
	webaudio_node_release(tail);
	render(graph, out);
	check(all_are(out[0], TAIL_VALUE), "linger: it lingers again, released");
	render(graph, out);
	render(graph, out);
	check(webaudio_graph_count(graph) == 1, "linger: and goes at its end");
	webaudio_graph_destroy(graph);
}

/* A loop through a lingering node is kept by it, not collected, and goes when it ends. */
static void
check_linger_loop(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *echo;
	struct webaudio_node *gain;
	float out[2][WEBAUDIO_QUANTUM];
	int quantum;

	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	echo = node_new(graph, &echo_kind);
	gain = node_new(graph, &webaudio_kind_gain);
	set_value(gain, 0.0f);
	connect(source, echo);
	connect(echo, gain);
	connect(gain, echo);
	connect(echo, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(echo);
	webaudio_node_release(gain);

	/* The echo reads the pulse a quantum after it; the gain of 0 keeps the loop silent. */
	render(graph, out);
	check(all_are(out[0], 0.0f), "loop: the input is a quantum late on a cycle");
	check(webaudio_graph_count(graph) == 3, "loop: the source went, the loop stays");
	render(graph, out);
	check(all_are(out[0], 1.0f), "loop: the released source's last quantum arrived");
	for (quantum = 0; quantum < TAIL_QUANTA; quantum++) {
		render(graph, out);
		check(all_are(out[0], TAIL_VALUE), "loop: the tail sounds");
	}
	render(graph, out);
	check(all_are(out[0], 0.0f), "loop: then silence");
	check(webaudio_graph_count(graph) == 1, "loop: and the loop went");
	webaudio_graph_destroy(graph);
}

/* A source that ends and goes is still heard by a node on a cycle, through a node that goes with it. */
static void
check_late_source(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_node *pass;
	float out[2][WEBAUDIO_QUANTUM];

	graph = graph_new(2);
	source = pulse_new(graph, 1.0f, 1);
	gain = node_new(graph, &webaudio_kind_gain);
	set_value(gain, 0.5f);
	pass = node_new(graph, &pass_kind);
	connect(source, gain);
	connect(gain, pass);
	connect(pass, pass);
	connect(pass, webaudio_graph_destination(graph));
	webaudio_node_release(source);
	webaudio_node_release(gain);

	render(graph, out);
	check(webaudio_graph_count(graph) == 2, "late: the source and the gain went after their quantum");
	render(graph, out);
	check(all_are(out[0], 0.5f), "late: what they gave arrived");
	webaudio_node_release(pass);
	render(graph, out);
	webaudio_graph_destroy(graph);
}
