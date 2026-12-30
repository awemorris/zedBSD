/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The graph of Web Audio (graph.h).
 */

#include "webaudio/graph.h"
#include "webaudio/node.h"

#include <errno.h>

/*
 * Makes a graph with its destination.
 */
int
webaudio_graph_create(
	double rate,
	uint32_t channels,
	struct webaudio_graph **graph)
{
	(void)rate;
	(void)channels;
	*graph = NULL;

	/* Not written yet. */
	return ENOTSUP;
}

/* The other calls are not written yet. */
void
webaudio_graph_destroy(
	struct webaudio_graph *graph)
{
	(void)graph;
}

struct webaudio_node *
webaudio_graph_destination(
	struct webaudio_graph *graph)
{
	(void)graph;
	return NULL;
}

void
webaudio_graph_render(
	struct webaudio_graph *graph,
	float *const *output)
{
	(void)graph;
	(void)output;
}

uint64_t
webaudio_graph_frame(
	struct webaudio_graph *graph)
{
	(void)graph;
	return 0;
}

int
webaudio_node_create(
	struct webaudio_graph *graph,
	const struct webaudio_kind *kind,
	struct webaudio_node **node)
{
	(void)graph;
	(void)kind;
	*node = NULL;
	return ENOTSUP;
}

void
webaudio_node_release(
	struct webaudio_node *node)
{
	(void)node;
}

int
webaudio_node_set_channels(
	struct webaudio_node *node,
	uint32_t count,
	enum webaudio_count_mode mode,
	enum webaudio_interpretation how)
{
	(void)node;
	(void)count;
	(void)mode;
	(void)how;
	return ENOTSUP;
}

int
webaudio_connect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_node *to,
	uint32_t input)
{
	(void)from;
	(void)output;
	(void)to;
	(void)input;
	return ENOTSUP;
}

int
webaudio_disconnect(
	struct webaudio_node *from,
	uint32_t output,
	struct webaudio_node *to,
	uint32_t input)
{
	(void)from;
	(void)output;
	(void)to;
	(void)input;
	return ENOTSUP;
}

void
webaudio_node_set_value(
	struct webaudio_node *node,
	float value)
{
	(void)node;
	(void)value;
}

void
webaudio_node_run(
	struct webaudio_node *node,
	int running)
{
	(void)node;
	(void)running;
}

const struct webaudio_kind webaudio_kind_gain;
const struct webaudio_kind webaudio_kind_constant;
