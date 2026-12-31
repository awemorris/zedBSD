/*
 * Checks the Web Audio parameters (webaudio/param.c) inside a graph
 * (webaudio/graph.c, webaudio/bus.c): the schedule of changes, what it gives
 * at every frame, the value a script reads, k-rate, connected nodes, the
 * range and failed allocations.  Every expected value is worked out from the
 * formulas of the Web Audio specification.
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

/* The most quanta one scenario renders. */
#define QUANTA_MAX	8

/* The frames they make. */
#define FRAMES_MAX	(QUANTA_MAX * WEBAUDIO_QUANTUM)

/* The tolerances: ramps and curves, and the approach of a target. */
#define EXACT		1e-6
#define NEAR		1e-5

/* The allocations of the graph and the parameters left to succeed; -1 for all. */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* The last answer of the tap node's compute: 1 when the quantum was one value. */
static int tap_constant;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static int allocation_allowed(void);
static void check(int ok, const char *what);
static void check_rate(double rate, const char *what, int ok);
static void tap_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void emit_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(double rate);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_param *tap_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static void render(struct webaudio_graph *graph, float *out, uint32_t quanta);
static int matches(const float *out, uint32_t first, uint32_t last, double rate, double (*expected)(double x), double tolerance);
static int flat(const float *out, uint32_t first, uint32_t last, double value);
static double scenario_set(double x);
static double scenario_linear(double x);
static double scenario_exponential(double x);
static double scenario_hold_zero(double x);
static double scenario_target(double x);
static double scenario_curve(double x);
static void check_defaults(void);
static void check_set(double rate);
static void check_linear(double rate);
static void check_exponential(double rate);
static void check_target(double rate);
static void check_curve(double rate);
static void check_without_prior(void);
static void check_target_then_ramp(void);
static void check_same_time(void);
static void check_cancel(void);
static void check_hold(void);
static void check_read_write(void);
static void check_unheard(void);
static void check_k_rate(void);
static void check_inputs(void);
static void check_range(void);
static void check_constant_flag(void);
static void check_pruning(void);
static void check_memory(void);

/* The unit times of the scenarios at the rate of the one running. */
static double rate_now;
static double block;		/* one quantum in seconds */
static double mid;		/* half a quantum */
static double odd;		/* a time between two frames */

/* The parameters of the tap node: a value wide enough for any scenario. */
static const struct webaudio_param_info tap_params[] = {
	{ "p", 0.5f, -1000.0f, 1000.0f, 1 }
};

/* The parameters of the narrow tap node, for the range check. */
static const struct webaudio_param_info narrow_params[] = {
	{ "p", 2.0f, 0.0f, 10.0f, 1 }
};

/* A source that gives its one parameter. */
static const struct webaudio_kind tap_kind = {
	"test-tap", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, tap_process, tap_params, 1, 0
};

/* The same with a narrow range. */
static const struct webaudio_kind narrow_kind = {
	"test-narrow", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, tap_process, narrow_params, 1, 0
};

/* A source of channels carrying 1, 2, 3 ... (as many as channel_count). */
static const struct webaudio_kind emit_kind = {
	"test-emit", 0, 1, sizeof(struct webaudio_node), 0, NULL, NULL, emit_process, NULL, 0, 0
};

/*
 * Runs every check.
 */
int
main(
	void)
{
	static const double rates[] = { 100.0, 44100.0, 48000.0 };
	uint32_t index;
	int error;

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	check_defaults();
	for (index = 0; index < 3; index++) {
		check_set(rates[index]);
		check_linear(rates[index]);
		check_exponential(rates[index]);
		check_target(rates[index]);
		check_curve(rates[index]);
	}
	check_without_prior();
	check_target_then_ramp();
	check_same_time();
	check_cancel();
	check_hold();
	check_read_write();
	check_unheard();
	check_k_rate();
	check_inputs();
	check_range();
	check_constant_flag();
	check_pruning();
	check_memory();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for the graph and parameters unless a failure was asked. */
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

/* Allocates zeroed memory unless a failure was asked. */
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

/* Grows memory unless a failure was asked. */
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

/* Prints one check of a scenario run at a rate. */
static void
check_rate(
	double rate,
	const char *what,
	int ok)
{
	char line[128];

	(void)snprintf(line, sizeof(line), "%s (rate %.0f)", what, rate);
	check(ok, line);
}

/* Gives the parameter as a mono signal. */
static void
tap_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_param *param;
	struct webaudio_bus *out;
	uint32_t frame;
	int error;

	param = &node->params[0];
	tap_constant = webaudio_param_compute(param, quantum);
	out = &node->outputs[0].bus;
	error = webaudio_bus_set(out, 1);
	if (error != 0)
		return;
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (tap_constant) {
			out->samples[frame] = param->values[0];
		} else {
			out->samples[frame] = param->values[frame];
		}
	}
	out->silent = 0;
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

/* Makes a mono graph at a rate and sets the unit times of the scenarios. */
static struct webaudio_graph *
graph_new(
	double rate)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(rate, 1, &graph);
	if (error != 0) {
		printf("FAIL graph create %d\n", error);
		exit(1);
	}
	rate_now = rate;
	block = (double)WEBAUDIO_QUANTUM / rate;
	mid = 64.0 / rate;
	odd = 200.5 / rate;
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

/* Makes a tap connected to the destination and gives its parameter. */
static struct webaudio_param *
tap_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind)
{
	struct webaudio_node *node;
	int error;

	node = node_new(graph, kind);
	error = webaudio_connect(node, 0, webaudio_graph_destination(graph), 0);
	if (error != 0) {
		printf("FAIL connect %d\n", error);
		exit(1);
	}
	return webaudio_node_param(node, 0);
}

/* Renders quanta one after another into out. */
static void
render(
	struct webaudio_graph *graph,
	float *out,
	uint32_t quanta)
{
	float *channels[1];
	uint32_t index;

	for (index = 0; index < quanta; index++) {
		channels[0] = out + index * WEBAUDIO_QUANTUM;
		webaudio_graph_render(graph, channels);
	}
}

/* Tells whether the frames first to last hold the expected values of their times. */
static int
matches(
	const float *out,
	uint32_t first,
	uint32_t last,
	double rate,
	double (*expected)(double x),
	double tolerance)
{
	uint32_t frame;
	double want;
	double difference;
	double scale;

	for (frame = first; frame < last; frame++) {
		want = expected((double)frame / rate);
		difference = fabs((double)out[frame] - want);
		scale = fabs(want);
		if (scale < 1.0)
			scale = 1.0;
		if (difference > tolerance * scale) {
			printf("     frame %u: %.9f, expected %.9f\n", frame, (double)out[frame], want);
			return 0;
		}
	}
	return 1;
}

/* Tells whether the frames first to last all hold value. */
static int
flat(
	const float *out,
	uint32_t first,
	uint32_t last,
	double value)
{
	uint32_t frame;
	double difference;

	for (frame = first; frame < last; frame++) {
		difference = fabs((double)out[frame] - value);
		if (difference > NEAR) {
			printf("     frame %u: %.9f, expected %.9f\n", frame, (double)out[frame], value);
			return 0;
		}
	}
	return 1;
}

/* 0.5 until the middle of the first quantum, then 2, 3 at the next, 4 between frames. */
static double
scenario_set(
	double x)
{
	if (x >= odd)
		return 4.0;
	if (x >= block)
		return 3.0;
	if (x >= mid)
		return 2.0;
	return 0.5;
}

/* 0.25 at mid, then a line to 2 at odd, then 2. */
static double
scenario_linear(
	double x)
{
	if (x >= odd)
		return 2.0;
	if (x >= mid)
		return 0.25 + (2.0 - 0.25) * (x - mid) / (odd - mid);
	return 0.5;
}

/* 1 at mid, then an exponential to 8 at three quanta, then 8. */
static double
scenario_exponential(
	double x)
{
	double end;

	end = 3.0 * block;
	if (x >= end)
		return 8.0;
	if (x >= mid)
		return 1.0 * pow(8.0 / 1.0, (x - mid) / (end - mid));
	return 0.5;
}

/* An exponential from 0, or across signs, holds until its time and then jumps. */
static double
scenario_hold_zero(
	double x)
{
	if (x >= 2.0 * block)
		return 3.0;
	if (x >= mid)
		return 0.0;
	return 0.5;
}

/* 1 until mid, then an approach to 0 with a constant of a quarter quantum, then 0.7 at three quanta. */
static double
scenario_target(
	double x)
{
	if (x >= 3.0 * block)
		return 0.7;
	if (x >= mid)
		return 0.0 + (1.0 - 0.0) * exp(-(x - mid) / (0.25 * block));
	return 0.5;
}

/* Five points stretched over two and a half quanta from mid. */
static double
scenario_curve(
	double x)
{
	static const double points[] = { 0.0, 1.0, -1.0, 0.5, 2.0 };
	double span;
	double place;
	int k;

	span = 2.5 * block;
	if (x < mid)
		return 0.5;
	if (x >= mid + span)
		return points[4];
	place = 4.0 * (x - mid) / span;
	k = (int)floor(place);
	if (k >= 4)
		return points[4];
	return points[k] + (points[k + 1] - points[k]) * (place - (double)k);
}

/* Row 1: no schedule is the default value. */
static void
check_defaults(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	float read;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	read = webaudio_param_read(param);
	check(read == 0.5f, "1: the default before computing");
	render(graph, out, 2);
	read = webaudio_param_read(param);
	check(flat(out, 0, 256, 0.5) && read == 0.5f, "1: no schedule gives the default");
	webaudio_graph_destroy(graph);
}

/* Row 2: set takes effect at the first frame at or after its time. */
static void
check_set(
	double rate)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];

	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 4.0f, odd);
	(void)webaudio_param_set(param, 2.0f, mid);
	(void)webaudio_param_set(param, 3.0f, block);
	render(graph, out, 3);
	check_rate(rate, "2: set at mid, boundary and between frames", matches(out, 0, 384, rate, scenario_set, EXACT));
	webaudio_graph_destroy(graph);
}

/* Row 3: a linear ramp, and the example at a rate of 100. */
static void
check_linear(
	double rate)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];

	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 0.25f, mid);
	(void)webaudio_param_linear(param, 2.0f, odd);
	render(graph, out, 3);
	check_rate(rate, "3: a linear ramp", matches(out, 0, 384, rate, scenario_linear, EXACT));
	webaudio_graph_destroy(graph);

	/* The example of the description: set 1 at 0, linear to 0 at 1 second. */
	if (rate != 100.0)
		return;
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_linear(param, 0.0f, 1.0);
	render(graph, out, 2);
	check(fabs(out[0] - 1.0) < EXACT && fabs(out[50] - 0.5) < EXACT && fabs(out[99] - 0.01) < EXACT && out[100] == 0.0f && out[200] == 0.0f,
	    "3: the example at rate 100");
	webaudio_graph_destroy(graph);
}

/* Row 4: exponential ramps, the held cases and the refused 0. */
static void
check_exponential(
	double rate)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	int error;

	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, mid);
	(void)webaudio_param_exponential(param, 8.0f, 3.0 * block);
	error = webaudio_param_exponential(param, 0.0f, 4.0 * block);
	check_rate(rate, "4: a value of 0 is ERANGE", error == ERANGE);
	render(graph, out, 4);
	check_rate(rate, "4: an exponential ramp", matches(out, 0, 512, rate, scenario_exponential, EXACT));
	webaudio_graph_destroy(graph);

	/* From 0 the value holds and then jumps. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 0.0f, mid);
	(void)webaudio_param_exponential(param, 3.0f, 2.0 * block);
	render(graph, out, 3);
	check_rate(rate, "4: from 0 holds until its time", matches(out, 0, 384, rate, scenario_hold_zero, EXACT));
	webaudio_graph_destroy(graph);

	/* Across signs the same. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, -1.0f, 0.0);
	(void)webaudio_param_exponential(param, 1.0f, 2.0 * block);
	render(graph, out, 3);
	check_rate(rate, "4: across signs holds until its time", flat(out, 0, 256, -1.0) && flat(out, 256, 384, 1.0));
	webaudio_graph_destroy(graph);
}

/* Row 5: an approach to a target, its constant of 0 and its end at the next change. */
static void
check_target(
	double rate)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];

	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 0.5f, 0.0);
	(void)webaudio_param_set(param, 1.0f, mid);
	(void)webaudio_param_target(param, 0.0f, mid, 0.25 * block);
	(void)webaudio_param_set(param, 0.7f, 3.0 * block);
	render(graph, out, 4);
	check_rate(rate, "5: an approach to a target until the next change", matches(out, 0, 512, rate, scenario_target, NEAR));
	webaudio_graph_destroy(graph);

	/* A constant of 0 jumps at its time. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_target(param, 5.0f, mid, 0.0);
	render(graph, out, 2);
	check_rate(rate, "5: a constant of 0 jumps", flat(out, 0, 64, 0.5) && flat(out, 64, 256, 5.0));
	webaudio_graph_destroy(graph);
}

/* Row 6: a curve of points, and what may not overlap it. */
static void
check_curve(
	double rate)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	static const float points[] = { 0.0f, 1.0f, -1.0f, 0.5f, 2.0f };
	float out[FRAMES_MAX];
	double span;
	int inside;
	int at_start;
	int at_end;
	int curve_inside;
	int over;
	int few;
	int empty;

	graph = graph_new(rate);
	span = 2.5 * block;
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_curve(param, points, 5, mid, span);
	inside = webaudio_param_set(param, 1.0f, mid + span / 2.0);
	at_start = webaudio_param_linear(param, 1.0f, mid);
	curve_inside = webaudio_param_curve(param, points, 5, mid + span / 2.0, span);
	render(graph, out, 4);
	check_rate(rate, "6: a curve and its last value", matches(out, 0, 512, rate, scenario_curve, EXACT));
	at_end = webaudio_param_set(param, 2.0f, mid + span);
	check_rate(rate, "6: an event inside the curve is EBUSY", inside == EBUSY && at_start == EBUSY && curve_inside == EBUSY && at_end == 0);

	(void)webaudio_param_set(param, 1.0f, 5.0 * block);
	over = webaudio_param_curve(param, points, 5, 4.5 * block, block);
	few = webaudio_param_curve(param, points, 1, 7.0 * block, block);
	empty = webaudio_param_curve(param, points, 5, 7.0 * block, 0.0);
	check_rate(rate, "6: a curve over an event is EBUSY, bad ones refused", over == EBUSY && few == EINVAL && empty == ERANGE);
	webaudio_graph_destroy(graph);
}

/* Row 7: a ramp with nothing before it begins at the current time and value. */
static void
check_without_prior(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	double rate;
	double now;
	double end;
	double want;
	uint32_t frame;
	int ok;

	rate = 48000.0;
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	render(graph, out, 2);
	now = 2.0 * block;
	end = 4.0 * block;
	(void)webaudio_param_linear(param, 1.5f, end);
	render(graph, out + 2 * WEBAUDIO_QUANTUM, 3);
	ok = flat(out, 0, 256, 0.5);
	for (frame = 256; frame < 640; frame++) {
		want = 1.5;
		if ((double)frame / rate < end)
			want = 0.5 + (1.5 - 0.5) * ((double)frame / rate - now) / (end - now);
		if (fabs(out[frame] - want) > EXACT)
			ok = 0;
	}
	check(ok, "7: a linear ramp with nothing before begins now");
	webaudio_graph_destroy(graph);

	/* The same of an exponential ramp. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	render(graph, out, 2);
	(void)webaudio_param_exponential(param, 2.0f, end);
	render(graph, out + 2 * WEBAUDIO_QUANTUM, 3);
	ok = flat(out, 0, 256, 0.5);
	for (frame = 256; frame < 640; frame++) {
		want = 2.0;
		if ((double)frame / rate < end)
			want = 0.5 * pow(2.0 / 0.5, ((double)frame / rate - now) / (end - now));
		if (fabs(out[frame] - want) > EXACT)
			ok = 0;
	}
	check(ok, "7: an exponential ramp with nothing before begins now");
	webaudio_graph_destroy(graph);
}

/* Row 8: a ramp after a target, before it has begun and after. */
static void
check_target_then_ramp(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	double rate;
	double want;
	double x;
	double from;
	uint32_t frame;
	int ok;

	/* Not begun: the ramp starts at the target's start with the value before it. */
	rate = 48000.0;
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_target(param, 0.0f, block, block);
	(void)webaudio_param_linear(param, 3.0f, 3.0 * block);
	render(graph, out, 4);
	ok = 1;
	for (frame = 0; frame < 512; frame++) {
		x = (double)frame / rate;
		want = 1.0;
		if (x >= 3.0 * block) {
			want = 3.0;
		} else if (x >= block) {
			want = 1.0 + (3.0 - 1.0) * (x - block) / (3.0 * block - block);
		}
		if (fabs(out[frame] - want) > EXACT)
			ok = 0;
	}
	check(ok, "8: a ramp after a target not begun");
	webaudio_graph_destroy(graph);

	/* Begun: the ramp starts now from the value now. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_target(param, 0.0f, 0.0, block);
	render(graph, out, 1);
	from = exp(-1.0);
	(void)webaudio_param_linear(param, 2.0f, 3.0 * block);
	render(graph, out + WEBAUDIO_QUANTUM, 3);
	ok = 1;
	for (frame = 0; frame < 512; frame++) {
		x = (double)frame / rate;
		if (x < block) {
			want = exp(-x / block);
		} else if (x < 3.0 * block) {
			want = from + (2.0 - from) * (x - block) / (3.0 * block - block);
		} else {
			want = 2.0;
		}
		if (fabs(out[frame] - want) > NEAR)
			ok = 0;
	}
	check(ok, "8: a ramp after a target begun starts now");
	webaudio_graph_destroy(graph);
}

/* Row 9: changes at the same time. */
static void
check_same_time(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	uint32_t index;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, mid);
	(void)webaudio_param_set(param, 2.0f, mid);
	check(param->event_count == 1, "9: the same kind replaces");
	render(graph, out, 1);
	check(flat(out, 0, 64, 0.5) && flat(out, 64, 128, 2.0), "9: with its value");
	webaudio_graph_destroy(graph);

	/* A target after a set at its time approaches from the set's value. */
	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, block);
	(void)webaudio_param_target(param, 0.0f, block, block);
	render(graph, out, 3);
	check(param->event_count >= 1 && fabs(out[128] - 1.0) < EXACT && fabs(out[256] - exp(-1.0)) < NEAR, "9: a different kind goes after");
	webaudio_graph_destroy(graph);

	/* A ramp at the time of a set comes after it: its value holds. */
	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, block);
	(void)webaudio_param_linear(param, 3.0f, block);
	render(graph, out, 2);
	check(flat(out, 128, 256, 3.0), "9: a ramp at a set's time wins");
	webaudio_graph_destroy(graph);

	/* Ramps to one time: the first leads up to it, the last holds from it, and those between are not kept. */
	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_linear(param, 2.0f, block);
	for (index = 0; index < 100; index++)
		(void)webaudio_param_linear(param, 7.0f + (float)index, block);
	check(param->event_count == 3, "9: ramps to one time keep the first and the last");
	render(graph, out, 2);
	check(fabs(out[64] - 1.5) < EXACT && flat(out, 128, 256, 106.0), "9: the first is seen up to it and the last from it");
	webaudio_graph_destroy(graph);
}

/* Row 10: cancel drops the changes at and after a time. */
static void
check_cancel(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	static const float points[] = { 5.0f, 9.0f };
	float out[FRAMES_MAX];
	int error;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_set(param, 2.0f, block);
	(void)webaudio_param_set(param, 3.0f, 2.0 * block);
	error = webaudio_param_cancel(param, 2.0 * block);
	render(graph, out, 3);
	check(error == 0 && flat(out, 128, 384, 2.0), "10: cancel at a change's time drops it");
	webaudio_graph_destroy(graph);

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_curve(param, points, 2, block, 2.0 * block);
	error = webaudio_param_cancel(param, 1.5 * block);
	render(graph, out, 4);
	check(error == 0 && flat(out, 0, 512, 1.0), "10: cancel inside a curve drops the whole curve");
	webaudio_graph_destroy(graph);
}

/* Row 11: hold keeps the value a time had. */
static void
check_hold(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	static const float points[] = { 0.0f, 4.0f };
	float out[FRAMES_MAX];
	double rate;
	double want;
	double x;
	uint32_t frame;
	int ok;
	int error;

	/* In a linear ramp: it ends at the time with the value then. */
	rate = 48000.0;
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 0.0f, 0.0);
	(void)webaudio_param_linear(param, 4.0f, 4.0 * block);
	(void)webaudio_param_set(param, 100.0f, 5.0 * block);
	(void)webaudio_param_hold(param, 1.5 * block);
	render(graph, out, 6);
	ok = 1;
	for (frame = 0; frame < 768; frame++) {
		x = (double)frame / rate;
		want = 1.5;
		if (x < 1.5 * block)
			want = 4.0 * x / (4.0 * block);
		if (fabs(out[frame] - want) > EXACT)
			ok = 0;
	}
	check(ok, "11: hold in a linear ramp");
	webaudio_graph_destroy(graph);

	/* In an exponential ramp. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_exponential(param, 16.0f, 4.0 * block);
	(void)webaudio_param_hold(param, 2.0 * block);
	render(graph, out, 4);
	check(flat(out, 256, 512, 4.0) && fabs(out[128] - 2.0) < EXACT, "11: hold in an exponential ramp");
	webaudio_graph_destroy(graph);

	/* In a target. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_target(param, 0.0f, 0.0, block);
	(void)webaudio_param_hold(param, 2.0 * block);
	render(graph, out, 4);
	check(fabs(out[128] - exp(-1.0)) < NEAR && flat(out, 256, 512, exp(-2.0)), "11: hold in a target");
	webaudio_graph_destroy(graph);

	/* In a curve: the points up to the time, then the value there; later changes may follow. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_curve(param, points, 2, block, 2.0 * block);
	(void)webaudio_param_hold(param, 2.0 * block);
	error = webaudio_param_set(param, 1.0f, 2.5 * block);
	render(graph, out, 4);
	ok = error == 0 && flat(out, 0, 128, 0.5) && fabs(out[192] - 1.0) < EXACT && flat(out, 256, 320, 2.0) && flat(out, 320, 512, 1.0);
	check(ok, "11: hold in a curve");
	webaudio_graph_destroy(graph);

	/* At a curve's beginning: the curve goes, and what was before it holds. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 0.5f, 0.0);
	(void)webaudio_param_curve(param, points, 2, block, 2.0 * block);
	(void)webaudio_param_hold(param, block);
	render(graph, out, 4);
	check(param->event_count == 1 && flat(out, 0, 512, 0.5), "11: hold at the beginning of a curve");
	webaudio_graph_destroy(graph);

	/* Over a plain set: later changes go. */
	graph = graph_new(rate);
	param = tap_new(graph, &tap_kind);
	(void)webaudio_param_set(param, 1.0f, 0.0);
	(void)webaudio_param_set(param, 2.0f, 3.0 * block);
	(void)webaudio_param_hold(param, block);
	render(graph, out, 4);
	check(flat(out, 0, 512, 1.0), "11: hold drops later changes");
	webaudio_graph_destroy(graph);
}

/* Row 12: what a script reads and writes. */
static void
check_read_write(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	float read;
	int error;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	error = webaudio_param_write(param, 3.0f);
	read = webaudio_param_read(param);
	check(error == 0 && read == 3.0f, "12: a written value is read back");
	render(graph, out, 2);
	check(flat(out, 0, 256, 3.0), "12: and is what is computed");

	(void)webaudio_param_linear(param, 7.0f, 6.0 * block);
	render(graph, out, 2);
	read = webaudio_param_read(param);
	check(fabs(read - (double)out[128]) < EXACT, "12: read is the start of the last quantum");
	webaudio_graph_destroy(graph);
}

/* Row 17: a parameter of a node that is not computed reads its schedule all the same. */
static void
check_unheard(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *gain;
	struct webaudio_node *source;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	float read;
	float after;
	int ok;

	/* A gain that nothing hears, with a line from 0 to 8 over eight quanta. */
	graph = graph_new(48000.0);
	gain = node_new(graph, &webaudio_kind_gain);
	param = webaudio_node_param(gain, 0);
	(void)webaudio_param_set(param, 0.0f, 0.0);
	(void)webaudio_param_linear(param, 8.0f, 8.0 * block);
	read = webaudio_param_read(param);
	check(read == 1.0f, "17: before any quantum, the value written");
	render(graph, out, 3);
	read = webaudio_param_read(param);
	render(graph, out, 1);
	after = webaudio_param_read(param);
	check(fabs(read - 2.0) < EXACT && fabs(after - 3.0) < EXACT, "17: then the schedule's at the last quantum's start");
	webaudio_graph_destroy(graph);

	/* A written value is read at once and stays while nothing else is scheduled. */
	graph = graph_new(48000.0);
	gain = node_new(graph, &webaudio_kind_gain);
	param = webaudio_node_param(gain, 0);
	render(graph, out, 2);
	(void)webaudio_param_write(param, 5.0f);
	read = webaudio_param_read(param);
	render(graph, out, 1);
	after = webaudio_param_read(param);
	check(read == 5.0f && after == 5.0f, "17: a written value is read back, then and a quantum later");
	webaudio_graph_destroy(graph);

	/* A gain that is taken off the output in the middle of a line, and put back. */
	graph = graph_new(48000.0);
	source = node_new(graph, &webaudio_kind_constant);
	gain = node_new(graph, &webaudio_kind_gain);
	param = webaudio_node_param(gain, 0);
	(void)webaudio_param_set(param, 0.0f, 0.0);
	(void)webaudio_param_linear(param, 8.0f, 8.0 * block);
	(void)webaudio_connect(source, 0, gain, 0);
	(void)webaudio_connect(gain, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_source_start(source, 0.0);
	render(graph, out, 2);
	(void)webaudio_disconnect(gain, 0, webaudio_graph_destination(graph), 0);
	render(graph, out, 2);
	read = webaudio_param_read(param);
	check(fabs(read - 3.0) < EXACT, "17: off the output, the line goes on");
	(void)webaudio_connect(gain, 0, webaudio_graph_destination(graph), 0);
	render(graph, out, 1);
	ok = 0;
	if (fabs((double)out[0] - 4.0) < EXACT && fabs((double)out[127] - (4.0 + 127.0 / 128.0)) < EXACT)
		ok = 1;
	check(ok, "17: put back, it sounds at the time's value");
	webaudio_graph_destroy(graph);
}

/* Row 13: k-rate gives one value a quantum. */
static void
check_k_rate(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	int ok;
	uint32_t quantum;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	webaudio_param_set_rate(param, 0);
	(void)webaudio_param_set(param, 0.0f, 0.0);
	(void)webaudio_param_linear(param, 4.0f, 4.0 * block);
	render(graph, out, 4);
	ok = 1;
	for (quantum = 0; quantum < 4; quantum++) {
		if (!flat(out, quantum * WEBAUDIO_QUANTUM, (quantum + 1) * WEBAUDIO_QUANTUM, (double)quantum))
			ok = 0;
	}
	check(ok && tap_constant, "13: k-rate takes the value at the quantum's start");
	webaudio_graph_destroy(graph);
}

/* Row 14: what is connected to a parameter is added to its schedule. */
static void
check_inputs(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *gain;
	struct webaudio_node *source;
	struct webaudio_node *signal;
	struct webaudio_node *stereo;
	struct webaudio_param *param;
	struct webaudio_param *offset;
	float out[FRAMES_MAX];
	int error;
	int again;
	int gone;

	graph = graph_new(48000.0);
	signal = node_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(signal, 0.0);
	gain = node_new(graph, &webaudio_kind_gain);
	param = webaudio_node_param(gain, 0);
	(void)webaudio_connect(signal, 0, gain, 0);
	(void)webaudio_connect(gain, 0, webaudio_graph_destination(graph), 0);
	source = node_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(source, 0.0);
	offset = webaudio_node_param(source, 0);
	(void)webaudio_param_write(offset, 0.5f);
	error = webaudio_param_connect(source, 0, param);
	again = webaudio_param_connect(source, 0, param);
	render(graph, out, 1);
	check(error == 0 && again == 0 && flat(out, 0, 128, 1.5), "14: the input is added to the schedule");

	stereo = node_new(graph, &emit_kind);
	(void)webaudio_node_set_channels(stereo, 2, WEBAUDIO_COUNT_EXPLICIT, WEBAUDIO_DISCRETE);
	(void)webaudio_param_connect(stereo, 0, param);
	render(graph, out, 1);
	check(flat(out, 0, 128, 3.0), "14: a stereo input is mixed to mono, and inputs add");

	gone = webaudio_param_disconnect(stereo, WEBAUDIO_ALL, param);
	error = webaudio_param_disconnect(stereo, WEBAUDIO_ALL, param);
	render(graph, out, 1);
	check(gone == 0 && error == ENOENT && flat(out, 0, 128, 1.5), "14: disconnected from a parameter");

	(void)webaudio_param_set(offset, 0.0f, 4.0 * block);
	(void)webaudio_param_linear(offset, 1.0f, 5.0 * block);
	render(graph, out, 1);
	webaudio_param_set_rate(param, 0);
	render(graph, out, 1);
	check(flat(out, 0, 128, 1.0), "14: k-rate takes the input's first sample");
	webaudio_param_set_rate(param, 1);

	/* Disconnecting everything from the source takes the parameter connection too. */
	(void)webaudio_param_write(offset, 0.25f);
	error = webaudio_disconnect(source, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
	render(graph, out, 1);
	check(error == 0 && flat(out, 0, 128, 1.0), "14: disconnect of everything takes parameter connections");

	/* A node connected only through a parameter is kept while the input is. */
	gain = node_new(graph, &webaudio_kind_gain);
	param = webaudio_node_param(gain, 0);
	(void)webaudio_param_connect(signal, 0, param);
	webaudio_node_release(gain);
	render(graph, out, 1);
	check(webaudio_graph_count(graph) == 6, "14: a node fed only at a parameter stays");
	(void)webaudio_source_stop(signal, 0.0);
	webaudio_node_release(signal);
	render(graph, out, 1);
	check(webaudio_graph_count(graph) == 4, "14: and goes with its source");

	/* A node on its own parameter is a cycle and muted. */
	gain = node_new(graph, &webaudio_kind_gain);
	param = webaudio_node_param(gain, 0);
	(void)webaudio_param_connect(gain, 0, param);
	(void)webaudio_connect(gain, 0, webaudio_graph_destination(graph), 0);
	render(graph, out, 1);
	check(gain->muted, "14: a cycle through a parameter is muted");
	webaudio_graph_destroy(graph);
}

/* Row 15: the range and not-a-number. */
static void
check_range(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	struct webaudio_node *source;
	float out[FRAMES_MAX];
	float read;

	graph = graph_new(48000.0);
	param = tap_new(graph, &narrow_kind);
	(void)webaudio_param_set(param, 20.0f, 0.0);
	(void)webaudio_param_set(param, -5.0f, block);
	(void)webaudio_param_set(param, NAN, 2.0 * block);
	render(graph, out, 3);
	check(flat(out, 0, 128, 10.0) && flat(out, 128, 256, 0.0) && flat(out, 256, 384, 2.0), "15: clamped, not-a-number is the default");

	(void)webaudio_param_write(param, 9.0f);
	source = node_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(source, 0.0);
	(void)webaudio_param_write(webaudio_node_param(source, 0), 5.0f);
	(void)webaudio_param_connect(source, 0, param);
	render(graph, out, 1);
	check(flat(out, 0, 128, 10.0), "15: the sum is clamped");

	(void)webaudio_param_write(param, 25.0f);
	read = webaudio_param_read(param);
	check(read == 10.0f, "15: a written value out of range reads clamped");
	webaudio_graph_destroy(graph);
}

/* Row 16: compute says when the quantum is one value. */
static void
check_constant_flag(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	render(graph, out, 1);
	check(tap_constant, "16: no schedule is one value");
	(void)webaudio_param_set(param, 1.0f, block + mid);
	(void)webaudio_param_linear(param, 2.0f, 2.0 * block);
	render(graph, out, 1);
	check(!tap_constant, "16: a change within the quantum is not");
	render(graph, out, 1);
	check(tap_constant, "16: passed changes are one value again");
	webaudio_graph_destroy(graph);
}

/* Row 17: passed changes are dropped. */
static void
check_pruning(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	float out[FRAMES_MAX];
	uint32_t round;
	uint32_t index;
	uint32_t most;
	int error;
	int failed;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	most = 0;
	failed = 0;
	for (round = 0; round < 1000; round++) {
		for (index = 0; index < 100; index++) {
			error = webaudio_param_set(param, (float)index, (double)(round * 128 + index) / 48000.0);
			if (error != 0)
				failed = 1;
		}
		render(graph, out, 1);
		if (param->event_count > most)
			most = param->event_count;
	}
	check(!failed && most <= 1000, "17: 100000 changes leave no more than 1000");
	webaudio_graph_destroy(graph);
}

/* Row 18: a failed allocation leaves the schedule as it was. */
static void
check_memory(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_param *param;
	static const float points[] = { 1.0f, 2.0f };
	float out[FRAMES_MAX];
	int error;
	int at;
	int refused;
	int count;

	graph = graph_new(48000.0);
	param = tap_new(graph, &tap_kind);
	allocations_left = 0;
	error = webaudio_param_set(param, 1.0f, 0.0);
	allocations_left = -1;
	check(error == ENOMEM && param->event_count == 0, "18: a change that cannot be kept is ENOMEM");

	refused = 0;
	for (at = 0; at < 2; at++) {
		count = (int)param->event_count;
		allocations_left = at;
		error = webaudio_param_curve(param, points, 2, block, block);
		allocations_left = -1;
		if (error == ENOMEM && (int)param->event_count == count)
			refused++;
		if (error == 0)
			(void)webaudio_param_cancel(param, 0.0);
	}
	check(refused >= 1, "18: a curve that cannot be copied is ENOMEM");
	render(graph, out, 2);
	check(flat(out, 0, 256, 0.5), "18: and nothing changed");
	webaudio_graph_destroy(graph);
}
