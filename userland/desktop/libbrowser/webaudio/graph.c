/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The graph of Web Audio (graph.h): its nodes, their connections, the order
 * in which they are computed and the computation of one quantum, with the
 * gain node and the destination.  A node's parameters (param.h) take
 * connections as its inputs do.  A source that runs out in a quantum is
 * ended after it, so that the nodes it feeds still read what it gave.  A
 * node with sound left when its input stops (an echo) lingers: it runs as a
 * source does until it has given all of it.  A node that listens (an
 * analyser) is computed while anything enters it, heard or not, though that
 * alone does not keep it.  The destination gives its mixed input on at its
 * one output, and what it gives the graph's owner is that input mixed by the
 * speakers rules to the graph's channels, whatever its own count is.  The
 * graph keeps for the script processors (script.c) how many of them need an
 * answer before the next quantum and whether one filled a block.  The
 * graph's listener is a node with parameters and nothing else: it is no part
 * of any connection of its own, and it is computed, before the nodes that
 * hear it, only when one of them is.
 *
 * The computation walks an order made once and kept until a connection, a
 * running source or the set of nodes changes.  The order is that of Tarjan's
 * walk of the strongly connected parts, which lists a part only after
 * everything it takes input from, and finds every node on a cycle.  Where a
 * cycle holds a node that may delay, the edges into that node are dropped
 * and the walk starts again; a cycle without one is muted.  Such a node reads
 * what its sources gave a quantum before, mixed at the end of that quantum
 * while they are all still there.  Every array the walk and the release of
 * nodes need is made when a node is, so computing never allocates but for the
 * buses (and, for a worklet node, its own copies of them).
 *
 * A worklet node (worklet.c) lets the lock go in the middle of a quantum
 * while its runner runs, and the other threads change the graph then.  The
 * computation stands meanwhile: a node that goes is taken off the graph's
 * list and kept until the quantum ends, so the order stays good; a
 * connection made then takes effect from the next quantum on; and no
 * collection runs.
 */

#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/param.h"
#include "webaudio/source.h"
#include "webaudio/worklet.h"
#include "base/thread.h"

#include <errno.h>
#include <float.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The walk has not reached a node yet. */
#define GRAPH_UNVISITED		UINT32_MAX

/* A frame number past this is taken as never (650 years at 48000 frames a second). */
#define GRAPH_FRAME_NEVER	1.0e15

/* The nodes a graph's arrays have room for at first. */
#define GRAPH_ROOM_FIRST	16U

/*
 * A connection from one node's output to another's input or parameter,
 * linked on both ends so that it can be found from the output and dropped
 * from the input.  It names the node fed, and the input or the parameter.
 */
struct webaudio_connection {
	struct webaudio_node *from;
	struct webaudio_node *to;
	uint32_t output;
	uint32_t input;			/* the node's input, when no parameter */
	struct webaudio_param *param;	/* the parameter fed, or NULL */
	struct webaudio_input *end;	/* the list it is on */
	struct webaudio_connection *next_out;
	struct webaudio_connection *next_in;
	struct webaudio_connection *previous_in;
	uint64_t since;			/* the first frame of the quantum from which it feeds; 0 for one made between quanta */
};

/*
 * What the walk that orders the nodes knows about one node: it holds the
 * node's mark, its place in the walk's numbering, where the walk of its
 * inputs has come to, and whether its inputs are left out to break a cycle.
 */
struct graph_record {
	struct webaudio_node *node;
	struct webaudio_connection *edge;
	uint32_t index;
	uint32_t low;
	uint32_t input;
	int stacked;
	int deferred;
	int mixed;
	int heard;			/* the walk went on to the listener from this node */
};

/*
 * A graph: its nodes and the order they are computed in.  Every field but
 * the lock is read and written with the lock held.
 */
struct webaudio_graph {
	struct wb_mutex lock;
	double rate;
	uint32_t channels;
	uint64_t frame;
	uint64_t lead_ns;		/* how long after now the next quantum is heard */
	struct webaudio_node *destination;
	struct webaudio_node *listener;
	struct webaudio_node *first;
	uint32_t count;
	uint32_t room;			/* the nodes the arrays below hold */
	struct webaudio_node **order;
	uint32_t order_count;
	struct graph_record *records;
	uint32_t *walk;			/* the records the walk is in */
	uint32_t *component;		/* the records of parts not listed yet */
	struct webaudio_node **settling;	/* nodes that may have to go */
	int dirty;			/* the order must be made again */
	int loose;			/* nodes may be left on a loop that nothing keeps */
	struct webaudio_node *ended_first;	/* the sources that ended and were not told yet */
	struct webaudio_node *ended_last;
	uint32_t script_holds;		/* the script processors whose answer the next quantum needs; computed offline only when 0 */
	int script_filled;		/* a script processor filled a block and it was not asked about since */
	struct webaudio_bus given;	/* the destination's input mixed to channels, where its own count differs */
	int standing;			/* a quantum is being computed: nodes taken out are kept and no collection runs */
	struct webaudio_node *gone_first;	/* the nodes taken out in it, linked by next */
	struct webaudio_runner runner;	/* who runs the worklet nodes; all NULL for nobody */
	int runner_gone;		/* the runner was taken away: no new node waits to be made */
	int ran;			/* a worklet node was run in the quantum being computed */
};

static int graph_reserve(struct webaudio_graph *graph, uint32_t count);
static int graph_node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind, uint32_t inputs, uint32_t outputs, const void *setting, struct webaudio_node **node);
static int graph_node_buses(struct webaudio_node *node);
static void graph_node_free(struct webaudio_node *node);
static uint32_t graph_input_count(const struct webaudio_node *node);
static struct webaudio_input *graph_input_at(const struct webaudio_node *node, uint32_t index);
static int graph_link(struct webaudio_node *from, uint32_t output, struct webaudio_node *to, uint32_t input, struct webaudio_param *param);
static int graph_unlink(struct webaudio_node *from, uint32_t output, const struct webaudio_node *to, uint32_t input, const struct webaudio_param *param);
static int graph_node_idle(const struct webaudio_node *node);
static void graph_settle(struct webaudio_graph *graph, uint32_t pending);
static void graph_loose(struct webaudio_graph *graph, const struct webaudio_node *node);
static void graph_collect(struct webaudio_graph *graph);
static void graph_node_drop_outputs(struct webaudio_node *node);
static void graph_node_unlink(struct webaudio_graph *graph, struct webaudio_node *node);
static void graph_node_close(struct webaudio_node *node);
static void graph_free_gone(struct webaudio_graph *graph);
static void graph_take_late(struct webaudio_graph *graph);
static int graph_node_audible(const struct webaudio_node *node);
static void graph_end_sources(struct webaudio_graph *graph);
static void graph_ended_add(struct webaudio_graph *graph, struct webaudio_node *node);
static void graph_ended_remove(struct webaudio_graph *graph, struct webaudio_node *node);
static void graph_connection_drop(struct webaudio_connection *connection);
static int graph_connection_wanted(const struct webaudio_connection *connection, const struct webaudio_node *to, uint32_t input, const struct webaudio_param *param);
static void graph_order(struct webaudio_graph *graph);
static int graph_order_walk(struct webaudio_graph *graph);
static int graph_walk(struct webaudio_graph *graph, uint32_t root, uint32_t *counter, uint32_t *parts);
static struct webaudio_node *graph_edge(struct graph_record *record);
static int graph_part(struct webaudio_graph *graph, uint32_t root, uint32_t *parts);
static int graph_self_edge(const struct graph_record *record);
static int graph_mix(struct webaudio_node *node);
static uint32_t graph_input_channels(const struct webaudio_node *node, const struct webaudio_input *input);
static int graph_node_active(const struct webaudio_node *node);
static int graph_node_sounding(const struct webaudio_node *node);
static void graph_mute(struct webaudio_node *node);
static void graph_run_unheard(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void gain_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void destination_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static int listener_open(struct webaudio_node *node);
static void listener_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);

/* The gain's one parameter, the factor. */
static const struct webaudio_param_info gain_params[] = {
	{ "gain", 1.0f, -FLT_MAX, FLT_MAX, 1 }
};

/* The listener's parameters: where it is, the direction it looks and the direction up. */
static const struct webaudio_param_info listener_params[WEBAUDIO_LISTENER_PARAMS] = {
	{ "positionX", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "positionY", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "positionZ", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "forwardX", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "forwardY", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "forwardZ", -1.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "upX", 0.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "upY", 1.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "upZ", 0.0f, -FLT_MAX, FLT_MAX, 1 }
};

/* The listener: nine parameters, no inputs and no outputs. */
static const struct webaudio_kind graph_kind_listener = {
	"listener", 0, 0, sizeof(struct webaudio_listener), 0, listener_open, NULL, listener_process, listener_params, WEBAUDIO_LISTENER_PARAMS, 0
};

/* The destination: its one input is what the graph gives, and it goes on at its one output as well. */
static const struct webaudio_kind graph_kind_destination = {
	"destination", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, destination_process, NULL, 0, 0
};

const struct webaudio_kind webaudio_kind_gain = {
	"gain", 1, 1, sizeof(struct webaudio_node), 0, NULL, NULL, gain_process, gain_params, 1, 0
};

/*
 * Makes a graph with its destination.
 *
 * The destination takes channels channels, explicitly, and is held by the
 * graph until the graph is destroyed, as the listener is.
 */
int
webaudio_graph_create(
	double rate,
	uint32_t channels,
	struct webaudio_graph **graph)
{
	struct webaudio_graph *made;
	struct webaudio_node *destination;
	struct webaudio_node *listener;
	int finite;
	int error;

	*graph = NULL;

	/* A rate is a positive number, and the channels are within the limit. */
	finite = isfinite(rate);
	if (!finite || rate <= 0.0)
		return EINVAL;
	if (channels == 0 || channels > WEBAUDIO_CHANNELS_MAX)
		return ERANGE;

	/* Allocates the graph. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->rate = rate;
	made->channels = channels;
	made->dirty = 1;

	/* The lock every call takes. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The destination, which mixes to the graph's channels. */
	error = graph_node_new(made, &graph_kind_destination, 0, 0, NULL, &destination);
	if (error != 0) {
		webaudio_graph_destroy(made);
		return error;
	}
	made->destination = destination;
	destination->channel_count = channels;
	destination->count_mode = WEBAUDIO_COUNT_EXPLICIT;

	/* Its input holds that many channels from the start, so it cannot fail later. */
	error = webaudio_bus_set(&destination->inputs[0].bus, channels);
	if (error != 0) {
		webaudio_graph_destroy(made);
		return error;
	}

	/* The listener the panners hear. */
	error = graph_node_new(made, &graph_kind_listener, 0, 0, NULL, &listener);
	if (error != 0) {
		webaudio_graph_destroy(made);
		return error;
	}
	made->listener = listener;

	/* The same room for the mix it is given at, when its own count is changed. */
	error = webaudio_bus_set(&made->given, channels);
	if (error != 0) {
		webaudio_graph_destroy(made);
		return error;
	}

	/* Succeeded: the caller has a graph. */
	*graph = made;
	return 0;
}

/*
 * Frees a graph and every node left in it.
 */
void
webaudio_graph_destroy(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	struct webaudio_node *next;
	struct webaudio_connection *connection;
	uint32_t output;

	/* Nothing was made. */
	if (graph == NULL)
		return;

	/* Frees every connection: each is on exactly one output. */
	for (node = graph->first; node != NULL; node = node->next) {
		for (output = 0; output < node->output_count; output++) {
			while (node->outputs[output].first != NULL) {
				connection = node->outputs[output].first;
				node->outputs[output].first = connection->next_out;
				free(connection);
			}
		}
	}

	/* Closes and frees every node, with the graph held, as a runner is told of a node's going. */
	wb_mutex_lock(&graph->lock);

	for (node = graph->first; node != NULL; node = next) {
		next = node->next;
		if (node->kind->close != NULL)
			node->kind->close(node);
		graph_node_free(node);
	}

	wb_mutex_unlock(&graph->lock);

	/* The arrays of the walk, the mix, the lock and the graph. */
	webaudio_bus_release(&graph->given);
	free(graph->order);
	free(graph->records);
	free(graph->walk);
	free(graph->component);
	free(graph->settling);
	wb_mutex_destroy(&graph->lock);
	free(graph);
}

/*
 * Reports a graph's destination, which lives as long as the graph.
 */
struct webaudio_node *
webaudio_graph_destination(
	struct webaudio_graph *graph)
{
	/* The destination never changes, so no lock is needed. */
	return graph->destination;
}

/*
 * Reports a graph's listener.
 */
struct webaudio_node *
webaudio_graph_listener(
	struct webaudio_graph *graph)
{
	/* The listener never changes, so no lock is needed. */
	return graph->listener;
}

/*
 * Computes the next quantum into the destination's channel arrays.
 */
void
webaudio_graph_render(
	struct webaudio_graph *graph,
	float *const *output)
{
	struct webaudio_quantum quantum;
	struct webaudio_node *node;
	struct webaudio_bus *bus;
	struct graph_record *record;
	struct webaudio_runner runner;
	uint32_t index;
	uint32_t channel;
	int ran;

	/* The quantum is computed with the graph held, which only a worklet node's runner lets go. */
	wb_mutex_lock(&graph->lock);

	/* Loops that nothing keeps go before the order is made. */
	graph_collect(graph);

	/* A change since the last quantum needs a new order. */
	if (graph->dirty) {
		graph_order(graph);
		graph->dirty = 0;
	}

	/* From here to the end of the quantum a node taken out is kept, so the order stays good. */
	graph->standing = 1;
	graph->ran = 0;

	quantum.frame = graph->frame;
	quantum.rate = graph->rate;
	quantum.lead_ns = graph->lead_ns;

	/*
	 * A node on a cycle whose inputs were left out reads what its sources
	 * gave last quantum: taken at the end of it, or now for a node that
	 * was not on a cycle then.
	 */
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];
		record = &graph->records[node->mark];
		node->late = record->deferred;
		if (!record->deferred)
			continue;
		if (quantum.frame != 0 && node->taken == quantum.frame) {
			record->mixed = 1;
			continue;
		}
		record->mixed = graph_mix(node);
	}

	/* Computes each node after the nodes it takes input from. */
	for (index = 0; index < graph->order_count; index++) {
		/* A node taken out while a worklet ran before it is computed no more. */
		node = graph->order[index];
		if (node->gone)
			continue;
		record = &graph->records[node->mark];

		/* A node on a cycle without a delay is silent; a source there still keeps its time. */
		if (node->muted) {
			node->active = node->running;
			if (node->running)
				graph_run_unheard(node, &quantum);
			graph_mute(node);
			continue;
		}

		/* A node whose inputs cannot be mixed for want of memory is silent this quantum. */
		if (!record->deferred)
			record->mixed = graph_mix(node);
		if (!record->mixed) {
			node->active = node->running;
			graph_mute(node);
			continue;
		}

		/* A node is active while it runs or an active node feeds it. */
		node->active = graph_node_active(node);

		/*
		 * A node with no work of its own has nothing to compute.  After a
		 * work that let the lock go, the record's pointer may be stale.
		 */
		if (node->kind->process != NULL)
			node->kind->process(node, &quantum);

		/* A delay on a cycle is active by what it gives alone, so that a cycle with nothing left in it ends. */
		if (node->late)
			node->active = graph_node_sounding(node);
	}

	/* What reached the destination; where it was mixed to another count, mixed to the graph's by the speakers rules. */
	bus = &graph->destination->inputs[0].bus;
	record = &graph->records[graph->destination->mark];
	if (record->mixed && bus->channels != graph->channels) {
		webaudio_bus_silence(&graph->given);
		webaudio_bus_add(&graph->given, bus, WEBAUDIO_SPEAKERS);
		bus = &graph->given;
	}

	/* Gives it; a channel that was not mixed is silence. */
	for (channel = 0; channel < graph->channels; channel++) {
		if (record->mixed && channel < bus->channels) {
			memcpy(output[channel], bus->samples + (size_t)channel * WEBAUDIO_QUANTUM, WEBAUDIO_QUANTUM * sizeof(float));
		} else {
			memset(output[channel], 0, WEBAUDIO_QUANTUM * sizeof(float));
		}
	}

	graph->frame += WEBAUDIO_QUANTUM;

	/* The inputs of the nodes on broken cycles are taken now, while what fed them this quantum is still there. */
	graph_take_late(graph);

	/* The sources that ran out stop and go, now that everything read them. */
	graph_end_sources(graph);

	/* The order is done with: the nodes taken out meanwhile are freed. */
	graph->standing = 0;
	graph_free_gone(graph);

	/* Whether to tell the runner, taken with the lock held: the runner may be named anew at once. */
	runner = graph->runner;
	ran = graph->ran;
	graph->ran = 0;

	wb_mutex_unlock(&graph->lock);

	/* The runner hears the end of a quantum in which it ran, with the lock let go. */
	if (ran && runner.after != NULL)
		runner.after(runner.owner);
}

/*
 * Reports the frames computed so far.
 */
uint64_t
webaudio_graph_frame(
	struct webaudio_graph *graph)
{
	uint64_t frame;

	/* Reads the count the computation advances. */
	wb_mutex_lock(&graph->lock);

	frame = graph->frame;

	wb_mutex_unlock(&graph->lock);

	/* Reports the frames. */
	return frame;
}

/*
 * Tells how long after now the next quanta are heard.
 */
void
webaudio_graph_set_lead(
	struct webaudio_graph *graph,
	uint64_t lead_ns)
{
	/* The computation takes it up with the graph held still. */
	wb_mutex_lock(&graph->lock);

	graph->lead_ns = lead_ns;

	wb_mutex_unlock(&graph->lock);
}

/*
 * Reports the nodes a graph holds.
 */
uint32_t
webaudio_graph_count(
	struct webaudio_graph *graph)
{
	uint32_t count;

	/* Reads the count the calls on nodes change; the listener is not counted. */
	wb_mutex_lock(&graph->lock);

	count = graph->count - 1U;

	wb_mutex_unlock(&graph->lock);

	/* Reports the nodes. */
	return count;
}

/*
 * Tells whether a source ended that webaudio_graph_ended would give.
 */
int
webaudio_graph_has_ended(
	struct webaudio_graph *graph)
{
	int ended;

	/* Looks at the list the computation adds to. */
	wb_mutex_lock(&graph->lock);

	ended = 0;
	if (graph->ended_first != NULL)
		ended = 1;

	wb_mutex_unlock(&graph->lock);

	/* Reports whether a source waits to be told of. */
	return ended;
}

/*
 * Tells whether any node of a graph runs.
 */
int
webaudio_graph_active(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	int active;

	/* Looks for a running node, with the graph held still. */
	wb_mutex_lock(&graph->lock);

	active = 0;
	for (node = graph->first; node != NULL; node = node->next) {
		if (node->running) {
			active = 1;
			break;
		}
	}

	wb_mutex_unlock(&graph->lock);

	/* Reports whether something sounds. */
	return active;
}

/*
 * Tells whether a script processor's answer is needed before the next quantum.
 */
int
webaudio_graph_blocked(
	struct webaudio_graph *graph)
{
	int blocked;

	/* Looks at the count the processors keep. */
	wb_mutex_lock(&graph->lock);

	blocked = 0;
	if (graph->script_holds != 0)
		blocked = 1;

	wb_mutex_unlock(&graph->lock);

	/* Reports whether the computing has to wait. */
	return blocked;
}

/*
 * Tells whether a script processor filled a block since the last call, and
 * forgets it.
 */
int
webaudio_graph_script_ready(
	struct webaudio_graph *graph)
{
	int filled;

	/* Reads the mark the computation sets and takes it back. */
	wb_mutex_lock(&graph->lock);

	filled = graph->script_filled;
	graph->script_filled = 0;

	wb_mutex_unlock(&graph->lock);

	/* Reports whether there is a block to tell the script of. */
	return filled;
}

/*
 * Notes that a script processor filled a block; the lock is held.
 */
void
webaudio_graph_script_filled(
	struct webaudio_graph *graph)
{
	graph->script_filled = 1;
}

/*
 * Counts one script processor more, or one fewer, whose answer the next
 * quantum needs; the lock is held.
 */
void
webaudio_graph_script_holds(
	struct webaudio_graph *graph,
	int holds)
{
	/* One count for each processor that waits, taken back once. */
	if (holds) {
		graph->script_holds++;
	} else {
		graph->script_holds--;
	}
}

/*
 * Gives every node of the graph to a function; the lock is held.
 */
void
webaudio_graph_each(
	struct webaudio_graph *graph,
	void (*visit)(struct webaudio_node *node, void *context),
	void *context)
{
	struct webaudio_node *node;

	/* The graph's list, newest first. */
	for (node = graph->first; node != NULL; node = node->next)
		visit(node, context);
}

/*
 * Reports who runs the worklet nodes; the lock is held.
 */
const struct webaudio_runner *
webaudio_graph_runner(
	struct webaudio_graph *graph)
{
	/* The graph's own copy, all NULL for nobody. */
	return &graph->runner;
}

/*
 * Names who runs the worklet nodes, keeping a copy, or nobody for NULL; the
 * lock is held.  Nobody named is told apart from nobody yet: a runner taken
 * away does not come to make the processors of the nodes made after.
 */
void
webaudio_graph_keep_runner(
	struct webaudio_graph *graph,
	const struct webaudio_runner *runner)
{
	/* Nobody is a runner with no call. */
	if (runner != NULL) {
		graph->runner = *runner;
		graph->runner_gone = 0;
	} else {
		memset(&graph->runner, 0, sizeof(graph->runner));
		graph->runner_gone = 1;
	}
}

/*
 * Tells whether the runner was taken away and none named since; the lock is
 * held.
 */
int
webaudio_graph_runner_gone(
	const struct webaudio_graph *graph)
{
	/* A graph that never had one still waits for its first. */
	return graph->runner_gone;
}

/*
 * Notes that a worklet node was run in the quantum being computed; the lock
 * is held.
 */
void
webaudio_graph_worklet_ran(
	struct webaudio_graph *graph)
{
	graph->ran = 1;
}

/*
 * Makes a node of a kind, held by the caller until webaudio_node_release.
 */
int
webaudio_node_create(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind,
	struct webaudio_node **node)
{
	int error;

	/* The kind's own numbers of inputs and outputs, and no setting. */
	error = webaudio_node_make(graph, kind, 0, 0, NULL, node);
	if (error != 0)
		return error;

	/* Succeeded: the caller holds a node. */
	return 0;
}

/*
 * Makes a node of a kind with that many inputs and outputs (0 for the
 * kind's own) and a setting its open reads, held by the caller until
 * webaudio_node_release.
 */
int
webaudio_node_make(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind,
	uint32_t inputs,
	uint32_t outputs,
	const void *setting,
	struct webaudio_node **node)
{
	int error;

	*node = NULL;

	/* A kind's node begins with the common node. */
	if (kind->size < sizeof(struct webaudio_node))
		return EINVAL;

	/* No node has more inputs or outputs than a signal has channels at most. */
	if (inputs > WEBAUDIO_CHANNELS_MAX || outputs > WEBAUDIO_CHANNELS_MAX)
		return ERANGE;

	/* Makes the node with the graph held still. */
	wb_mutex_lock(&graph->lock);

	error = graph_node_new(graph, kind, inputs, outputs, setting, node);

	wb_mutex_unlock(&graph->lock);

	/* Reports why the node could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the caller holds a node. */
	return 0;
}

/*
 * Lets a node go: it lives on while something feeds it or it runs.
 */
void
webaudio_node_release(
	struct webaudio_node *node)
{
	struct webaudio_graph *graph;
	int idle;

	/* Nothing was held. */
	if (node == NULL)
		return;

	/* The graph holds its destination and its listener for as long as it lives. */
	graph = node->graph;
	if (node == graph->destination || node == graph->listener)
		return;

	/* Drops the hold and lets the node go where nothing else keeps it. */
	wb_mutex_lock(&graph->lock);

	node->held = 0;
	graph_ended_remove(graph, node);
	idle = graph_node_idle(node);
	if (idle) {
		graph->settling[0] = node;
		graph_settle(graph, 1);
	} else {
		graph_loose(graph, node);
	}

	wb_mutex_unlock(&graph->lock);
}

/*
 * Gives a node parameters listed for it alone, from its kind's open.
 *
 * The node keeps its own copy of the list, without the names, which the
 * caller's memory holds.  It is refused once the node is part of the graph,
 * where the computing could see it, and where the node has parameters
 * already.
 */
int
webaudio_node_set_params(
	struct webaudio_node *node,
	const struct webaudio_param_info *list,
	uint32_t count)
{
	struct webaudio_input *input;
	uint32_t index;
	int error;

	/* Only a node not linked yet, that has no parameter, takes them. */
	if (node->previous != NULL || node->next != NULL || node->graph->first == node)
		return EINVAL;
	if (node->param_count != 0 || node->params != NULL)
		return EINVAL;

	/* No parameter is nothing to make. */
	if (count == 0)
		return 0;
	if (list == NULL)
		return EINVAL;

	/* The node's own copy of the list, which the parameters point into. */
	node->infos = calloc(count, sizeof(*node->infos));
	if (node->infos == NULL)
		return ENOMEM;
	memcpy(node->infos, list, (size_t)count * sizeof(*node->infos));
	for (index = 0; index < count; index++)
		node->infos[index].name = NULL;

	/* The parameters, at their defaults; from here the node's release lets them go. */
	node->params = calloc(count, sizeof(*node->params));
	if (node->params == NULL)
		return ENOMEM;
	node->param_count = count;
	for (index = 0; index < count; index++)
		webaudio_param_init(&node->params[index], node, &node->infos[index]);

	/* Each one's input takes one silent channel, as those of a kind's own do. */
	for (index = 0; index < count; index++) {
		input = &node->params[index].input;
		error = webaudio_bus_set(&input->bus, 1);
		if (error != 0)
			return error;
		webaudio_bus_silence(&input->bus);
	}

	/* Succeeded: the node has its parameters. */
	return 0;
}

/*
 * Sets how many channels a node's inputs take and how they are mixed.
 */
int
webaudio_node_set_channels(
	struct webaudio_node *node,
	uint32_t count,
	enum webaudio_count_mode mode,
	enum webaudio_interpretation how)
{
	struct webaudio_graph *graph;

	/* The count is within the limit, and the mode and rule are ones there are. */
	if (count == 0 || count > WEBAUDIO_CHANNELS_MAX)
		return ERANGE;
	if (mode != WEBAUDIO_COUNT_MAX && mode != WEBAUDIO_COUNT_CLAMPED_MAX && mode != WEBAUDIO_COUNT_EXPLICIT)
		return EINVAL;
	if (how != WEBAUDIO_SPEAKERS && how != WEBAUDIO_DISCRETE)
		return EINVAL;

	/* The next quantum mixes by the new settings. */
	graph = node->graph;
	wb_mutex_lock(&graph->lock);

	node->channel_count = count;
	node->count_mode = mode;
	node->interpretation = how;

	wb_mutex_unlock(&graph->lock);

	/* Succeeded: the node has its new settings. */
	return 0;
}

/*
 * Connects an output of a node to an input of a node; the same connection
 * twice is one.
 */
int
webaudio_connect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_node *to,
	uint32_t input)
{
	int error;

	/* Both nodes are of one graph. */
	if (from == NULL || to == NULL)
		return EINVAL;
	if (from->graph != to->graph)
		return EINVAL;

	/* The numbers name an output and an input there are. */
	if (output >= from->output_count)
		return ERANGE;
	if (input >= to->input_count)
		return ERANGE;

	/* Links them with the graph held still. */
	wb_mutex_lock(&from->graph->lock);

	error = graph_link(from, output, to, input, NULL);

	wb_mutex_unlock(&from->graph->lock);

	/* Reports why they could not be connected. */
	if (error != 0)
		return error;

	/* Succeeded: the output feeds the input. */
	return 0;
}

/*
 * Connects an output of a node to a parameter of a node; the same connection
 * twice is one.
 */
int
webaudio_param_connect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_param *param)
{
	int error;

	/* The node and the parameter's node are of one graph. */
	if (from == NULL || param == NULL)
		return EINVAL;
	if (from->graph != param->node->graph)
		return EINVAL;

	/* The number names an output there is. */
	if (output >= from->output_count)
		return ERANGE;

	/* Links them with the graph held still. */
	wb_mutex_lock(&from->graph->lock);

	error = graph_link(from, output, param->node, 0, param);

	wb_mutex_unlock(&from->graph->lock);

	/* Reports why they could not be connected. */
	if (error != 0)
		return error;

	/* Succeeded: the output feeds the parameter. */
	return 0;
}

/*
 * Drops the connections from a node that match: every output or one, every
 * node and parameter or one node, every input of it or one.
 */
int
webaudio_disconnect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_node *to,
	uint32_t input)
{
	int matched;

	/* The numbers and the node name things there are. */
	if (from == NULL)
		return EINVAL;
	if (output != WEBAUDIO_ALL && output >= from->output_count)
		return ERANGE;
	if (to == NULL && input != WEBAUDIO_ALL)
		return EINVAL;
	if (to != NULL) {
		if (to->graph != from->graph)
			return EINVAL;
		if (input != WEBAUDIO_ALL && input >= to->input_count)
			return ERANGE;
	}

	wb_mutex_lock(&from->graph->lock);

	matched = graph_unlink(from, output, to, input, NULL);

	wb_mutex_unlock(&from->graph->lock);

	/* There was nothing to disconnect. */
	if (!matched)
		return ENOENT;

	/* Succeeded: the connections are gone. */
	return 0;
}

/*
 * Drops the connections from a node's output, or from every one, to a
 * parameter.
 */
int
webaudio_param_disconnect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_param *param)
{
	int matched;

	/* The number and the parameter name things there are. */
	if (from == NULL || param == NULL)
		return EINVAL;
	if (from->graph != param->node->graph)
		return EINVAL;
	if (output != WEBAUDIO_ALL && output >= from->output_count)
		return ERANGE;

	wb_mutex_lock(&from->graph->lock);

	matched = graph_unlink(from, output, NULL, WEBAUDIO_ALL, param);

	wb_mutex_unlock(&from->graph->lock);

	/* There was nothing to disconnect. */
	if (!matched)
		return ENOENT;

	/* Succeeded: the connections are gone. */
	return 0;
}

/*
 * Takes and gives the lock of a graph, for the parameters' calls.
 */
void
webaudio_graph_lock(
	struct webaudio_graph *graph)
{
	wb_mutex_lock(&graph->lock);
}

/*
 * Gives back the lock of a graph.
 */
void
webaudio_graph_unlock(
	struct webaudio_graph *graph)
{
	wb_mutex_unlock(&graph->lock);
}

/*
 * Reports the rate of a graph, which never changes.
 */
double
webaudio_graph_rate(
	const struct webaudio_graph *graph)
{
	/* Reports the rate. */
	return graph->rate;
}

/*
 * Reports the frames a graph has computed; the lock is held.
 */
uint64_t
webaudio_graph_position(
	const struct webaudio_graph *graph)
{
	/* Reports the frames. */
	return graph->frame;
}

/*
 * Reports the first frame of the next quantum to be computed, past the one
 * being computed; the lock is held.
 */
uint64_t
webaudio_graph_next(
	const struct webaudio_graph *graph)
{
	/* A change made while a quantum is computed is heard from the one after. */
	if (graph->standing)
		return graph->frame + WEBAUDIO_QUANTUM;

	/* Reports the frames. */
	return graph->frame;
}

/*
 * Finds the first frame whose time is a time or later.
 */
uint64_t
webaudio_frame_of(
	double time,
	double rate)
{
	uint64_t frame;
	double scaled;

	/* Every frame is at or after a time of 0 or less. */
	if (time <= 0.0)
		return 0;

	/* A time too far to count is never reached. */
	scaled = time * rate;
	if (!(scaled < GRAPH_FRAME_NEVER))
		return UINT64_MAX;

	/* The product may round either way: the comparison of times decides. */
	frame = (uint64_t)ceil(scaled);
	while (frame > 0 && (double)(frame - 1U) / rate >= time)
		frame--;
	while ((double)frame / rate < time)
		frame++;

	/* Reports the frame. */
	return frame;
}

/*
 * Keeps and computes a source that was started; the lock is held.
 */
void
webaudio_graph_start(
	struct webaudio_node *node)
{
	node->running = 1;
	node->graph->dirty = 1;
}

/*
 * Notes a source that ran out in the quantum being computed; the lock is
 * held.
 */
void
webaudio_graph_finish(
	struct webaudio_node *node)
{
	node->finished = 1;
}

/*
 * Keeps and computes a node that has sound left with no input, as a running
 * source is, until it calls webaudio_graph_finish; its end is told to
 * nobody.  Called from the node's process, with the lock held.
 */
void
webaudio_graph_linger(
	struct webaudio_node *node)
{
	/* A node that runs already is kept. */
	if (node->running)
		return;

	node->running = 1;
	node->lingering = 1;
	node->graph->dirty = 1;
}

/*
 * Tells whether any sample of a bus is loud enough to count as sound.
 */
int
webaudio_bus_audible(
	const struct webaudio_bus *bus)
{
	size_t samples;
	size_t index;
	float sample;

	/* A silent bus holds zeros. */
	if (bus->silent)
		return 0;

	/* The first sample that is loud enough answers. */
	samples = (size_t)bus->channels * WEBAUDIO_QUANTUM;
	for (index = 0; index < samples; index++) {
		sample = bus->samples[index];
		if (sample >= WEBAUDIO_AUDIBLE || sample <= -WEBAUDIO_AUDIBLE)
			return 1;
	}

	/* Every sample is silence. */
	return 0;
}

/*
 * Gives one source that ended since the last call, or NULL.
 */
struct webaudio_node *
webaudio_graph_ended(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;

	/* Takes the first of the list. */
	wb_mutex_lock(&graph->lock);

	node = graph->ended_first;
	if (node != NULL)
		graph_ended_remove(graph, node);

	wb_mutex_unlock(&graph->lock);

	/* Reports the source. */
	return node;
}

/* Grows the arrays of the walk and the release for that many nodes. */
static int
graph_reserve(
	struct webaudio_graph *graph,
	uint32_t count)
{
	struct webaudio_node **order;
	struct webaudio_node **settling;
	struct graph_record *records;
	uint32_t *walk;
	uint32_t *component;
	uint32_t room;

	/* The arrays hold them already. */
	if (count <= graph->room)
		return 0;

	room = graph->room;
	if (room == 0)
		room = GRAPH_ROOM_FIRST;
	while (room < count) {
		if (room > UINT32_MAX / 2U)
			return ENOMEM;
		room *= 2U;
	}

	/* Each array grows by itself; a failure leaves the graph's room as it was. */
	order = realloc(graph->order, (size_t)room * sizeof(*order));
	if (order == NULL)
		return ENOMEM;
	graph->order = order;
	records = realloc(graph->records, (size_t)room * sizeof(*records));
	if (records == NULL)
		return ENOMEM;
	graph->records = records;
	walk = realloc(graph->walk, (size_t)room * sizeof(*walk));
	if (walk == NULL)
		return ENOMEM;
	graph->walk = walk;
	component = realloc(graph->component, (size_t)room * sizeof(*component));
	if (component == NULL)
		return ENOMEM;
	graph->component = component;
	settling = realloc(graph->settling, (size_t)room * sizeof(*settling));
	if (settling == NULL)
		return ENOMEM;
	graph->settling = settling;

	/* Succeeded: every array has the new room. */
	graph->room = room;
	return 0;
}

/* Allocates a node and links it into the graph; the graph's lock is held. */
static int
graph_node_new(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind,
	uint32_t inputs,
	uint32_t outputs,
	const void *setting,
	struct webaudio_node **node)
{
	struct webaudio_node *made;
	uint32_t input_room;
	uint32_t output_room;
	uint32_t index;
	int error;

	/* Loops that nothing keeps go before the arrays grow to hold them, though not while the walk's marks are in use. */
	if (graph->count >= graph->room && !graph->standing)
		graph_collect(graph);

	/* Room in the arrays first, so that nothing after it can fail for them. */
	error = graph_reserve(graph, graph->count + 1U);
	if (error != 0)
		return error;

	/* Allocates the node, of its kind's size. */
	made = calloc(1, kind->size);
	if (made == NULL)
		return ENOMEM;
	made->kind = kind;
	made->graph = graph;
	made->channel_count = 2;
	made->count_mode = WEBAUDIO_COUNT_MAX;
	made->interpretation = WEBAUDIO_SPEAKERS;
	made->held = 1;
	made->setting = setting;

	/* The kind's own numbers of inputs and outputs where none were given. */
	made->input_count = kind->inputs;
	if (inputs != 0)
		made->input_count = inputs;
	made->output_count = kind->outputs;
	if (outputs != 0)
		made->output_count = outputs;

	/* Its inputs and outputs; a node with none still gets an array, so no size is 0. */
	input_room = made->input_count;
	if (input_room == 0)
		input_room = 1;
	made->inputs = calloc(input_room, sizeof(*made->inputs));
	if (made->inputs == NULL) {
		graph_node_free(made);
		return ENOMEM;
	}
	output_room = made->output_count;
	if (output_room == 0)
		output_room = 1;
	made->outputs = calloc(output_room, sizeof(*made->outputs));
	if (made->outputs == NULL) {
		graph_node_free(made);
		return ENOMEM;
	}

	/* Its parameters, at their defaults. */
	made->param_count = kind->param_count;
	if (kind->param_count != 0) {
		made->params = calloc(kind->param_count, sizeof(*made->params));
		if (made->params == NULL) {
			graph_node_free(made);
			return ENOMEM;
		}
		for (index = 0; index < kind->param_count; index++)
			webaudio_param_init(&made->params[index], made, &kind->params[index]);
	}

	/* Each bus holds one channel from the start, so a muted node can always give silence. */
	error = graph_node_buses(made);
	if (error != 0) {
		graph_node_free(made);
		return error;
	}

	/* The kind's own preparation, which alone may read the setting. */
	if (kind->open != NULL) {
		error = kind->open(made);
		if (error != 0) {
			graph_node_free(made);
			return error;
		}
	}
	made->setting = NULL;

	/* Links the node first in the graph's list. */
	made->next = graph->first;
	if (graph->first != NULL)
		graph->first->previous = made;
	graph->first = made;
	graph->count++;

	/* Succeeded: the caller has the node. */
	*node = made;
	return 0;
}

/* Gives each input and output of a new node a silent bus of one channel. */
static int
graph_node_buses(
	struct webaudio_node *node)
{
	struct webaudio_input *input;
	uint32_t index;
	int error;

	/* The inputs and the parameters' inputs. */
	for (index = 0; index < graph_input_count(node); index++) {
		input = graph_input_at(node, index);
		error = webaudio_bus_set(&input->bus, 1);
		if (error != 0)
			return error;
		webaudio_bus_silence(&input->bus);
	}

	/* The outputs. */
	for (index = 0; index < node->output_count; index++) {
		error = webaudio_bus_set(&node->outputs[index].bus, 1);
		if (error != 0)
			return error;
		webaudio_bus_silence(&node->outputs[index].bus);
	}

	/* Succeeded: every bus holds a channel. */
	return 0;
}

/* Frees a node's memory; its kind has let its own things go and no connection is left on it. */
static void
graph_node_free(
	struct webaudio_node *node)
{
	uint32_t index;

	/* The buses of its inputs and outputs, as far as they were made. */
	if (node->inputs != NULL) {
		for (index = 0; index < node->input_count; index++)
			webaudio_bus_release(&node->inputs[index].bus);
	}
	if (node->outputs != NULL) {
		for (index = 0; index < node->output_count; index++)
			webaudio_bus_release(&node->outputs[index].bus);
	}

	/* The parameters, their schedules and the node's own list of them. */
	if (node->params != NULL) {
		for (index = 0; index < node->param_count; index++)
			webaudio_param_release(&node->params[index]);
	}

	free(node->params);
	free(node->infos);
	free(node->inputs);
	free(node->outputs);
	free(node);
}

/* The inputs a node takes connections at: its own and its parameters'. */
static uint32_t
graph_input_count(
	const struct webaudio_node *node)
{
	/* Reports both together. */
	return node->input_count + node->param_count;
}

/* One of those inputs, the node's own first. */
static struct webaudio_input *
graph_input_at(
	const struct webaudio_node *node,
	uint32_t index)
{
	/* The node's own. */
	if (index < node->input_count)
		return &node->inputs[index];

	/* A parameter's. */
	return &node->params[index - node->input_count].input;
}

/* Links an output to an input or a parameter; the same connection twice is one.  The lock is held. */
static int
graph_link(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_node *to,
	uint32_t input,
	struct webaudio_param *param)
{
	struct webaudio_connection *connection;
	struct webaudio_input *end;

	/* The list the connection will be on. */
	if (param != NULL) {
		end = &param->input;
	} else {
		end = &to->inputs[input];
	}

	/* The same connection made already is left as it is. */
	for (connection = from->outputs[output].first; connection != NULL; connection = connection->next_out) {
		if (connection->end == end)
			return 0;
	}

	/* Allocates the connection. */
	connection = calloc(1, sizeof(*connection));
	if (connection == NULL)
		return ENOMEM;
	connection->from = from;
	connection->to = to;
	connection->output = output;
	connection->input = input;
	connection->param = param;
	connection->end = end;

	/*
	 * One made while a quantum is computed feeds from the next quantum.  A
	 * node on a broken cycle reads a quantum late, and there it takes one
	 * more quantum, as a connection made between two quanta does.
	 */
	if (from->graph->standing) {
		connection->since = from->graph->frame + WEBAUDIO_QUANTUM;
		if (to->late)
			connection->since += WEBAUDIO_QUANTUM;
	}

	/* Links it at both ends. */
	connection->next_out = from->outputs[output].first;
	from->outputs[output].first = connection;
	connection->next_in = end->first;
	if (connection->next_in != NULL)
		connection->next_in->previous_in = connection;
	end->first = connection;
	to->incoming++;
	from->graph->dirty = 1;

	/* Succeeded: the output feeds the end. */
	return 0;
}

/* Drops the matching connections from a node and lets go what nothing keeps; 1 where any matched. */
static int
graph_unlink(
	struct webaudio_node *from,
	uint32_t output,
	const struct webaudio_node *to,
	uint32_t input,
	const struct webaudio_param *param)
{
	struct webaudio_graph *graph;
	struct webaudio_connection **link;
	struct webaudio_connection *connection;
	struct webaudio_node *target;
	uint32_t each;
	uint32_t pending;
	int matched;
	int wanted;
	int idle;

	/* Takes the matching connections off their lists and notes the nodes nothing feeds now. */
	graph = from->graph;
	matched = 0;
	pending = 0;
	for (each = 0; each < from->output_count; each++) {
		if (output != WEBAUDIO_ALL && each != output)
			continue;

		link = &from->outputs[each].first;
		while (*link != NULL) {
			connection = *link;
			wanted = graph_connection_wanted(connection, to, input, param);
			if (!wanted) {
				link = &connection->next_out;
				continue;
			}

			/* The connection goes from both ends. */
			target = connection->to;
			*link = connection->next_out;
			graph_connection_drop(connection);
			matched = 1;

			idle = graph_node_idle(target);
			if (idle) {
				graph->settling[pending] = target;
				pending++;
			}
		}
	}

	/* Nodes nothing keeps go only now, when no list is being walked; a loop may be cut off. */
	if (matched) {
		graph->dirty = 1;
		graph->loose = 1;
	}
	graph_settle(graph, pending);

	/* Reports whether anything matched. */
	return matched;
}

/* Tells whether nothing keeps a node: no owner, no running, no input. */
static int
graph_node_idle(
	const struct webaudio_node *node)
{
	/* Any one of the three keeps it. */
	if (node->held)
		return 0;
	if (node->running)
		return 0;
	if (node->incoming != 0)
		return 0;

	/* Nothing keeps it. */
	return 1;
}

/*
 * Takes down the pending idle nodes at the start of the settling array, and
 * those they leave idle.  A node is noted only when it becomes idle, so each
 * is noted once and the array never overflows.
 */
static void
graph_settle(
	struct webaudio_graph *graph,
	uint32_t pending)
{
	struct webaudio_node *node;
	struct webaudio_node *target;
	struct webaudio_connection *connection;
	uint32_t output;
	int idle;

	/* Takes one node at a time, so that a long chain needs no recursion. */
	while (pending > 0) {
		pending--;
		node = graph->settling[pending];

		/* Its outputs go; a node they fed may become idle in turn. */
		for (output = 0; output < node->output_count; output++) {
			while (node->outputs[output].first != NULL) {
				connection = node->outputs[output].first;
				node->outputs[output].first = connection->next_out;
				target = connection->to;
				graph_connection_drop(connection);
				idle = graph_node_idle(target);
				if (idle) {
					graph->settling[pending] = target;
					pending++;
				} else {
					graph_loose(graph, target);
				}
			}
		}

		/* The node leaves the list and is freed. */
		graph_node_unlink(graph, node);
	}
}

/* Notes a node that stays without an owner or a source of its own: it may be on a loop. */
static void
graph_loose(
	struct webaudio_graph *graph,
	const struct webaudio_node *node)
{
	/* An owner or a running source keeps it for certain. */
	if (node->held || node->running)
		return;

	/* Something feeds it; the next collection sees whether that is kept. */
	graph->loose = 1;
}

/*
 * Frees the nodes that only feed each other: those no held node and no
 * running source reaches.  A node that must sound on after its sources
 * stopped (a delay with echoes left) marks itself running while it does, and
 * a node on a cycle with sound it has not heard yet is kept to hear it.
 */
static void
graph_collect(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	struct webaudio_node *next;
	struct webaudio_connection *connection;
	uint32_t pending;
	uint32_t output;
	int waits;

	/* Nothing changed that could have cut a loop off. */
	if (!graph->loose)
		return;
	graph->loose = 0;

	/* The marks are the walk's, so the order is made again whatever is found. */
	graph->dirty = 1;

	/* Begins at every node an owner holds, a source runs or sound waits for. */
	pending = 0;
	for (node = graph->first; node != NULL; node = node->next) {
		node->mark = 0;
		waits = 0;
		if (node->waiting != 0 && node->waiting == graph->frame)
			waits = 1;

		/* A node kept only to hear is looked at again in the next collection. */
		if (waits && !node->held && !node->running)
			graph->loose = 1;
		if (node->held || node->running || waits) {
			node->mark = 1;
			graph->settling[pending] = node;
			pending++;
		}
	}

	/* Marks everything they feed, each node noted once. */
	while (pending > 0) {
		pending--;
		node = graph->settling[pending];
		for (output = 0; output < node->output_count; output++) {
			for (connection = node->outputs[output].first; connection != NULL; connection = connection->next_out) {
				if (connection->to->mark != 0)
					continue;
				connection->to->mark = 1;
				graph->settling[pending] = connection->to;
				pending++;
			}
		}
	}

	/* The connections of the unmarked nodes go first; no marked node feeds an unmarked one. */
	for (node = graph->first; node != NULL; node = node->next) {
		if (node->mark == 0)
			graph_node_drop_outputs(node);
	}

	/* Then the nodes themselves. */
	for (node = graph->first; node != NULL; node = next) {
		next = node->next;
		if (node->mark == 0)
			graph_node_unlink(graph, node);
	}
}

/*
 * Mixes the inputs of the nodes on broken cycles for the next quantum.  A
 * node that heard nothing and has sound coming is marked, so that a
 * collection keeps it until it has heard it.  A node whose inputs cannot be
 * mixed for want of memory is mixed again when that quantum starts.
 */
static void
graph_take_late(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	uint32_t index;
	int heard;
	int coming;
	int mixed;

	/* Each such node of the order. */
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];

		/* Only the nodes on broken cycles read a quantum late, and one taken out reads no more. */
		if (node->gone || !node->late)
			continue;

		/* What it heard this quantum, then what it takes for the next. */
		heard = graph_node_audible(node);
		mixed = graph_mix(node);
		if (!mixed)
			continue;
		node->taken = graph->frame;
		coming = graph_node_audible(node);
		if (coming && !heard)
			node->waiting = graph->frame;
	}
}

/* Tells whether any input of a node carries sound. */
static int
graph_node_audible(
	const struct webaudio_node *node)
{
	uint32_t index;
	int audible;

	/* The node's own inputs; a parameter's input is no sound. */
	for (index = 0; index < node->input_count; index++) {
		audible = webaudio_bus_audible(&node->inputs[index].bus);
		if (audible)
			return 1;
	}

	/* None does. */
	return 0;
}

/*
 * Stops the sources and lingering nodes that ran out in the quantum: a held
 * source is listed to be told of, one nothing keeps goes.
 */
static void
graph_end_sources(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	uint32_t index;
	uint32_t pending;
	int lingered;
	int idle;

	/* Every source and lingering node that runs is in the order. */
	pending = 0;
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];
		if (node->gone || !node->finished)
			continue;
		lingered = node->lingering;
		node->finished = 0;
		node->running = 0;
		node->lingering = 0;
		graph->dirty = 1;
		if (node->held && !lingered) {
			graph_ended_add(graph, node);
			continue;
		}
		idle = graph_node_idle(node);
		if (idle) {
			graph->settling[pending] = node;
			pending++;
		} else {
			graph_loose(graph, node);
		}
	}

	/* Those nothing keeps go together. */
	graph_settle(graph, pending);
}

/* Puts a source at the end of the list of ended ones, once. */
static void
graph_ended_add(
	struct webaudio_graph *graph,
	struct webaudio_node *node)
{
	/* A processor run again may end again before it was told of. */
	if (node->listed)
		return;

	node->ended_previous = graph->ended_last;
	node->ended_next = NULL;
	if (graph->ended_last != NULL) {
		graph->ended_last->ended_next = node;
	} else {
		graph->ended_first = node;
	}
	graph->ended_last = node;
	node->listed = 1;
}

/* Takes a node off the list of ended sources, when it is on it. */
static void
graph_ended_remove(
	struct webaudio_graph *graph,
	struct webaudio_node *node)
{
	/* Not on it. */
	if (!node->listed)
		return;

	if (node->ended_previous != NULL) {
		node->ended_previous->ended_next = node->ended_next;
	} else {
		graph->ended_first = node->ended_next;
	}
	if (node->ended_next != NULL) {
		node->ended_next->ended_previous = node->ended_previous;
	} else {
		graph->ended_last = node->ended_previous;
	}
	node->listed = 0;
}

/* Takes every connection off a node's outputs. */
static void
graph_node_drop_outputs(
	struct webaudio_node *node)
{
	struct webaudio_connection *connection;
	uint32_t output;

	/* Each output's list, one connection at a time. */
	for (output = 0; output < node->output_count; output++) {
		while (node->outputs[output].first != NULL) {
			connection = node->outputs[output].first;
			node->outputs[output].first = connection->next_out;
			graph_connection_drop(connection);
		}
	}
}

/* Takes a node with no connection left out of the graph and frees it. */
static void
graph_node_unlink(
	struct webaudio_graph *graph,
	struct webaudio_node *node)
{
	/* Out of the list. */
	if (node->previous != NULL) {
		node->previous->next = node->next;
	} else {
		graph->first = node->next;
	}
	if (node->next != NULL)
		node->next->previous = node->previous;
	graph->count--;

	/* It is not told of any more. */
	graph_ended_remove(graph, node);
	graph->dirty = 1;

	/* While a quantum is computed the order may name it: it is kept to the end of the quantum. */
	if (graph->standing) {
		node->gone = 1;
		node->next = graph->gone_first;
		graph->gone_first = node;
		return;
	}

	graph_node_close(node);
}

/* Lets the kind of a node out of the graph let its own things go, then frees it. */
static void
graph_node_close(
	struct webaudio_node *node)
{
	if (node->kind->close != NULL)
		node->kind->close(node);
	graph_node_free(node);
}

/* Closes and frees the nodes taken out while a quantum was computed. */
static void
graph_free_gone(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;

	/* One at a time, as each is gone from the list before it closes. */
	while (graph->gone_first != NULL) {
		node = graph->gone_first;
		graph->gone_first = node->next;
		graph_node_close(node);
	}
}

/* Takes a connection off the input it enters and frees it; the caller took it off the output. */
static void
graph_connection_drop(
	struct webaudio_connection *connection)
{
	struct webaudio_input *input;

	/* Unlinks it from the input's list. */
	input = connection->end;
	if (connection->previous_in != NULL) {
		connection->previous_in->next_in = connection->next_in;
	} else {
		input->first = connection->next_in;
	}
	if (connection->next_in != NULL)
		connection->next_in->previous_in = connection->previous_in;

	connection->to->incoming--;
	free(connection);
}

/* Tells whether a connection matches what a disconnect named. */
static int
graph_connection_wanted(
	const struct webaudio_connection *connection,
	const struct webaudio_node *to,
	uint32_t input,
	const struct webaudio_param *param)
{
	/* A named parameter must be the one fed. */
	if (param != NULL && connection->param != param)
		return 0;

	/* A named node must be the one fed, at an input of its own. */
	if (to != NULL && (connection->to != to || connection->param != NULL))
		return 0;

	/* A named input of it must be the one fed. */
	if (input != WEBAUDIO_ALL && connection->input != input)
		return 0;

	/* It matches. */
	return 1;
}

/* Makes the order of the nodes that are computed, from the destination and the running sources. */
static void
graph_order(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	struct graph_record *record;
	uint32_t index;
	int restart;

	/* Numbers the nodes, and forgets the cycles broken before. */
	index = 0;
	for (node = graph->first; node != NULL; node = node->next) {
		record = &graph->records[index];
		record->node = node;
		record->deferred = 0;
		record->mixed = 0;
		node->mark = index;
		index++;
	}

	/* Each new cycle broken makes the walk start again; every node is deferred at most once. */
	do {
		restart = graph_order_walk(graph);
	} while (restart);
}

/* Walks the graph once; 1 where a cycle was broken and the walk must start again. */
static int
graph_order_walk(
	struct webaudio_graph *graph)
{
	struct webaudio_node *node;
	struct webaudio_connection *connection;
	uint32_t index;
	uint32_t input;
	uint32_t counter;
	uint32_t parts;
	int restart;

	/* Forgets the last walk. */
	for (node = graph->first; node != NULL; node = node->next) {
		node->muted = 0;
		node->late = 0;
		graph->records[node->mark].index = GRAPH_UNVISITED;
		graph->records[node->mark].stacked = 0;
	}
	graph->order_count = 0;
	counter = 0;
	parts = 0;

	/* The destination and what feeds it. */
	restart = graph_walk(graph, graph->destination->mark, &counter, &parts);
	if (restart)
		return 1;

	/* The running sources, whether anything hears them or not. */
	for (node = graph->first; node != NULL; node = node->next) {
		if (!node->running)
			continue;
		restart = graph_walk(graph, node->mark, &counter, &parts);
		if (restart)
			return 1;
	}

	/* The nodes that measure what enters them, whether anything hears them or not. */
	for (node = graph->first; node != NULL; node = node->next) {
		if (!node->kind->listens || node->incoming == 0)
			continue;
		restart = graph_walk(graph, node->mark, &counter, &parts);
		if (restart)
			return 1;
	}

	/* What feeds a node on a broken cycle is computed too; the order grows as it is walked. */
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];
		if (!graph->records[node->mark].deferred)
			continue;
		for (input = 0; input < graph_input_count(node); input++) {
			for (connection = graph_input_at(node, input)->first; connection != NULL; connection = connection->next_in) {
				restart = graph_walk(graph, connection->from->mark, &counter, &parts);
				if (restart)
					return 1;
			}
		}
	}

	/* The order is complete. */
	return 0;
}

/* Tarjan's walk from one node, over an array of its own instead of the stack of calls. */
static int
graph_walk(
	struct webaudio_graph *graph,
	uint32_t root,
	uint32_t *counter,
	uint32_t *parts)
{
	struct graph_record *record;
	struct graph_record *next;
	struct webaudio_node *source;
	uint32_t depth;
	uint32_t current;
	int restart;

	/* A node walked already is listed already. */
	if (graph->records[root].index != GRAPH_UNVISITED)
		return 0;

	/* Enters the root. */
	depth = 0;
	current = root;
	for (;;) {
		record = &graph->records[current];

		/* A node entered for the first time is numbered and stacked. */
		if (record->index == GRAPH_UNVISITED) {
			record->index = *counter;
			record->low = *counter;
			record->input = 0;
			record->edge = NULL;
			record->heard = 0;
			record->stacked = 1;
			(*counter)++;
			graph->component[*parts] = current;
			(*parts)++;
			graph->walk[depth] = current;
			depth++;
		}

		/* The next node it takes input from. */
		source = graph_edge(record);
		if (source != NULL) {
			next = &graph->records[source->mark];
			if (next->index == GRAPH_UNVISITED) {
				current = source->mark;
				continue;
			}

			/* A node still stacked closes a cycle back to it. */
			if (next->stacked && next->index < record->low)
				record->low = next->index;
			continue;
		}

		/* Every input walked: the part ends here when nothing above it was reached. */
		depth--;
		if (record->low == record->index) {
			restart = graph_part(graph, current, parts);
			if (restart)
				return 1;
		}

		/* Back to the node that led here. */
		if (depth == 0)
			break;
		current = graph->walk[depth - 1U];
		if (record->low < graph->records[current].low)
			graph->records[current].low = record->low;
	}

	/* The walk from this root is done. */
	return 0;
}

/* Reports the next node an input of this one takes from, or NULL when there is none. */
static struct webaudio_node *
graph_edge(
	struct graph_record *record)
{
	struct webaudio_node *node;
	struct webaudio_node *source;
	uint32_t count;

	/* The edges into a node on a broken cycle are left out. */
	if (record->deferred)
		return NULL;

	/* Moves past the inputs that have no connection left. */
	node = record->node;
	count = graph_input_count(node);
	while (record->edge == NULL && record->input < count) {
		record->edge = graph_input_at(node, record->input)->first;
		record->input++;
	}

	/* After its inputs, a node that hears the listener takes from it, once. */
	if (record->edge == NULL) {
		if (!node->hears || record->heard)
			return NULL;
		record->heard = 1;
		return node->graph->listener;
	}

	/* Gives the connection's source and moves to the next. */
	source = record->edge->from;
	record->edge = record->edge->next_in;
	return source;
}

/* Lists a strongly connected part, muting it or breaking it where it is a cycle. */
static int
graph_part(
	struct webaudio_graph *graph,
	uint32_t root,
	uint32_t *parts)
{
	struct graph_record *record;
	uint32_t first;
	uint32_t index;
	uint32_t size;
	int cyclic;
	int self;
	int broken;

	/* The part is everything stacked above the root. */
	first = *parts;
	while (first > 0) {
		first--;
		if (graph->component[first] == root)
			break;
	}
	size = *parts - first;

	/* One node is a cycle only when it feeds itself. */
	cyclic = size > 1;
	if (!cyclic) {
		self = graph_self_edge(&graph->records[root]);
		cyclic = self;
	}

	/* A cycle through a delaying node is broken before those nodes. */
	if (cyclic) {
		broken = 0;
		for (index = first; index < *parts; index++) {
			record = &graph->records[graph->component[index]];
			if (record->node->kind->delays && !record->deferred) {
				record->deferred = 1;
				broken = 1;
			}
		}
		if (broken)
			return 1;
	}

	/* The part is listed; a cycle without a delay is muted. */
	for (index = first; index < *parts; index++) {
		record = &graph->records[graph->component[index]];
		record->stacked = 0;
		record->node->muted = cyclic;
		graph->order[graph->order_count] = record->node;
		graph->order_count++;
	}
	*parts = first;

	/* The part is in the order. */
	return 0;
}

/* Tells whether a node takes input from itself, over an edge not left out. */
static int
graph_self_edge(
	const struct graph_record *record)
{
	struct webaudio_connection *connection;
	uint32_t input;

	/* The edges of a node on a broken cycle are left out. */
	if (record->deferred)
		return 0;

	/* Looks for a connection from itself. */
	for (input = 0; input < graph_input_count(record->node); input++) {
		for (connection = graph_input_at(record->node, input)->first; connection != NULL; connection = connection->next_in) {
			if (connection->from == record->node)
				return 1;
		}
	}

	/* It does not feed itself. */
	return 0;
}

/* Mixes each input of a node from what is connected to it; 0 for want of memory. */
static int
graph_mix(
	struct webaudio_node *node)
{
	struct webaudio_input *input;
	struct webaudio_connection *connection;
	uint32_t index;
	uint32_t channels;
	int error;

	/* Each input takes its number of channels and the sum of its sources. */
	for (index = 0; index < node->input_count; index++) {
		input = &node->inputs[index];
		channels = graph_input_channels(node, input);
		error = webaudio_bus_set(&input->bus, channels);
		if (error != 0)
			return 0;
		webaudio_bus_silence(&input->bus);
		input->active = 0;
		for (connection = input->first; connection != NULL; connection = connection->next_in) {
			/* One made in the quantum being computed does not feed yet. */
			if (connection->since > node->graph->frame)
				continue;
			webaudio_bus_add(&input->bus, &connection->from->outputs[connection->output].bus, node->interpretation);
			if (connection->from->active)
				input->active = 1;
		}
	}

	/* A parameter takes what is connected to it down to one channel. */
	for (index = 0; index < node->param_count; index++) {
		input = &node->params[index].input;
		error = webaudio_bus_set(&input->bus, 1);
		if (error != 0)
			return 0;
		webaudio_bus_silence(&input->bus);
		for (connection = input->first; connection != NULL; connection = connection->next_in) {
			if (connection->since > node->graph->frame)
				continue;
			webaudio_bus_add(&input->bus, &connection->from->outputs[connection->output].bus, WEBAUDIO_SPEAKERS);
		}
	}

	/* Succeeded: the inputs are mixed. */
	return 1;
}

/* Works out the number of channels of an input from the node's settings. */
static uint32_t
graph_input_channels(
	const struct webaudio_node *node,
	const struct webaudio_input *input)
{
	const struct webaudio_connection *connection;
	uint32_t channels;
	uint32_t given;

	/* An explicit count does not look at what is connected. */
	if (node->count_mode == WEBAUDIO_COUNT_EXPLICIT)
		return node->channel_count;

	/* The most of the connected outputs, silent ones too; one when none is connected. */
	channels = 1;
	for (connection = input->first; connection != NULL; connection = connection->next_in) {
		if (connection->since > node->graph->frame)
			continue;
		given = connection->from->outputs[connection->output].bus.channels;
		if (given > channels)
			channels = given;
	}

	/* A clamped count is held to the node's. */
	if (node->count_mode == WEBAUDIO_COUNT_CLAMPED_MAX && channels > node->channel_count)
		channels = node->channel_count;

	/* Reports the count. */
	return channels;
}

/* Tells whether a node runs or an active node feeds an input of its own, by the last mix. */
static int
graph_node_active(
	const struct webaudio_node *node)
{
	uint32_t index;

	/* A running node is active by itself. */
	if (node->running)
		return 1;

	/* Else what feeds it makes it active. */
	for (index = 0; index < node->input_count; index++) {
		if (node->inputs[index].active)
			return 1;
	}

	/* Nothing does. */
	return 0;
}

/* Tells whether any output of a node holds a sample of at least the smallest normal magnitude, 2^-126. */
static int
graph_node_sounding(
	const struct webaudio_node *node)
{
	const struct webaudio_bus *bus;
	size_t samples;
	size_t frame;
	uint32_t index;

	/* The first such sample of any output answers. */
	for (index = 0; index < node->output_count; index++) {
		bus = &node->outputs[index].bus;
		if (bus->silent)
			continue;
		samples = (size_t)bus->channels * WEBAUDIO_QUANTUM;
		for (frame = 0; frame < samples; frame++) {
			if (bus->samples[frame] >= FLT_MIN || bus->samples[frame] <= -FLT_MIN)
				return 1;
		}
	}

	/* None has. */
	return 0;
}

/* Makes every output of a node one channel of silence. */
static void
graph_mute(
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

/* Computes a running source of a muted cycle with nothing coming in, so that its start, stop and end go on. */
static void
graph_run_unheard(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	uint32_t index;

	/* Its inputs and parameters' inputs hear nothing. */
	for (index = 0; index < graph_input_count(node); index++) {
		webaudio_bus_silence(&graph_input_at(node, index)->bus);
		graph_input_at(node, index)->active = 0;
	}

	/* The kind moves its state on; its outputs are silenced after. */
	node->kind->process(node, quantum);
}

/* Gives the destination's input on at its output, which other nodes may take. */
static void
destination_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *input;
	struct webaudio_bus *output;
	int error;

	(void)quantum;

	/* The output has the input's channels, or one of silence for want of memory. */
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, input->channels);
	if (error != 0) {
		graph_mute(node);
		return;
	}

	/* Silence in is silence out, else a copy. */
	if (input->silent) {
		webaudio_bus_silence(output);
		return;
	}
	memcpy(output->samples, input->samples, (size_t)input->channels * WEBAUDIO_QUANTUM * sizeof(float));
	output->silent = 0;
}

/* Holds the parameters' defaults, which are read where the listener is not computed. */
static int
listener_open(
	struct webaudio_node *node)
{
	struct webaudio_listener *listener;
	struct webaudio_param *param;
	uint32_t index;
	uint32_t frame;

	listener = (struct webaudio_listener *)node;
	for (index = 0; index < WEBAUDIO_LISTENER_PARAMS; index++) {
		param = &node->params[index];
		for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
			param->values[frame] = param->info->value;
		listener->steady[index] = 1;
	}

	/* Succeeded: nothing to allocate. */
	return 0;
}

/* Computes the listener's values of the quantum, for the nodes that hear it. */
static void
listener_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_listener *listener;
	uint32_t index;

	listener = (struct webaudio_listener *)node;
	for (index = 0; index < WEBAUDIO_LISTENER_PARAMS; index++)
		listener->steady[index] = webaudio_param_compute(&node->params[index], quantum);
}

/* Gives the input times the gain. */
static void
gain_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_param *gain;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	uint32_t channel;
	uint32_t frame;
	uint32_t samples;
	float value;
	int constant;
	int error;

	/* The factor of the quantum, computed whatever comes in. */
	gain = &node->params[0];
	constant = webaudio_param_compute(gain, quantum);
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;
	value = gain->values[0];

	/* The output has the input's channels, or one of silence for want of memory. */
	error = webaudio_bus_set(output, input->channels);
	if (error != 0) {
		graph_mute(node);
		return;
	}

	/* Silence in, or a gain of 0 throughout, is silence out. */
	if (input->silent || (constant && value == 0.0f)) {
		webaudio_bus_silence(output);
		return;
	}

	/* A gain of 1 copies, another one value multiplies, and a changing one follows the frames. */
	samples = input->channels * WEBAUDIO_QUANTUM;
	if (constant && value == 1.0f) {
		memcpy(output->samples, input->samples, (size_t)samples * sizeof(float));
	} else if (constant) {
		for (frame = 0; frame < samples; frame++)
			output->samples[frame] = input->samples[frame] * value;
	} else {
		for (channel = 0; channel < input->channels; channel++) {
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
				output->samples[channel * WEBAUDIO_QUANTUM + frame] = input->samples[channel * WEBAUDIO_QUANTUM + frame] * gain->values[frame];
		}
	}
	output->silent = 0;
}
