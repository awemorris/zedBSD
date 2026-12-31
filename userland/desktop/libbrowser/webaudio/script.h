/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The script processor of Web Audio, as the computing and the script meet it
 * (script.c): the node, its running, and the blocks of sound a script takes
 * and answers.  A block's answer is played a fixed time after the block's
 * first frame.  Every call takes the graph's lock and may be made from any
 * thread while the graph is computed.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_SCRIPT_H
#define KEILAND_BROWSER_WEBAUDIO_SCRIPT_H

#include "webaudio/graph.h"

#include <stdint.h>

/* How a script processor works: the setting of webaudio_node_make. */
struct webaudio_script_setting {
	uint32_t size;		/* 256 to 16384, a power of two */
	uint32_t inputs;	/* channels, 0 to 32 */
	uint32_t outputs;
	int waits;		/* an offline context's: the computing waits for the script */
};

extern const struct webaudio_kind webaudio_kind_script;

/* One block for the script: its number, and the time its answer is played at, in seconds. */
struct webaudio_script_block {
	uint64_t number;
	double time;
};

/* Begins the running of a processor just made or connected again. */
void webaudio_script_start(struct webaudio_node *node);

/* Takes the oldest block waiting, copying its input channels; 0, ENOENT when none waits, or EINVAL for another kind of node. */
int webaudio_script_take(struct webaudio_node *node, struct webaudio_script_block *block, float *const *input);

/* Gives a block's answer (NULL for silence).  A late one, or one of a block given up, is dropped. */
void webaudio_script_answer(struct webaudio_node *node, uint64_t number, const float *const *output);

/* The node of a graph whose waiting block is due first: its tag, or 0 when no block waits. */
uint32_t webaudio_script_waiting(struct webaudio_graph *graph);

#endif
