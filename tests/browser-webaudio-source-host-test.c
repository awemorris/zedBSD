/*
 * Checks the Web Audio sources (webaudio/source.c, webaudio/oscillator.c)
 * inside a graph: start and stop, the ended list, the buffer source's
 * offset, speed, interpolation and loop, the oscillator's waveforms,
 * failed allocations and short-lived sources.  Expected values are worked
 * out from the Web Audio specification; the waveforms are summed directly
 * from their Fourier coefficients.  With the argument "bench" it times one
 * second of 32 sources instead.
 *   browser-webaudio-source-host-test [bench]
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
#include <time.h>

/* The rate of every graph. */
#define RATE		48000.0

/* The most frames a scenario renders: one second and a little. */
#define FRAMES_MAX	(376 * WEBAUDIO_QUANTUM)

#define PI		3.14159265358979323846

/* The allocations of the engine left to succeed; -1 for all. */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* What the last renders made, left and right. */
static float left[FRAMES_MAX];
static float right[FRAMES_MAX];

/* The frames in left and right. */
static uint32_t rendered;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static int allocation_allowed(void);
static void check(int ok, const char *what);
static struct webaudio_graph *graph_new(void);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_node *source_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_buffer *ramp_new(uint32_t length, double rate);
static struct webaudio_node *player_new(struct webaudio_graph *graph, struct webaudio_buffer *buffer);
static void set_param(struct webaudio_node *node, uint32_t index, float value);
static void render(struct webaudio_graph *graph, uint32_t quanta);
static double seconds(double frames);
static int left_is(uint32_t first, uint32_t last, double value);
static int left_ramp(uint32_t first, uint32_t last, double start, double step);
static void check_times(void);
static void check_ended(void);
static void check_offset(void);
static void check_between_frames(void);
static void check_speed(void);
static void check_exact(void);
static void check_loop(void);
static void check_ends(void);
static void check_empty(void);
static void check_given_buffer(void);
static void check_muted(void);
static void check_channels(void);
static void check_oscillator(void);
static void check_shapes(void);
static void check_extremes(void);
static void check_custom(void);
static void check_change(void);
static void check_memory(void);
static void check_short_lived(void);
static uint32_t chosen_harmonics(double frequency);
static double shape_coefficient(enum webaudio_shape shape, uint32_t harmonic);
static double shape_sum(enum webaudio_shape shape, uint32_t harmonics, double phase);
static double shape_peak(enum webaudio_shape shape);
static int bench(void);

/*
 * Runs every check, or the timing alone with the argument "bench".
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

	if (argc > 1 && strcmp(argv[1], "bench") == 0)
		return bench();

	check_times();
	check_ended();
	check_offset();
	check_between_frames();
	check_speed();
	check_exact();
	check_loop();
	check_ends();
	check_empty();
	check_given_buffer();
	check_muted();
	check_channels();
	check_oscillator();
	check_shapes();
	check_extremes();
	check_custom();
	check_change();
	check_memory();
	check_short_lived();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for the engine unless a failure was asked. */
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

/* Makes a stereo graph and empties the output gathered. */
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
	rendered = 0;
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

/* Makes a source connected to the destination. */
static struct webaudio_node *
source_new(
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
	return node;
}

/* Makes a mono buffer whose sample i is i. */
static struct webaudio_buffer *
ramp_new(
	uint32_t length,
	double rate)
{
	struct webaudio_buffer *buffer;
	uint32_t index;
	int error;

	error = webaudio_buffer_create(rate, 1, length, &buffer);
	if (error != 0) {
		printf("FAIL buffer create %d\n", error);
		exit(1);
	}
	for (index = 0; index < length; index++)
		buffer->samples[0][index] = (float)index;
	return buffer;
}

/* Makes a buffer source of a buffer, connected to the destination. */
static struct webaudio_node *
player_new(
	struct webaudio_graph *graph,
	struct webaudio_buffer *buffer)
{
	struct webaudio_node *node;

	node = source_new(graph, &webaudio_kind_buffer_source);
	webaudio_source_set_buffer(node, buffer);
	return node;
}

/* Writes a parameter's value from now on. */
static void
set_param(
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

/* Renders quanta, gathering them after those before. */
static void
render(
	struct webaudio_graph *graph,
	uint32_t quanta)
{
	float *channels[2];
	uint32_t index;

	for (index = 0; index < quanta; index++) {
		channels[0] = left + rendered;
		channels[1] = right + rendered;
		webaudio_graph_render(graph, channels);
		rendered += WEBAUDIO_QUANTUM;
	}
}

/* The time of a frame. */
static double
seconds(
	double frames)
{
	return frames / RATE;
}

/* Tells whether the left frames first to last all hold value. */
static int
left_is(
	uint32_t first,
	uint32_t last,
	double value)
{
	uint32_t frame;

	for (frame = first; frame < last; frame++) {
		if (fabs((double)left[frame] - value) > 1e-6) {
			printf("     frame %u: %.9f, expected %.9f\n", frame, (double)left[frame], value);
			return 0;
		}
	}
	return 1;
}

/* Tells whether the left frames first to last go from start by step a frame. */
static int
left_ramp(
	uint32_t first,
	uint32_t last,
	double start,
	double step)
{
	uint32_t frame;
	double want;

	for (frame = first; frame < last; frame++) {
		want = start + step * (double)(frame - first);
		if (fabs((double)left[frame] - want) > 1e-6 * (1.0 + fabs(want))) {
			printf("     frame %u: %.9f, expected %.9f\n", frame, (double)left[frame], want);
			return 0;
		}
	}
	return 1;
}

/* Row 1: a source sounds from its start up to its stop. */
static void
check_times(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *other;
	int stopped;
	int start;
	int again;
	int before;
	int after;

	graph = graph_new();
	source = source_new(graph, &webaudio_kind_constant);
	before = webaudio_source_stop(source, seconds(10));
	check(before == EINVAL, "1: stop before start is EINVAL");
	start = webaudio_source_start(source, seconds(100));
	again = webaudio_source_start(source, seconds(100));
	check(start == 0 && again == EALREADY, "1: a second start is EALREADY");
	(void)webaudio_source_stop(source, seconds(300));
	stopped = webaudio_source_stop(source, seconds(250));
	render(graph, 3);
	check(stopped == 0 && left_is(0, 100, 0.0) && left_is(100, 250, 1.0) && left_is(250, 384, 0.0), "1: sounds from start up to stop, replaced");
	after = webaudio_source_stop(source, seconds(1000));
	render(graph, 1);
	check(after == 0 && left_is(384, 512, 0.0), "1: stop after the end does nothing");

	/* A stop at or before the start: not one frame, and it ends. */
	other = source_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(other, seconds(700));
	(void)webaudio_source_stop(other, seconds(600));
	render(graph, 2);
	check(left_is(512, 768, 0.0), "1: stop before start time plays nothing");
	check(webaudio_graph_ended(graph) == source && webaudio_graph_ended(graph) == other, "1: and both ended");

	/* A time passed already is now; with no stop it sounds on. */
	other = source_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(other, 0.0);
	render(graph, 40);
	check(left_is(768, 768 + 40 * WEBAUDIO_QUANTUM, 1.0) && webaudio_graph_ended(graph) == NULL, "1: a past start is now, and no stop sounds on");
	webaudio_graph_destroy(graph);
}

/* Row 2: the ended list. */
static void
check_ended(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *kept;
	struct webaudio_node *dropped;
	struct webaudio_node *late;
	struct webaudio_node *first;
	struct webaudio_node *second;

	graph = graph_new();
	kept = source_new(graph, &webaudio_kind_constant);
	dropped = source_new(graph, &webaudio_kind_constant);
	late = source_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(kept, 0.0);
	(void)webaudio_source_start(dropped, 0.0);
	(void)webaudio_source_start(late, 0.0);
	(void)webaudio_source_stop(kept, seconds(10));
	(void)webaudio_source_stop(dropped, seconds(10));
	(void)webaudio_source_stop(late, seconds(10));
	webaudio_node_release(dropped);
	check(webaudio_graph_count(graph) == 4, "2: a released running source is kept");
	render(graph, 1);
	webaudio_node_release(late);
	check(!kept->running, "2: a source that ended runs no more");
	first = webaudio_graph_ended(graph);
	second = webaudio_graph_ended(graph);
	check(first == kept && second == NULL, "2: only a held source is told of");
	check(webaudio_graph_count(graph) == 2, "2: the released ones are gone");
	webaudio_graph_destroy(graph);
}

/* Row 3: a buffer source's offset and length. */
static void
check_offset(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;

	graph = graph_new();
	buffer = ramp_new(1000, RATE);
	source = player_new(graph, buffer);
	(void)webaudio_source_start_at(source, 0.0, seconds(100), seconds(50));
	render(graph, 1);
	check(left_ramp(0, 50, 100.0, 1.0) && left_is(50, 128, 0.0), "3: from an offset for a length");
	check(webaudio_graph_ended(graph) == source, "3: and it ends");

	webaudio_graph_destroy(graph);
	graph = graph_new();
	webaudio_buffer_release(buffer);
	buffer = ramp_new(200, RATE);
	source = player_new(graph, buffer);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 2);
	check(left_ramp(0, 200, 0.0, 1.0) && left_is(200, 256, 0.0) && webaudio_graph_ended(graph) == source, "3: without a length, to the end");
	webaudio_graph_destroy(graph);

	/* A start time passed already plays from the offset, not further in. */
	graph = graph_new();
	render(graph, 1);
	source = player_new(graph, buffer);
	(void)webaudio_source_start_at(source, 0.0, seconds(20), INFINITY);
	render(graph, 1);
	check(left_ramp(128, 256, 20.0, 1.0), "3: a past start time plays from the offset");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 4: a start between two frames reads the buffer as far as the time passed. */
static void
check_between_frames(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;

	buffer = ramp_new(1000, RATE);
	graph = graph_new();
	source = player_new(graph, buffer);
	(void)webaudio_source_start(source, seconds(10.5));
	render(graph, 1);
	check(left_is(0, 11, 0.0) && left_ramp(11, 128, 0.5, 1.0), "4: a start between frames");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, 2.0f);
	(void)webaudio_source_start(source, seconds(10.5));
	render(graph, 1);
	check(left_ramp(11, 128, 1.0, 2.0), "4: moved on by the speed");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 5: the speed from the playback rate, the detune and the two rates. */
static void
check_speed(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	struct webaudio_buffer *half;
	struct webaudio_param *rate;

	buffer = ramp_new(1000, RATE);
	half = ramp_new(1000, RATE / 2.0);

	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, 2.0f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left_ramp(0, 128, 0.0, 2.0), "5: playback rate 2");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 1, 1200.0f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left_ramp(0, 128, 0.0, 2.0), "5: detune of 1200 cents doubles");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, half);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left_ramp(0, 128, 0.0, 0.5), "5: a buffer of half the rate steps by half");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, half);
	set_param(source, 0, 0.5f);
	set_param(source, 1, 1200.0f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left_ramp(0, 128, 0.0, 0.5), "5: rate, detune and buffer rate together");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, -1.0f);
	(void)webaudio_source_start_at(source, 0.0, seconds(10), INFINITY);
	render(graph, 1);
	check(left_ramp(0, 11, 10.0, -1.0) && left_is(11, 128, 0.0) && webaudio_graph_ended(graph) == source, "5: a negative rate goes backwards and ends at 0");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, 0.0f);
	(void)webaudio_source_start_at(source, 0.0, seconds(5), INFINITY);
	render(graph, 2);
	check(left_is(0, 256, 5.0), "5: a rate of 0 stays on one sample");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = player_new(graph, buffer);
	rate = webaudio_node_param(source, 0);
	(void)webaudio_param_set(rate, 2.0f, seconds(64));
	(void)webaudio_source_start(source, 0.0);
	render(graph, 2);
	check(left_ramp(0, 128, 0.0, 1.0) && left_ramp(128, 256, 128.0, 2.0), "5: the rate is one value a quantum");
	webaudio_graph_destroy(graph);

	webaudio_buffer_release(buffer);
	webaudio_buffer_release(half);
}

/* Acceptance: at speed 1 and the same rate the output is the buffer, bit for bit. */
static void
check_exact(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	static float expected[2][3000];
	uint32_t index;
	uint32_t seed;
	int same;
	int error;

	error = webaudio_buffer_create(RATE, 2, 1000, &buffer);
	if (error != 0) {
		check(0, "6: buffer");
		return;
	}
	seed = 1;
	for (index = 0; index < 1000; index++) {
		seed = seed * 1103515245U + 12345U;
		buffer->samples[0][index] = (float)(seed >> 8) / 16777216.0f - 0.5f;
		buffer->samples[1][index] = -buffer->samples[0][index] / 3.0f;
	}
	for (index = 0; index < 3000; index++) {
		expected[0][index] = buffer->samples[0][index % 1000U];
		expected[1][index] = buffer->samples[1][index % 1000U];
	}

	graph = graph_new();
	source = player_new(graph, buffer);
	webaudio_source_set_loop(source, 1, 0.0, 0.0);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 23);
	same = memcmp(left, expected[0], 23U * WEBAUDIO_QUANTUM * sizeof(float)) == 0;
	if (same)
		same = memcmp(right, expected[1], 23U * WEBAUDIO_QUANTUM * sizeof(float)) == 0;
	check(same, "6: speed 1 copies the samples unchanged, over the loop too");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 7: loops. */
static void
check_loop(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	struct webaudio_buffer *short_buffer;
	uint32_t frame;
	int ok;

	buffer = ramp_new(100, RATE);
	short_buffer = ramp_new(40, RATE);

	graph = graph_new();
	source = player_new(graph, buffer);
	webaudio_source_set_loop(source, 1, seconds(10), seconds(20));
	(void)webaudio_source_start(source, 0.0);
	render(graph, 2);
	ok = left_ramp(0, 20, 0.0, 1.0);
	for (frame = 20; frame < 256; frame++) {
		if (left[frame] != (float)(10U + (frame - 20U) % 10U))
			ok = 0;
	}
	check(ok, "7: loops between its start and end");

	/* The loop changed while it plays, then switched off. */
	webaudio_source_set_loop(source, 1, seconds(30), seconds(40));
	render(graph, 1);
	ok = 1;
	for (frame = 256; frame < 384; frame++) {
		if (left[frame] < 30.0f || left[frame] >= 40.0f)
			ok = 0;
	}
	check(ok, "7: a loop changed while playing is followed");
	webaudio_source_set_loop(source, 0, 0.0, 0.0);
	render(graph, 2);
	check(left_is(512, 640, 0.0) && webaudio_graph_ended(graph) == source, "7: switched off, it plays to the end");
	webaudio_graph_destroy(graph);

	/* Half speed reads between the loop's end and its start. */
	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, 0.5f);
	webaudio_source_set_loop(source, 1, seconds(10), seconds(12));
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left[22] == 11.0f && left[23] == 10.5f && left[24] == 10.0f && left[25] == 10.5f && left[26] == 11.0f && left[27] == 10.5f,
	    "7: the sample after the loop's end is its start");
	webaudio_graph_destroy(graph);

	/* Backwards from after the loop: down into it, then round. */
	graph = graph_new();
	source = player_new(graph, short_buffer);
	set_param(source, 0, -1.0f);
	webaudio_source_set_loop(source, 1, seconds(10), seconds(20));
	(void)webaudio_source_start_at(source, 0.0, seconds(30), INFINITY);
	render(graph, 1);
	ok = left_ramp(0, 21, 30.0, -1.0);
	for (frame = 21; frame < 128; frame++) {
		if (left[frame] != (float)(19U - (frame - 21U) % 10U))
			ok = 0;
	}
	check(ok, "7: a backward loop entered from after it");
	webaudio_graph_destroy(graph);

	/* Forwards from after the loop: it begins at the loop's end, which is its start. */
	graph = graph_new();
	source = player_new(graph, short_buffer);
	webaudio_source_set_loop(source, 1, seconds(10), seconds(20));
	(void)webaudio_source_start_at(source, 0.0, seconds(30), INFINITY);
	render(graph, 1);
	ok = 1;
	for (frame = 0; frame < 128; frame++) {
		if (left[frame] != (float)(10U + frame % 10U))
			ok = 0;
	}
	check(ok, "7: a start after the loop begins at its end");
	webaudio_graph_destroy(graph);

	/* Backwards from before the loop: it begins at the loop's start. */
	graph = graph_new();
	source = player_new(graph, short_buffer);
	set_param(source, 0, -1.0f);
	webaudio_source_set_loop(source, 1, seconds(10), seconds(20));
	(void)webaudio_source_start_at(source, 0.0, seconds(5), INFINITY);
	render(graph, 1);
	ok = left[0] == 10.0f;
	for (frame = 1; frame < 128; frame++) {
		if (left[frame] != (float)(19U - (frame - 1U) % 10U))
			ok = 0;
	}
	check(ok, "7: a backward start before the loop begins at its start");
	webaudio_graph_destroy(graph);

	/* Times out of order loop the whole buffer. */
	graph = graph_new();
	source = player_new(graph, short_buffer);
	webaudio_source_set_loop(source, 1, seconds(20), seconds(10));
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left[39] == 39.0f && left[40] == 0.0f && left[41] == 1.0f && left[127] == (float)(127 % 40), "7: start >= end loops the whole buffer");
	webaudio_graph_destroy(graph);

	webaudio_buffer_release(buffer);
	webaudio_buffer_release(short_buffer);
}

/* Row 7: past the last sample, forwards and backwards. */
static void
check_ends(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;

	buffer = ramp_new(4, RATE);

	/* A quarter speed: the line through the last two samples goes on up to the buffer's end. */
	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, 0.25f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left_ramp(0, 16, 0.0, 0.25) && left_is(16, 128, 0.0) && webaudio_graph_ended(graph) == source,
	    "7: the line goes on after the last sample");
	webaudio_graph_destroy(graph);

	/* Backwards from the end, and from past it: a frame of silence, then the last sample. */
	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, -1.0f);
	(void)webaudio_source_start_at(source, 0.0, seconds(10), INFINITY);
	render(graph, 1);
	check(left_is(0, 1, 0.0) && left_ramp(1, 5, 3.0, -1.0) && left_is(5, 128, 0.0) && webaudio_graph_ended(graph) == source,
	    "7: backwards from the end begins with silence");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);

	/* A buffer of one sample has no line to go on. */
	buffer = ramp_new(1, RATE);
	buffer->samples[0][0] = 0.5f;
	graph = graph_new();
	source = player_new(graph, buffer);
	set_param(source, 0, 0.25f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	check(left_is(0, 4, 0.5) && left_is(4, 128, 0.0), "7: one sample holds");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 8: no buffer, or an empty one, is silent and ends at once, whatever its start. */
static void
check_empty(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *none;
	struct webaudio_node *empty;
	struct webaudio_node *later;
	struct webaudio_buffer *buffer;
	struct webaudio_node *first;
	struct webaudio_node *second;
	struct webaudio_node *third;

	buffer = ramp_new(0, RATE);
	graph = graph_new();
	none = source_new(graph, &webaudio_kind_buffer_source);
	empty = player_new(graph, buffer);
	later = source_new(graph, &webaudio_kind_buffer_source);
	(void)webaudio_source_start(none, 0.0);
	(void)webaudio_source_start(empty, 0.0);
	(void)webaudio_source_start(later, seconds(1000));
	(void)webaudio_source_stop(later, seconds(100000));
	render(graph, 1);
	first = webaudio_graph_ended(graph);
	second = webaudio_graph_ended(graph);
	third = webaudio_graph_ended(graph);
	check(left_is(0, 128, 0.0) && first != NULL && second != NULL && third != NULL && webaudio_graph_ended(graph) == NULL,
	    "8: no buffer or an empty one ends at once, a later start too");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 8: a buffer given before the next quantum is played. */
static void
check_given_buffer(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;

	buffer = ramp_new(1000, RATE);
	graph = graph_new();
	source = source_new(graph, &webaudio_kind_buffer_source);
	(void)webaudio_source_start(source, 0.0);
	webaudio_source_set_buffer(source, buffer);
	render(graph, 1);
	check(left_ramp(0, 128, 0.0, 1.0) && webaudio_graph_ended(graph) == NULL, "8: a buffer given before the first quantum plays");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 17: a source on a cycle without a delay is silent but moves through its buffer. */
static void
check_muted(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_buffer *buffer;
	struct webaudio_buffer *brief;
	struct webaudio_node *ended;
	int waiting;

	/* source -> gain, and the gain back into the source's rate and to the output. */
	buffer = ramp_new(1000, RATE);
	graph = graph_new();
	source = node_new(graph, &webaudio_kind_buffer_source);
	gain = node_new(graph, &webaudio_kind_gain);
	webaudio_source_set_buffer(source, buffer);
	(void)webaudio_connect(source, 0, gain, 0);
	(void)webaudio_param_connect(gain, 0, webaudio_node_param(source, 0));
	(void)webaudio_connect(gain, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 2);
	check(source->muted && left_is(0, 256, 0.0), "17: a buffer source on a cycle is silent");

	/* Without the loop it sounds again, from where it has come to. */
	(void)webaudio_param_disconnect(gain, 0, webaudio_node_param(source, 0));
	render(graph, 1);
	check(!source->muted && left_ramp(256, 384, 256.0, 1.0), "17: it has played on while silent");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);

	/* One that runs out on the loop is told of. */
	brief = ramp_new(200, RATE);
	graph = graph_new();
	source = node_new(graph, &webaudio_kind_buffer_source);
	gain = node_new(graph, &webaudio_kind_gain);
	webaudio_source_set_buffer(source, brief);
	(void)webaudio_connect(source, 0, gain, 0);
	(void)webaudio_param_connect(gain, 0, webaudio_node_param(source, 0));
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	waiting = webaudio_graph_has_ended(graph);
	render(graph, 1);
	ended = webaudio_graph_ended(graph);
	check(waiting == 0 && ended == source, "17: it ends when its buffer runs out");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(brief);
}

/* Row 9: the output has the buffer's channels. */
static void
check_channels(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *bare;
	struct webaudio_buffer *buffer;
	uint32_t index;
	int error;

	error = webaudio_buffer_create(RATE, 2, 256, &buffer);
	if (error != 0) {
		check(0, "9: buffer");
		return;
	}
	for (index = 0; index < 256; index++) {
		buffer->samples[0][index] = 1.0f;
		buffer->samples[1][index] = 2.0f;
	}
	graph = graph_new();
	source = player_new(graph, buffer);
	bare = source_new(graph, &webaudio_kind_buffer_source);
	(void)webaudio_source_start(source, 0.0);
	(void)webaudio_source_start(bare, seconds(1000000));
	render(graph, 1);
	check(left_is(0, 128, 1.0) && right[0] == 2.0f && right[127] == 2.0f, "9: the buffer's two channels");
	check(source->outputs[0].bus.channels == 2 && bare->outputs[0].bus.channels == 1, "9: one channel without a buffer");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Row 10: the oscillator's frequency, detune and phase. */
static void
check_oscillator(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_param *frequency;
	uint32_t frame;
	double phase;
	double value;
	int ok;

	graph = graph_new();
	source = source_new(graph, &webaudio_kind_oscillator);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 4);
	ok = 1;
	for (frame = 0; frame < 512; frame++) {
		if (fabs(left[frame] - sin(2.0 * PI * 440.0 * (double)frame / RATE)) > 1e-4)
			ok = 0;
	}
	check(ok, "10: a sine at 440 Hz from 0");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = source_new(graph, &webaudio_kind_oscillator);
	set_param(source, 0, 220.0f);
	set_param(source, 1, 1200.0f);
	(void)webaudio_source_start(source, seconds(10.5));
	render(graph, 2);
	ok = left_is(0, 11, 0.0);
	for (frame = 11; frame < 256; frame++) {
		if (fabs(left[frame] - sin(2.0 * PI * 440.0 * ((double)frame - 10.5) / RATE)) > 1e-4)
			ok = 0;
	}
	check(ok, "10: detuned, and started between frames");
	webaudio_graph_destroy(graph);

	/* A changing frequency moves the phase by each frame's own. */
	graph = graph_new();
	source = source_new(graph, &webaudio_kind_oscillator);
	frequency = webaudio_node_param(source, 0);
	(void)webaudio_param_set(frequency, 100.0f, 0.0);
	(void)webaudio_param_linear(frequency, 1000.0f, seconds(256));
	(void)webaudio_source_start(source, 0.0);
	render(graph, 2);
	ok = 1;
	phase = 0.0;
	for (frame = 0; frame < 256; frame++) {
		value = sin(2.0 * PI * phase);
		if (fabs(left[frame] - value) > 1e-4)
			ok = 0;
		phase += (100.0 + 900.0 * (double)frame / 256.0) / RATE;
	}
	check(ok, "10: a swept frequency");
	webaudio_graph_destroy(graph);
}

/* The harmonics of the table the rules choose: the most of 1024 / 2^(k/3) below half the rate. */
static uint32_t
chosen_harmonics(
	double frequency)
{
	uint32_t step;
	uint32_t harmonics;

	for (step = 0; step <= 30; step++) {
		harmonics = (uint32_t)floor(1024.0 / pow(2.0, (double)step / 3.0) + 0.5);
		if ((double)harmonics * frequency < RATE / 2.0)
			return harmonics;
	}
	return 0;
}

/* The specification's sine coefficient of a shape. */
static double
shape_coefficient(
	enum webaudio_shape shape,
	uint32_t harmonic)
{
	double n;

	n = (double)harmonic;
	switch (shape) {
	case WEBAUDIO_SINE:
		return harmonic == 1 ? 1.0 : 0.0;
	case WEBAUDIO_SQUARE:
		return 2.0 / (n * PI) * (1.0 - pow(-1.0, n));
	case WEBAUDIO_SAWTOOTH:
		return pow(-1.0, n + 1.0) * 2.0 / (n * PI);
	case WEBAUDIO_TRIANGLE:
		return 8.0 * sin(n * PI / 2.0) / ((PI * n) * (PI * n));
	}
	return 0.0;
}

/* The sum of a shape's first harmonics at a phase of 0 to 1. */
static double
shape_sum(
	enum webaudio_shape shape,
	uint32_t harmonics,
	double phase)
{
	double sum;
	uint32_t n;

	sum = 0.0;
	for (n = 1; n <= harmonics; n++)
		sum += shape_coefficient(shape, n) * sin(2.0 * PI * (double)n * phase);
	return sum;
}

/* The greatest value of the fullest sum of a shape, by which every table is scaled. */
static double
shape_peak(
	enum webaudio_shape shape)
{
	static double coefficients[1025];
	static double sines[4096];
	double peak;
	double sum;
	uint32_t n;
	uint32_t point;

	for (n = 1; n <= 1024; n++)
		coefficients[n] = shape_coefficient(shape, n);
	for (point = 0; point < 4096; point++)
		sines[point] = sin(2.0 * PI * (double)point / 4096.0);
	peak = 0.0;
	for (point = 0; point < 4096; point++) {
		sum = 0.0;
		for (n = 1; n <= 1024; n++)
			sum += coefficients[n] * sines[(n * point) % 4096U];
		if (fabs(sum) > peak)
			peak = fabs(sum);
	}
	return peak;
}

/* Row 11: the four shapes at three frequencies for a second. */
static void
check_shapes(
	void)
{
	static const enum webaudio_shape shapes[] = { WEBAUDIO_SINE, WEBAUDIO_SQUARE, WEBAUDIO_SAWTOOTH, WEBAUDIO_TRIANGLE };
	static const char *const names[] = { "sine", "square", "sawtooth", "triangle" };
	static const double frequencies[] = { 440.0, 4000.0, 15000.0 };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_wave *wave;
	char what[96];
	double peak;
	double frequency;
	double reference;
	double difference;
	double signal;
	double noise;
	double worst;
	double snr;
	uint32_t harmonics;
	uint32_t fit;
	uint32_t frame;
	uint32_t shape;
	uint32_t tone;
	int ok;
	int error;

	for (shape = 0; shape < 4; shape++) {
		peak = shape_peak(shapes[shape]);
		for (tone = 0; tone < 3; tone++) {
			frequency = frequencies[tone];
			harmonics = chosen_harmonics(frequency);
			graph = graph_new();
			source = source_new(graph, &webaudio_kind_oscillator);
			error = webaudio_wave_shape(RATE, shapes[shape], &wave);
			if (error != 0) {
				check(0, "11: wave");
				webaudio_graph_destroy(graph);
				continue;
			}
			webaudio_source_set_wave(source, wave);
			webaudio_wave_release(wave);
			set_param(source, 0, (float)frequency);
			(void)webaudio_source_start(source, 0.0);
			render(graph, 375);

			signal = 0.0;
			noise = 0.0;
			worst = 0.0;
			for (frame = 0; frame < 48000; frame++) {
				reference = shape_sum(shapes[shape], harmonics, fmod(frequency * (double)frame / RATE, 1.0)) / peak;
				difference = (double)left[frame] - reference;
				signal += reference * reference;
				noise += difference * difference;
				if (fabs(difference) > worst)
					worst = fabs(difference);
			}
			snr = 10.0 * log10(signal / (noise + 1e-30));
			ok = snr >= 60.0;
			if (shapes[shape] == WEBAUDIO_SINE)
				ok = worst <= 1e-4;

			/* The table chosen keeps most of what fits below half the rate. */
			fit = (uint32_t)floor((RATE / 2.0 - 1e-6) / frequency);
			if (fit >= 4 && (double)harmonics < 0.75 * (double)fit)
				ok = 0;
			(void)snprintf(what, sizeof(what), "11: %s at %.0f Hz (%u harmonics, %.1f dB, worst %.2g)", names[shape], frequency, harmonics, snr, worst);
			check(ok, what);
			webaudio_graph_destroy(graph);
		}
	}
}

/* Row 12: too high a frequency is silent; a negative one goes backwards. */
static void
check_extremes(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	uint32_t frame;
	int ok;

	graph = graph_new();
	source = source_new(graph, &webaudio_kind_oscillator);
	set_param(source, 0, 24000.0f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	set_param(source, 0, 30000.0f);
	render(graph, 1);
	set_param(source, 0, -30000.0f);
	render(graph, 1);
	check(left_is(0, 384, 0.0), "12: half the rate and above is silent");
	webaudio_graph_destroy(graph);

	graph = graph_new();
	source = source_new(graph, &webaudio_kind_oscillator);
	set_param(source, 0, -440.0f);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 2);
	ok = 1;
	for (frame = 0; frame < 256; frame++) {
		if (fabs(left[frame] + sin(2.0 * PI * 440.0 * (double)frame / RATE)) > 1e-4)
			ok = 0;
	}
	check(ok, "12: a negative frequency runs backwards");
	webaudio_graph_destroy(graph);
}

/* Row 13: custom waves, normalized or not, and no direct current. */
static void
check_custom(
	void)
{
	static const float cosines[] = { 5.0f, 0.0f };
	static const float sines[] = { 7.0f, 2.0f };
	static const float mixed_cosines[] = { 0.0f, 3.0f };
	static const float mixed_sines[] = { 0.0f, 4.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_wave *wave;
	uint32_t frame;
	double angle;
	double want;
	int round;
	int ok;
	int error;

	for (round = 0; round < 3; round++) {
		graph = graph_new();
		source = source_new(graph, &webaudio_kind_oscillator);
		if (round == 0) {
			error = webaudio_wave_custom(RATE, cosines, sines, 2, 1, &wave);
		} else if (round == 1) {
			error = webaudio_wave_custom(RATE, cosines, sines, 2, 0, &wave);
		} else {
			error = webaudio_wave_custom(RATE, mixed_cosines, mixed_sines, 2, 1, &wave);
		}
		if (error != 0) {
			check(0, "13: wave");
			webaudio_graph_destroy(graph);
			continue;
		}
		webaudio_source_set_wave(source, wave);
		webaudio_wave_release(wave);
		(void)webaudio_source_start(source, 0.0);
		render(graph, 2);
		ok = 1;
		for (frame = 0; frame < 256; frame++) {
			angle = 2.0 * PI * 440.0 * (double)frame / RATE;
			if (round == 0) {
				want = sin(angle);
			} else if (round == 1) {
				want = 2.0 * sin(angle);
			} else {
				want = (3.0 * cos(angle) + 4.0 * sin(angle)) / 5.0;
			}
			if (fabs(left[frame] - want) > 1e-4)
				ok = 0;
		}
		if (round == 0)
			check(ok, "13: a custom wave is normalized and its index 0 ignored");
		else if (round == 1)
			check(ok, "13: without normalization");
		else
			check(ok, "13: cosine and sine together peak at 1");
		webaudio_graph_destroy(graph);
	}
}

/* Row 14: a shape changed while sounding goes on from the same phase. */
static void
check_change(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_wave *square;
	double peak;
	double want;
	uint32_t frame;
	int ok;
	int error;

	graph = graph_new();
	source = source_new(graph, &webaudio_kind_oscillator);
	(void)webaudio_source_start(source, 0.0);
	render(graph, 1);
	error = webaudio_wave_shape(RATE, WEBAUDIO_SQUARE, &square);
	if (error != 0) {
		check(0, "14: wave");
		webaudio_graph_destroy(graph);
		return;
	}
	webaudio_source_set_wave(source, square);
	webaudio_wave_release(square);
	render(graph, 2);
	peak = shape_peak(WEBAUDIO_SQUARE);
	ok = 1;
	for (frame = 128; frame < 384; frame++) {
		want = shape_sum(WEBAUDIO_SQUARE, chosen_harmonics(440.0), fmod(440.0 * (double)frame / RATE, 1.0)) / peak;
		if (fabs(left[frame] - want) > 1e-3)
			ok = 0;
	}
	check(ok, "14: a changed shape keeps the phase");
	webaudio_graph_destroy(graph);
}

/* Row 15: failed allocations. */
static void
check_memory(
	void)
{
	static const float cosines[] = { 0.0f, 0.0f };
	static const float sines[] = { 0.0f, 1.0f };
	struct webaudio_graph *graph;
	struct webaudio_node *node;
	struct webaudio_buffer *buffer;
	struct webaudio_wave *wave;
	int error;
	int at;
	int refused;
	int made;

	refused = 0;
	made = 0;
	for (at = 0; at < 8; at++) {
		allocations_left = at;
		error = webaudio_buffer_create(RATE, 2, 16, &buffer);
		allocations_left = -1;
		if (error == ENOMEM) {
			refused++;
		} else if (error == 0) {
			webaudio_buffer_release(buffer);
			made++;
		}
	}
	check(refused == 3 && made == 5, "15: a buffer is made whole or ENOMEM");

	graph = graph_new();
	refused = 0;
	made = 0;
	for (at = 0; at < 24; at++) {
		allocations_left = at;
		error = webaudio_node_create(graph, &webaudio_kind_buffer_source, &node);
		allocations_left = -1;
		if (error == ENOMEM)
			refused++;
		else if (error == 0)
			made++;
	}
	check(refused > 0 && made > 0 && refused + made == 24, "15: a buffer source is made whole or ENOMEM");

	allocations_left = 0;
	error = webaudio_wave_custom(RATE, cosines, sines, 2, 1, &wave);
	allocations_left = -1;
	check(error == ENOMEM, "15: a wave that cannot be made is ENOMEM");

	/* A table that cannot be made while computing is silence, and made later. */
	node = source_new(graph, &webaudio_kind_oscillator);
	error = webaudio_wave_custom(RATE, cosines, sines, 2, 0, &wave);
	if (error == 0) {
		webaudio_source_set_wave(node, wave);
		webaudio_wave_release(wave);
	}
	(void)webaudio_source_start(node, 0.0);
	allocations_left = 0;
	render(graph, 1);
	allocations_left = -1;
	check(error == 0 && left_is(0, 128, 0.0), "15: a table that cannot be made is silent");
	render(graph, 1);
	check(fabs(left[129]) > 0.01, "15: and made once there is memory");
	webaudio_graph_destroy(graph);
}

/* Acceptance: many short sources, released at once, go when they end. */
static void
check_short_lived(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_buffer *buffer;
	float out_left[WEBAUDIO_QUANTUM];
	float out_right[WEBAUDIO_QUANTUM];
	float *channels[2];
	uint32_t index;
	uint32_t most;
	uint32_t count;
	uint64_t at;
	int failed;

	buffer = ramp_new(4800, RATE);
	graph = graph_new();
	channels[0] = out_left;
	channels[1] = out_right;
	most = 0;
	failed = 0;
	for (index = 0; index < 1000; index++) {
		at = (uint64_t)index * 480U;
		while (webaudio_graph_frame(graph) < at)
			webaudio_graph_render(graph, channels);
		source = player_new(graph, buffer);
		if (webaudio_source_start(source, seconds((double)at)) != 0)
			failed = 1;
		webaudio_node_release(source);
		count = webaudio_graph_count(graph);
		if (count > most)
			most = count;
	}
	printf("     most nodes %u\n", most);
	check(!failed && most <= 20, "16: 1000 short sources leave no more than 20 nodes");
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
}

/* Times one second of 16 buffer sources and 16 oscillators, each through a gain. */
static int
bench(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_buffer *buffer;
	struct timespec start;
	struct timespec end;
	double milliseconds;
	int index;

	buffer = ramp_new(48000, RATE);
	graph = graph_new();
	for (index = 0; index < 32; index++) {
		gain = node_new(graph, &webaudio_kind_gain);
		(void)webaudio_connect(gain, 0, webaudio_graph_destination(graph), 0);
		set_param(gain, 0, 0.03f);
		if (index < 16) {
			source = node_new(graph, &webaudio_kind_buffer_source);
			webaudio_source_set_buffer(source, buffer);
			webaudio_source_set_loop(source, 1, 0.0, 0.0);
		} else {
			source = node_new(graph, &webaudio_kind_oscillator);
			set_param(source, 0, 110.0f * (float)(index - 15));
		}
		(void)webaudio_connect(source, 0, gain, 0);
		(void)webaudio_source_start(source, 0.0);
	}
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	render(graph, 375);
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	milliseconds = (double)(end.tv_sec - start.tv_sec) * 1000.0 + (double)(end.tv_nsec - start.tv_nsec) / 1.0e6;
	printf("bench: 1 s of 32 sources and 32 gains computed in %.2f ms\n", milliseconds);
	webaudio_graph_destroy(graph);
	webaudio_buffer_release(buffer);
	return 0;
}
