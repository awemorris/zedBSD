/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node of an audio worklet, as the computing and the worklet's runner
 * meet it (worklet.c): a node whose sound a runner makes a quantum at a
 * time.  The graph's lock is let go while the runner runs, so that a runner
 * that takes long holds up only the computing: the other threads go on
 * changing the graph.  What a runner is given are copies in the node's own
 * memory, never the graph's buses.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_WORKLET_H
#define KEILAND_BROWSER_WEBAUDIO_WORKLET_H

#include "webaudio/graph.h"

#include <stdint.h>

/* What a run came to, besides 1 (go on) and 0 (go on only while something active enters). */
#define WEBAUDIO_WORKLET_FAILED	(-1)	/* silent from now on */
#define WEBAUDIO_WORKLET_ABSENT	(-2)	/* it did not run: silent this quantum */

struct webaudio_param_info;		/* param.h */

/* The setting of webaudio_node_make for a worklet's node; read only while the node is made. */
struct webaudio_worklet_setting {
	const uint32_t *counts;			/* the channels of each output, 0 for the default; NULL: all 0 */
	uint32_t outputs;			/* how many counts there are */
	const struct webaudio_param_info *params;
	uint32_t param_count;
	uint32_t tag;				/* the node's number, by which its runner and webaudio_worklet_made name it */
};

/* One input or output of a call: channels arrays of WEBAUDIO_QUANTUM samples, one after another. */
struct webaudio_worklet_side {
	uint32_t channels;
	float *samples;
};

/* What a runner is given.  The memory is the node's, and good until run returns. */
struct webaudio_worklet_call {
	uint64_t frame;
	double rate;
	uint32_t tag;
	uint32_t input_count;
	uint32_t output_count;
	uint32_t param_count;
	const struct webaudio_worklet_side *inputs;
	struct webaudio_worklet_side *outputs;	/* zeros before the call */
	const float *params;			/* WEBAUDIO_QUANTUM for each parameter */
	const int *each_frame;			/* whether a parameter has a value for each frame; else its first is all */
};

/* Who runs the worklet nodes of a graph. */
struct webaudio_runner {
	int (*run)(void *owner, const struct webaudio_worklet_call *call);	/* on the thread that computes, without the graph's lock */
	void (*after)(void *owner);		/* after a quantum in which run was called, without the lock */
	void (*gone)(void *owner, uint32_t tag);	/* a node went: on any thread, with the lock held; it takes no lock of the graph */
	void *owner;
};

extern const struct webaudio_kind webaudio_kind_worklet;

/*
 * Names the runner of a graph (copied), or nobody (NULL), after which no node
 * waits to be made, those made later included.  This, webaudio_worklet_made
 * and a node's going only lower what holds up the graph; they wake no offline
 * computing that waits, so the caller follows with webaudio_offline_answered.
 */
void webaudio_graph_set_runner(struct webaudio_graph *graph, const struct webaudio_runner *runner);

/* Begins the running of a node just made. */
void webaudio_worklet_start(struct webaudio_node *node);

/* The processor of the node of a number is there, or failed: an offline computing no longer waits for it. */
void webaudio_worklet_made(struct webaudio_graph *graph, uint32_t tag);

#endif
