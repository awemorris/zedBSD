/*
 * Checks the worklet node of the Web Audio graph (webaudio/worklet.c): the
 * calls of its runner and what they are given, its outputs, its running and
 * ending, its parameters, its holding up of an offline computing, and the
 * changes another thread makes to the graph while the runner runs with the
 * graph's lock let go.  The test is the runner: it records each call and
 * writes input 0 times a gain plus a bias.  Every expected value is worked
 * out by hand from the rules of the node.  The threads of the engine go
 * through the test's table, which counts the locks the thread holds.
 *   browser-webaudio-worklet-host-test [threads]
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/effect.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "webaudio/source.h"
#include "webaudio/worklet.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The rate every graph of the test runs at. */
#define RATE		48000.0

/* The tags of the checks' nodes, and of the thread check's. */
#define TAGS		8U
#define MANY_TAGS	65536U

/* The inputs, outputs and parameters a call is recorded for. */
#define SIDES		4U

/* The quanta of the thread check, and the nodes its mutator holds at most. */
#define QUANTA		2000U
#define HELD		48U

/* The longest a run of the thread check waits (us). */
#define PAUSE_US	200U

/* What the runner of the test saw of one tag's calls. */
struct seen {
	int calls;
	uint64_t frame;
	double rate;
	uint32_t input_count;
	uint32_t output_count;
	uint32_t param_count;
	uint32_t in_channels[SIDES];
	float in_first[SIDES][2];	/* the first sample of the first two channels of each input */
	uint32_t out_channels[SIDES];
	float params[SIDES][3];		/* a parameter's samples 0, 64 and 127 */
	int each_frame[SIDES];
	int zeros;			/* every output was 0 before every call */
};

/* One thread of the thread check: its graph and the state of its random numbers. */
struct many {
	struct webaudio_graph *graph;
	uint32_t seed;
	int stop;			/* atomic: the mutator ends */
};

/* The locks of the engine's the thread holds. */
static PORTABLE_THREAD_LOCAL int locks_held;

/* The table of threads the test's table passes to. */
static const struct browser_threads *posix_threads;
static struct browser_threads counting_threads;

/* The checks that failed. */
static int failures;

/*
 * The allocations of the graph's files left to succeed before the next fails;
 * -1 lets every one succeed.  Set by the memory check only.
 */
static int allocations_left = -1;

/* What the runner saw by tag, and the order of the calls since it was last cleared. */
static struct seen seen[TAGS];
static uint32_t order[16];
static int order_count;

/* What a run of each tag writes and reports. */
static float gain_of[TAGS];
static float bias_of[TAGS];
static int result_of[TAGS];

/* The parameter a run writes or reads, and what it read. */
static struct webaudio_param *during_param;
static float during_value;

/* What a run does with the graph, once, while it runs; NULL for nothing. */
static void (*during)(void);
static struct webaudio_graph *during_graph;
static struct webaudio_node *during_node;
static struct webaudio_node *during_other;

/* The calls of after and gone, and whether each was made with the lock as it must be. */
static int afters;
static int gones;
static uint32_t gone_tag;
static int run_locked;
static int after_locked;
static int gone_unlocked;

/* The thread check: whether each tag's node is gone, how often, and the runs' sum of what they read. */
static int many_gone[MANY_TAGS];
static int many_runs_after_gone;
static int many_bad_calls;
static float many_sum;
static uint32_t many_run_seed = 12345;
static int many_ending;			/* atomic: every run fails from now on */
static int many_inside;			/* atomic: a run is under way */
static int many_runs;
static int many_changes_inside;		/* the changes made while a run was under way */

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static int allocation_allowed(void);
static void counting_lock(void *context, void *mutex);
static void counting_unlock(void *context, void *mutex);
static void check(int ok, const char *what);
static void forget(void);
static int probe_run(void *owner, const struct webaudio_worklet_call *call);
static void probe_after(void *owner);
static void probe_gone(void *owner, uint32_t tag);
static void passing_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static struct webaudio_graph *graph_new(int with_runner);
static struct webaudio_node *node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind);
static struct webaudio_node *constant_new(struct webaudio_graph *graph, float value);
static struct webaudio_node *worklet_new(struct webaudio_graph *graph, uint32_t inputs, uint32_t outputs, const uint32_t *counts, const struct webaudio_param_info *params, uint32_t param_count, uint32_t tag);
static struct webaudio_node *stereo_new(struct webaudio_graph *graph, float left, float right);
static void join(struct webaudio_node *from, struct webaudio_node *to);
static void into_destination(struct webaudio_graph *graph, struct webaudio_node *from);
static void render(struct webaudio_graph *graph, float out[2][WEBAUDIO_QUANTUM]);
static int all_are(const float *samples, float value);
static void check_example(void);
static void check_order(void);
static void check_no_runner(void);
static void check_inputs(void);
static void check_outputs(void);
static void check_params(void);
static void check_going_on(void);
static void check_failed(void);
static void during_changes(void);
static void check_during(void);
static void during_take_later(void);
static void check_during_later(void);
static void during_release_self(void);
static void during_take_self(void);
static void check_itself(void);
static void check_gone(void);
static void check_made(void);
static void check_after(void);
static void during_join_stale(void);
static void check_late(void);
static void check_muted(void);
static void check_errors(void);
static void check_memory(void);
static void during_start_zero(void);
static void during_start_current(void);
static void check_start_during(void);
static void during_write(void);
static void during_read(void);
static void during_ramp(void);
static void check_param_during(void);
static void check_cycle(void);
static struct webaudio_node *cycle_new(struct webaudio_graph *graph, struct webaudio_node **delay);
static uint32_t random_next(uint32_t *seed);
static void pause_us(uint32_t microseconds);
static int many_run(void *owner, const struct webaudio_worklet_call *call);
static void many_gone_of(void *owner, uint32_t tag);
static void many_mutate(void *argument);
static void check_threads(void);

/* The runner of the checks and of the thread check. */
static const struct webaudio_runner probe_runner = { probe_run, probe_after, probe_gone, NULL };
static const struct webaudio_runner many_runner = { many_run, NULL, many_gone_of, NULL };

/* A node that passes its input on and lets a cycle go through it. */
static const struct webaudio_kind delay_kind = {
	"test-delay", 1, 1, sizeof(struct webaudio_node), 1, NULL, NULL, passing_process, NULL, 0, 0
};

/* Two parameters: one with a value each frame, one with a value a quantum. */
static const struct webaudio_param_info two_params[2] = {
	{ "a", 0.5f, -1.0f, 2.0f, 1 },
	{ "k", 3.0f, 0.0f, 10.0f, 0 }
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

	/* The engine takes the program's threads, counted, before it makes a mutex. */
	posix_threads = browser_threads_posix();
	counting_threads = *posix_threads;
	counting_threads.mutex_lock = counting_lock;
	counting_threads.mutex_unlock = counting_unlock;
	error = browser_threads_set(&counting_threads);
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	/* The thread check is run by itself, so that each sanitizer runs it alone as well. */
	if (argc > 1 && strcmp(argv[1], "threads") == 0) {
		check_threads();
	} else {
		check_example();
		check_order();
		check_no_runner();
		check_inputs();
		check_outputs();
		check_params();
		check_going_on();
		check_failed();
		check_during();
		check_during_later();
		check_itself();
		check_gone();
		check_made();
		check_after();
		check_late();
		check_muted();
		check_errors();
		check_memory();
		check_start_during();
		check_param_during();
		check_cycle();
	}

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* The graph's malloc, refused when the check says so. */
void *
webaudio_test_malloc(
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;

	/* Succeeded: as malloc does. */
	return malloc(size);
}

/* The graph's calloc. */
void *
webaudio_test_calloc(
	size_t count,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;

	/* Succeeded: as calloc does. */
	return calloc(count, size);
}

/* The graph's realloc. */
void *
webaudio_test_realloc(
	void *pointer,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;

	/* Succeeded: as realloc does. */
	return realloc(pointer, size);
}

/* Takes one of the allocations left, or refuses. */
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

/* Takes a mutex of the engine's and counts it. */
static void
counting_lock(
	void *context,
	void *mutex)
{
	posix_threads->mutex_lock(context, mutex);
	locks_held++;
}

/* Gives a mutex back. */
static void
counting_unlock(
	void *context,
	void *mutex)
{
	locks_held--;
	posix_threads->mutex_unlock(context, mutex);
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

/* Forgets what the runner saw and sets every tag to double its input and go on. */
static void
forget(
	void)
{
	uint32_t tag;

	memset(seen, 0, sizeof(seen));
	for (tag = 0; tag < TAGS; tag++) {
		seen[tag].zeros = 1;
		gain_of[tag] = 2.0f;
		bias_of[tag] = 0.0f;
		result_of[tag] = 1;
	}
	order_count = 0;
	during = NULL;
	afters = 0;
	gones = 0;
	gone_tag = 0;
	run_locked = 0;
	after_locked = 0;
	gone_unlocked = 0;
}

/* Records a call, does what the check asked with the graph, and writes input 0 times the gain plus the bias. */
static int
probe_run(
	void *owner,
	const struct webaudio_worklet_call *call)
{
	const struct webaudio_worklet_side *in;
	struct webaudio_worklet_side *out;
	struct seen *saw;
	uint32_t index;
	uint32_t channel;
	uint32_t frame;
	float value;
	void (*act)(void);

	(void)owner;
	if (locks_held != 0)
		run_locked = 1;

	saw = &seen[call->tag];
	saw->calls++;
	saw->frame = call->frame;
	saw->rate = call->rate;
	saw->input_count = call->input_count;
	saw->output_count = call->output_count;
	saw->param_count = call->param_count;
	for (index = 0; index < call->input_count && index < SIDES; index++) {
		in = &call->inputs[index];
		saw->in_channels[index] = in->channels;
		saw->in_first[index][0] = 0.0f;
		saw->in_first[index][1] = 0.0f;
		for (channel = 0; channel < in->channels && channel < 2U; channel++)
			saw->in_first[index][channel] = in->samples[channel * WEBAUDIO_QUANTUM];
	}
	for (index = 0; index < call->param_count && index < SIDES; index++) {
		saw->params[index][0] = call->params[index * WEBAUDIO_QUANTUM];
		saw->params[index][1] = call->params[index * WEBAUDIO_QUANTUM + 64U];
		saw->params[index][2] = call->params[index * WEBAUDIO_QUANTUM + 127U];
		saw->each_frame[index] = call->each_frame[index];
	}
	if (order_count < 16) {
		order[order_count] = call->tag;
		order_count++;
	}

	/* The check's changes to the graph, once. */
	act = during;
	during = NULL;
	if (act != NULL)
		act();

	for (index = 0; index < call->output_count; index++) {
		out = &call->outputs[index];
		if (index < SIDES)
			saw->out_channels[index] = out->channels;
		for (channel = 0; channel < out->channels; channel++) {
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
				if (out->samples[channel * WEBAUDIO_QUANTUM + frame] != 0.0f)
					saw->zeros = 0;
				value = bias_of[call->tag];
				if (call->input_count != 0 && channel < call->inputs[0].channels)
					value += call->inputs[0].samples[channel * WEBAUDIO_QUANTUM + frame] * gain_of[call->tag];
				out->samples[channel * WEBAUDIO_QUANTUM + frame] = value;
			}
		}
	}

	return result_of[call->tag];
}

/* Counts the end of a quantum with a run, and reads the graph, which the lock let go allows. */
static void
probe_after(
	void *owner)
{
	(void)owner;
	if (locks_held != 0)
		after_locked = 1;
	afters++;
	if (during_graph != NULL)
		(void)webaudio_graph_frame(during_graph);
}

/* Counts a node that went. */
static void
probe_gone(
	void *owner,
	uint32_t tag)
{
	(void)owner;
	if (locks_held == 0)
		gone_unlocked = 1;
	gones++;
	gone_tag = tag;
}

/* The delay kind: its input is its output. */
static void
passing_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *input;
	struct webaudio_bus *output;

	(void)quantum;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;
	if (webaudio_bus_set(output, input->channels) != 0)
		return;
	memcpy(output->samples, input->samples, (size_t)input->channels * WEBAUDIO_QUANTUM * sizeof(float));
	output->silent = input->silent;
}

/* Makes a graph of two channels, with the probe runner or nobody. */
static struct webaudio_graph *
graph_new(
	int with_runner)
{
	struct webaudio_graph *graph;
	int error;

	error = webaudio_graph_create(RATE, 2, &graph);
	if (error != 0) {
		printf("FAIL graph %d\n", error);
		exit(1);
	}
	if (with_runner)
		webaudio_graph_set_runner(graph, &probe_runner);
	during_graph = graph;
	return graph;
}

/* Makes a node of a kind. */
static struct webaudio_node *
node_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind)
{
	struct webaudio_node *node;
	int error;

	error = webaudio_node_create(graph, kind, &node);
	if (error != 0) {
		printf("FAIL node %d\n", error);
		exit(1);
	}
	return node;
}

/* Makes a started source of one value. */
static struct webaudio_node *
constant_new(
	struct webaudio_graph *graph,
	float value)
{
	struct webaudio_node *node;

	node = node_new(graph, &webaudio_kind_constant);
	(void)webaudio_param_write(webaudio_node_param(node, 0), value);
	(void)webaudio_source_start(node, 0.0);
	return node;
}

/* Makes a worklet node of a tag, not started and not reported made. */
static struct webaudio_node *
worklet_new(
	struct webaudio_graph *graph,
	uint32_t inputs,
	uint32_t outputs,
	const uint32_t *counts,
	const struct webaudio_param_info *params,
	uint32_t param_count,
	uint32_t tag)
{
	struct webaudio_worklet_setting setting;
	struct webaudio_node *node;
	int error;

	setting.counts = counts;
	setting.outputs = outputs;
	setting.params = params;
	setting.param_count = param_count;
	setting.tag = tag;
	error = webaudio_node_make(graph, &webaudio_kind_worklet, inputs, outputs, &setting, &node);
	if (error != 0) {
		printf("FAIL worklet %d\n", error);
		exit(1);
	}
	return node;
}

/* Makes a started buffer source of two channels, long enough for the checks. */
static struct webaudio_node *
stereo_new(
	struct webaudio_graph *graph,
	float left,
	float right)
{
	struct webaudio_buffer *buffer;
	struct webaudio_node *node;
	uint32_t frame;
	int error;

	error = webaudio_buffer_create(RATE, 2, 64U * WEBAUDIO_QUANTUM, &buffer);
	if (error != 0) {
		printf("FAIL buffer %d\n", error);
		exit(1);
	}
	for (frame = 0; frame < buffer->length; frame++) {
		buffer->samples[0][frame] = left;
		buffer->samples[1][frame] = right;
	}
	node = node_new(graph, &webaudio_kind_buffer_source);
	webaudio_source_set_buffer(node, buffer);
	webaudio_buffer_release(buffer);
	(void)webaudio_source_start(node, 0.0);
	return node;
}

/* Connects the first output of a node to the first input of another. */
static void
join(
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

/* Connects a node to the destination. */
static void
into_destination(
	struct webaudio_graph *graph,
	struct webaudio_node *from)
{
	join(from, webaudio_graph_destination(graph));
}

/* Renders one quantum. */
static void
render(
	struct webaudio_graph *graph,
	float out[2][WEBAUDIO_QUANTUM])
{
	float *planes[2];

	planes[0] = out[0];
	planes[1] = out[1];
	webaudio_graph_render(graph, planes);
}

/* Whether every sample of a channel is a value. */
static int
all_are(
	const float *samples,
	float value)
{
	uint32_t frame;

	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
		if (samples[frame] != value) {
			printf("frame %u: %f, not %f\n", frame, (double)samples[frame], (double)value);
			return 0;
		}
	}
	return 1;
}

/* The frame the graph was at, read while a run was under way. */
static uint64_t frame_during;

/* Reads the graph's frame from within a run. */
static void
during_frame(
	void)
{
	frame_during = webaudio_graph_frame(during_graph);
}

/* A constant of 1 through a doubling worklet is 2, once a quantum, without the lock. */
static void
check_example(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	source = constant_new(graph, 1.0f);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	webaudio_worklet_made(graph, 1);
	join(source, worklet);
	into_destination(graph, worklet);

	frame_during = 99;
	during = during_frame;
	render(graph, out);
	check(all_are(out[0], 2.0f) && all_are(out[1], 2.0f), "row 1: a constant of 1 doubled by the runner is 2 at the destination, with no delay");
	check(seen[1].calls == 1 && seen[1].frame == 0 && seen[1].rate == RATE && frame_during == 0, "row 1: run once in the quantum, at its frame, and the graph can be read meanwhile");
	check(!run_locked, "row 1: run without the graph's lock");
	render(graph, out);
	check(seen[1].calls == 2 && seen[1].frame == 128 && all_are(out[0], 2.0f), "row 1: once again in the next quantum");
	webaudio_graph_destroy(graph);
}

/* Two worklets in a row are run in the nodes' order, the second on what the first gave. */
static void
check_order(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *first;
	struct webaudio_node *second;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	source = constant_new(graph, 1.0f);
	second = worklet_new(graph, 1, 1, NULL, NULL, 0, 2);
	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(second);
	webaudio_worklet_start(first);
	join(source, first);
	join(first, second);
	into_destination(graph, second);
	render(graph, out);
	check(order_count == 2 && order[0] == 1 && order[1] == 2, "row 1: two worklets are run in the order of the graph");
	check(all_are(out[0], 4.0f), "row 1: the second reads what the first gave this quantum");
	webaudio_graph_destroy(graph);
}

/* With nobody to run it, or a run that did not happen, a node is silent and stays. */
static void
check_no_runner(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(0);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	render(graph, out);
	render(graph, out);
	check(seen[1].calls == 0 && all_are(out[0], 0.0f) && webaudio_graph_active(graph), "row 2: with no runner the output is silent and the node runs on");

	webaudio_graph_set_runner(graph, &probe_runner);
	result_of[1] = WEBAUDIO_WORKLET_ABSENT;
	bias_of[1] = 99.0f;
	render(graph, out);
	check(all_are(out[0], 0.0f), "row 2: a run that reports it did not happen is silent");
	render(graph, out);
	check(seen[1].calls == 2 && all_are(out[0], 0.0f) && webaudio_graph_active(graph), "row 2: and the node is run again");
	webaudio_graph_destroy(graph);
}

/* What the inputs are given: nothing for an input nothing active feeds, the mix for another. */
static void
check_inputs(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *worklet;
	struct webaudio_node *gain;
	struct webaudio_node *idle;
	struct webaudio_node *first;
	struct webaudio_node *second;
	struct webaudio_node *silent;
	struct webaudio_node *stereo;
	float out[2][WEBAUDIO_QUANTUM];
	int error;

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 2, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	render(graph, out);
	check(seen[1].input_count == 2 && seen[1].in_channels[0] == 0 && seen[1].in_channels[1] == 0, "row 3: an input with nothing connected has no channel");

	/* A gain with nothing into it and a source not started are not active. */
	gain = node_new(graph, &webaudio_kind_gain);
	idle = node_new(graph, &webaudio_kind_constant);
	join(gain, worklet);
	error = webaudio_connect(idle, 0, worklet, 1);
	if (error != 0)
		printf("FAIL connect %d\n", error);
	render(graph, out);
	check(seen[1].in_channels[0] == 0 && seen[1].in_channels[1] == 0, "row 3: an input fed only by nodes not active has no channel");
	(void)webaudio_source_start(idle, 0.0);
	render(graph, out);
	check(seen[1].in_channels[1] == 1 && seen[1].in_first[1][0] == 1.0f, "row 4: once its source starts, the input has its channel");

	/* Two sources into one input are mixed: 0.25 and 0.5 make 0.75. */
	first = constant_new(graph, 0.25f);
	second = constant_new(graph, 0.5f);
	join(first, worklet);
	join(second, worklet);
	render(graph, out);
	check(seen[1].in_channels[0] == 1 && seen[1].in_first[0][0] == 0.75f, "row 4: the input is the mix of what feeds it");

	/* A source of zeros is active: a channel of zeros. */
	(void)webaudio_disconnect(first, 0, worklet, 0);
	(void)webaudio_disconnect(second, 0, worklet, 0);
	silent = constant_new(graph, 0.0f);
	join(silent, worklet);
	render(graph, out);
	check(seen[1].in_channels[0] == 1 && seen[1].in_first[0][0] == 0.0f, "row 4: an active source of silence gives a channel of zeros");

	/* Two channels keep two. */
	(void)webaudio_disconnect(silent, 0, worklet, 0);
	stereo = stereo_new(graph, 0.5f, -0.25f);
	join(stereo, worklet);
	render(graph, out);
	check(seen[1].in_channels[0] == 2 && seen[1].in_first[0][0] == 0.5f && seen[1].in_first[0][1] == -0.25f, "row 4: two channels stay two");

	/* Through a gain the source's ending leaves the input with nothing again. */
	(void)webaudio_disconnect(stereo, 0, worklet, 0);
	join(idle, gain);
	render(graph, out);
	check(seen[1].in_channels[0] == 1, "row 4: a node fed by an active one is active");
	(void)webaudio_source_stop(idle, 0.0);
	render(graph, out);
	render(graph, out);
	check(seen[1].in_channels[0] == 0 && seen[1].in_channels[1] == 0, "row 3: after the source ended the inputs have no channel");
	webaudio_graph_destroy(graph);
}

/* The channels of the outputs, and their zeros before each run. */
static void
check_outputs(
	void)
{
	static const uint32_t three[1] = { 3 };
	static const uint32_t pair[2] = { 0, 4 };
	struct webaudio_graph *graph;
	struct webaudio_node *stereo;
	struct webaudio_node *worklet;
	struct webaudio_node *counted;
	struct webaudio_node *two_in;
	struct webaudio_node *two_out;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	stereo = stereo_new(graph, 0.5f, -0.25f);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	counted = worklet_new(graph, 1, 1, three, NULL, 0, 2);
	two_in = worklet_new(graph, 2, 1, NULL, NULL, 0, 3);
	two_out = worklet_new(graph, 1, 2, pair, NULL, 0, 4);
	gain_of[1] = 1.0f;
	join(stereo, worklet);
	join(stereo, counted);
	join(stereo, two_in);
	(void)webaudio_connect(stereo, 0, two_in, 1);
	join(stereo, two_out);
	webaudio_worklet_start(worklet);
	webaudio_worklet_start(counted);
	webaudio_worklet_start(two_in);
	webaudio_worklet_start(two_out);
	into_destination(graph, worklet);
	render(graph, out);
	check(seen[1].out_channels[0] == 2 && all_are(out[0], 0.5f) && all_are(out[1], -0.25f), "row 5: one input and one output: the input's channels");
	check(seen[2].out_channels[0] == 3, "row 5: a count given is the output's");
	check(seen[3].out_channels[0] == 1, "row 5: else one channel where there are two inputs");
	check(seen[4].out_channels[0] == 1 && seen[4].out_channels[1] == 4, "row 5: two outputs: one channel for none given, four for four");
	render(graph, out);
	check(seen[1].zeros && seen[2].zeros && seen[3].zeros && seen[4].zeros, "row 6: the outputs are zeros before each run");

	(void)webaudio_disconnect(stereo, 0, worklet, 0);
	bias_of[1] = 2.0f;
	render(graph, out);
	check(seen[1].out_channels[0] == 1 && all_are(out[0], 2.0f) && all_are(out[1], 2.0f), "row 5: with no input the one output has one channel");
	webaudio_graph_destroy(graph);
}

/* The parameters of one node: their values each frame or one a quantum, scheduled and connected. */
static void
check_params(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *worklet;
	struct webaudio_node *source;
	struct webaudio_param *a;
	struct webaudio_param *k;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 0, 1, NULL, two_params, 2, 1);
	webaudio_worklet_start(worklet);
	a = webaudio_node_param(worklet, 0);
	k = webaudio_node_param(worklet, 1);
	check(a != NULL && k != NULL && webaudio_node_param(worklet, 2) == NULL, "row 7: the node has its two parameters");
	render(graph, out);
	check(seen[1].param_count == 2 && seen[1].each_frame[0] && !seen[1].each_frame[1], "row 7: one has a value each frame, one a quantum");
	check(seen[1].params[0][0] == 0.5f && seen[1].params[0][1] == 0.5f && seen[1].params[0][2] == 0.5f && seen[1].params[1][0] == 3.0f, "row 7: their defaults, a still one spread over the quantum");

	/* From frame 128 a ramp from 0 to 1 over one quantum: n/128 at frame 128 + n. */
	(void)webaudio_param_set(a, 0.0f, 128.0 / RATE);
	(void)webaudio_param_linear(a, 1.0f, 256.0 / RATE);
	render(graph, out);
	check(seen[1].params[0][0] == 0.0f && seen[1].params[0][1] == 0.5f && seen[1].params[0][2] == 127.0f / 128.0f, "row 7: a ramp has its value each frame");

	/* Past the range is held to it, and what is connected is added. */
	(void)webaudio_param_set(a, 5.0f, 256.0 / RATE);
	source = constant_new(graph, 0.25f);
	(void)webaudio_param_connect(source, 0, k);
	render(graph, out);
	check(seen[1].params[0][0] == 2.0f, "row 7: held to the range");
	check(seen[1].params[1][0] == 3.25f, "row 7: what is connected is added");
	webaudio_graph_destroy(graph);
}

/* What the runner reports: go on, go on while fed, and the running that follows. */
static void
check_going_on(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];
	int calls;

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	bias_of[1] = 3.0f;
	render(graph, out);
	render(graph, out);
	render(graph, out);
	check(seen[1].calls == 3 && all_are(out[0], 3.0f), "row 8: a run that goes on is called each quantum, with no input");

	source = constant_new(graph, 1.0f);
	join(source, worklet);
	result_of[1] = 0;
	render(graph, out);
	render(graph, out);
	check(seen[1].calls == 5 && all_are(out[0], 5.0f) && !webaudio_graph_has_ended(graph), "row 9: going on while fed, its output is used and it is called again");

	/* The source goes; the node is not called for that: it is silent and ends. */
	(void)webaudio_disconnect(source, 0, worklet, 0);
	(void)webaudio_source_stop(source, 0.0);
	webaudio_node_release(source);
	render(graph, out);
	check(seen[1].calls == 5 && all_are(out[0], 0.0f), "row 10: with no active input it is not called and is silent");
	check(webaudio_graph_ended(graph) == worklet && !webaudio_graph_active(graph), "row 10: and it ends as a source does");
	render(graph, out);
	check(seen[1].calls == 5 && all_are(out[0], 0.0f), "row 10: an ended one is not called and is silent");

	/* An active input calls it again; going on makes it a source once more. */
	source = constant_new(graph, 1.0f);
	join(source, worklet);
	render(graph, out);
	check(seen[1].calls == 6 && all_are(out[0], 5.0f), "row 11: an active input calls it again");
	(void)webaudio_disconnect(source, 0, worklet, 0);
	render(graph, out);
	calls = seen[1].calls;
	check(calls == 6 && all_are(out[0], 0.0f), "row 11: not a source again, it is silent without the input");
	join(source, worklet);
	result_of[1] = 1;
	render(graph, out);
	(void)webaudio_disconnect(source, 0, worklet, 0);
	render(graph, out);
	check(seen[1].calls == calls + 2 && all_are(out[0], 3.0f), "row 11: going on, it is a source again and runs with no input");
	webaudio_graph_destroy(graph);
	check(!gone_unlocked, "row 15: a node that goes with its graph is told with the lock held");

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	result_of[1] = 0;
	bias_of[1] = 3.0f;
	render(graph, out);
	check(seen[1].calls == 1 && all_are(out[0], 3.0f), "row 10: a node never fed is run, and the output of that run is used");
	render(graph, out);
	check(seen[1].calls == 1 && all_are(out[0], 0.0f) && webaudio_graph_ended(graph) == worklet, "row 10: and it has ended");
	webaudio_graph_destroy(graph);
}

/* A failed run silences the node for good. */
static void
check_failed(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	struct webaudio_node *after;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	result_of[1] = WEBAUDIO_WORKLET_FAILED;
	bias_of[1] = 99.0f;
	render(graph, out);
	check(seen[1].calls == 1 && all_are(out[0], 0.0f), "row 12: a failed run is silent in its own quantum");
	check(webaudio_graph_ended(graph) == worklet && !webaudio_graph_active(graph), "row 12: and ends as a source");
	source = constant_new(graph, 1.0f);
	join(source, worklet);
	result_of[1] = 1;
	render(graph, out);
	check(seen[1].calls == 1 && all_are(out[0], 0.0f), "row 12: it is called no more, though fed");
	webaudio_graph_destroy(graph);

	/* What a failed node feeds hears an input of no channel, though the failed one is fed. */
	forget();
	graph = graph_new(1);
	source = constant_new(graph, 1.0f);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	join(source, worklet);
	after = worklet_new(graph, 1, 1, NULL, NULL, 0, 2);
	webaudio_worklet_start(after);
	join(worklet, after);
	into_destination(graph, after);
	result_of[1] = WEBAUDIO_WORKLET_FAILED;
	render(graph, out);
	check(seen[2].calls == 1 && seen[2].in_channels[0] == 0, "row 12: a node that fails feeds nothing active in that quantum");
	render(graph, out);
	check(seen[2].calls == 2 && seen[2].in_channels[0] == 0, "row 12: nor after, though it is still fed");
	webaudio_graph_destroy(graph);
}

/* Changes the graph from within a run, as another thread would while the lock is let go. */
static void
during_changes(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *node;
	uint32_t index;

	graph = during_graph;
	frame_during = webaudio_graph_frame(graph);
	source = constant_new(graph, 10.0f);
	into_destination(graph, source);

	/* Many nodes, so that the graph's arrays grow while the order is walked. */
	for (index = 0; index < 100U; index++) {
		node = node_new(graph, &webaudio_kind_gain);
		join(during_node, node);
		webaudio_node_release(node);
	}

	(void)webaudio_param_write(webaudio_node_param(during_node, 0), 4.0f);
	(void)webaudio_disconnect(during_other, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
	(void)webaudio_graph_count(graph);
}

/* A connection made during a run feeds from the next quantum; the other changes are safe. */
static void
check_during(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	struct webaudio_node *gain;
	struct webaudio_node *hundred;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	source = constant_new(graph, 1.0f);
	gain = node_new(graph, &webaudio_kind_gain);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	hundred = constant_new(graph, 100.0f);
	webaudio_worklet_start(worklet);
	join(source, worklet);
	join(worklet, gain);
	into_destination(graph, gain);
	into_destination(graph, hundred);

	during = during_changes;
	during_node = gain;
	during_other = hundred;
	render(graph, out);
	check(frame_during == 0, "row 13: the frame is read during a run without waiting");
	check(all_are(out[0], 8.0f) || all_are(out[0], 108.0f), "row 13: a source connected during a run does not feed that quantum");
	render(graph, out);
	check(all_are(out[0], 18.0f), "row 13: it feeds from the next, and what was disconnected is gone");
	webaudio_graph_destroy(graph);
}

/* Takes the node after the running worklet out of the graph. */
static void
during_take_later(
	void)
{
	webaudio_node_release(during_node);
	(void)webaudio_disconnect(during_other, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
}

/* A node later in the order that is taken out during a run is not computed, and goes at the quantum's end. */
static void
check_during_later(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *first;
	struct webaudio_node *second;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t count;

	forget();
	graph = graph_new(1);
	source = constant_new(graph, 1.0f);
	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	second = worklet_new(graph, 1, 1, NULL, NULL, 0, 2);
	webaudio_worklet_start(first);
	result_of[2] = 0;
	join(source, first);
	join(first, second);
	into_destination(graph, second);
	render(graph, out);
	check(seen[2].calls == 1 && all_are(out[0], 4.0f), "row 13: two worklets before a change, the second not a source");
	count = webaudio_graph_count(graph);

	during = during_take_later;
	during_node = second;
	during_other = first;
	gones = 0;
	render(graph, out);
	check(seen[2].calls == 1 && all_are(out[0], 0.0f), "row 13: a node taken out before its turn is not computed");
	check(gones == 1 && gone_tag == 2 && webaudio_graph_count(graph) == count - 1U && !gone_unlocked, "row 15: it goes once, at the end of the quantum, with the lock held");
	render(graph, out);
	check(seen[1].calls == 3 && gones == 1, "row 13: the graph goes on");
	webaudio_graph_destroy(graph);
}

/* Lets the running node's hold go. */
static void
during_release_self(
	void)
{
	webaudio_node_release(during_node);
}

/* Takes the running node out: its input goes, and nothing else keeps it. */
static void
during_take_self(
	void)
{
	webaudio_node_release(during_node);
	(void)webaudio_disconnect(during_other, 0, during_node, 0);
}

/* The running node let go during its own run stays while it runs, and is taken out safely where nothing keeps it. */
static void
check_itself(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	bias_of[1] = 2.0f;
	during = during_release_self;
	during_node = worklet;
	render(graph, out);
	check(all_are(out[0], 2.0f) && gones == 0, "row 14: a running node let go during its run gives its output");
	render(graph, out);
	check(seen[1].calls == 2 && all_are(out[0], 2.0f), "row 14: and goes on");
	result_of[1] = 0;
	render(graph, out);
	check(all_are(out[0], 2.0f) && gones == 1 && gone_tag == 1, "row 14: once it ends it goes");
	webaudio_graph_destroy(graph);

	forget();
	graph = graph_new(1);
	source = constant_new(graph, 1.0f);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 3);
	join(source, worklet);
	into_destination(graph, worklet);
	during = during_take_self;
	during_node = worklet;
	during_other = source;
	render(graph, out);
	check(seen[3].calls == 1 && all_are(out[0], 0.0f) && gones == 1 && gone_tag == 3, "row 14: a node taken out during its own run takes nothing from it and goes at the end");
	render(graph, out);
	check(seen[3].calls == 1 && webaudio_graph_count(graph) == 2U, "row 14: only the source and the destination are left");
	webaudio_graph_destroy(graph);
}

/* gone: once, at once outside a quantum, on the releasing thread with the lock held. */
static void
check_gone(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 5);
	render(graph, out);
	webaudio_node_release(worklet);
	check(gones == 1 && gone_tag == 5 && !gone_unlocked, "row 15: a node that goes is told of once, at once, with the lock held");
	render(graph, out);
	check(gones == 1, "row 15: and only once");
	webaudio_graph_set_runner(graph, NULL);
	webaudio_graph_destroy(graph);
}

/* A new node holds up the computing until it is reported made, or goes, or the runner does. */
static void
check_made(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *first;
	struct webaudio_node *second;

	forget();
	graph = graph_new(1);
	check(!webaudio_graph_blocked(graph), "row 16: nothing waits at first");
	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	check(webaudio_graph_blocked(graph), "row 16: a node just made holds up the computing");
	webaudio_worklet_made(graph, 1);
	check(!webaudio_graph_blocked(graph), "row 16: reported made, it no longer does");
	webaudio_worklet_made(graph, 1);
	second = worklet_new(graph, 1, 1, NULL, NULL, 0, 2);
	check(webaudio_graph_blocked(graph), "row 16: told twice is as told once: the next one holds it up");
	webaudio_worklet_made(graph, 2);
	check(!webaudio_graph_blocked(graph), "row 16: and it is let go once");
	webaudio_node_release(first);
	webaudio_node_release(second);

	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 3);
	webaudio_node_release(first);
	check(!webaudio_graph_blocked(graph), "row 16: a node that goes holds up nothing");

	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 4);
	webaudio_graph_set_runner(graph, NULL);
	check(!webaudio_graph_blocked(graph), "row 16: with the runner gone nothing waits");
	webaudio_worklet_made(graph, 4);
	check(!webaudio_graph_blocked(graph), "row 16: and a report then changes nothing");
	webaudio_node_release(first);

	/* Nobody comes to make the processor of a node made after the runner went, until one is named. */
	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 5);
	check(!webaudio_graph_blocked(graph), "row 16: a node made after the runner went holds up nothing");
	webaudio_graph_set_runner(graph, &probe_runner);
	second = worklet_new(graph, 1, 1, NULL, NULL, 0, 6);
	check(webaudio_graph_blocked(graph), "row 16: with a runner named again a new one holds it up");
	webaudio_node_release(first);
	webaudio_node_release(second);
	webaudio_graph_destroy(graph);
}

/* after: once for a quantum with a run, however many, and none without. */
static void
check_after(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *first;
	struct webaudio_node *second;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	render(graph, out);
	check(afters == 0, "row 17: no run, no after");
	first = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	second = worklet_new(graph, 1, 1, NULL, NULL, 0, 2);
	webaudio_worklet_start(first);
	webaudio_worklet_start(second);
	render(graph, out);
	check(seen[1].calls == 1 && seen[2].calls == 1 && afters == 1 && !after_locked, "row 17: two runs, one after, without the lock");
	result_of[1] = 0;
	result_of[2] = 0;
	render(graph, out);
	render(graph, out);
	check(afters == 2, "row 17: none for a quantum where nothing ran");
	webaudio_graph_destroy(graph);
}

/* The stale node and the delay of the late check. */
static struct webaudio_node *stale_node;
static struct webaudio_node *late_node;

/* Connects the stale node to the delay of the cycle. */
static void
during_join_stale(
	void)
{
	join(stale_node, late_node);
}

/*
 * A node on a delay's cycle reads a quantum late: a source connected to it
 * during a run, whose bus is left from long ago, is read only once it was
 * computed again, as when connected between two quanta.
 */
static void
check_late(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	source = constant_new(graph, 7.0f);
	stale_node = node_new(graph, &webaudio_kind_gain);
	join(source, stale_node);
	into_destination(graph, stale_node);
	render(graph, out);
	check(all_are(out[0], 7.0f), "late: the node is computed once, holding 7");
	(void)webaudio_disconnect(stale_node, 0, webaudio_graph_destination(graph), 0);
	(void)webaudio_param_write(webaudio_node_param(source, 0), 1.0f);

	/* A delay in a cycle with a silent gain, heard at the destination. */
	late_node = node_new(graph, &delay_kind);
	gain = node_new(graph, &webaudio_kind_gain);
	(void)webaudio_param_write(webaudio_node_param(gain, 0), 0.0f);
	join(late_node, gain);
	join(gain, late_node);
	into_destination(graph, late_node);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	render(graph, out);
	render(graph, out);
	check(all_are(out[0], 0.0f), "late: the cycle is silent before");

	during = during_join_stale;
	render(graph, out);
	check(all_are(out[0], 0.0f), "late: the quantum of the connection does not read it");
	render(graph, out);
	check(all_are(out[0], 0.0f), "late: nor the next, which would read what was left in its bus");
	render(graph, out);
	check(all_are(out[0], 1.0f), "late: then what it gave, computed again");
	webaudio_graph_destroy(graph);
}

/* In a cycle without a delay the node is silent; a running one is still run, with nothing coming in. */
static void
check_muted(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *gain;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	forget();
	graph = graph_new(1);
	gain = node_new(graph, &webaudio_kind_gain);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	join(worklet, gain);
	join(gain, worklet);
	into_destination(graph, worklet);
	bias_of[1] = 5.0f;
	render(graph, out);
	check(seen[1].calls == 1 && seen[1].in_channels[0] == 0 && all_are(out[0], 0.0f), "muted: run with no input, and silent");
	webaudio_graph_destroy(graph);
}

/* The settings refused, and a list of parameters given to a node already in the graph. */
static void
check_errors(
	void)
{
	static const uint32_t high[1] = { 33 };
	static const uint32_t one[1] = { 1 };
	struct webaudio_worklet_setting setting;
	struct webaudio_graph *graph;
	struct webaudio_node *node;
	int error;

	forget();
	graph = graph_new(1);
	error = webaudio_node_create(graph, &webaudio_kind_worklet, &node);
	check(error == EINVAL, "errors: a node needs a setting");

	setting.counts = high;
	setting.outputs = 1;
	setting.params = NULL;
	setting.param_count = 0;
	setting.tag = 0;
	error = webaudio_node_make(graph, &webaudio_kind_worklet, 1, 1, &setting, &node);
	check(error == ERANGE, "errors: 33 channels of an output are refused");
	setting.counts = one;
	error = webaudio_node_make(graph, &webaudio_kind_worklet, 1, 2, &setting, &node);
	check(error == EINVAL, "errors: a count for each output");
	setting.counts = NULL;
	setting.param_count = 1;
	error = webaudio_node_make(graph, &webaudio_kind_worklet, 1, 1, &setting, &node);
	check(error == EINVAL && !webaudio_graph_blocked(graph), "errors: a list of parameters is needed for a count of them");

	node = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_graph_lock(graph);
	error = webaudio_node_set_params(node, two_params, 2);
	webaudio_graph_unlock(graph);
	check(error == EINVAL && webaudio_node_param(node, 0) == NULL, "errors: parameters are not given to a node in the graph");
	webaudio_graph_destroy(graph);
}

/* Every allocation that fails while a node is made leaves nothing behind, and one during a quantum is silence. */
static void
check_memory(
	void)
{
	static const uint32_t counts[2] = { 2, 1 };
	struct webaudio_worklet_setting setting;
	struct webaudio_graph *graph;
	struct webaudio_node *node;
	struct webaudio_node *stereo;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t count;
	int left;
	int error;
	int all;

	forget();
	graph = graph_new(1);
	setting.counts = counts;
	setting.outputs = 2;
	setting.params = two_params;
	setting.param_count = 2;
	setting.tag = 1;
	count = webaudio_graph_count(graph);
	all = 1;
	for (left = 0; left < 200; left++) {
		allocations_left = left;
		error = webaudio_node_make(graph, &webaudio_kind_worklet, 2, 2, &setting, &node);
		allocations_left = -1;
		if (error == 0)
			break;
		if (error != ENOMEM || node != NULL || webaudio_graph_blocked(graph) || webaudio_graph_count(graph) != count)
			all = 0;
	}
	check(all && left > 10 && left < 200, "memory: each failed allocation is ENOMEM and nothing is left");

	webaudio_worklet_start(node);
	stereo = stereo_new(graph, 0.5f, 0.5f);
	join(stereo, node);
	into_destination(graph, node);
	all = 1;
	for (left = 0; left < 8; left++) {
		allocations_left = left;
		render(graph, out);
		allocations_left = -1;
		if (out[0][0] != 0.0f && out[0][0] != 1.0f)
			all = 0;
	}
	render(graph, out);
	check(all && all_are(out[0], 1.0f), "memory: a quantum without memory is silent, and the next is whole");
	webaudio_graph_destroy(graph);
}

/* The next of a sequence of random numbers (xorshift). */
static uint32_t
random_next(
	uint32_t *seed)
{
	uint32_t value;

	value = *seed;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*seed = value;
	return value;
}

/* Waits some microseconds. */
static void
pause_us(
	uint32_t microseconds)
{
	struct timespec pause;

	pause.tv_sec = 0;
	pause.tv_nsec = (long)microseconds * 1000L;
	(void)nanosleep(&pause, NULL);
}

/* The runner of the thread check: waits, reads all it is given, writes all it may, and reports at random. */
static int
many_run(
	void *owner,
	const struct webaudio_worklet_call *call)
{
	uint32_t index;
	uint32_t sample;
	uint32_t pick;

	(void)owner;
	if (locks_held != 0)
		run_locked = 1;
	if (many_gone[call->tag] != 0)
		many_runs_after_gone++;
	if (call->input_count > 2U || call->output_count > 2U || call->param_count > 2U)
		many_bad_calls++;

	many_runs++;
	portable_atomic_store(&many_inside, 1, PORTABLE_RELEASE);
	pause_us(random_next(&many_run_seed) % (PAUSE_US + 1U));

	for (index = 0; index < call->input_count; index++) {
		for (sample = 0; sample < call->inputs[index].channels * WEBAUDIO_QUANTUM; sample++)
			many_sum += call->inputs[index].samples[sample];
	}
	for (sample = 0; sample < call->param_count * WEBAUDIO_QUANTUM; sample++)
		many_sum += call->params[sample];
	for (index = 0; index < call->output_count; index++) {
		for (sample = 0; sample < call->outputs[index].channels * WEBAUDIO_QUANTUM; sample++)
			call->outputs[index].samples[sample] = 0.125f;
	}
	portable_atomic_store(&many_inside, 0, PORTABLE_RELEASE);

	if (portable_atomic_load(&many_ending, PORTABLE_ACQUIRE))
		return WEBAUDIO_WORKLET_FAILED;
	pick = random_next(&many_run_seed) % 32U;
	if (pick == 0)
		return WEBAUDIO_WORKLET_FAILED;
	if (pick == 1)
		return WEBAUDIO_WORKLET_ABSENT;
	if (pick < 10U)
		return 0;
	return 1;
}

/* Marks a node gone, under the graph's lock or, at the graph's end, alone. */
static void
many_gone_of(
	void *owner,
	uint32_t tag)
{
	(void)owner;
	many_gone[tag]++;
}

/* Makes, connects, disconnects, releases and changes nodes at random until told to stop. */
static void
many_mutate(
	void *argument)
{
	static const uint32_t counts[2] = { 2, 0 };
	struct webaudio_worklet_setting setting;
	struct webaudio_node *held[HELD];
	struct webaudio_node *node;
	struct webaudio_node *other;
	struct webaudio_param *param;
	struct many *many;
	uint32_t count;
	uint32_t tag;
	uint32_t pick;
	uint32_t index;
	uint32_t inputs;
	uint32_t outputs;
	double now;
	int error;

	many = argument;
	count = 0;
	tag = 1;
	while (!portable_atomic_load(&many->stop, PORTABLE_ACQUIRE)) {
		pick = random_next(&many->seed) % 100U;
		if (portable_atomic_load(&many_inside, PORTABLE_ACQUIRE))
			many_changes_inside++;

		/* A new node, a worklet more often than the others. */
		if (pick < 25U && count < HELD) {
			index = random_next(&many->seed) % 8U;
			node = NULL;
			if (index < 4U && tag < MANY_TAGS) {
				inputs = random_next(&many->seed) % 3U;
				outputs = random_next(&many->seed) % 3U;
				setting.counts = NULL;
				setting.outputs = outputs;
				if (outputs == 2U && index == 0)
					setting.counts = counts;
				setting.params = two_params;
				setting.param_count = random_next(&many->seed) % 3U;
				setting.tag = tag;
				error = webaudio_node_make(many->graph, &webaudio_kind_worklet, inputs, outputs, &setting, &node);
				if (error == 0) {
					tag++;
					if ((random_next(&many->seed) & 1U) != 0)
						webaudio_worklet_start(node);
				}
			} else if (index == 4U) {
				node = constant_new(many->graph, 0.5f);
			} else if (index == 5U) {
				error = webaudio_node_create(many->graph, &delay_kind, &node);
			} else {
				error = webaudio_node_create(many->graph, &webaudio_kind_gain, &node);
			}
			if (node != NULL) {
				held[count] = node;
				count++;
			}
		} else if (pick < 50U && count != 0) {
			/* A connection from one held node to another or to the destination. */
			node = held[random_next(&many->seed) % count];
			other = held[random_next(&many->seed) % count];
			if ((random_next(&many->seed) % 4U) == 0)
				other = webaudio_graph_destination(many->graph);
			if (node->output_count != 0 && other->input_count != 0)
				(void)webaudio_connect(node, random_next(&many->seed) % node->output_count, other, random_next(&many->seed) % other->input_count);
		} else if (pick < 55U && count != 0) {
			/* A connection to a parameter. */
			node = held[random_next(&many->seed) % count];
			other = held[random_next(&many->seed) % count];
			param = webaudio_node_param(other, random_next(&many->seed) % 2U);
			if (node->output_count != 0 && param != NULL)
				(void)webaudio_param_connect(node, random_next(&many->seed) % node->output_count, param);
		} else if (pick < 65U && count != 0) {
			node = held[random_next(&many->seed) % count];
			(void)webaudio_disconnect(node, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
		} else if (pick < 80U && count != 0) {
			/* A node let go, disconnected first or not. */
			index = random_next(&many->seed) % count;
			node = held[index];
			if ((random_next(&many->seed) & 1U) != 0)
				(void)webaudio_disconnect(node, WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
			webaudio_node_release(node);
			count--;
			held[index] = held[count];
		} else if (pick < 86U && count != 0) {
			param = webaudio_node_param(held[random_next(&many->seed) % count], 0);
			if (param != NULL) {
				now = (double)webaudio_graph_frame(many->graph) / RATE;
				(void)webaudio_param_linear(param, 0.25f, now + 0.01);
			}
		} else if (pick < 90U) {
			(void)webaudio_graph_frame(many->graph);
			(void)webaudio_graph_count(many->graph);
			(void)webaudio_graph_blocked(many->graph);
			(void)webaudio_graph_active(many->graph);
			(void)webaudio_graph_ended(many->graph);
		} else if (pick < 93U) {
			webaudio_worklet_made(many->graph, random_next(&many->seed) % (tag + 1U));
		} else if (pick < 95U) {
			webaudio_graph_set_runner(many->graph, NULL);
			webaudio_graph_set_runner(many->graph, &many_runner);
		} else if (pick == 95U) {
			/* The page lets everything go at once. */
			while (count != 0) {
				count--;
				webaudio_node_release(held[count]);
			}
		}

		pause_us(random_next(&many->seed) % 8U);
	}

	while (count != 0) {
		count--;
		(void)webaudio_disconnect(held[count], WEBAUDIO_ALL, NULL, WEBAUDIO_ALL);
		webaudio_node_release(held[count]);
	}
}

/* One thread computes while another changes the graph at random, through 2000 quanta. */
static void
check_threads(
	void)
{
	struct webaudio_worklet_setting setting;
	struct webaudio_node *node;
	struct wb_thread thread;
	struct many many;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t quantum;
	uint32_t tag;
	uint32_t made;
	uint32_t wrong;
	int error;

	forget();
	many.graph = graph_new(0);
	webaudio_graph_set_runner(many.graph, &many_runner);
	many.seed = 2463534242U;
	many.stop = 0;

	/* One worklet that the test holds keeps the runner busy. */
	setting.counts = NULL;
	setting.outputs = 1;
	setting.params = two_params;
	setting.param_count = 2;
	setting.tag = 0;
	error = webaudio_node_make(many.graph, &webaudio_kind_worklet, 1, 1, &setting, &node);
	check(error == 0, "rows 13, 14: a worklet for the thread check");
	webaudio_worklet_start(node);
	into_destination(many.graph, node);

	error = wb_thread_start("mutate", 512U * 1024U, many_mutate, &many, &thread);
	check(error == 0, "rows 13, 14: the changing thread starts");
	for (quantum = 0; quantum < QUANTA; quantum++) {
		/* A report for no node reads every node's number while the other thread makes them. */
		webaudio_worklet_made(many.graph, MANY_TAGS);
		render(many.graph, out);
		if ((quantum % 7U) == 0)
			pause_us(20);
	}
	portable_atomic_store(&many.stop, 1, PORTABLE_RELEASE);
	wb_thread_join(&thread);

	/* Every run fails from now on, so the running ones end. */
	webaudio_graph_set_runner(many.graph, &many_runner);
	portable_atomic_store(&many_ending, 1, PORTABLE_RELEASE);
	webaudio_node_release(node);
	for (quantum = 0; quantum < 8U; quantum++)
		render(many.graph, out);
	webaudio_graph_destroy(many.graph);

	made = 0;
	wrong = 0;
	for (tag = 0; tag < MANY_TAGS; tag++) {
		if (many_gone[tag] != 0)
			made++;
		if (many_gone[tag] > 1 && tag != 0)
			wrong++;
	}
	printf("     %d runs, %d changes begun during a run, %u worklets went, sum %f\n", many_runs, many_changes_inside, made, (double)many_sum);
	check(many_runs > 500 && many_changes_inside > 100, "row 13: the graph was changed while nodes ran");
	check(made > 10U && wrong == 0, "row 15: each node that went was told of once");
	check(many_runs_after_gone == 0, "rows 13, 14: no node is run after it went");
	check(many_bad_calls == 0 && !run_locked, "rows 13, 14: every run is given its node's sides, without the lock");
}

/* Starts the source at time 0, which is past. */
static void
during_start_zero(
	void)
{
	(void)webaudio_source_start(during_other, 0.0);
}

/* Starts the source at the current time as the graph tells it. */
static void
during_start_current(
	void)
{
	double time;

	time = (double)webaudio_graph_frame(during_graph) / RATE;
	(void)webaudio_source_start(during_other, time);
}

/* A source started while a quantum is computed for now or earlier gives its whole beginning. */
static void
check_start_during(
	void)
{
	static void (*const acts[2])(void) = { during_start_zero, during_start_current };
	static const char *const names[2] = {
		"row 13: started for time 0 during a run, a buffer is heard from its first sample",
		"row 13: started for the current time during a run, a buffer is heard from its first sample"
	};
	struct webaudio_graph *graph;
	struct webaudio_buffer *buffer;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];
	uint32_t act;
	uint32_t frame;
	int error;

	for (act = 0; act < 2U; act++) {
		forget();
		graph = graph_new(1);
		worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
		webaudio_worklet_start(worklet);
		into_destination(graph, worklet);

		/* A ramp of 1, 2, 3 and on. */
		error = webaudio_buffer_create(RATE, 1, 8U * WEBAUDIO_QUANTUM, &buffer);
		if (error != 0) {
			printf("FAIL buffer %d\n", error);
			exit(1);
		}
		for (frame = 0; frame < buffer->length; frame++)
			buffer->samples[0][frame] = (float)(frame + 1U);
		source = node_new(graph, &webaudio_kind_buffer_source);
		webaudio_source_set_buffer(source, buffer);
		webaudio_buffer_release(buffer);
		into_destination(graph, source);
		render(graph, out);

		during_other = source;
		during = acts[act];
		render(graph, out);
		check(all_are(out[0], 0.0f), "row 13: a source started during a run is silent in that quantum");
		render(graph, out);
		check(out[0][0] == 1.0f && out[0][WEBAUDIO_QUANTUM - 1U] == (float)WEBAUDIO_QUANTUM, names[act]);
		webaudio_node_release(worklet);
		webaudio_node_release(source);
		webaudio_graph_destroy(graph);
	}
}

/* Writes a parameter's value and reads it back. */
static void
during_write(
	void)
{
	(void)webaudio_param_write(during_param, 9.0f);
	during_value = webaudio_param_read(during_param);
}

/* Reads a parameter. */
static void
during_read(
	void)
{
	during_value = webaudio_param_read(during_param);
}

/* Ramps a parameter with nothing before the ramp. */
static void
during_ramp(
	void)
{
	(void)webaudio_param_linear(during_param, 129.0f, 384.0 / RATE);
}

/* A change to a parameter made while a quantum is computed is heard from the next one. */
static void
check_param_during(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_node *source;
	struct webaudio_node *worklet;
	float out[2][WEBAUDIO_QUANTUM];

	/* A value written beats a change scheduled inside the quantum being computed. */
	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	source = constant_new(graph, 1.0f);
	into_destination(graph, source);
	render(graph, out);
	during_param = webaudio_node_param(source, 0);
	(void)webaudio_param_set(during_param, 2.0f, (double)(WEBAUDIO_QUANTUM + 64U) / RATE);
	during = during_write;
	during_value = 0.0f;
	render(graph, out);
	check(during_value == 9.0f, "row 13: a value written during a run is read back at once");
	check(webaudio_param_read(during_param) == 9.0f, "row 13: and after the quantum");
	render(graph, out);
	check(all_are(out[0], 9.0f), "row 13: and is heard in the next quantum over a change of the one computed");
	webaudio_node_release(worklet);
	webaudio_node_release(source);
	webaudio_graph_destroy(graph);

	/* A parameter the quantum being computed has read reads its start. */
	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	source = constant_new(graph, 0.0f);
	join(source, worklet);
	during_param = webaudio_node_param(source, 0);
	(void)webaudio_param_set(during_param, 0.0f, 0.0);
	(void)webaudio_param_linear(during_param, 4096.0f, 4096.0 / RATE);
	render(graph, out);
	render(graph, out);
	during = during_read;
	during_value = 0.0f;
	render(graph, out);
	check(during_value == 2.0f * (float)WEBAUDIO_QUANTUM, "row 13: read during a run, a ramp computed for the quantum gives its start");
	webaudio_node_release(worklet);
	webaudio_node_release(source);
	webaudio_graph_destroy(graph);

	/* A ramp with nothing before it starts where the next quantum does. */
	forget();
	graph = graph_new(1);
	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	into_destination(graph, worklet);
	source = node_new(graph, &webaudio_kind_constant);
	(void)webaudio_source_start(source, 0.0);
	into_destination(graph, source);
	render(graph, out);
	during_param = webaudio_node_param(source, 0);
	during = during_ramp;
	render(graph, out);
	render(graph, out);
	check(out[0][0] == 1.0f && out[0][64] == 65.0f, "row 13: a ramp begun during a run runs from the next quantum");
	webaudio_node_release(worklet);
	webaudio_node_release(source);
	webaudio_graph_destroy(graph);
}

/* Makes a started worklet node of a halving gain that goes on only while fed, in a cycle with a delay of 375 frames. */
static struct webaudio_node *
cycle_new(
	struct webaudio_graph *graph,
	struct webaudio_node **delay)
{
	static const double longest = 0.01;
	struct webaudio_node *worklet;
	int error;

	worklet = worklet_new(graph, 1, 1, NULL, NULL, 0, 1);
	webaudio_worklet_start(worklet);
	error = webaudio_node_make(graph, &webaudio_kind_delay, 0, 0, &longest, delay);
	if (error != 0) {
		printf("FAIL delay %d\n", error);
		exit(1);
	}
	(void)webaudio_param_write(webaudio_node_param(*delay, 0), 0.0078125f);
	join(worklet, *delay);
	join(*delay, worklet);
	return worklet;
}

/* A cycle through a delay ends once nothing is left in it, and not while something is. */
static void
check_cycle(
	void)
{
	struct webaudio_graph *graph;
	struct webaudio_buffer *buffer;
	struct webaudio_node *impulse;
	struct webaudio_node *worklet;
	struct webaudio_node *delay;
	float out[2][WEBAUDIO_QUANTUM];
	float expected;
	float next;
	uint32_t quantum;
	uint32_t frame;
	uint32_t position;
	uint32_t echo;
	int exact;
	int calls;
	int error;
	int held;

	/* A silent cycle let go of is run no more and goes. */
	forget();
	graph = graph_new(1);
	worklet = cycle_new(graph, &delay);
	gain_of[1] = 0.5f;
	for (quantum = 0; quantum < 3U; quantum++)
		render(graph, out);
	result_of[1] = 0;
	webaudio_node_release(worklet);
	webaudio_node_release(delay);
	seen[1].calls = 0;
	for (quantum = 0; quantum < 100U; quantum++)
		render(graph, out);
	check(seen[1].calls <= 2 && !webaudio_graph_active(graph) && webaudio_graph_count(graph) == 1U, "row 10: a silent cycle through a delay ends and goes");
	webaudio_graph_destroy(graph);

	/*
	 * An impulse comes back every 375 frames at half the height: held, the
	 * cycle gives it down to the smallest the delay keeps; let go of, as
	 * long as it can be heard, and then it goes.
	 */
	for (held = 0; held < 2; held++) {
		forget();
		graph = graph_new(1);
		worklet = cycle_new(graph, &delay);
		gain_of[1] = 0.5f;
		result_of[1] = 0;
		into_destination(graph, worklet);
		error = webaudio_buffer_create(RATE, 1, 1, &buffer);
		if (error != 0) {
			printf("FAIL buffer %d\n", error);
			exit(1);
		}
		buffer->samples[0][0] = 1.0f;
		impulse = node_new(graph, &webaudio_kind_buffer_source);
		webaudio_source_set_buffer(impulse, buffer);
		webaudio_buffer_release(buffer);
		join(impulse, worklet);
		(void)webaudio_source_start(impulse, 0.0);
		webaudio_node_release(impulse);
		if (!held) {
			webaudio_node_release(worklet);
			webaudio_node_release(delay);
		}

		/* The first echo, at frame 0, is half the impulse. */
		exact = 1;
		echo = 0;
		next = 0.5f;
		position = 0;
		for (quantum = 0; quantum < 400U; quantum++) {
			render(graph, out);
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++) {
				expected = 0.0f;
				if (position == echo * 375U) {
					expected = next;
					next *= 0.5f;
					echo++;
				}
				position++;

				/* Held, echoes down to 2^-91 are checked; let go of, those down to 2^-24. */
				if (held && echo <= 91U && out[0][frame] != expected)
					exact = 0;
				if (!held && echo <= 24U && out[0][frame] != expected)
					exact = 0;
			}
		}
		if (held)
			check(exact, "row 10: a held cycle gives every echo, down to the smallest");
		else
			check(exact, "row 10: a cycle let go of gives every echo while it can be heard");
		calls = seen[1].calls;
		for (quantum = 0; quantum < 40U; quantum++)
			render(graph, out);
		check(seen[1].calls == calls && all_are(out[0], 0.0f) && !webaudio_graph_active(graph), "row 10: and once nothing is left the node is run no more");
		if (held) {
			webaudio_node_release(worklet);
			webaudio_node_release(delay);
		}
		render(graph, out);
		render(graph, out);
		webaudio_graph_destroy(graph);
	}
}
