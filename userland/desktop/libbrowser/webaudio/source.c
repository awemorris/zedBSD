/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sources of Web Audio (source.h): the start and stop every source has,
 * shared sample buffers, the buffer source and the constant source.
 *
 * A buffer source keeps its place in the buffer as a double in frames of
 * the buffer, so that long buffers and speeds that are not whole stay
 * exact, and reads between samples with a straight line.  Past the last
 * sample the line through the last two goes on, so that buffers cut from one
 * sound and started end to end meet without a step.  A speed of exactly 1
 * from a whole place copies the samples unchanged.
 */

#include "webaudio/source.h"
#include "webaudio/param.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A place this near a whole sample is that sample: the rounding of times must not blur it. */
#define SOURCE_SNAP		1.0e-6

/*
 * A buffer source: the buffer it plays, where it is in it, how much it has
 * used of the length it was given, and its loop.
 */
struct buffer_source {
	struct webaudio_source source;
	struct webaudio_buffer *buffer;
	double offset;			/* the start's offset, seconds */
	double duration;		/* the start's length in seconds of the buffer, or INFINITY */
	double position;		/* frames of the buffer */
	double used;			/* frames of the buffer played so far */
	double loop_start;		/* seconds */
	double loop_end;		/* seconds */
	int loop;
	int begun;			/* the place is set: the first frame was computed */
	int looping;			/* the place is inside the loop and does not leave it */
};

/* The loop of a buffer source in frames of its buffer, for one quantum. */
struct source_loop {
	double start;
	double end;
	double length;
	int active;
};

static int source_is_source(const struct webaudio_node *node);
static double source_now(const struct webaudio_node *node);
static void source_silence(struct webaudio_node *node);
static void buffer_close(struct webaudio_node *node);
static void buffer_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static double buffer_speed(struct buffer_source *source, const struct webaudio_quantum *quantum);
static void buffer_begin(struct buffer_source *source, const struct source_loop *loop, const struct webaudio_quantum *quantum, uint32_t first, double speed);
static void buffer_loop_bounds(const struct buffer_source *source, struct source_loop *loop);
static int buffer_copy(struct buffer_source *source, const struct source_loop *loop, struct webaudio_bus *output, uint32_t first, uint32_t last, double speed);
static int buffer_play(struct buffer_source *source, const struct source_loop *loop, struct webaudio_bus *output, uint32_t first, uint32_t last, double speed);
static void buffer_wrap(struct buffer_source *source, const struct source_loop *loop);
static void buffer_read(const struct buffer_source *source, const struct source_loop *loop, struct webaudio_bus *output, uint32_t frame);
static void constant_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);

/* The buffer source's parameters: both one value a quantum. */
static const struct webaudio_param_info buffer_params[] = {
	{ "playbackRate", 1.0f, -FLT_MAX, FLT_MAX, 0 },
	{ "detune", 0.0f, -FLT_MAX, FLT_MAX, 0 }
};

/* The constant source's one parameter, the value it gives. */
static const struct webaudio_param_info constant_params[] = {
	{ "offset", 1.0f, -FLT_MAX, FLT_MAX, 1 }
};

const struct webaudio_kind webaudio_kind_buffer_source = {
	"buffer-source", 0, 1, sizeof(struct buffer_source), 0, NULL, buffer_close, buffer_process, buffer_params, 2, 0
};

const struct webaudio_kind webaudio_kind_constant = {
	"constant", 0, 1, sizeof(struct webaudio_source), 0, NULL, NULL, constant_process, constant_params, 1, 0
};

/*
 * Makes a buffer of silence, held once.
 */
int
webaudio_buffer_create(
	double rate,
	uint32_t channels,
	uint32_t length,
	struct webaudio_buffer **buffer)
{
	struct webaudio_buffer *made;
	size_t frames;
	uint32_t channel;
	int finite;

	*buffer = NULL;

	/* A rate is positive and the channels are within the limit. */
	finite = isfinite(rate);
	if (!finite || rate <= 0.0)
		return EINVAL;
	if (channels == 0 || channels > WEBAUDIO_CHANNELS_MAX)
		return ERANGE;

	/* Allocates the buffer. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->references = 1;
	made->rate = rate;
	made->channels = channels;
	made->length = length;

	/* And each channel's samples; an empty buffer still gets one, so no size is 0. */
	frames = length;
	if (frames == 0)
		frames = 1;
	for (channel = 0; channel < channels; channel++) {
		made->samples[channel] = calloc(frames, sizeof(float));
		if (made->samples[channel] == NULL) {
			webaudio_buffer_release(made);
			return ENOMEM;
		}
	}

	/* Succeeded: the caller holds the buffer. */
	*buffer = made;
	return 0;
}

/*
 * Takes one more hold on a buffer.
 */
struct webaudio_buffer *
webaudio_buffer_keep(
	struct webaudio_buffer *buffer)
{
	(void)portable_atomic_add_fetch(&buffer->references, 1, PORTABLE_RELAXED);

	/* The same buffer, held once more. */
	return buffer;
}

/*
 * Lets go of one hold; the last one frees the samples.
 */
void
webaudio_buffer_release(
	struct webaudio_buffer *buffer)
{
	uint32_t channel;
	int left;

	/* Nothing held. */
	if (buffer == NULL)
		return;

	/* Another holder remains. */
	left = portable_atomic_sub_fetch(&buffer->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	/* The last holder frees it. */
	for (channel = 0; channel < buffer->channels; channel++)
		free(buffer->samples[channel]);
	free(buffer);
}

/*
 * Starts a source; a buffer source plays all of its buffer.
 */
int
webaudio_source_start(
	struct webaudio_node *node,
	double when)
{
	int error;

	/* The buffer source's start with no offset and no length. */
	error = webaudio_source_start_at(node, when, 0.0, INFINITY);
	if (error != 0)
		return error;

	/* Succeeded: the source starts. */
	return 0;
}

/*
 * Starts a source at a time; a buffer source from an offset for a length of
 * the buffer.
 */
int
webaudio_source_start_at(
	struct webaudio_node *node,
	double when,
	double offset,
	double duration)
{
	struct webaudio_source *source;
	struct buffer_source *player;
	double now;
	int finite;
	int is_source;

	/* A source, a time that is a number and not before the graph began. */
	is_source = source_is_source(node);
	if (!is_source)
		return EINVAL;
	finite = isfinite(when);
	if (!finite)
		return EINVAL;
	finite = isfinite(offset);
	if (!finite || when < 0.0 || offset < 0.0 || !(duration >= 0.0))
		return ERANGE;

	source = (struct webaudio_source *)node;
	webaudio_graph_lock(node->graph);

	/* A source starts once. */
	if (source->state != WEBAUDIO_SOURCE_IDLE) {
		webaudio_graph_unlock(node->graph);
		return EALREADY;
	}

	/* A time passed already is now. */
	now = source_now(node);
	source->start = when;
	if (when < now)
		source->start = now;
	source->stop = INFINITY;
	source->state = WEBAUDIO_SOURCE_SCHEDULED;
	if (node->kind == &webaudio_kind_buffer_source) {
		player = (struct buffer_source *)node;
		player->offset = offset;
		player->duration = duration;
	}

	/* The graph keeps and computes it until it ends. */
	webaudio_graph_start(node);

	webaudio_graph_unlock(node->graph);

	/* Succeeded: the source is scheduled. */
	return 0;
}

/*
 * Sets when a started source stops; a later call replaces the time, and
 * after the end it does nothing.
 */
int
webaudio_source_stop(
	struct webaudio_node *node,
	double when)
{
	struct webaudio_source *source;
	double now;
	int finite;
	int is_source;

	/* A source and a time that is a number, not before the graph began. */
	is_source = source_is_source(node);
	if (!is_source)
		return EINVAL;
	finite = isfinite(when);
	if (!finite)
		return EINVAL;
	if (when < 0.0)
		return ERANGE;

	source = (struct webaudio_source *)node;
	webaudio_graph_lock(node->graph);

	/* A source not started cannot be stopped. */
	if (source->state == WEBAUDIO_SOURCE_IDLE) {
		webaudio_graph_unlock(node->graph);
		return EINVAL;
	}

	/* A time passed already is now. */
	if (source->state == WEBAUDIO_SOURCE_SCHEDULED) {
		now = source_now(node);
		source->stop = when;
		if (when < now)
			source->stop = now;
	}

	webaudio_graph_unlock(node->graph);

	/* Succeeded: the stop is noted. */
	return 0;
}

/*
 * Gives a buffer source the buffer it plays, or none.
 */
void
webaudio_source_set_buffer(
	struct webaudio_node *node,
	struct webaudio_buffer *buffer)
{
	struct buffer_source *source;
	struct webaudio_buffer *old;

	/* Only a buffer source takes a buffer. */
	if (node->kind != &webaudio_kind_buffer_source)
		return;
	source = (struct buffer_source *)node;
	if (buffer != NULL)
		(void)webaudio_buffer_keep(buffer);

	webaudio_graph_lock(node->graph);

	old = source->buffer;
	source->buffer = buffer;

	webaudio_graph_unlock(node->graph);

	/* The one replaced is let go. */
	webaudio_buffer_release(old);
}

/*
 * Sets a buffer source's loop; times in seconds of the buffer, both 0 or out
 * of order for the whole of it.
 */
void
webaudio_source_set_loop(
	struct webaudio_node *node,
	int loop,
	double start,
	double end)
{
	struct buffer_source *source;

	/* Only a buffer source loops. */
	if (node->kind != &webaudio_kind_buffer_source)
		return;
	source = (struct buffer_source *)node;

	webaudio_graph_lock(node->graph);

	source->loop = loop != 0;
	source->loop_start = start;
	source->loop_end = end;
	if (!source->loop)
		source->looping = 0;

	webaudio_graph_unlock(node->graph);
}

/*
 * Works out which frames of a quantum a source sounds in; 1 when its stop
 * time falls within the quantum.
 */
int
webaudio_source_window(
	const struct webaudio_source *source,
	const struct webaudio_quantum *quantum,
	uint32_t *first,
	uint32_t *last)
{
	uint64_t begin;
	uint64_t end;
	uint64_t after;

	/* From the first frame at or after the start, up to the first at or after the stop. */
	*first = 0;
	*last = 0;
	if (source->state != WEBAUDIO_SOURCE_SCHEDULED)
		return 0;
	begin = webaudio_frame_of(source->start, quantum->rate);
	end = webaudio_frame_of(source->stop, quantum->rate);
	after = quantum->frame + WEBAUDIO_QUANTUM;
	if (begin > quantum->frame) {
		if (begin >= after) {
			*first = WEBAUDIO_QUANTUM;
		} else {
			*first = (uint32_t)(begin - quantum->frame);
		}
	}
	if (end >= after) {
		*last = WEBAUDIO_QUANTUM;
	} else if (end > quantum->frame) {
		*last = (uint32_t)(end - quantum->frame);
	}
	if (*last < *first)
		*last = *first;

	/* The stop is reached within this quantum. */
	if (end <= after)
		return 1;

	/* It sounds on. */
	return 0;
}

/*
 * Ends a source: the graph lets it go or notes it, once this quantum is done.
 */
void
webaudio_source_finish(
	struct webaudio_source *source)
{
	source->state = WEBAUDIO_SOURCE_ENDED;
	webaudio_graph_finish(&source->node);
}

/* Tells whether a node is one of the three sources. */
static int
source_is_source(
	const struct webaudio_node *node)
{
	/* The three kinds. */
	if (node->kind == &webaudio_kind_buffer_source)
		return 1;
	if (node->kind == &webaudio_kind_oscillator)
		return 1;
	if (node->kind == &webaudio_kind_constant)
		return 1;

	/* Anything else. */
	return 0;
}

/* The time a change to a node is heard from, the current time between quanta; the lock is held. */
static double
source_now(
	const struct webaudio_node *node)
{
	uint64_t position;
	double rate;

	rate = webaudio_graph_rate(node->graph);
	position = webaudio_graph_next(node->graph);

	/* Reports the time. */
	return (double)position / rate;
}

/* Makes a source's output one channel of silence. */
static void
source_silence(
	struct webaudio_node *node)
{
	struct webaudio_bus *output;
	int error;

	/* One channel always fits. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);
}

/* Lets the buffer go with the node. */
static void
buffer_close(
	struct webaudio_node *node)
{
	webaudio_buffer_release(((struct buffer_source *)node)->buffer);
}

/* Plays one quantum of the buffer. */
static void
buffer_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct buffer_source *source;
	struct source_loop loop;
	struct webaudio_bus *output;
	uint32_t channels;
	uint32_t first;
	uint32_t last;
	double speed;
	int stopping;
	int copied;
	int ran_out;
	int error;

	/* The speed is computed whatever the source does, so that its schedule moves on. */
	source = (struct buffer_source *)node;
	speed = buffer_speed(source, quantum);
	if (source->source.state != WEBAUDIO_SOURCE_SCHEDULED) {
		source_silence(node);
		return;
	}

	stopping = webaudio_source_window(&source->source, quantum, &first, &last);

	/* No samples: silent, and done at once, whatever its start and stop. */
	if (source->buffer == NULL || source->buffer->length == 0) {
		source_silence(node);
		webaudio_source_finish(&source->source);
		return;
	}

	/* The output takes the buffer's channels. */
	output = &node->outputs[0].bus;
	channels = source->buffer->channels;
	error = webaudio_bus_set(output, channels);
	if (error != 0) {
		source_silence(node);
		if (stopping)
			webaudio_source_finish(&source->source);
		return;
	}
	webaudio_bus_silence(output);

	/* Plays the frames of the window. */
	ran_out = 0;
	if (first < last) {
		buffer_loop_bounds(source, &loop);
		if (!source->begun)
			buffer_begin(source, &loop, quantum, first, speed);
		copied = buffer_copy(source, &loop, output, first, last, speed);
		if (!copied)
			ran_out = buffer_play(source, &loop, output, first, last, speed);
		output->silent = 0;
	}

	/* The end of the buffer, of the length asked, or the stop time ends it. */
	if (ran_out || stopping)
		webaudio_source_finish(&source->source);
}

/* Works out the buffer frames a frame of the graph moves by, from the two parameters. */
static double
buffer_speed(
	struct buffer_source *source,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_param *rate;
	struct webaudio_param *detune;
	double speed;
	int finite;

	/* Both parameters are computed, one value each. */
	rate = &source->source.node.params[0];
	detune = &source->source.node.params[1];
	(void)webaudio_param_compute(rate, quantum);
	(void)webaudio_param_compute(detune, quantum);

	/* The playback rate, detuned, in the buffer's rate. */
	speed = (double)rate->values[0];
	if (detune->values[0] != 0.0f)
		speed *= pow(2.0, (double)detune->values[0] / 1200.0);
	if (source->buffer != NULL)
		speed *= source->buffer->rate / quantum->rate;

	/* An unbounded speed stands still. */
	finite = isfinite(speed);
	if (!finite)
		return 0.0;

	/* Reports the speed. */
	return speed;
}

/* Sets the place at the first frame: the offset, moved on by the time passed since the start. */
static void
buffer_begin(
	struct buffer_source *source,
	const struct source_loop *loop,
	const struct webaudio_quantum *quantum,
	uint32_t first,
	double speed)
{
	double time;
	double offset;
	double moved;
	double whole;
	double length;

	/* The offset, within the buffer, in its frames. */
	length = (double)source->buffer->length;
	offset = source->offset * source->buffer->rate;
	whole = floor(offset + 0.5);
	if (fabs(offset - whole) < SOURCE_SNAP)
		offset = whole;
	if (offset > length)
		offset = length;

	/* A start that would run away from the loop begins at the loop's end it would leave by. */
	if (loop->active) {
		if (speed >= 0.0 && offset > loop->end) {
			offset = loop->end;
			source->looping = 1;
		} else if (speed < 0.0 && offset < loop->start) {
			offset = loop->start;
		}
	}

	/* The part of a frame between the start time and the first frame. */
	time = (double)(quantum->frame + first) / quantum->rate;
	moved = (time - source->source.start) * quantum->rate * speed;
	whole = floor(moved + 0.5);
	if (fabs(moved - whole) < SOURCE_SNAP)
		moved = whole;

	source->position = offset + moved;
	source->used = fabs(moved);
	source->offset = offset / source->buffer->rate;
	source->begun = 1;
}

/* Works out the loop of the quantum in frames of the buffer. */
static void
buffer_loop_bounds(
	const struct buffer_source *source,
	struct source_loop *loop)
{
	double length;
	double start;
	double end;

	/* The whole buffer unless the times name a part of it. */
	length = (double)source->buffer->length;
	start = 0.0;
	end = length;
	if ((source->loop_start != 0.0 || source->loop_end != 0.0) && source->loop_start < source->loop_end) {
		start = source->loop_start * source->buffer->rate;
		end = source->loop_end * source->buffer->rate;
		if (start < 0.0)
			start = 0.0;
		if (end > length)
			end = length;
		if (!(start < end)) {
			start = 0.0;
			end = length;
		}
	}

	loop->start = start;
	loop->end = end;
	loop->length = end - start;
	loop->active = source->loop;
}

/* Copies a run at a speed of exactly 1 from a whole place that stays within bounds; 0 when it cannot. */
static int
buffer_copy(
	struct buffer_source *source,
	const struct source_loop *loop,
	struct webaudio_bus *output,
	uint32_t first,
	uint32_t last,
	double speed)
{
	uint32_t channel;
	size_t start;
	uint32_t count;
	double limit;
	double frames;

	/* Only forward at full speed, from a whole frame, with the loop already entered. */
	if (speed != 1.0)
		return 0;
	if (source->position != floor(source->position) || source->position < 0.0)
		return 0;
	if (loop->active && (!source->looping || source->position < loop->start))
		return 0;

	/* The whole run is inside the buffer, or the loop, and the length asked. */
	count = last - first;
	limit = (double)source->buffer->length;
	if (loop->active)
		limit = loop->end;
	if (source->position + (double)count > limit)
		return 0;
	if (isfinite(source->duration)) {
		frames = source->duration * source->buffer->rate;
		if (source->used + (double)count > frames)
			return 0;
	}

	start = (size_t)source->position;
	for (channel = 0; channel < source->buffer->channels; channel++)
		memcpy(output->samples + (size_t)channel * WEBAUDIO_QUANTUM + first, source->buffer->samples[channel] + start, count * sizeof(float));
	source->position += (double)count;
	source->used += (double)count;

	/* Copied. */
	return 1;
}

/* Plays a run frame by frame; 1 when the buffer or the length asked ran out. */
static int
buffer_play(
	struct buffer_source *source,
	const struct source_loop *loop,
	struct webaudio_bus *output,
	uint32_t first,
	uint32_t last,
	double speed)
{
	uint32_t frame;
	double length;
	double limit;

	/* The length asked, in frames of the buffer. */
	length = (double)source->buffer->length;
	limit = INFINITY;
	if (isfinite(source->duration))
		limit = source->duration * source->buffer->rate - SOURCE_SNAP;

	for (frame = first; frame < last; frame++) {
		if (source->used >= limit)
			return 1;

		/* Enters the loop, then stays inside it. */
		if (loop->active) {
			buffer_wrap(source, loop);
		}

		/* Outside the loop the buffer's ends end the sound. */
		if (!source->looping) {
			if (speed >= 0.0 && source->position >= length)
				return 1;
			if (source->position < 0.0)
				return 1;
		}

		/* Playing back from the buffer's end or past it, the sound has not reached the samples yet: silence. */
		if (source->looping || source->position < length)
			buffer_read(source, loop, output, frame);
		source->position += speed;
		source->used += fabs(speed);
	}

	/* It goes on, unless the length asked was just used up. */
	if (source->used >= limit)
		return 1;
	return 0;
}

/* Enters the loop when the place has reached it; once in, keeps the place inside it, also after the loop moved. */
static void
buffer_wrap(
	struct buffer_source *source,
	const struct source_loop *loop)
{
	double start_frame;
	double beyond;

	/* Playback that began before the loop's end enters at its start; one that began after it, at its end. */
	if (!source->looping) {
		start_frame = source->offset * source->buffer->rate;
		if (start_frame < loop->end) {
			if (source->position >= loop->start)
				source->looping = 1;
		} else if (source->position < loop->end) {
			source->looping = 1;
		}
		if (!source->looping)
			return;
	}

	/* Keeps the remainder, so that a loop shorter than a step stays in time. */
	if (source->position >= loop->end) {
		beyond = fmod(source->position - loop->start, loop->length);
		source->position = loop->start + beyond;
	} else if (source->position < loop->start) {
		beyond = fmod(loop->start - source->position, loop->length);
		source->position = loop->end - beyond;
		if (source->position >= loop->end)
			source->position -= loop->length;
	}
}

/* Writes one frame of output from the place, on a straight line between two samples. */
static void
buffer_read(
	const struct buffer_source *source,
	const struct source_loop *loop,
	struct webaudio_bus *output,
	uint32_t frame)
{
	const float *samples;
	uint32_t channel;
	uint32_t index;
	uint32_t next;
	uint32_t length;
	double fraction;
	float value;

	/* The two samples around the place. */
	length = source->buffer->length;
	index = (uint32_t)source->position;
	if (index >= length)
		index = length - 1U;
	fraction = source->position - (double)index;

	/* In the loop the sample after its end is its first. */
	next = index + 1U;
	if (source->looping && (double)next >= loop->end)
		next = (uint32_t)loop->start;

	/* After the last sample the line from the one before it goes on; a buffer of one sample holds it. */
	if (next >= length) {
		next = index;
		if (index > 0) {
			next = index - 1U;
			fraction = -fraction;
		}
	}

	for (channel = 0; channel < source->buffer->channels; channel++) {
		samples = source->buffer->samples[channel];
		value = samples[index];
		if (fraction != 0.0)
			value = (float)((double)value + ((double)samples[next] - (double)value) * fraction);
		output->samples[channel * WEBAUDIO_QUANTUM + frame] = value;
	}
}

/* Gives one channel of the parameter's value while the source runs. */
static void
constant_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct webaudio_source *source;
	struct webaudio_param *offset;
	struct webaudio_bus *output;
	uint32_t frame;
	uint32_t first;
	uint32_t last;
	float value;
	int constant;
	int stopping;
	int error;

	/* The value of the quantum, computed whether it runs or not. */
	source = (struct webaudio_source *)node;
	offset = &node->params[0];
	constant = webaudio_param_compute(offset, quantum);
	stopping = webaudio_source_window(source, quantum, &first, &last);

	/* One channel always fits. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;

	/* Outside its times, or of 0 throughout, it is silence. */
	value = offset->values[0];
	if (first >= last || (constant && value == 0.0f)) {
		webaudio_bus_silence(output);
	} else {
		webaudio_bus_silence(output);
		for (frame = first; frame < last; frame++) {
			if (!constant)
				value = offset->values[frame];
			output->samples[frame] = value;
		}
		output->silent = 0;
	}

	/* The stop time ends it. */
	if (stopping)
		webaudio_source_finish(source);
}
