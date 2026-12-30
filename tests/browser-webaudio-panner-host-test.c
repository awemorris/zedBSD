/*
 * Checks the Web Audio panner and the graph's listener.  Every expected value
 * is worked out by hand from the panning, distance and cone formulas of the
 * Web Audio specification.
 *   browser-webaudio-panner-host-test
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
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rate every graph of the test runs at. */
#define RATE		48000.0

/* The square root of a half: a signal placed in the middle. */
#define HALF		0.70710678118654752

/* The places of the listener's parameters. */
#define LISTENER_POSITION	0
#define LISTENER_FORWARD	3
#define LISTENER_UP		6

/* The places of the panner's parameters. */
#define PANNER_POSITION		0
#define PANNER_ORIENTATION	3

/*
 * A scene of the test: a graph with one source of channels (the first
 * carries 1, the second 2) through a panner and a probe to the destination.
 */
struct scene {
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *panner;
	struct webaudio_node *probe;
	float out[2][WEBAUDIO_QUANTUM];
};

/*
 * The allocations of the graph and the nodes left to succeed before the next
 * fails; -1 lets every one succeed.  Set by the memory check only.
 */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* The arc cosines the panner took. */
static int arc_cosines;

/* What the probe node saw of its input last. */
static uint32_t probe_channels;
static int probe_silent;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);
double webaudio_test_acos(double value);

static int allocation_allowed(void);
static void check(int ok, const char *what);
static void emit_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void probe_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void nan_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(void);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_node *emit_new(struct webaudio_graph *graph, uint32_t channels);
static void connect(struct webaudio_node *from, struct webaudio_node *to);
static void param_connect(struct webaudio_node *from, struct webaudio_node *to, uint32_t index);
static void write_value(struct webaudio_node *node, uint32_t index, float value);
static void write_three(struct webaudio_node *node, uint32_t first, float x, float y, float z);
static void scene_open(struct scene *scene, uint32_t channels);
static void scene_close(struct scene *scene);
static void scene_render(struct scene *scene);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static int near(float got, double wanted);
static int heard(const struct scene *scene, double left, double right);
static void set_space(struct webaudio_node *node, const struct webaudio_space *space);
static struct webaudio_space space_default(void);
static void check_parameters(void);
static void check_directions(void);
static void check_listener_turned(void);
static void check_stereo(void);
static void check_channels(void);
static void check_distances(void);
static void check_cone(void);
static void check_once(void);
static void check_frames(void);
static void check_listener_fed(void);
static void check_listener_loop(void);
static void check_listener_unread(void);
static void check_finite(void);
static void check_memory(void);

/* A source of channels carrying 1, 2 ... (as many as channel_count). */
static const struct webaudio_kind emit_kind = {
	"test-emit", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, emit_process, NULL, 0, 0
};

/* A node that records what reaches it. */
static const struct webaudio_kind probe_kind = {
	"test-probe", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, probe_process, NULL, 0, 0
};

/* A source of values that are not numbers. */
static const struct webaudio_kind nan_kind = {
	"test-nan", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, nan_process, NULL, 0, 0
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

	check_parameters();
	check_directions();
	check_listener_turned();
	check_stereo();
	check_channels();
	check_distances();
	check_cone();
	check_once();
	check_frames();
	check_listener_fed();
	check_listener_loop();
	check_listener_unread();
	check_finite();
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

/* Counts the panner's arc cosines. */
double
webaudio_test_acos(
	double value)
{
	arc_cosines++;
	return acos(value);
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

/* Records the input's channels and silence, and passes it on. */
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
	probe_channels = in->channels;
	probe_silent = in->silent;
	error = webaudio_bus_set(out, in->channels);
	if (error != 0)
		return;
	webaudio_bus_silence(out);
	webaudio_bus_add(out, in, WEBAUDIO_DISCRETE);
}

/* Puts values that are not numbers on one channel. */
static void
nan_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_bus *out;
	uint32_t frame;
	int error;

	(void)quantum;

	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, 1);
	if (error != 0)
		return;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		out->samples[frame] = NAN;
	out->silent = 0;
}

/* Makes a graph, ending the test where that fails. */
static struct webaudio_graph *
graph_new(
	void)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(RATE, 2, &graph);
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

/* Makes a source of that many channels. */
static struct webaudio_node *
emit_new(
	struct webaudio_graph *graph,
	uint32_t channels)
{
	struct webaudio_node *node;

	node = node_new(graph, &emit_kind);
	node->channel_count = channels;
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

/* Connects the first output of a node to a parameter of another. */
static void
param_connect(
	struct webaudio_node *from,
	struct webaudio_node *to,
	uint32_t index)
{
	int error;

	error = webaudio_param_connect(from, 0, webaudio_node_param(to, index));
	if (error != 0) {
		printf("FAIL param connect %d\n", error);
		exit(1);
	}
}

/* Sets a parameter of a node from now on. */
static void
write_value(
	struct webaudio_node *node,
	uint32_t index,
	float value)
{
	int error;

	error = webaudio_param_write(webaudio_node_param(node, index), value);
	if (error != 0) {
		printf("FAIL param write %d\n", error);
		exit(1);
	}
}

/* Sets three parameters of a node, a position or a direction. */
static void
write_three(
	struct webaudio_node *node,
	uint32_t first,
	float x,
	float y,
	float z)
{
	write_value(node, first, x);
	write_value(node, first + 1U, y);
	write_value(node, first + 2U, z);
}

/* Makes a graph with a source through a panner and a probe to its destination. */
static void
scene_open(
	struct scene *scene,
	uint32_t channels)
{
	scene->graph = graph_new();
	scene->source = emit_new(scene->graph, channels);
	scene->panner = node_new(scene->graph, &webaudio_kind_panner);
	scene->probe = node_new(scene->graph, &probe_kind);
	connect(scene->source, scene->panner);
	connect(scene->panner, scene->probe);
	connect(scene->probe, webaudio_graph_destination(scene->graph));
}

/* Frees a scene. */
static void
scene_close(
	struct scene *scene)
{
	webaudio_graph_destroy(scene->graph);
}

/* Renders one quantum of a scene into its arrays. */
static void
scene_render(
	struct scene *scene)
{
	render(scene->graph, scene->out);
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

/* Tells whether a sample is what it should be. */
static int
near(
	float got,
	double wanted)
{
	double off;

	off = fabs((double)got - wanted);
	return off < 1.0e-6;
}

/* Tells whether every frame of the last quantum carries these two values. */
static int
heard(
	const struct scene *scene,
	double left,
	double right)
{
	uint32_t frame;
	int ok;

	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		ok = near(scene->out[0][frame], left) && near(scene->out[1][frame], right);
		if (!ok) {
			printf("     got %.8f %.8f, wanted %.8f %.8f at frame %u\n", scene->out[0][frame], scene->out[1][frame], left, right, frame);
			return 0;
		}
	}
	return 1;
}

/* Gives a panner its distance and cone settings, ending the test where that fails. */
static void
set_space(
	struct webaudio_node *node,
	const struct webaudio_space *space)
{
	int error;

	error = webaudio_panner_set(node, space);
	if (error != 0) {
		printf("FAIL panner set %d\n", error);
		exit(1);
	}
}

/* The settings a new panner has. */
static struct webaudio_space
space_default(
	void)
{
	struct webaudio_space space;

	space.model = WEBAUDIO_DISTANCE_INVERSE;
	space.reference = 1.0;
	space.most = 10000.0;
	space.rolloff = 1.0;
	space.inner = 360.0;
	space.outer = 360.0;
	space.outer_gain = 0.0;
	return space;
}

/* 1, 2: the parameters, in their order, with their defaults; the listener is not counted. */
static void
check_parameters(
	void)
{
	static const float panner_values[6] = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
	static const float listener_values[9] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *panner;
	struct webaudio_node *listener;
	struct webaudio_param *param;
	struct webaudio_space space;
	uint32_t index;
	float value;
	int error;
	int ok;

	graph = graph_new();
	listener = webaudio_graph_listener(graph);
	check(listener != NULL && listener->input_count == 0 && listener->output_count == 0, "2: the graph has a listener with no inputs and no outputs");
	check(webaudio_graph_count(graph) == 1, "2: the listener is not counted");
	check(listener->kind->param_count == 9, "2: nine parameters of the listener");
	ok = 1;
	for (index = 0; index < 9 && index < listener->kind->param_count; index++) {
		param = webaudio_node_param(listener, index);
		value = webaudio_param_read(param);
		if (value != listener_values[index] || !param->info->each_frame || param->values[0] != listener_values[index] || param->values[127] != listener_values[index])
			ok = 0;
	}
	check(ok, "2: position, forward and up with their defaults, a value each frame, held before any computation");

	/* The listener is the graph's: releasing it does nothing. */
	webaudio_node_release(listener);
	check(webaudio_graph_listener(graph) == listener && webaudio_graph_count(graph) == 1, "2: a release of the listener does nothing");

	panner = node_new(graph, &webaudio_kind_panner);
	check(panner->kind->param_count == 6 && webaudio_graph_count(graph) == 2, "1: six parameters of a panner");
	ok = 1;
	for (index = 0; index < 6 && index < panner->kind->param_count; index++) {
		param = webaudio_node_param(panner, index);
		value = webaudio_param_read(param);
		if (value != panner_values[index] || !param->info->each_frame)
			ok = 0;
	}
	check(ok, "1: position and orientation with their defaults, a value each frame");

	space = space_default();
	error = webaudio_panner_set(panner, &space);
	check(error == 0, "1: a panner takes settings");
	error = webaudio_panner_set(webaudio_graph_destination(graph), &space);
	check(error == EINVAL, "1: another kind of node does not");
	webaudio_graph_destroy(graph);
}

/* Where a source is heard from, with the listener at the origin looking along -Z. */
static void
check_directions(
	void)
{
	static const float places[10][3] = {
		{ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 10.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 1.0f }, { -1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f },
		{ 1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }
	};
	static const double left[10] = {
		0.0, HALF, 0.0, 1.0,
		HALF, 0.27059805007309851, 0.65328148243818829, HALF,
		0.0, HALF
	};
	static const double right[10] = {
		1.0, HALF, 0.1, 0.0,
		HALF, 0.65328148243818829, 0.27059805007309851, HALF,
		HALF, HALF
	};
	static const char *const names[10] = {
		"example: at (1,0,0) only the right", "example: ahead both sides", "example: at (10,0,0) a tenth on the right", "at (-1,0,0) only the left",
		"behind is the middle", "behind to the right comes from 45 degrees right", "behind to the left from 45 degrees left", "straight above is the middle",
		"above and to the right is the right", "6: at the listener, the middle and no distance"
	};
	struct scene scene;
	uint32_t index;
	int ok;

	scene_open(&scene, 1);
	for (index = 0; index < 10; index++) {
		write_three(scene.panner, PANNER_POSITION, places[index][0], places[index][1], places[index][2]);
		scene_render(&scene);
		ok = heard(&scene, left[index], right[index]);
		check(ok, names[index]);
	}
	scene_close(&scene);
}

/* The listener's place and turn move what is heard. */
static void
check_listener_turned(
	void)
{
	struct scene scene;
	struct webaudio_node *listener;
	int ok;

	scene_open(&scene, 1);
	listener = webaudio_graph_listener(scene.graph);

	/* Looking along +X, the right is +Z. */
	write_three(listener, LISTENER_FORWARD, 1.0f, 0.0f, 0.0f);
	write_three(scene.panner, PANNER_POSITION, 0.0f, 0.0f, 1.0f);
	scene_render(&scene);
	ok = heard(&scene, 0.0, 1.0);
	check(ok, "a turned listener: +Z is on the right");
	write_three(scene.panner, PANNER_POSITION, 1.0f, 0.0f, 0.0f);
	scene_render(&scene);
	ok = heard(&scene, HALF, HALF);
	check(ok, "a turned listener: +X is ahead");

	/* Upside down the sides change over. */
	write_three(listener, LISTENER_FORWARD, 0.0f, 0.0f, -1.0f);
	write_three(listener, LISTENER_UP, 0.0f, -1.0f, 0.0f);
	scene_render(&scene);
	ok = heard(&scene, 1.0, 0.0);
	check(ok, "an upside down listener: +X is on the left");

	/* A moved listener. */
	write_three(listener, LISTENER_UP, 0.0f, 1.0f, 0.0f);
	write_three(listener, LISTENER_POSITION, 5.0f, 0.0f, 0.0f);
	write_three(scene.panner, PANNER_POSITION, 6.0f, 0.0f, 0.0f);
	scene_render(&scene);
	ok = heard(&scene, 0.0, 1.0);
	check(ok, "a moved listener: relative places count");

	/* Forward and up that do not span a plane: the middle. */
	write_three(listener, LISTENER_POSITION, 0.0f, 0.0f, 0.0f);
	write_three(listener, LISTENER_FORWARD, 0.0f, 1.0f, 0.0f);
	write_three(scene.panner, PANNER_POSITION, 1.0f, 0.0f, 0.0f);
	scene_render(&scene);
	ok = heard(&scene, HALF, HALF);
	check(ok, "forward along up: the middle");
	scene_close(&scene);
}

/* A stereo input keeps both sides and moves one toward the other. */
static void
check_stereo(
	void)
{
	static const float places[5][3] = {
		{ 0.0f, 0.0f, -1.0f }, { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, -1.0f }, { -1.0f, 0.0f, -1.0f }
	};
	static const double left[5] = { 1.0, 0.0, 3.0, 0.5, 1.7071067811865475 };
	static const double right[5] = { 2.0, 3.0, 0.0, 1.9142135623730950, 1.0 };
	static const char *const names[5] = {
		"stereo ahead stays as it is", "stereo on the right", "stereo on the left", "stereo 45 degrees right", "stereo 45 degrees left"
	};
	struct scene scene;
	uint32_t index;
	int ok;

	scene_open(&scene, 2);
	for (index = 0; index < 5; index++) {
		write_three(scene.panner, PANNER_POSITION, places[index][0], places[index][1], places[index][2]);
		scene_render(&scene);
		ok = heard(&scene, left[index], right[index]);
		check(ok, names[index]);
	}
	scene_close(&scene);
}

/* 3: two channels out, one of silence for silence in. */
static void
check_channels(
	void)
{
	struct scene scene;
	uint32_t channels;

	for (channels = 1; channels <= 2; channels++) {
		scene_open(&scene, channels);
		scene_render(&scene);
		check(probe_channels == 2 && !probe_silent, "3: two channels for a mono or a stereo input");
		webaudio_node_release(scene.source);
		scene_render(&scene);
		check(probe_channels == 1 && probe_silent, "3: one channel of silence for silence in");
		scene_close(&scene);
	}
}

/* 4: the three distance models. */
static void
check_distances(
	void)
{
	static const struct {
		enum webaudio_distance model;
		double reference;
		double most;
		double rolloff;
		float distance;
		double gain;
		const char *name;
	} cases[] = {
		{ WEBAUDIO_DISTANCE_LINEAR, 1.0, 10.0, 1.0, 5.5f, 0.5, "4: linear half way" },
		{ WEBAUDIO_DISTANCE_LINEAR, 1.0, 10.0, 1.0, 0.5f, 1.0, "4: linear under the reference" },
		{ WEBAUDIO_DISTANCE_LINEAR, 1.0, 10.0, 1.0, 20.0f, 0.0, "4: linear past the most" },
		{ WEBAUDIO_DISTANCE_LINEAR, 1.0, 10.0, 0.5, 10.0f, 0.5, "4: linear with rolloff" },
		{ WEBAUDIO_DISTANCE_LINEAR, 1.0, 10.0, 2.0, 5.5f, 0.5, "4: linear holds rolloff to 1" },
		{ WEBAUDIO_DISTANCE_LINEAR, 10.0, 1.0, 1.0, 5.5f, 0.5, "4: linear takes the smaller as the reference" },
		{ WEBAUDIO_DISTANCE_LINEAR, 5.0, 5.0, 0.25, 7.0f, 0.75, "4: linear with the reference the most" },
		{ WEBAUDIO_DISTANCE_INVERSE, 1.0, 10000.0, 1.0, 4.0f, 0.25, "4: inverse" },
		{ WEBAUDIO_DISTANCE_INVERSE, 1.0, 10000.0, 2.0, 4.0f, 0.14285714285714285, "4: inverse keeps rolloff over 1" },
		{ WEBAUDIO_DISTANCE_INVERSE, 2.0, 10000.0, 1.0, 4.0f, 0.5, "4: inverse with a reference" },
		{ WEBAUDIO_DISTANCE_INVERSE, 2.0, 10000.0, 1.0, 1.0f, 1.0, "4: inverse under the reference" },
		{ WEBAUDIO_DISTANCE_INVERSE, 1.0, 2.0, 1.0, 4.0f, 0.25, "4: inverse does not stop at the most" },
		{ WEBAUDIO_DISTANCE_INVERSE, 0.0, 10000.0, 1.0, 4.0f, 0.0, "4: inverse with no reference" },
		{ WEBAUDIO_DISTANCE_EXPONENTIAL, 1.0, 10000.0, 2.0, 4.0f, 0.0625, "4: exponential" },
		{ WEBAUDIO_DISTANCE_EXPONENTIAL, 2.0, 10000.0, 1.0, 8.0f, 0.25, "4: exponential with a reference" },
		{ WEBAUDIO_DISTANCE_EXPONENTIAL, 2.0, 10000.0, 1.0, 1.0f, 1.0, "4: exponential under the reference" },
		{ WEBAUDIO_DISTANCE_EXPONENTIAL, 1.0, 10000.0, 0.0, 4.0f, 1.0, "4: exponential with no rolloff" },
		{ WEBAUDIO_DISTANCE_EXPONENTIAL, 0.0, 10000.0, 1.0, 4.0f, 0.0, "4: exponential with no reference" }
	};
	struct scene scene;
	struct webaudio_space space;
	uint32_t index;
	int ok;

	scene_open(&scene, 1);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		space = space_default();
		space.model = cases[index].model;
		space.reference = cases[index].reference;
		space.most = cases[index].most;
		space.rolloff = cases[index].rolloff;
		set_space(scene.panner, &space);
		write_three(scene.panner, PANNER_POSITION, cases[index].distance, 0.0f, 0.0f);
		scene_render(&scene);
		ok = heard(&scene, 0.0, cases[index].gain);
		check(ok, cases[index].name);
	}
	scene_close(&scene);
}

/* 5: the cone turns down a source that does not face the listener. */
static void
check_cone(
	void)
{
	static const struct {
		double inner;
		double outer;
		float x;
		float y;
		double gain;
		const char *name;
	} cases[] = {
		{ 90.0, 180.0, -1.0f, 0.0f, 1.0, "5: facing the listener" },
		{ 90.0, 180.0, -0.70710678f, 0.70710678f, 1.0, "5: at the inner angle" },
		{ 90.0, 180.0, -0.38268343f, 0.92387953f, 0.6, "5: half way between the angles" },
		{ 90.0, 180.0, 0.0f, 1.0f, 0.2, "5: at the outer angle" },
		{ 90.0, 180.0, 1.0f, 0.0f, 0.2, "5: facing away" },
		{ -90.0, -180.0, -0.38268343f, 0.92387953f, 0.6, "5: the angles are taken without their signs" },
		{ 90.0, 180.0, 0.0f, 0.0f, 1.0, "5: no orientation" },
		{ 360.0, 360.0, 1.0f, 0.0f, 1.0, "5: both angles all round" },
		{ 360.0, 90.0, 1.0f, 0.0f, 1.0, "5: an inner angle all round" },
		{ 90.0, 90.0, 0.0f, 1.0f, 0.2, "5: the two angles the same" }
	};
	struct scene scene;
	struct webaudio_space space;
	uint32_t index;
	int ok;

	scene_open(&scene, 1);
	write_three(scene.panner, PANNER_POSITION, 1.0f, 0.0f, 0.0f);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		space = space_default();
		space.inner = cases[index].inner;
		space.outer = cases[index].outer;
		space.outer_gain = 0.2;
		set_space(scene.panner, &space);
		write_three(scene.panner, PANNER_ORIENTATION, cases[index].x, cases[index].y, 0.0f);
		scene_render(&scene);
		ok = heard(&scene, 0.0, cases[index].gain);
		check(ok, cases[index].name);
	}

	/* The cone and the distance together: a quarter for the distance, 0.6 for the cone. */
	space = space_default();
	space.inner = 90.0;
	space.outer = 180.0;
	space.outer_gain = 0.2;
	set_space(scene.panner, &space);
	write_three(scene.panner, PANNER_POSITION, 4.0f, 0.0f, 0.0f);
	write_three(scene.panner, PANNER_ORIENTATION, -0.38268343f, 0.92387953f, 0.0f);
	scene_render(&scene);
	ok = heard(&scene, 0.0, 0.15);
	check(ok, "5: the distance and the cone multiply");
	scene_close(&scene);
}

/* 7: with every parameter still, the direction is worked out only after a change. */
static void
check_once(
	void)
{
	struct scene scene;
	struct webaudio_space space;
	int ok;

	scene_open(&scene, 1);
	write_three(scene.panner, PANNER_POSITION, 1.0f, 0.0f, 0.0f);
	arc_cosines = 0;
	scene_render(&scene);
	ok = arc_cosines == 1;
	scene_render(&scene);
	scene_render(&scene);
	check(ok && arc_cosines == 1, "7: worked out once for values that stay");
	ok = heard(&scene, 0.0, 1.0);
	check(ok, "7: and kept");

	write_value(scene.panner, PANNER_POSITION, -1.0f);
	arc_cosines = 0;
	scene_render(&scene);
	scene_render(&scene);
	ok = heard(&scene, 1.0, 0.0);
	check(arc_cosines == 1 && ok, "7: again after a change of the panner's value");

	space = space_default();
	space.rolloff = 0.0;
	space.reference = 2.0;
	set_space(scene.panner, &space);
	arc_cosines = 0;
	scene_render(&scene);
	scene_render(&scene);
	check(arc_cosines == 1, "7: again after a change of the settings");

	write_value(webaudio_graph_listener(scene.graph), LISTENER_POSITION, -2.0f);
	arc_cosines = 0;
	scene_render(&scene);
	scene_render(&scene);
	ok = heard(&scene, 0.0, 1.0);
	check(arc_cosines == 1 && ok, "7: again after a change of the listener's value");
	scene_close(&scene);
}

/* 1, 8: a value that changes is followed frame by frame. */
static void
check_frames(
	void)
{
	struct scene scene;
	struct webaudio_param *param;
	struct webaudio_node *listener;
	int which;
	int error;
	int ok;

	for (which = 0; which < 2; which++) {
		/* The source moves from left to right, or the listener from right to left. */
		scene_open(&scene, 1);
		write_three(scene.panner, PANNER_POSITION, 0.0f, 0.0f, -1.0f);
		listener = webaudio_graph_listener(scene.graph);
		param = webaudio_node_param(scene.panner, PANNER_POSITION);
		if (which == 1)
			param = webaudio_node_param(listener, LISTENER_POSITION);
		if (which == 0) {
			error = webaudio_param_set(param, -1.0f, 0.0);
			if (error == 0)
				error = webaudio_param_linear(param, 1.0f, 128.0 / RATE);
		} else {
			error = webaudio_param_set(param, 1.0f, 0.0);
			if (error == 0)
				error = webaudio_param_linear(param, -1.0f, 128.0 / RATE);
		}
		check(error == 0, "8: a ramp scheduled");

		arc_cosines = 0;
		scene_render(&scene);
		check(arc_cosines == 128, "8: worked out each frame");
		ok = near(scene.out[0][0], 0.65328148243818829) && near(scene.out[1][0], 0.27059805007309851);
		check(ok, "8: 45 degrees left at the first frame");
		ok = near(scene.out[0][32], 0.76084521303612304) && near(scene.out[1][32], 0.47022820183397851);
		check(ok, "8: nearer and turned at a quarter of the way");
		ok = near(scene.out[0][64], HALF) && near(scene.out[1][64], HALF);
		check(ok, "8: ahead half way");
		scene_close(&scene);
	}
}

/* 9: what feeds a listener parameter is heard by every panner in the same quantum. */
static void
check_listener_fed(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *listener;
	struct webaudio_node *panner[2];
	struct webaudio_node *source;
	struct webaudio_node *constant;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t index;
	int error;

	graph = graph_new();
	listener = webaudio_graph_listener(graph);
	source = emit_new(graph, 1);
	for (index = 0; index < 2; index++) {
		panner[index] = node_new(graph, &webaudio_kind_panner);
		connect(source, panner[index]);
		connect(panner[index], webaudio_graph_destination(graph));
	}

	/* A constant of 1 puts the listener at (1,0,0): both panners' sources are on its left. */
	constant = node_new(graph, &webaudio_kind_constant);
	write_value(constant, 0, 1.0f);
	param_connect(constant, listener, LISTENER_POSITION);
	error = webaudio_source_start(constant, 0.0);
	check(error == 0, "9: a constant into the listener's position");
	render(graph, out);
	check(near(out[0][0], 2.0) && near(out[1][0], 0.0), "9: both panners hear it in the same quantum");
	check(near(out[0][127], 2.0) && near(out[1][127], 0.0), "9: at every frame");

	/* Without it the listener is back at the origin, where the panners are. */
	error = webaudio_source_stop(constant, 0.0);
	webaudio_node_release(constant);
	render(graph, out);
	render(graph, out);
	check(error == 0 && near(out[0][0], 2.0 * HALF) && near(out[1][0], 2.0 * HALF), "9: and the listener is back once it goes");
	webaudio_graph_destroy(graph);
}

/* 10: a panner into the listener's parameters makes a cycle with no delay. */
static void
check_listener_loop(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *listener;
	struct webaudio_node *looped;
	struct webaudio_node *outside;
	struct webaudio_node *gain;
	struct webaudio_node *source;
	struct webaudio_node *constant;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t round;
	uint32_t frame;
	uint32_t quantum;
	int fed;
	int error;
	int ok;

	for (fed = 0; fed < 2; fed++) {
		graph = graph_new();
		listener = webaudio_graph_listener(graph);
		source = emit_new(graph, 1);
		looped = node_new(graph, &webaudio_kind_panner);
		outside = node_new(graph, &webaudio_kind_panner);
		connect(source, looped);
		connect(source, outside);
		connect(looped, webaudio_graph_destination(graph));
		connect(outside, webaudio_graph_destination(graph));
		if (!fed)
			write_value(outside, PANNER_POSITION, 1.0f);
		if (fed) {
			/* The listener is computed at (1,0,0) before the loop is made. */
			constant = node_new(graph, &webaudio_kind_constant);
			write_value(constant, 0, 1.0f);
			param_connect(constant, listener, LISTENER_POSITION);
			error = webaudio_source_start(constant, 0.0);
			check(error == 0, "10: a constant into the listener");
			render(graph, out);
		}

		gain = node_new(graph, &webaudio_kind_gain);
		connect(looped, gain);
		param_connect(gain, listener, LISTENER_POSITION);
		ok = 1;
		for (quantum = 0; quantum < 4; quantum++) {
			render(graph, out);
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
				/* The looped panner is silent; the other one reads the listener as it was. */
				if (!fed && !(near(out[0][frame], 0.0) && near(out[1][frame], 1.0)))
					ok = 0;
				if (fed && !(near(out[0][frame], 1.0) && near(out[1][frame], 0.0)))
					ok = 0;
				for (round = 0; round < 2; round++) {
					if (!isfinite(out[round][frame]))
						ok = 0;
				}
			}
		}
		if (fed) {
			check(ok, "10: the loop is silent and the listener keeps what it last computed");
		} else {
			check(ok, "10: the loop is silent and the listener is at its defaults");
		}
		check(looped->muted && gain->muted && listener->muted && !outside->muted, "10: the panner, the gain and the listener are on the cycle");
		webaudio_graph_destroy(graph);
	}
}

/* 11: a listener nobody reads is not computed, and keeps no panner. */
static void
check_listener_unread(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *listener;
	struct webaudio_node *panner;
	struct webaudio_node *source;
	struct webaudio_node *constant;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	graph = graph_new();
	listener = webaudio_graph_listener(graph);
	constant = node_new(graph, &webaudio_kind_constant);
	param_connect(constant, listener, LISTENER_POSITION);
	error = webaudio_source_start(constant, 0.0);
	check(error == 0, "11: a constant into the listener");
	render(graph, out);
	render(graph, out);
	check(listener->params[0].computed == 0, "11: not computed with no panner");

	panner = node_new(graph, &webaudio_kind_panner);
	connect(panner, webaudio_graph_destination(graph));
	render(graph, out);
	check(listener->params[0].computed == webaudio_graph_frame(graph), "11: computed for a panner");

	/* The panner goes with its source; the listener does not keep it. */
	source = emit_new(graph, 1);
	connect(source, panner);
	render(graph, out);
	error = webaudio_source_stop(constant, 0.0);
	webaudio_node_release(constant);
	webaudio_node_release(panner);
	webaudio_node_release(source);
	render(graph, out);
	render(graph, out);
	check(error == 0 && webaudio_graph_count(graph) == 1, "11: a discarded panner goes");
	webaudio_graph_destroy(graph);
}

/* 12: every setting gives finite sound no louder than the input. */
static void
check_finite(
	void)
{
	static const double references[5] = { 0.0, 1.0e-300, 1.0, 5.0, 1.0e308 };
	static const double mosts[4] = { 1.0e-300, 5.0, 10000.0, 1.0e308 };
	static const double rolloffs[3] = { 0.0, 1.0, 1.0e308 };
	static const float places[4][3] = {
		{ 0.0f, 0.0f, 0.0f }, { 5.0f, 0.0f, 0.0f }, { FLT_MAX, -FLT_MAX, FLT_MAX }, { -FLT_MAX, 0.0f, 0.0f }
	};
	struct scene scene;
	struct webaudio_space space;
	struct webaudio_node *nan;
	uint32_t model;
	uint32_t reference;
	uint32_t most;
	uint32_t rolloff;
	uint32_t place;
	uint32_t frame;
	uint32_t listening;
	int bad;

	scene_open(&scene, 1);
	bad = 0;
	for (listening = 0; listening < 3; listening++) {
		/* The listener where it starts, huge, or with no direction at all. */
		if (listening == 1) {
			write_three(webaudio_graph_listener(scene.graph), LISTENER_POSITION, -FLT_MAX, FLT_MAX, -FLT_MAX);
			write_three(webaudio_graph_listener(scene.graph), LISTENER_FORWARD, FLT_MAX, FLT_MAX, FLT_MAX);
			write_three(webaudio_graph_listener(scene.graph), LISTENER_UP, -FLT_MAX, FLT_MAX, 0.0f);
		}
		if (listening == 2) {
			write_three(webaudio_graph_listener(scene.graph), LISTENER_FORWARD, 0.0f, 0.0f, 0.0f);
			write_three(webaudio_graph_listener(scene.graph), LISTENER_UP, 0.0f, 0.0f, 0.0f);
		}
		write_three(scene.panner, PANNER_ORIENTATION, FLT_MAX, FLT_MAX, -FLT_MAX);
		for (model = 0; model < 3; model++) {
			for (reference = 0; reference < 5; reference++) {
				for (most = 0; most < 4; most++) {
					for (rolloff = 0; rolloff < 3; rolloff++) {
						for (place = 0; place < 4; place++) {
							space = space_default();
							space.model = (enum webaudio_distance)model;
							space.reference = references[reference];
							space.most = mosts[most];
							space.rolloff = rolloffs[rolloff];
							space.inner = 0.5;
							space.outer = 270.0;
							space.outer_gain = 0.5;
							set_space(scene.panner, &space);
							write_three(scene.panner, PANNER_POSITION, places[place][0], places[place][1], places[place][2]);
							scene_render(&scene);
							for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
								if (!isfinite(scene.out[0][frame]) || !isfinite(scene.out[1][frame]))
									bad = 1;
								if (fabsf(scene.out[0][frame]) > 1.001f || fabsf(scene.out[1][frame]) > 1.001f)
									bad = 1;
							}
						}
					}
				}
			}
		}
	}
	check(!bad, "12: every setting gives finite sound no louder than the input");

	/* A value that is not a number from a connection. */
	nan = node_new(scene.graph, &nan_kind);
	param_connect(nan, scene.panner, PANNER_POSITION);
	scene_render(&scene);
	check(isfinite(scene.out[0][0]) && isfinite(scene.out[1][0]), "12: a value that is not a number is not passed on");
	scene_close(&scene);
}

/* A graph with its listener is made whole or not at all, and so is a panner. */
static void
check_memory(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *made;
	int refused;
	int created;
	int error;
	int at;

	refused = 0;
	created = 0;
	for (at = 0; at < 48; at++) {
		allocations_left = at;
		error = webaudio_graph_create(RATE, 2, &graph);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
			webaudio_graph_destroy(graph);
		}
	}
	check(refused > 0 && created > 0 && refused + created == 48, "a graph is made whole or ENOMEM");

	graph = graph_new();
	refused = 0;
	created = 0;
	for (at = 0; at < 32; at++) {
		allocations_left = at;
		error = webaudio_node_create(graph, &webaudio_kind_panner, &made);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			created++;
			webaudio_node_release(made);
		}
	}
	check(refused > 0 && created > 0 && refused + created == 32, "a panner is made whole or ENOMEM");
	check(webaudio_graph_count(graph) == 1, "and leaves nothing");
	webaudio_graph_destroy(graph);
}
