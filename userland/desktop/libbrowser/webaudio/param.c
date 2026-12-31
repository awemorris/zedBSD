/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parameters of Web Audio nodes (param.h): a schedule of changes kept in
 * the order of their times, and what it gives at each frame of a quantum.
 *
 * At a time, the last change at or before it is in effect, unless the next
 * change is a ramp, which then runs from where the change in effect ends.
 * The computation fills each run of frames that follows one formula in one
 * loop.  Changes that have been passed are dropped, all but the one in
 * effect; a target keeps the value it began from, which the dropped changes
 * can no longer give.
 */

#include "webaudio/param.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The changes a schedule has room for at first. */
#define PARAM_ROOM_FIRST	8U

/* The formulas a run of frames may follow. */
enum param_shape {
	PARAM_CONSTANT,
	PARAM_LINEAR,
	PARAM_EXPONENTIAL,
	PARAM_TARGET,
	PARAM_CURVE
};

/*
 * The formula that holds from a time until another takes over: its shape,
 * the two points of a ramp, or the start, goal and time constant of a
 * target, or the curve.
 */
struct param_segment {
	enum param_shape shape;
	double until;
	double begin_time;
	double end_time;
	double begin_value;
	double end_value;
	double constant;
	const struct webaudio_event *event;
};

static int param_add(struct webaudio_param *param, const struct webaudio_event *event);
static int param_add_locked(struct webaudio_param *param, struct webaudio_event *event);
static int param_overlaps(const struct webaudio_param *param, const struct webaudio_event *event);
static int param_reserve(struct webaudio_param *param, uint32_t count);
static uint32_t param_replaces(const struct webaudio_param *param, uint32_t place, const struct webaudio_event *event);
static void param_insert(struct webaudio_param *param, uint32_t index, const struct webaudio_event *event);
static void param_truncate(struct webaudio_param *param, uint32_t count);
static int param_is_ramp(enum webaudio_event_type type);
static uint32_t param_passed(const struct webaudio_param *param, double time);
static double param_curve_value(const struct webaudio_event *event, double time);
static double param_target_value(const struct webaudio_event *event, double start, double time);
static double param_before(const struct webaudio_param *param, uint32_t index);
static double param_target_start(struct webaudio_param *param, uint32_t index, int store);
static void param_segment(struct webaudio_param *param, uint32_t passed, double time, int store, struct param_segment *segment);
static double param_segment_value(const struct param_segment *segment, double time);
static double param_value_at(struct webaudio_param *param, double time);
static double param_now(const struct webaudio_param *param);
static int param_schedule(struct webaudio_param *param, const struct webaudio_quantum *quantum);
static void param_prune(struct webaudio_param *param, double time);
static float param_clamp(const struct webaudio_param_info *info, float value);

/*
 * Prepares a parameter of a node: no schedule, the default value.  The
 * input's bus is the graph's to make.
 */
void
webaudio_param_init(
	struct webaudio_param *param,
	struct webaudio_node *node,
	const struct webaudio_param_info *info)
{
	memset(param, 0, sizeof(*param));
	param->info = info;
	param->node = node;
	param->value = info->value;
	param->read = info->value;
	param->each_frame = info->each_frame;
}

/*
 * Frees a parameter's schedule and input bus; no connection is left on it.
 */
void
webaudio_param_release(
	struct webaudio_param *param)
{
	param_truncate(param, 0);
	free(param->events);
	param->events = NULL;
	param->event_room = 0;
	webaudio_bus_release(&param->input.bus);
}

/*
 * Computes one quantum: the schedule, plus the mix of what is connected,
 * held to the range.
 */
int
webaudio_param_compute(
	struct webaudio_param *param,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *bus;
	uint32_t frame;
	int constant;

	/* What the schedule gives for the quantum. */
	constant = param_schedule(param, quantum);
	param->computed = quantum->frame + WEBAUDIO_QUANTUM;

	/* A script reads the schedule's value at the quantum's start. */
	param->read = param_clamp(param->info, param->values[0]);

	/* What is connected is added: its first sample alone for a value a quantum. */
	bus = &param->input.bus;
	if (bus->channels != 0 && !bus->silent) {
		if (constant && param->each_frame) {
			for (frame = 1; frame < WEBAUDIO_QUANTUM; frame++)
				param->values[frame] = param->values[0];
			constant = 0;
		}
		if (constant) {
			param->values[0] += bus->samples[0];
		} else {
			for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
				param->values[frame] += bus->samples[frame];
		}
	}

	/* The sum is held to the parameter's range. */
	if (constant) {
		param->values[0] = param_clamp(param->info, param->values[0]);
		return 1;
	}
	for (frame = 0; frame < WEBAUDIO_QUANTUM; frame++)
		param->values[frame] = param_clamp(param->info, param->values[frame]);

	/* The values differ from frame to frame. */
	return 0;
}

/*
 * Schedules a value from a time on.
 */
int
webaudio_param_set(
	struct webaudio_param *param,
	float value,
	double time)
{
	struct webaudio_event event;
	int finite;
	int error;

	/* A time is a number. */
	finite = isfinite(time);
	if (!finite)
		return EINVAL;

	memset(&event, 0, sizeof(event));
	event.type = WEBAUDIO_EVENT_SET;
	event.time = time;
	event.value = value;

	/* Puts it into the schedule. */
	error = param_add(param, &event);
	if (error != 0)
		return error;

	/* Succeeded: the change is scheduled. */
	return 0;
}

/*
 * Schedules a straight ramp that reaches a value at a time.
 */
int
webaudio_param_linear(
	struct webaudio_param *param,
	float value,
	double time)
{
	struct webaudio_event event;
	int finite;
	int error;

	/* A time is a number. */
	finite = isfinite(time);
	if (!finite)
		return EINVAL;

	memset(&event, 0, sizeof(event));
	event.type = WEBAUDIO_EVENT_LINEAR;
	event.time = time;
	event.value = value;

	/* Puts it into the schedule. */
	error = param_add(param, &event);
	if (error != 0)
		return error;

	/* Succeeded: the ramp is scheduled. */
	return 0;
}

/*
 * Schedules an exponential ramp that reaches a value, not 0, at a time.
 */
int
webaudio_param_exponential(
	struct webaudio_param *param,
	float value,
	double time)
{
	struct webaudio_event event;
	int finite;
	int error;

	/* A time is a number, and no exponential reaches 0. */
	finite = isfinite(time);
	if (!finite)
		return EINVAL;
	if (value == 0.0f)
		return ERANGE;

	memset(&event, 0, sizeof(event));
	event.type = WEBAUDIO_EVENT_EXPONENTIAL;
	event.time = time;
	event.value = value;

	/* Puts it into the schedule. */
	error = param_add(param, &event);
	if (error != 0)
		return error;

	/* Succeeded: the ramp is scheduled. */
	return 0;
}

/*
 * Schedules an approach to a value from a time on, with a time constant.
 */
int
webaudio_param_target(
	struct webaudio_param *param,
	float value,
	double time,
	double constant)
{
	struct webaudio_event event;
	int finite;
	int error;

	/* A time is a number, and a time constant is not negative. */
	finite = isfinite(time);
	if (!finite)
		return EINVAL;
	finite = isfinite(constant);
	if (!finite || constant < 0.0)
		return ERANGE;

	memset(&event, 0, sizeof(event));
	event.type = WEBAUDIO_EVENT_TARGET;
	event.time = time;
	event.value = value;
	event.span = constant;

	/* Puts it into the schedule. */
	error = param_add(param, &event);
	if (error != 0)
		return error;

	/* Succeeded: the approach is scheduled. */
	return 0;
}

/*
 * Schedules a curve of points stretched over a span of seconds from a time.
 */
int
webaudio_param_curve(
	struct webaudio_param *param,
	const float *values,
	uint32_t count,
	double time,
	double span)
{
	struct webaudio_event event;
	int finite;
	int error;

	/* At least two points, a time that is a number and a span that is positive. */
	if (values == NULL || count < 2)
		return EINVAL;
	finite = isfinite(time);
	if (!finite)
		return EINVAL;
	finite = isfinite(span);
	if (!finite || span <= 0.0)
		return ERANGE;

	memset(&event, 0, sizeof(event));
	event.type = WEBAUDIO_EVENT_CURVE;
	event.time = time;
	event.span = span;
	event.end = time + span;
	event.value = values[count - 1U];
	event.curve_count = count;

	/* The points are kept as they are now. */
	event.curve = malloc((size_t)count * sizeof(*event.curve));
	if (event.curve == NULL)
		return ENOMEM;
	memcpy(event.curve, values, (size_t)count * sizeof(*event.curve));

	/* Puts it into the schedule, or lets the copy go. */
	error = param_add(param, &event);
	if (error != 0) {
		free(event.curve);
		return error;
	}

	/* Succeeded: the curve is scheduled. */
	return 0;
}

/*
 * Drops the changes at and after a time, and a curve the time is inside.
 */
int
webaudio_param_cancel(
	struct webaudio_param *param,
	double time)
{
	const struct webaudio_event *event;
	uint32_t index;
	uint32_t kept;
	int finite;
	int drop;

	/* A time is a number. */
	finite = isfinite(time);
	if (!finite)
		return EINVAL;

	/* Keeps the others, in order. */
	webaudio_graph_lock(param->node->graph);

	kept = 0;
	for (index = 0; index < param->event_count; index++) {
		event = &param->events[index];
		drop = 0;
		if (event->time >= time) {
			drop = 1;
		} else if (event->type == WEBAUDIO_EVENT_CURVE && time < event->end) {
			drop = 1;
		}
		if (drop) {
			free(event->curve);
			continue;
		}
		param->events[kept] = *event;
		kept++;
	}
	param->event_count = kept;

	webaudio_graph_unlock(param->node->graph);

	/* Succeeded: the later changes are gone. */
	return 0;
}

/*
 * Keeps the value the schedule has at a time, dropping what comes after it.
 */
int
webaudio_param_hold(
	struct webaudio_param *param,
	double time)
{
	struct webaudio_event *current;
	struct webaudio_event *next;
	struct webaudio_event held;
	uint32_t passed;
	double start;
	int ramp;
	int finite;
	int error;

	/* A time is a number. */
	finite = isfinite(time);
	if (!finite)
		return EINVAL;

	webaudio_graph_lock(param->node->graph);

	/* Room for one more change first, so that nothing fails halfway. */
	error = param_reserve(param, param->event_count + 1U);
	if (error != 0) {
		webaudio_graph_unlock(param->node->graph);
		return error;
	}

	/* A curve that begins at the time is not under way: it goes with what is after it. */
	passed = param_passed(param, time);
	if (passed > 0 && param->events[passed - 1U].type == WEBAUDIO_EVENT_CURVE && param->events[passed - 1U].time == time) {
		passed--;
		param_truncate(param, passed);
	}

	/* With nothing at or before the time, every change is after it. */
	if (passed == 0) {
		param_truncate(param, 0);
		webaudio_graph_unlock(param->node->graph);
		return 0;
	}

	/* The change in effect, the one after it, and when a ramp after it starts. */
	current = &param->events[passed - 1U];
	next = NULL;
	ramp = 0;
	start = current->time;
	if (current->type == WEBAUDIO_EVENT_CURVE)
		start = current->end;
	if (passed < param->event_count) {
		next = &param->events[passed];
		ramp = param_is_ramp(next->type);
	}

	memset(&held, 0, sizeof(held));
	held.type = WEBAUDIO_EVENT_SET;
	held.time = time;
	held.value = (float)param_value_at(param, time);

	if (ramp && time >= start) {
		/* A ramp under way ends at the time, at the value it had there. */
		next->value = held.value;
		next->time = time;
		param_truncate(param, passed + 1U);
	} else if (current->type == WEBAUDIO_EVENT_TARGET) {
		/* An approach under way stops at the value it had there. */
		param_truncate(param, passed);
		param_insert(param, passed, &held);
	} else if (current->type == WEBAUDIO_EVENT_CURVE && time < current->end) {
		/* A curve under way stops at the time. */
		current->end = time;
		param_truncate(param, passed);
		param_insert(param, passed, &held);
	} else {
		/* The value already holds: only the later changes go. */
		param_truncate(param, passed);
	}

	webaudio_graph_unlock(param->node->graph);

	/* Succeeded: the value holds from the time. */
	return 0;
}

/*
 * Sets the value from the current time on, as a script's assignment does.
 */
int
webaudio_param_write(
	struct webaudio_param *param,
	float value)
{
	struct webaudio_event event;
	int error;

	webaudio_graph_lock(param->node->graph);

	memset(&event, 0, sizeof(event));
	event.type = WEBAUDIO_EVENT_SET;
	event.time = param_now(param);
	event.value = value;
	error = param_add_locked(param, &event);
	if (error == 0) {
		param->value = value;
		param->read = param_clamp(param->info, value);
		param->computed = webaudio_graph_next(param->node->graph);
	}

	webaudio_graph_unlock(param->node->graph);

	/* Reports why the value could not be set. */
	if (error != 0)
		return error;

	/* Succeeded: the value is set. */
	return 0;
}

/*
 * Reports the value a script reads: the schedule's at the start of the last
 * quantum computed, or the one written since.  A parameter of a node that the
 * last quantum did not compute reads the schedule's value of that time.
 */
float
webaudio_param_read(
	struct webaudio_param *param)
{
	uint64_t position;
	uint64_t next;
	double rate;
	double time;
	double scheduled;
	float value;

	webaudio_graph_lock(param->node->graph);

	/* Before any quantum, and after or in a quantum that computed it, the value kept holds. */
	position = webaudio_graph_position(param->node->graph);
	next = webaudio_graph_next(param->node->graph);
	if (position == 0 || param->computed == position || param->computed == next) {
		value = param->read;
	} else {
		/* Nobody computed it: the schedule says, at the start of the last quantum. */
		rate = webaudio_graph_rate(param->node->graph);
		time = (double)(position - WEBAUDIO_QUANTUM) / rate;
		scheduled = param_value_at(param, time);
		value = param_clamp(param->info, (float)scheduled);
	}

	webaudio_graph_unlock(param->node->graph);

	/* Reports the value. */
	return value;
}

/*
 * Chooses a value for each frame, or one a quantum.
 */
void
webaudio_param_set_rate(
	struct webaudio_param *param,
	int each_frame)
{
	webaudio_graph_lock(param->node->graph);

	param->each_frame = each_frame != 0;

	webaudio_graph_unlock(param->node->graph);
}

/*
 * Finds a node's parameter by its place in the node's list, or NULL.
 */
struct webaudio_param *
webaudio_node_param(
	struct webaudio_node *node,
	uint32_t index)
{
	/* The node has so many parameters. */
	if (index >= node->param_count)
		return NULL;

	/* Gives the node's own. */
	return &node->params[index];
}

/* Takes the lock and adds a change to a schedule. */
static int
param_add(
	struct webaudio_param *param,
	const struct webaudio_event *event)
{
	struct webaudio_event added;
	int error;

	added = *event;
	webaudio_graph_lock(param->node->graph);

	error = param_add_locked(param, &added);

	webaudio_graph_unlock(param->node->graph);

	/* Reports why the change was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the change is in the schedule. */
	return 0;
}

/*
 * Adds a change at its place, after those at its time; one that nothing would
 * be seen of any more is replaced.  A ramp with nothing before it gets a change of the current value
 * now; a ramp after a target that has begun replaces it with one.
 */
static int
param_add_locked(
	struct webaudio_param *param,
	struct webaudio_event *event)
{
	struct webaudio_event start;
	struct webaudio_event *before;
	uint32_t place;
	uint32_t prior;
	uint32_t replaced;
	uint64_t frame;
	uint64_t position;
	double now;
	double rate;
	float value;
	int overlaps;
	int ramp;
	int error;

	/* Nothing may fall inside a curve, nor a curve over anything. */
	overlaps = param_overlaps(param, event);
	if (overlaps)
		return EBUSY;

	/* Room for the change and the one a ramp may add, first. */
	error = param_reserve(param, param->event_count + 2U);
	if (error != 0)
		return error;

	/* Where it goes, and the change it replaces, if any. */
	place = param_passed(param, event->time);
	replaced = param_replaces(param, place, event);
	prior = replaced;

	/* A ramp needs something to run from. */
	ramp = param_is_ramp(event->type);
	if (ramp) {
		rate = webaudio_graph_rate(param->node->graph);
		position = webaudio_graph_next(param->node->graph);
		now = (double)position / rate;
		value = (float)param_value_at(param, now);
		if (now > event->time)
			now = event->time;
		memset(&start, 0, sizeof(start));
		start.type = WEBAUDIO_EVENT_SET;
		start.time = now;
		start.value = value;

		if (prior == 0) {
			/* Nothing before the ramp: the current value, now. */
			param_insert(param, 0, &start);
			place++;
			replaced++;
		} else {
			before = &param->events[prior - 1U];
			frame = webaudio_frame_of(before->time, rate);
			if (before->type == WEBAUDIO_EVENT_TARGET && frame < position) {
				/* A target under way: the ramp starts from where it is now. */
				*before = start;
			}
		}
	}

	/* Takes the replaced change's place, or goes after those at its time. */
	if (replaced < place) {
		free(param->events[replaced].curve);
		param->events[replaced] = *event;
	} else {
		param_insert(param, place, event);
	}

	/* Succeeded: the change is in the schedule. */
	return 0;
}

/*
 * Finds the change that one going to a place replaces, or gives the place:
 * the one before it, when it is of the same kind and time.  A ramp is seen
 * up to its time, so it is replaced only when another change at that time
 * is before it.
 */
static uint32_t
param_replaces(
	const struct webaudio_param *param,
	uint32_t place,
	const struct webaudio_event *event)
{
	int ramp;

	/* Another kind or another time: both stay. */
	if (place == 0)
		return place;
	if (param->events[place - 1U].time != event->time || param->events[place - 1U].type != event->type)
		return place;

	/* A ramp that is the first change at its time is what leads up to it. */
	ramp = param_is_ramp(event->type);
	if (ramp && (place == 1 || param->events[place - 2U].time != event->time))
		return place;

	/* The one before it. */
	return place - 1U;
}

/* Tells whether a change falls inside a curve, or, a curve, over another change. */
static int
param_overlaps(
	const struct webaudio_param *param,
	const struct webaudio_event *event)
{
	const struct webaudio_event *other;
	uint32_t index;

	/* Every change is looked at against the curves. */
	for (index = 0; index < param->event_count; index++) {
		other = &param->events[index];
		if (other->type == WEBAUDIO_EVENT_CURVE && other->time <= event->time && event->time < other->end)
			return 1;
		if (event->type == WEBAUDIO_EVENT_CURVE && other->time > event->time && other->time < event->end)
			return 1;
	}

	/* Nothing in the way. */
	return 0;
}

/* Grows the schedule's array to hold that many changes. */
static int
param_reserve(
	struct webaudio_param *param,
	uint32_t count)
{
	struct webaudio_event *events;
	uint32_t room;

	/* It holds them already. */
	if (count <= param->event_room)
		return 0;

	room = param->event_room;
	if (room == 0)
		room = PARAM_ROOM_FIRST;
	while (room < count) {
		if (room > UINT32_MAX / 2U)
			return ENOMEM;
		room *= 2U;
	}

	/* The old array stays on failure. */
	events = realloc(param->events, (size_t)room * sizeof(*events));
	if (events == NULL)
		return ENOMEM;
	param->events = events;

	/* Succeeded: the array has the new room. */
	param->event_room = room;
	return 0;
}

/* Puts a change at an index; the room for it was reserved. */
static void
param_insert(
	struct webaudio_param *param,
	uint32_t index,
	const struct webaudio_event *event)
{
	size_t after;

	after = (size_t)(param->event_count - index) * sizeof(*param->events);
	memmove(&param->events[index + 1U], &param->events[index], after);
	param->events[index] = *event;
	param->event_count++;
}

/* Drops the changes from an index on. */
static void
param_truncate(
	struct webaudio_param *param,
	uint32_t count)
{
	/* Each curve's points go with it. */
	while (param->event_count > count) {
		param->event_count--;
		free(param->events[param->event_count].curve);
	}
}

/* Tells whether a change is a ramp. */
static int
param_is_ramp(
	enum webaudio_event_type type)
{
	/* The two kinds of ramp. */
	if (type == WEBAUDIO_EVENT_LINEAR)
		return 1;
	if (type == WEBAUDIO_EVENT_EXPONENTIAL)
		return 1;

	/* Anything else. */
	return 0;
}

/* Counts the changes at or before a time. */
static uint32_t
param_passed(
	const struct webaudio_param *param,
	double time)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The changes are in the order of their times: halves the range. */
	low = 0;
	high = param->event_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (param->events[middle].time <= time) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Reports the count. */
	return low;
}

/* The value of a curve at a time: straight lines between its points. */
static double
param_curve_value(
	const struct webaudio_event *event,
	double time)
{
	double place;
	double fraction;
	uint32_t index;
	uint32_t last;

	/* Before it, its first point; after it, its last. */
	last = event->curve_count - 1U;
	if (time <= event->time)
		return (double)event->curve[0];
	if (time >= event->time + event->span)
		return (double)event->curve[last];

	/* Between two points. */
	place = (double)last * (time - event->time) / event->span;
	index = (uint32_t)place;
	if (index >= last)
		return (double)event->curve[last];
	fraction = place - (double)index;

	/* Reports the point on the line. */
	return (double)event->curve[index] + ((double)event->curve[index + 1U] - (double)event->curve[index]) * fraction;
}

/* The value of an approach to a target at a time, from the value it began from. */
static double
param_target_value(
	const struct webaudio_event *event,
	double start,
	double time)
{
	/* A time constant of 0 jumps. */
	if (event->span == 0.0)
		return (double)event->value;

	/* Reports the value on the way. */
	return (double)event->value + (start - (double)event->value) * exp(-(time - event->time) / event->span);
}

/* The value the changes before one give at its time. */
static double
param_before(
	const struct webaudio_param *param,
	uint32_t index)
{
	const struct webaudio_event *event;
	uint32_t first;
	uint32_t each;
	double value;
	double when;

	/* Skips back over targets that have not begun: their start depends on what is before them. */
	first = index;
	while (first > 0) {
		event = &param->events[first - 1U];
		if (event->type != WEBAUDIO_EVENT_TARGET || event->started)
			break;
		first--;
	}

	/* The value of the change found, at the time of the one after it. */
	value = (double)param->value;
	if (first > 0) {
		event = &param->events[first - 1U];
		when = param->events[first].time;
		if (event->type == WEBAUDIO_EVENT_TARGET) {
			value = param_target_value(event, event->start, when);
		} else if (event->type == WEBAUDIO_EVENT_CURVE) {
			if (when > event->end)
				when = event->end;
			value = param_curve_value(event, when);
		} else {
			value = (double)event->value;
		}
	}

	/* Follows the targets forward to the one asked. */
	for (each = first; each < index; each++)
		value = param_target_value(&param->events[each], value, param->events[each + 1U].time);

	/* Reports the value. */
	return value;
}

/* The value a target began from, kept once the computation has reached it. */
static double
param_target_start(
	struct webaudio_param *param,
	uint32_t index,
	int store)
{
	struct webaudio_event *event;
	double value;

	/* Kept already. */
	event = &param->events[index];
	if (event->started)
		return event->start;

	/* Works it out from the changes before it. */
	value = param_before(param, index);
	if (store) {
		event->start = value;
		event->started = 1;
	}

	/* Reports the value. */
	return value;
}

/* Finds the formula that holds at a time, with that many changes at or before it. */
static void
param_segment(
	struct webaudio_param *param,
	uint32_t passed,
	double time,
	int store,
	struct param_segment *segment)
{
	const struct webaudio_event *current;
	const struct webaudio_event *next;
	double start_time;
	double start_value;
	int ramp;

	/* Before the first change the value last given holds. */
	memset(segment, 0, sizeof(*segment));
	segment->shape = PARAM_CONSTANT;
	segment->end_value = (double)param->value;
	segment->until = INFINITY;
	next = NULL;
	ramp = 0;
	if (passed < param->event_count) {
		next = &param->events[passed];
		segment->until = next->time;
		ramp = param_is_ramp(next->type);
	}
	if (passed == 0)
		return;
	current = &param->events[passed - 1U];

	/* A ramp next runs from where the change in effect ends. */
	if (ramp) {
		start_time = current->time;
		start_value = (double)current->value;
		if (current->type == WEBAUDIO_EVENT_CURVE) {
			start_time = current->end;
			start_value = param_curve_value(current, current->end);
		} else if (current->type == WEBAUDIO_EVENT_TARGET) {
			start_value = param_target_start(param, passed - 1U, store);
		}
		if (time >= start_time) {
			segment->shape = PARAM_LINEAR;
			segment->begin_time = start_time;
			segment->begin_value = start_value;
			segment->end_time = next->time;
			segment->end_value = (double)next->value;

			/* An exponential from 0, to 0 or across signs holds its start. */
			if (next->type == WEBAUDIO_EVENT_EXPONENTIAL) {
				segment->shape = PARAM_EXPONENTIAL;
				if (start_value == 0.0 || next->value == 0.0f || (start_value < 0.0) != (next->value < 0.0f)) {
					segment->shape = PARAM_CONSTANT;
					segment->end_value = start_value;
				}
			}
			return;
		}
		segment->until = start_time;
	}

	/* Otherwise the change in effect says. */
	segment->end_value = (double)current->value;
	if (current->type == WEBAUDIO_EVENT_CURVE) {
		segment->end_value = param_curve_value(current, current->end);
		if (time < current->end) {
			segment->shape = PARAM_CURVE;
			segment->event = current;
			if (current->end < segment->until)
				segment->until = current->end;
		}
	} else if (current->type == WEBAUDIO_EVENT_TARGET && current->span != 0.0) {
		segment->shape = PARAM_TARGET;
		segment->begin_time = current->time;
		segment->begin_value = param_target_start(param, passed - 1U, store);
		segment->constant = current->span;
	}
}

/* The value of a formula at a time. */
static double
param_segment_value(
	const struct param_segment *segment,
	double time)
{
	double fraction;
	float value;

	/* Each shape by its formula. */
	switch (segment->shape) {
	case PARAM_LINEAR:
		fraction = (time - segment->begin_time) / (segment->end_time - segment->begin_time);

		/* The sum is of floats, as pages that work out a ramp's samples add them. */
		value = (float)segment->begin_value + (float)((segment->end_value - segment->begin_value) * fraction);
		return value;
	case PARAM_EXPONENTIAL:
		fraction = (time - segment->begin_time) / (segment->end_time - segment->begin_time);
		return segment->begin_value * pow(segment->end_value / segment->begin_value, fraction);
	case PARAM_TARGET:
		return segment->end_value + (segment->begin_value - segment->end_value) * exp(-(time - segment->begin_time) / segment->constant);
	case PARAM_CURVE:
		return param_curve_value(segment->event, time);
	default:
		break;
	}

	/* A constant. */
	return segment->end_value;
}

/* The value the schedule has at a time, keeping nothing. */
static double
param_value_at(
	struct webaudio_param *param,
	double time)
{
	struct param_segment segment;
	uint32_t passed;
	double value;

	passed = param_passed(param, time);
	param_segment(param, passed, time, 0, &segment);
	value = param_segment_value(&segment, time);

	/* Reports the value. */
	return value;
}

/* The current time of the graph, the start of the next quantum not yet being computed. */
static double
param_now(
	const struct webaudio_param *param)
{
	uint64_t position;
	double rate;

	rate = webaudio_graph_rate(param->node->graph);
	position = webaudio_graph_next(param->node->graph);

	/* Reports the time. */
	return (double)position / rate;
}

/* Fills the values from the schedule: 1 when they are all the first one. */
static int
param_schedule(
	struct webaudio_param *param,
	const struct webaudio_quantum *quantum)
{
	struct param_segment segment;
	uint64_t frame;
	uint64_t until;
	uint32_t frames;
	uint32_t offset;
	uint32_t run;
	uint32_t index;
	uint32_t passed;
	double time;

	/* Nothing scheduled: the value held. */
	if (param->event_count == 0) {
		param->values[0] = param->value;
		return 1;
	}

	/* One value a quantum is the one of its first frame. */
	frames = WEBAUDIO_QUANTUM;
	if (!param->each_frame)
		frames = 1;

	/* Each run of frames that follows one formula. */
	passed = param_passed(param, (double)quantum->frame / quantum->rate);
	offset = 0;
	while (offset < frames) {
		frame = quantum->frame + offset;
		time = (double)frame / quantum->rate;
		while (passed < param->event_count && param->events[passed].time <= time)
			passed++;
		param_segment(param, passed, time, 1, &segment);

		/* The run ends where another formula takes over, or with the quantum. */
		run = frames - offset;
		if (isfinite(segment.until)) {
			until = webaudio_frame_of(segment.until, quantum->rate);
			if (until > frame && until - frame < run)
				run = (uint32_t)(until - frame);
		}

		/* A whole quantum of one value needs no loop. */
		if (offset == 0 && run == frames && segment.shape == PARAM_CONSTANT) {
			param->values[0] = (float)segment.end_value;
			param->value = param->values[0];
			param_prune(param, (double)(quantum->frame + frames - 1U) / quantum->rate);
			return 1;
		}

		for (index = 0; index < run; index++) {
			time = (double)(frame + index) / quantum->rate;
			param->values[offset + index] = (float)param_segment_value(&segment, time);
		}
		offset += run;
	}

	/* The last value computed is held from now on. */
	param->value = param->values[frames - 1U];
	param_prune(param, (double)(quantum->frame + frames - 1U) / quantum->rate);

	/* One value only for a value a quantum. */
	if (!param->each_frame)
		return 1;
	return 0;
}

/* Drops the changes passed by a time, but the one in effect. */
static void
param_prune(
	struct webaudio_param *param,
	double time)
{
	uint32_t passed;
	uint32_t index;
	uint32_t dropped;
	size_t after;

	/* Nothing before the change in effect. */
	passed = param_passed(param, time);
	if (passed < 2)
		return;

	/* A target in effect keeps what it began from before the others go. */
	if (param->events[passed - 1U].type == WEBAUDIO_EVENT_TARGET)
		(void)param_target_start(param, passed - 1U, 1);

	/* The earlier changes and their points go. */
	dropped = passed - 1U;
	for (index = 0; index < dropped; index++)
		free(param->events[index].curve);
	after = (size_t)(param->event_count - dropped) * sizeof(*param->events);
	memmove(param->events, &param->events[dropped], after);
	param->event_count -= dropped;
}

/* Holds a value to a parameter's range; not-a-number is the default. */
static float
param_clamp(
	const struct webaudio_param_info *info,
	float value)
{
	int nan;

	nan = isnan(value);
	if (nan)
		return info->value;
	if (value < info->least)
		return info->least;
	if (value > info->most)
		return info->most;

	/* Within the range. */
	return value;
}
