/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a file that writes a kind of node sees: the signal buses, the node
 * itself and the table of a kind.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_NODE_H
#define KEILAND_BROWSER_WEBAUDIO_NODE_H

#include "webaudio/graph.h"

/* A sample whose magnitude is below this (-146 dB, half the last bit of 24) is silence to the end of a tail. */
#define WEBAUDIO_AUDIBLE	5.0e-8f

/*
 * One quantum of samples of some channels.  silent says every sample is 0
 * (they are 0 then as well).
 */
struct webaudio_bus {
	uint32_t channels;
	uint32_t room;			/* the channels samples holds */
	int silent;
	float *samples;			/* channel after channel, WEBAUDIO_QUANTUM each */
};

/*
 * What a node's work is given: when the quantum starts, the graph's rate and
 * how long after now (ns) the quantum is heard (0 for one not played).
 */
struct webaudio_quantum {
	uint64_t frame;
	double rate;
	uint64_t lead_ns;
};

/* A kind of node.  The calls are made with the graph's lock held; a kind's process may let it go while it waits (worklet.c). */
struct webaudio_kind {
	const char *name;
	uint32_t inputs;
	uint32_t outputs;
	size_t size;			/* of the node, which begins with struct webaudio_node */
	int delays;			/* a cycle may go through it */
	int (*open)(struct webaudio_node *node);
	void (*close)(struct webaudio_node *node);
	void (*process)(struct webaudio_node *node, const struct webaudio_quantum *quantum);
	const struct webaudio_param_info *params;	/* the parameters of each node of the kind */
	uint32_t param_count;
	int listens;			/* computed whenever something enters it, heard or not */
};

struct webaudio_connection;		/* graph.c's */
struct webaudio_param;			/* param.h */
struct webaudio_param_info;

/* One input of a node: the connections that end there and their mix. */
struct webaudio_input {
	struct webaudio_connection *first;
	struct webaudio_bus bus;	/* what is connected, mixed */
	int active;			/* a node that is active feeds it, as of the last mix */
};

/* One output of a node: the connections that leave it and what it gives. */
struct webaudio_output {
	struct webaudio_connection *first;
	struct webaudio_bus bus;
};

/*
 * A node of a graph.  It lives while its owner holds it, while a
 * connection enters it or while it is a running source.
 */
struct webaudio_node {
	const struct webaudio_kind *kind;
	struct webaudio_graph *graph;
	struct webaudio_node *previous, *next;	/* the graph's nodes */
	struct webaudio_input *inputs;
	struct webaudio_output *outputs;
	uint32_t input_count;		/* of this node: the kind's, unless it was made with others */
	uint32_t output_count;
	const void *setting;		/* what webaudio_node_make was given, while open runs */
	uint32_t channel_count;
	enum webaudio_count_mode count_mode;
	enum webaudio_interpretation interpretation;
	int held;
	int hears;			/* it reads the graph's listener, which is computed before it; set by its kind's open */
	uint32_t tag;			/* the owner's number for it; the graph never reads it */
	int running;			/* a source that sounds: it is kept, and computed even when nothing hears it */
	uint32_t incoming;		/* connections to it */
	uint32_t mark;			/* the walk's state */
	int muted;			/* on a cycle without a delay */
	struct webaudio_param *params;	/* param_count of them */
	int finished;			/* a source, or a lingering node, that ran out in the quantum being computed */
	int lingering;			/* it runs to sound on, not as a source: its end is told to nobody */
	int late;			/* on a cycle: its input is a quantum old */
	uint64_t taken;			/* the frame of the quantum a late node's inputs were taken for, at the end of the one before */
	uint64_t waiting;		/* the frame of the quantum in which a late node first has sound to hear, or 0 */
	int listed;			/* on the graph's list of ended sources */
	struct webaudio_node *ended_previous, *ended_next;	/* that list */
	uint32_t param_count;		/* the kind's, unless its kind lists them for each node */
	struct webaudio_param_info *infos;	/* the node's own copy of a list, or NULL */
	int active;			/* in the last quantum computed: it ran, or an active node fed an input of it */
	int gone;			/* taken out while a quantum is computed; freed at its end */
};

/* The parameters of the graph's listener: the position, the direction it looks and the direction up. */
#define WEBAUDIO_LISTENER_PARAMS	9

/*
 * The graph's listener, computed for the panners that hear it.  steady tells
 * for each parameter whether its values of the last computation were all one.
 */
struct webaudio_listener {
	struct webaudio_node node;
	int steady[WEBAUDIO_LISTENER_PARAMS];
};

/* Makes room for a bus of that many channels; 0 or ENOMEM. */
int webaudio_bus_set(struct webaudio_bus *bus, uint32_t channels);
void webaudio_bus_silence(struct webaudio_bus *bus);
void webaudio_bus_add(struct webaudio_bus *to, const struct webaudio_bus *from, enum webaudio_interpretation how);
void webaudio_bus_release(struct webaudio_bus *bus);

/* Whether any sample of a bus is at least WEBAUDIO_AUDIBLE in magnitude. */
int webaudio_bus_audible(const struct webaudio_bus *bus);

/* For the parameters: the graph's lock, and, with it held, the rate and the frames computed. */
void webaudio_graph_lock(struct webaudio_graph *graph);
void webaudio_graph_unlock(struct webaudio_graph *graph);
double webaudio_graph_rate(const struct webaudio_graph *graph);
uint64_t webaudio_graph_position(const struct webaudio_graph *graph);

/* The frame a change made now is heard from: past a quantum that is being computed.  With the lock held. */
uint64_t webaudio_graph_next(const struct webaudio_graph *graph);

/* Finds the first frame whose time is a time or later (a frame past all times is UINT64_MAX). */
uint64_t webaudio_frame_of(double time, double rate);

/*
 * Gives a node parameters listed for it alone, keeping its own copy of the
 * list: for the kinds that have none of their own, from their open and once,
 * before the node is part of the graph.  0, EINVAL or ENOMEM; on failure the
 * node goes with what was made, as open's failure makes it.
 */
int webaudio_node_set_params(struct webaudio_node *node, const struct webaudio_param_info *list, uint32_t count);

/* For the sources: keeps and computes a started source, and ends one during its process.  With the lock held. */
void webaudio_graph_start(struct webaudio_node *node);
void webaudio_graph_finish(struct webaudio_node *node);

/* Keeps and computes a node that has sound left with no input, until it calls webaudio_graph_finish.  From its process. */
void webaudio_graph_linger(struct webaudio_node *node);

#endif
