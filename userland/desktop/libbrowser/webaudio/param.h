/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A parameter of a Web Audio node: a value that follows a schedule of timed
 * changes, plus whatever nodes are connected to it, computed one quantum at
 * a time.  A change at time t takes effect at the first frame whose time
 * (its number divided by the rate) is t or later.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_PARAM_H
#define KEILAND_BROWSER_WEBAUDIO_PARAM_H

#include "webaudio/graph.h"
#include "webaudio/node.h"

/* One scheduled change. */
enum webaudio_event_type {
	WEBAUDIO_EVENT_SET,
	WEBAUDIO_EVENT_LINEAR,
	WEBAUDIO_EVENT_EXPONENTIAL,
	WEBAUDIO_EVENT_TARGET,
	WEBAUDIO_EVENT_CURVE
};

/*
 * One entry of a parameter's schedule, kept until a later entry has taken
 * over from it.  A curve keeps its own copy of its points.
 */
struct webaudio_event {
	enum webaudio_event_type type;
	double time;
	double span;			/* a curve's seconds, or a target's time constant */
	float value;
	float *curve;
	uint32_t curve_count;
	double end;			/* a curve: when it stops holding the parameter (time + span unless held early) */
	double start;			/* a target that has begun: the value it began from */
	int started;			/* a target that has begun */
};

/* What a parameter is, for its kind of node. */
struct webaudio_param_info {
	const char *name;
	float value;			/* the default */
	float least;
	float most;
	int each_frame;			/* a value for each frame, unless told otherwise */
};

/*
 * A parameter of one node.  It lives as long as its node; its schedule and
 * values are read and written with the graph's lock held.
 */
struct webaudio_param {
	const struct webaudio_param_info *info;
	struct webaudio_node *node;
	struct webaudio_input input;
	struct webaudio_event *events;	/* in the order of their times */
	uint32_t event_count;
	uint32_t event_room;
	uint64_t computed;		/* the end of the last quantum it was computed for, 0 for none */
	float value;			/* what the schedule gave last */
	float read;			/* what a script reads */
	int each_frame;
	float values[WEBAUDIO_QUANTUM];
};

void webaudio_param_init(struct webaudio_param *param, struct webaudio_node *node, const struct webaudio_param_info *info);
void webaudio_param_release(struct webaudio_param *param);

/* Computes the quantum's values into values: 1 when they are all values[0], else 0.  With the graph's lock held. */
int webaudio_param_compute(struct webaudio_param *param, const struct webaudio_quantum *quantum);

/* For the owner of the graph: each takes the lock.  0, EBUSY (a curve in the way), ERANGE, EINVAL or ENOMEM. */
int webaudio_param_set(struct webaudio_param *param, float value, double time);
int webaudio_param_linear(struct webaudio_param *param, float value, double time);
int webaudio_param_exponential(struct webaudio_param *param, float value, double time);
int webaudio_param_target(struct webaudio_param *param, float value, double time, double constant);
int webaudio_param_curve(struct webaudio_param *param, const float *values, uint32_t count, double time, double span);
int webaudio_param_cancel(struct webaudio_param *param, double time);
int webaudio_param_hold(struct webaudio_param *param, double time);
int webaudio_param_write(struct webaudio_param *param, float value);
float webaudio_param_read(struct webaudio_param *param);
void webaudio_param_set_rate(struct webaudio_param *param, int each_frame);
int webaudio_param_connect(struct webaudio_node *from, uint32_t output, struct webaudio_param *param);
int webaudio_param_disconnect(struct webaudio_node *from, uint32_t output, struct webaudio_param *param);	/* WEBAUDIO_ALL for every output */

/* Finds a node's parameter by its place in the kind's list. */
struct webaudio_param *webaudio_node_param(struct webaudio_node *node, uint32_t index);

#endif
