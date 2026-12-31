/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node of an audio worklet (worklet.h): in each quantum it copies its
 * mixed inputs and its parameters' values into memory of its own, lets the
 * graph's lock go, has the graph's runner make the outputs there, takes the
 * lock again and copies them to its buses.
 *
 * The node runs from its start.  Once the runner reports that it goes on
 * only while something active enters, it ends as a source does when nothing
 * active enters, without being run again for that, and runs again when the
 * runner asks to go on while something does.  A new node holds up an offline computing until its processor was
 * reported made, so that the processor is there before the first quantum.
 * The node listens: it is computed while anything enters it, heard or not.
 *
 * The node may be taken out of the graph while its runner runs; the graph
 * keeps it to the end of the quantum, and it takes nothing from the run.
 */

#include "webaudio/worklet.h"

#include "webaudio/node.h"
#include "webaudio/param.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * A worklet node.  Every field is read and written with the graph's lock
 * held, but for the samples a call points to, which only the computing
 * thread's runner uses while it runs.
 */
struct worklet_node {
	struct webaudio_node node;
	uint32_t *counts;			/* the channels asked of each output, 0 for the default */
	struct webaudio_worklet_side *inputs;	/* the copies the runner reads */
	struct webaudio_worklet_side *outputs;	/* where the runner writes */
	uint32_t *input_room;			/* the channels the samples of each input hold */
	uint32_t *output_room;
	float *params;				/* WEBAUDIO_QUANTUM for each parameter */
	int *each_frame;			/* whether each parameter has a value for each frame */
	int failed;				/* the runner failed it: silent and run no more */
	int fed_only;				/* the last run went on only while something active enters */
	int holds;				/* counted among the nodes that hold up the next quantum */
};

static int worklet_open(struct webaudio_node *node);
static void worklet_close(struct webaudio_node *node);
static void worklet_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void worklet_free(struct worklet_node *worklet);
static void worklet_compute_params(struct worklet_node *worklet, const struct webaudio_quantum *quantum);
static int worklet_fed(const struct worklet_node *worklet);
static int worklet_prepare(struct worklet_node *worklet);
static int worklet_grow(struct webaudio_worklet_side *side, uint32_t *room, uint32_t channels);
static void worklet_take(struct worklet_node *worklet, int result);
static void worklet_give(struct worklet_node *worklet, uint32_t index);
static void worklet_silence(struct webaudio_node *node);
static void worklet_let_go(struct worklet_node *worklet);
static void worklet_let_go_each(struct webaudio_node *node, void *context);
static void worklet_let_go_tagged(struct webaudio_node *node, void *context);

/* A worklet node is made with the inputs and outputs its maker names, none by default. */
const struct webaudio_kind webaudio_kind_worklet = {
	"worklet", 0, 0, sizeof(struct worklet_node), 0, worklet_open, worklet_close, worklet_process, NULL, 0, 1
};

/*
 * Names the runner of a graph, or nobody.  With nobody, no node of the graph
 * waits for its processor any more, and none made after until a runner is
 * named again.
 */
void
webaudio_graph_set_runner(
	struct webaudio_graph *graph,
	const struct webaudio_runner *runner)
{
	webaudio_graph_lock(graph);

	webaudio_graph_keep_runner(graph, runner);
	if (runner == NULL)
		webaudio_graph_each(graph, worklet_let_go_each, NULL);

	webaudio_graph_unlock(graph);
}

/*
 * Begins the running of a worklet node just made.
 */
void
webaudio_worklet_start(
	struct webaudio_node *node)
{
	/* Only a worklet node runs this way. */
	if (node->kind != &webaudio_kind_worklet)
		return;

	webaudio_graph_lock(node->graph);

	webaudio_graph_start(node);

	webaudio_graph_unlock(node->graph);
}

/*
 * Notes that the processor of the worklet node of a tag is there or failed:
 * the computing no longer waits for it.
 */
void
webaudio_worklet_made(
	struct webaudio_graph *graph,
	uint32_t tag)
{
	webaudio_graph_lock(graph);

	webaudio_graph_each(graph, worklet_let_go_tagged, &tag);

	webaudio_graph_unlock(graph);
}

/*
 * Takes the setting and makes the node's memory but the samples, which grow
 * as the channels need them, and begins to hold up the graph.  On failure
 * nothing of the node's own is left.
 */
static int
worklet_open(
	struct webaudio_node *node)
{
	const struct webaudio_worklet_setting *setting;
	struct worklet_node *worklet;
	uint32_t inputs;
	uint32_t outputs;
	uint32_t params;
	uint32_t index;
	int gone;
	int error;

	/* A node is made with a setting. */
	setting = node->setting;
	if (setting == NULL)
		return EINVAL;

	/* A count is given for each output, and none is past what a signal may have. */
	if (setting->counts != NULL && setting->outputs != node->output_count)
		return EINVAL;
	if (setting->counts != NULL) {
		for (index = 0; index < node->output_count; index++) {
			if (setting->counts[index] > WEBAUDIO_CHANNELS_MAX)
				return ERANGE;
		}
	}

	/* The number is there before another thread can find the node. */
	node->tag = setting->tag;

	/* The parameters of this node alone. */
	error = webaudio_node_set_params(node, setting->params, setting->param_count);
	if (error != 0)
		return error;

	/* Arrays for each input and output, one at least, so no size is 0. */
	worklet = (struct worklet_node *)node;
	inputs = node->input_count;
	if (inputs == 0)
		inputs = 1;
	outputs = node->output_count;
	if (outputs == 0)
		outputs = 1;
	worklet->counts = calloc(outputs, sizeof(*worklet->counts));
	if (worklet->counts == NULL)
		goto fail;
	worklet->inputs = calloc(inputs, sizeof(*worklet->inputs));
	if (worklet->inputs == NULL)
		goto fail;
	worklet->outputs = calloc(outputs, sizeof(*worklet->outputs));
	if (worklet->outputs == NULL)
		goto fail;
	worklet->input_room = calloc(inputs, sizeof(*worklet->input_room));
	if (worklet->input_room == NULL)
		goto fail;
	worklet->output_room = calloc(outputs, sizeof(*worklet->output_room));
	if (worklet->output_room == NULL)
		goto fail;

	/* The values of the parameters, a quantum each. */
	params = node->param_count;
	if (params == 0)
		params = 1;
	worklet->params = calloc(params, WEBAUDIO_QUANTUM * sizeof(*worklet->params));
	if (worklet->params == NULL)
		goto fail;
	worklet->each_frame = calloc(params, sizeof(*worklet->each_frame));
	if (worklet->each_frame == NULL)
		goto fail;

	/* The counts asked of the outputs. */
	if (setting->counts != NULL) {
		for (index = 0; index < node->output_count; index++)
			worklet->counts[index] = setting->counts[index];
	}

	/* An offline computing waits for the processor, unless the runner was taken away and nobody comes to make it. */
	gone = webaudio_graph_runner_gone(node->graph);
	if (!gone) {
		worklet->holds = 1;
		webaudio_graph_script_holds(node->graph, 1);
	}

	/* Succeeded: the node waits for its processor. */
	return 0;

fail:
	worklet_free(worklet);
	return ENOMEM;
}

/* Tells the runner that the node goes, no longer holds up the graph, and frees the node's own memory. */
static void
worklet_close(
	struct webaudio_node *node)
{
	const struct webaudio_runner *runner;
	struct worklet_node *worklet;

	/* A node that goes holds up nothing. */
	worklet = (struct worklet_node *)node;
	worklet_let_go(worklet);

	/* The runner lets go of what it keeps for the node. */
	runner = webaudio_graph_runner(node->graph);
	if (runner->gone != NULL)
		runner->gone(runner->owner, node->tag);

	worklet_free(worklet);
}

/* Computes a quantum: the parameters, then the run, where the node is to run. */
static void
worklet_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct worklet_node *worklet;
	struct webaudio_worklet_call call;
	struct webaudio_runner runner;
	int fed;
	int ready;
	int result;

	/* The parameters are computed even where nothing runs, so that their schedules keep time. */
	worklet = (struct worklet_node *)node;
	worklet_compute_params(worklet, quantum);

	/* A failed one is silent, and no longer active whatever feeds it. */
	if (worklet->failed) {
		worklet_silence(node);
		node->active = 0;
		return;
	}

	/* One that neither runs nor is fed by an active node has nothing to do. */
	fed = worklet_fed(worklet);
	if (!node->running && !fed) {
		worklet_silence(node);
		return;
	}

	/* One that went on only while fed ends, without a run, when nothing feeds it any more. */
	if (!fed && worklet->fed_only) {
		if (node->running)
			webaudio_graph_finish(node);
		worklet_silence(node);
		return;
	}

	/* Without a runner the node stays as it is, silent. */
	runner = *webaudio_graph_runner(node->graph);
	if (runner.run == NULL) {
		worklet_silence(node);
		return;
	}

	/* The copies the runner reads and writes; for want of memory the quantum is silent. */
	ready = worklet_prepare(worklet);
	if (!ready) {
		worklet_silence(node);
		return;
	}

	/* What the runner is given. */
	call.frame = quantum->frame;
	call.rate = quantum->rate;
	call.tag = node->tag;
	call.input_count = node->input_count;
	call.output_count = node->output_count;
	call.param_count = node->param_count;
	call.inputs = worklet->inputs;
	call.outputs = worklet->outputs;
	call.params = worklet->params;
	call.each_frame = worklet->each_frame;

	/* The runner runs with the graph free, so that it holds up nobody but the computing. */
	webaudio_graph_worklet_ran(node->graph);
	webaudio_graph_unlock(node->graph);

	result = runner.run(runner.owner, &call);

	webaudio_graph_lock(node->graph);

	/* A node taken out while it ran is heard by nothing. */
	if (node->gone)
		return;

	worklet_take(worklet, result);
}

/* Frees what a node allocated for itself. */
static void
worklet_free(
	struct worklet_node *worklet)
{
	uint32_t index;

	/* The samples of each side, where the arrays were made. */
	if (worklet->inputs != NULL) {
		for (index = 0; index < worklet->node.input_count; index++)
			free(worklet->inputs[index].samples);
	}
	if (worklet->outputs != NULL) {
		for (index = 0; index < worklet->node.output_count; index++)
			free(worklet->outputs[index].samples);
	}

	free(worklet->counts);
	free(worklet->inputs);
	free(worklet->outputs);
	free(worklet->input_room);
	free(worklet->output_room);
	free(worklet->params);
	free(worklet->each_frame);
}

/* Computes each parameter and keeps its values, all of them for a value each frame. */
static void
worklet_compute_params(
	struct worklet_node *worklet,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_param *param;
	float *values;
	uint32_t index;
	uint32_t frame;
	int constant;

	/* A constant value is spread over the quantum, so a runner may read either way. */
	for (index = 0; index < worklet->node.param_count; index++) {
		param = &worklet->node.params[index];
		values = worklet->params + (size_t)index * WEBAUDIO_QUANTUM;
		constant = webaudio_param_compute(param, quantum);
		worklet->each_frame[index] = param->each_frame;
		if (constant) {
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
				values[frame] = param->values[0];
		} else {
			memcpy(values, param->values, WEBAUDIO_QUANTUM * sizeof(float));
		}
	}
}

/* Tells whether an active node feeds any input, by the quantum's mix. */
static int
worklet_fed(
	const struct worklet_node *worklet)
{
	uint32_t index;

	/* The first that is fed answers. */
	for (index = 0; index < worklet->node.input_count; index++) {
		if (worklet->node.inputs[index].active)
			return 1;
	}

	/* None is. */
	return 0;
}

/* Copies the inputs and zeroes the outputs of a call; 0 for want of memory. */
static int
worklet_prepare(
	struct worklet_node *worklet)
{
	const struct webaudio_bus *bus;
	struct webaudio_worklet_side *side;
	uint32_t channels;
	uint32_t index;
	int error;

	/* An input nothing active feeds has no channel; another has its mix. */
	for (index = 0; index < worklet->node.input_count; index++) {
		side = &worklet->inputs[index];
		if (!worklet->node.inputs[index].active) {
			side->channels = 0;
			continue;
		}
		bus = &worklet->node.inputs[index].bus;
		error = worklet_grow(side, &worklet->input_room[index], bus->channels);
		if (error != 0)
			return 0;
		memcpy(side->samples, bus->samples, (size_t)bus->channels * WEBAUDIO_QUANTUM * sizeof(float));
		side->channels = bus->channels;
	}

	/* An output has the count asked for, else that of a single input into it, else one. */
	for (index = 0; index < worklet->node.output_count; index++) {
		side = &worklet->outputs[index];
		channels = worklet->counts[index];
		if (channels == 0 && worklet->node.input_count == 1 && worklet->node.output_count == 1)
			channels = worklet->inputs[0].channels;
		if (channels == 0)
			channels = 1;
		error = worklet_grow(side, &worklet->output_room[index], channels);
		if (error != 0)
			return 0;
		memset(side->samples, 0, (size_t)channels * WEBAUDIO_QUANTUM * sizeof(float));
		side->channels = channels;
	}

	/* Succeeded: the call's memory is ready. */
	return 1;
}

/* Makes room in a side's samples for that many channels; 0 or ENOMEM, the old samples kept. */
static int
worklet_grow(
	struct webaudio_worklet_side *side,
	uint32_t *room,
	uint32_t channels)
{
	float *samples;

	/* There is room already. */
	if (channels <= *room)
		return 0;

	samples = realloc(side->samples, (size_t)channels * WEBAUDIO_QUANTUM * sizeof(*samples));
	if (samples == NULL)
		return ENOMEM;
	side->samples = samples;
	*room = channels;

	/* Succeeded: the side holds that many channels. */
	return 0;
}

/* Takes what a run came to: the outputs, and whether the node goes on. */
static void
worklet_take(
	struct worklet_node *worklet,
	int result)
{
	struct webaudio_node *node;
	uint32_t index;
	int fed;

	node = &worklet->node;

	/* A failed one is silent from this quantum on, and ends as a source does. */
	if (result == WEBAUDIO_WORKLET_FAILED) {
		worklet->failed = 1;
		worklet_silence(node);
		node->active = 0;
		if (node->running)
			webaudio_graph_finish(node);
		return;
	}

	/* One that did not run is silent this quantum. */
	if (result == WEBAUDIO_WORKLET_ABSENT) {
		worklet_silence(node);
		return;
	}

	/* What it wrote is what it gives. */
	for (index = 0; index < node->output_count; index++)
		worklet_give(worklet, index);

	/* One that goes on only while fed ends when nothing feeds it; one that goes on runs, again if it had ended. */
	worklet->fed_only = result == 0;
	if (result == 0) {
		fed = worklet_fed(worklet);
		if (!fed && node->running)
			webaudio_graph_finish(node);
	} else if (!node->running) {
		webaudio_graph_start(node);
	}
}

/* Copies an output's samples to its bus, one silent channel for want of memory. */
static void
worklet_give(
	struct worklet_node *worklet,
	uint32_t index)
{
	const struct webaudio_worklet_side *side;
	struct webaudio_bus *bus;
	size_t samples;
	size_t frame;
	int error;

	/* The bus takes the channels the run wrote. */
	side = &worklet->outputs[index];
	bus = &worklet->node.outputs[index].bus;
	error = webaudio_bus_set(bus, side->channels);
	if (error != 0) {
		error = webaudio_bus_set(bus, 1);
		if (error == 0)
			webaudio_bus_silence(bus);
		return;
	}
	samples = (size_t)side->channels * WEBAUDIO_QUANTUM;
	memcpy(bus->samples, side->samples, samples * sizeof(float));

	/* The bus says it is silent only when every sample is 0. */
	bus->silent = 1;
	for (frame = 0; frame < samples; frame++) {
		if (bus->samples[frame] != 0.0f) {
			bus->silent = 0;
			break;
		}
	}
}

/* Makes every output of a node one channel of silence. */
static void
worklet_silence(
	struct webaudio_node *node)
{
	struct webaudio_bus *bus;
	uint32_t index;
	int error;

	/* One channel always fits, as every bus holds one from the start. */
	for (index = 0; index < node->output_count; index++) {
		bus = &node->outputs[index].bus;
		error = webaudio_bus_set(bus, 1);
		if (error != 0)
			continue;
		webaudio_bus_silence(bus);
	}
}

/* No longer counts a node among those that hold up the graph; the lock is held. */
static void
worklet_let_go(
	struct worklet_node *worklet)
{
	/* The graph counts each node once. */
	if (!worklet->holds)
		return;
	worklet->holds = 0;
	webaudio_graph_script_holds(worklet->node.graph, 0);
}

/* Lets go the hold of a worklet node, for webaudio_graph_set_runner. */
static void
worklet_let_go_each(
	struct webaudio_node *node,
	void *context)
{
	(void)context;

	/* Only worklet nodes hold up the graph this way. */
	if (node->kind != &webaudio_kind_worklet)
		return;
	worklet_let_go((struct worklet_node *)node);
}

/* Lets go the hold of the worklet node of a tag, for webaudio_worklet_made. */
static void
worklet_let_go_tagged(
	struct webaudio_node *node,
	void *context)
{
	const uint32_t *tag;

	/* The one node of the tag. */
	tag = context;
	if (node->kind != &webaudio_kind_worklet || node->tag != *tag)
		return;
	worklet_let_go((struct worklet_node *)node);
}
