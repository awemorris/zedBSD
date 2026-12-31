/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The graph of Web Audio: nodes, the connections between them and the
 * computation of one quantum of sound.  It knows nothing of scripts or
 * devices.  The computation may run on one thread while another makes,
 * connects and releases nodes: every call takes the graph's one lock, which
 * the computation lets go only while a worklet node's runner runs.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_GRAPH_H
#define KEILAND_BROWSER_WEBAUDIO_GRAPH_H

#include <stddef.h>
#include <stdint.h>

/* The frames of one quantum, the unit the graph computes. */
#define WEBAUDIO_QUANTUM	128U

/* The most channels a signal may have. */
#define WEBAUDIO_CHANNELS_MAX	32U

/* Every output, input or node, for webaudio_disconnect. */
#define WEBAUDIO_ALL		UINT32_MAX

/* How a node chooses the number of channels of its inputs. */
enum webaudio_count_mode {
	WEBAUDIO_COUNT_MAX,
	WEBAUDIO_COUNT_CLAMPED_MAX,
	WEBAUDIO_COUNT_EXPLICIT
};

/* How channels are mixed when the numbers of two signals differ. */
enum webaudio_interpretation {
	WEBAUDIO_SPEAKERS,
	WEBAUDIO_DISCRETE
};

struct webaudio_graph;
struct webaudio_node;
struct webaudio_kind;		/* what a kind of node is and does (node.h) */
struct webaudio_runner;		/* who runs the worklet nodes (worklet.h) */

/* A node that scales its input, and a source of one constant value. */
extern const struct webaudio_kind webaudio_kind_gain;
extern const struct webaudio_kind webaudio_kind_constant;

/* Makes a graph with its destination, of channels channels, which counts as held. */
int webaudio_graph_create(double rate, uint32_t channels, struct webaudio_graph **graph);

/* Frees a graph and every node left in it, held or not: no node of it is used after. */
void webaudio_graph_destroy(struct webaudio_graph *graph);

struct webaudio_node *webaudio_graph_destination(struct webaudio_graph *graph);

/* The graph's listener: a node with parameters and no inputs, held by the graph.  Made with it. */
struct webaudio_node *webaudio_graph_listener(struct webaudio_graph *graph);

/* Computes the next quantum: channels arrays of WEBAUDIO_QUANTUM floats, the destination's.  One thread at a time. */
void webaudio_graph_render(struct webaudio_graph *graph, float *const *output);

/* The frames computed so far. */
uint64_t webaudio_graph_frame(struct webaudio_graph *graph);

/* Tells how long after now (ns) the next quanta computed are heard, which the nodes that read live sound take up. */
void webaudio_graph_set_lead(struct webaudio_graph *graph, uint64_t lead_ns);

/* The nodes the graph holds, its destination among them but not its listener. */
uint32_t webaudio_graph_count(struct webaudio_graph *graph);

/* Whether a source ended that webaudio_graph_ended would give. */
int webaudio_graph_has_ended(struct webaudio_graph *graph);

/* Whether any node runs: a source that was started and has not ended, or a node that still sounds on. */
int webaudio_graph_active(struct webaudio_graph *graph);

/* Whether a script processor's answer is needed before the next quantum (script.h). */
int webaudio_graph_blocked(struct webaudio_graph *graph);

/* Whether a script processor filled a block since the last call; forgets it. */
int webaudio_graph_script_ready(struct webaudio_graph *graph);

/*
 * For the script processors, with the graph's lock held: a block of one was
 * filled; one more (1) or one fewer (0) of them needs an answer before the
 * next quantum; and every node of the graph, given to visit.
 */
void webaudio_graph_script_filled(struct webaudio_graph *graph);
void webaudio_graph_script_holds(struct webaudio_graph *graph, int holds);
void webaudio_graph_each(struct webaudio_graph *graph, void (*visit)(struct webaudio_node *node, void *context), void *context);

/*
 * For the worklet nodes (worklet.c), with the graph's lock held: who runs
 * them (nobody is a runner of no calls), the naming of it, and the noting
 * that one was run in the quantum being computed.
 */
const struct webaudio_runner *webaudio_graph_runner(struct webaudio_graph *graph);
void webaudio_graph_keep_runner(struct webaudio_graph *graph, const struct webaudio_runner *runner);
int webaudio_graph_runner_gone(const struct webaudio_graph *graph);
void webaudio_graph_worklet_ran(struct webaudio_graph *graph);

/* Makes a node, held by the caller until webaudio_node_release. */
int webaudio_node_create(struct webaudio_graph *graph, const struct webaudio_kind *kind, struct webaudio_node **node);
void webaudio_node_release(struct webaudio_node *node);

/* Makes a node of a kind with that many inputs and outputs (0 for the kind's own) and a setting its open reads. */
int webaudio_node_make(struct webaudio_graph *graph, const struct webaudio_kind *kind, uint32_t inputs, uint32_t outputs, const void *setting, struct webaudio_node **node);

int webaudio_node_set_channels(struct webaudio_node *node, uint32_t count, enum webaudio_count_mode mode, enum webaudio_interpretation how);

int webaudio_connect(struct webaudio_node *from, uint32_t output, struct webaudio_node *to, uint32_t input);
int webaudio_disconnect(struct webaudio_node *from, uint32_t output, struct webaudio_node *to, uint32_t input);


#endif
