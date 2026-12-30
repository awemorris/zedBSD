/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The graph of Web Audio (graph.h): its nodes, their connections, the order
 * in which they are computed and the computation of one quantum, with the
 * gain node, the constant source and the destination.
 *
 * The computation walks an order made once and kept until a connection, a
 * running source or the set of nodes changes.  The order is that of Tarjan's
 * walk of the strongly connected parts, which lists a part only after
 * everything it takes input from, and finds every node on a cycle.  Where a
 * cycle holds a node that may delay, the edges into that node are dropped
 * and the walk starts again; a cycle without one is muted.  Every array the
 * walk and the release of nodes need is made when a node is, so computing
 * never allocates but for the buses.
 */

#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "base/thread.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The walk has not reached a node yet. */
#define GRAPH_UNVISITED		UINT32_MAX

/* The nodes a graph's arrays have room for at first. */
#define GRAPH_ROOM_FIRST	16U

/*
 * A connection from one node's output to another's input, linked on both
 * ends so that it can be found from the output and dropped from the input.
 */
struct webaudio_connection {
	struct webaudio_node *from;
	struct webaudio_node *to;
	uint32_t output;
	uint32_t input;
	struct webaudio_connection *next_out;
	struct webaudio_connection *next_in;
	struct webaudio_connection *previous_in;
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
	struct webaudio_node *destination;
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
};

/*
 * A gain or a constant source: a node with one value, which both kinds keep
 * in the same place so that the calls that change it need not tell them
 * apart.
 */
struct graph_value_node {
	struct webaudio_node node;
	float value;
};

static int graph_reserve(struct webaudio_graph *graph, uint32_t count);
static int graph_node_new(struct webaudio_graph *graph, const struct webaudio_kind *kind, struct webaudio_node **node);
static int graph_node_buses(struct webaudio_node *node);
static void graph_node_free(struct webaudio_node *node);
static int graph_node_idle(const struct webaudio_node *node);
static void graph_settle(struct webaudio_graph *graph, uint32_t pending);
static void graph_loose(struct webaudio_graph *graph, const struct webaudio_node *node);
static void graph_collect(struct webaudio_graph *graph);
static void graph_node_drop_outputs(struct webaudio_node *node);
static void graph_node_unlink(struct webaudio_graph *graph, struct webaudio_node *node);
static void graph_connection_drop(struct webaudio_connection *connection);
static int graph_connection_wanted(const struct webaudio_connection *connection, const struct webaudio_node *to, uint32_t input);
static void graph_order(struct webaudio_graph *graph);
static int graph_order_walk(struct webaudio_graph *graph);
static int graph_walk(struct webaudio_graph *graph, uint32_t root, uint32_t *counter, uint32_t *parts);
static struct webaudio_node *graph_edge(struct graph_record *record);
static int graph_part(struct webaudio_graph *graph, uint32_t root, uint32_t *parts);
static int graph_self_edge(const struct graph_record *record);
static int graph_mix(struct webaudio_node *node);
static uint32_t graph_input_channels(const struct webaudio_node *node, const struct webaudio_input *input);
static void graph_mute(struct webaudio_node *node);
static int gain_open(struct webaudio_node *node);
static void gain_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static int constant_open(struct webaudio_node *node);
static void constant_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);

/* The destination: its one input is what the graph gives. */
static const struct webaudio_kind graph_kind_destination = {
	"destination", 1, 0, sizeof(struct webaudio_node), 0, NULL, NULL, NULL
};

const struct webaudio_kind webaudio_kind_gain = {
	"gain", 1, 1, sizeof(struct graph_value_node), 0, gain_open, NULL, gain_process
};

const struct webaudio_kind webaudio_kind_constant = {
	"constant", 0, 1, sizeof(struct graph_value_node), 0, constant_open, NULL, constant_process
};

/*
 * Makes a graph with its destination.
 *
 * The destination takes channels channels, explicitly, and is held by the
 * graph until the graph is destroyed.
 */
int
webaudio_graph_create(
	double rate,
	uint32_t channels,
	struct webaudio_graph **graph)
{
	struct webaudio_graph *made;
	struct webaudio_node *destination;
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
	error = graph_node_new(made, &graph_kind_destination, &destination);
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
		for (output = 0; output < node->kind->outputs; output++) {
			while (node->outputs[output].first != NULL) {
				connection = node->outputs[output].first;
				node->outputs[output].first = connection->next_out;
				free(connection);
			}
		}
	}

	/* Closes and frees every node. */
	for (node = graph->first; node != NULL; node = next) {
		next = node->next;
		if (node->kind->close != NULL)
			node->kind->close(node);
		graph_node_free(node);
	}

	/* The arrays of the walk, the lock and the graph. */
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
	uint32_t index;
	uint32_t channel;

	/* The whole quantum is computed with the graph held still. */
	wb_mutex_lock(&graph->lock);

	/* Loops that nothing keeps go before the order is made. */
	graph_collect(graph);

	/* A change since the last quantum needs a new order. */
	if (graph->dirty) {
		graph_order(graph);
		graph->dirty = 0;
	}

	quantum.frame = graph->frame;
	quantum.rate = graph->rate;

	/* A node on a cycle whose inputs were left out reads what its sources gave last quantum. */
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];
		record = &graph->records[node->mark];
		if (record->deferred)
			record->mixed = graph_mix(node);
	}

	/* Computes each node after the nodes it takes input from. */
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];
		record = &graph->records[node->mark];

		/* A node on a cycle without a delay is silent. */
		if (node->muted) {
			graph_mute(node);
			continue;
		}

		/* A node whose inputs cannot be mixed for want of memory is silent this quantum. */
		if (!record->deferred)
			record->mixed = graph_mix(node);
		if (!record->mixed) {
			graph_mute(node);
			continue;
		}

		/* The destination has nothing to compute. */
		if (node->kind->process != NULL)
			node->kind->process(node, &quantum);
	}

	/* Gives what reached the destination; a channel it has not is silence. */
	bus = &graph->destination->inputs[0].bus;
	record = &graph->records[graph->destination->mark];
	for (channel = 0; channel < graph->channels; channel++) {
		if (record->mixed && channel < bus->channels) {
			memcpy(output[channel], bus->samples + (size_t)channel * WEBAUDIO_QUANTUM, WEBAUDIO_QUANTUM * sizeof(float));
		} else {
			memset(output[channel], 0, WEBAUDIO_QUANTUM * sizeof(float));
		}
	}

	graph->frame += WEBAUDIO_QUANTUM;

	wb_mutex_unlock(&graph->lock);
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
 * Reports the nodes a graph holds.
 */
uint32_t
webaudio_graph_count(
	struct webaudio_graph *graph)
{
	uint32_t count;

	/* Reads the count the calls on nodes change. */
	wb_mutex_lock(&graph->lock);

	count = graph->count;

	wb_mutex_unlock(&graph->lock);

	/* Reports the nodes. */
	return count;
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

	*node = NULL;

	/* A kind's node begins with the common node. */
	if (kind->size < sizeof(struct webaudio_node))
		return EINVAL;

	/* Makes the node with the graph held still. */
	wb_mutex_lock(&graph->lock);

	error = graph_node_new(graph, kind, node);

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

	/* The graph holds its destination for as long as it lives. */
	graph = node->graph;
	if (node == graph->destination)
		return;

	/* Drops the hold and lets the node go where nothing else keeps it. */
	wb_mutex_lock(&graph->lock);

	node->held = 0;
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
	struct webaudio_graph *graph;
	struct webaudio_connection *connection;

	/* Both nodes are of one graph. */
	if (from == NULL || to == NULL)
		return EINVAL;
	if (from->graph != to->graph)
		return EINVAL;

	/* The numbers name an output and an input there are. */
	if (output >= from->kind->outputs)
		return ERANGE;
	if (input >= to->kind->inputs)
		return ERANGE;

	graph = from->graph;
	wb_mutex_lock(&graph->lock);

	/* The same connection made already is left as it is. */
	for (connection = from->outputs[output].first; connection != NULL; connection = connection->next_out) {
		if (connection->to == to && connection->input == input) {
			wb_mutex_unlock(&graph->lock);
			return 0;
		}
	}

	/* Allocates the connection. */
	connection = calloc(1, sizeof(*connection));
	if (connection == NULL) {
		wb_mutex_unlock(&graph->lock);
		return ENOMEM;
	}
	connection->from = from;
	connection->to = to;
	connection->output = output;
	connection->input = input;

	/* Links it at both ends. */
	connection->next_out = from->outputs[output].first;
	from->outputs[output].first = connection;
	connection->next_in = to->inputs[input].first;
	if (connection->next_in != NULL)
		connection->next_in->previous_in = connection;
	to->inputs[input].first = connection;
	to->incoming++;
	graph->dirty = 1;

	wb_mutex_unlock(&graph->lock);

	/* Succeeded: the output feeds the input. */
	return 0;
}

/*
 * Drops the connections from a node that match: every output or one, every
 * node or one, every input of it or one.
 */
int
webaudio_disconnect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_node *to,
	uint32_t input)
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

	/* The numbers and the node name things there are. */
	if (from == NULL)
		return EINVAL;
	if (output != WEBAUDIO_ALL && output >= from->kind->outputs)
		return ERANGE;
	if (to == NULL && input != WEBAUDIO_ALL)
		return EINVAL;
	if (to != NULL) {
		if (to->graph != from->graph)
			return EINVAL;
		if (input != WEBAUDIO_ALL && input >= to->kind->inputs)
			return ERANGE;
	}

	graph = from->graph;
	wb_mutex_lock(&graph->lock);

	/* Takes the matching connections off their lists and notes the nodes nothing feeds now. */
	matched = 0;
	pending = 0;
	for (each = 0; each < from->kind->outputs; each++) {
		if (output != WEBAUDIO_ALL && each != output)
			continue;

		link = &from->outputs[each].first;
		while (*link != NULL) {
			connection = *link;
			wanted = graph_connection_wanted(connection, to, input);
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

	wb_mutex_unlock(&graph->lock);

	/* There was nothing to disconnect. */
	if (!matched)
		return ENOENT;

	/* Succeeded: the connections are gone. */
	return 0;
}

/*
 * Sets the value of a gain or of a constant source.
 */
void
webaudio_node_set_value(
	struct webaudio_node *node,
	float value)
{
	struct graph_value_node *valued;

	/* Only those two kinds have a value. */
	if (node->kind != &webaudio_kind_gain && node->kind != &webaudio_kind_constant)
		return;

	valued = (struct graph_value_node *)node;
	wb_mutex_lock(&node->graph->lock);

	valued->value = value;

	wb_mutex_unlock(&node->graph->lock);
}

/*
 * Starts or stops a source: a running one is kept and computed.
 */
void
webaudio_node_run(
	struct webaudio_node *node,
	int running)
{
	struct webaudio_graph *graph;
	int idle;

	graph = node->graph;
	wb_mutex_lock(&graph->lock);

	node->running = running != 0;
	graph->dirty = 1;

	/* A stopped source nothing keeps goes. */
	idle = graph_node_idle(node);
	if (idle) {
		graph->settling[0] = node;
		graph_settle(graph, 1);
	} else {
		graph_loose(graph, node);
	}

	wb_mutex_unlock(&graph->lock);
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
	struct webaudio_node **node)
{
	struct webaudio_node *made;
	uint32_t inputs;
	uint32_t outputs;
	int error;

	/* Loops that nothing keeps go before the arrays grow to hold them. */
	if (graph->count >= graph->room)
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

	/* Its inputs and outputs; a kind with none still gets an array, so no size is 0. */
	inputs = kind->inputs;
	if (inputs == 0)
		inputs = 1;
	made->inputs = calloc(inputs, sizeof(*made->inputs));
	if (made->inputs == NULL) {
		graph_node_free(made);
		return ENOMEM;
	}
	outputs = kind->outputs;
	if (outputs == 0)
		outputs = 1;
	made->outputs = calloc(outputs, sizeof(*made->outputs));
	if (made->outputs == NULL) {
		graph_node_free(made);
		return ENOMEM;
	}

	/* Each bus holds one channel from the start, so a muted node can always give silence. */
	error = graph_node_buses(made);
	if (error != 0) {
		graph_node_free(made);
		return error;
	}

	/* The kind's own preparation. */
	if (kind->open != NULL) {
		error = kind->open(made);
		if (error != 0) {
			graph_node_free(made);
			return error;
		}
	}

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
	uint32_t index;
	int error;

	/* The inputs. */
	for (index = 0; index < node->kind->inputs; index++) {
		error = webaudio_bus_set(&node->inputs[index].bus, 1);
		if (error != 0)
			return error;
		webaudio_bus_silence(&node->inputs[index].bus);
	}

	/* The outputs. */
	for (index = 0; index < node->kind->outputs; index++) {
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
		for (index = 0; index < node->kind->inputs; index++)
			webaudio_bus_release(&node->inputs[index].bus);
	}
	if (node->outputs != NULL) {
		for (index = 0; index < node->kind->outputs; index++)
			webaudio_bus_release(&node->outputs[index].bus);
	}

	free(node->inputs);
	free(node->outputs);
	free(node);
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
		for (output = 0; output < node->kind->outputs; output++) {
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
 * stopped (a delay with echoes left) marks itself running while it does.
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

	/* Nothing changed that could have cut a loop off. */
	if (!graph->loose)
		return;
	graph->loose = 0;

	/* The marks are the walk's, so the order is made again whatever is found. */
	graph->dirty = 1;

	/* Begins at every node an owner holds or a source runs. */
	pending = 0;
	for (node = graph->first; node != NULL; node = node->next) {
		node->mark = 0;
		if (node->held || node->running) {
			node->mark = 1;
			graph->settling[pending] = node;
			pending++;
		}
	}

	/* Marks everything they feed, each node noted once. */
	while (pending > 0) {
		pending--;
		node = graph->settling[pending];
		for (output = 0; output < node->kind->outputs; output++) {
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

/* Takes every connection off a node's outputs. */
static void
graph_node_drop_outputs(
	struct webaudio_node *node)
{
	struct webaudio_connection *connection;
	uint32_t output;

	/* Each output's list, one connection at a time. */
	for (output = 0; output < node->kind->outputs; output++) {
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

	/* The kind lets its own things go, then the memory goes. */
	if (node->kind->close != NULL)
		node->kind->close(node);
	graph_node_free(node);
	graph->dirty = 1;
}

/* Takes a connection off the input it enters and frees it; the caller took it off the output. */
static void
graph_connection_drop(
	struct webaudio_connection *connection)
{
	struct webaudio_input *input;

	/* Unlinks it from the input's list. */
	input = &connection->to->inputs[connection->input];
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
	uint32_t input)
{
	/* A named node must be the one fed. */
	if (to != NULL && connection->to != to)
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

	/* What feeds a node on a broken cycle is computed too; the order grows as it is walked. */
	for (index = 0; index < graph->order_count; index++) {
		node = graph->order[index];
		if (!graph->records[node->mark].deferred)
			continue;
		for (input = 0; input < node->kind->inputs; input++) {
			for (connection = node->inputs[input].first; connection != NULL; connection = connection->next_in) {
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

	/* The edges into a node on a broken cycle are left out. */
	if (record->deferred)
		return NULL;

	/* Moves past the inputs that have no connection left. */
	node = record->node;
	while (record->edge == NULL && record->input < node->kind->inputs) {
		record->edge = node->inputs[record->input].first;
		record->input++;
	}
	if (record->edge == NULL)
		return NULL;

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
	for (input = 0; input < record->node->kind->inputs; input++) {
		for (connection = record->node->inputs[input].first; connection != NULL; connection = connection->next_in) {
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
	for (index = 0; index < node->kind->inputs; index++) {
		input = &node->inputs[index];
		channels = graph_input_channels(node, input);
		error = webaudio_bus_set(&input->bus, channels);
		if (error != 0)
			return 0;
		webaudio_bus_silence(&input->bus);
		for (connection = input->first; connection != NULL; connection = connection->next_in)
			webaudio_bus_add(&input->bus, &connection->from->outputs[connection->output].bus, node->interpretation);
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

/* Makes every output of a node one channel of silence. */
static void
graph_mute(
	struct webaudio_node *node)
{
	struct webaudio_bus *bus;
	uint32_t index;
	int error;

	/* One channel always fits, as every bus holds one from the start. */
	for (index = 0; index < node->kind->outputs; index++) {
		bus = &node->outputs[index].bus;
		error = webaudio_bus_set(bus, 1);
		if (error != 0)
			continue;
		webaudio_bus_silence(bus);
	}
}

/* A gain begins at 1. */
static int
gain_open(
	struct webaudio_node *node)
{
	((struct graph_value_node *)node)->value = 1.0f;

	/* Succeeded: the gain is ready. */
	return 0;
}

/* Gives the input times the gain. */
static void
gain_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct graph_value_node *gain;
	struct webaudio_bus *input;
	struct webaudio_bus *output;
	uint32_t sample;
	uint32_t samples;
	float value;
	int error;

	(void)quantum;

	gain = (struct graph_value_node *)node;
	input = &node->inputs[0].bus;
	output = &node->outputs[0].bus;
	value = gain->value;

	/* The output has the input's channels, or one of silence for want of memory. */
	error = webaudio_bus_set(output, input->channels);
	if (error != 0) {
		graph_mute(node);
		return;
	}

	/* Silence in, or a gain of 0, is silence out. */
	if (input->silent || value == 0.0f) {
		webaudio_bus_silence(output);
		return;
	}

	/* A gain of 1 copies; any other multiplies. */
	samples = input->channels * WEBAUDIO_QUANTUM;
	if (value == 1.0f) {
		memcpy(output->samples, input->samples, (size_t)samples * sizeof(float));
	} else {
		for (sample = 0; sample < samples; sample++)
			output->samples[sample] = input->samples[sample] * value;
	}
	output->silent = 0;
}

/* A constant source begins at 1, not running. */
static int
constant_open(
	struct webaudio_node *node)
{
	((struct graph_value_node *)node)->value = 1.0f;

	/* Succeeded: the source is ready. */
	return 0;
}

/* Gives one channel of the value while the source runs. */
static void
constant_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct graph_value_node *constant;
	struct webaudio_bus *output;
	uint32_t frame;
	float value;
	int error;

	(void)quantum;

	constant = (struct graph_value_node *)node;
	output = &node->outputs[0].bus;
	value = constant->value;

	/* One channel always fits. */
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;

	/* A stopped source, or one of 0, is silence. */
	if (!node->running || value == 0.0f) {
		webaudio_bus_silence(output);
		return;
	}

	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		output->samples[frame] = value;
	output->silent = 0;
}
