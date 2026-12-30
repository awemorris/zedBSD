/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sources of Web Audio: recorded samples played by a buffer source, a
 * waveform made by an oscillator, and the constant source.  Each sounds from
 * its start time up to its stop time; when it ends the graph notes it
 * (webaudio_graph_ended).
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_SOURCE_H
#define KEILAND_BROWSER_WEBAUDIO_SOURCE_H

#include "webaudio/graph.h"
#include "webaudio/node.h"

/*
 * Samples shared by a script, the nodes that play them and the thread that
 * computes: planar floats, freed when the last holder lets go.
 */
struct webaudio_buffer {
	int references;			/* atomic */
	double rate;
	uint32_t channels;
	uint32_t length;
	float *samples[WEBAUDIO_CHANNELS_MAX];
};

int webaudio_buffer_create(double rate, uint32_t channels, uint32_t length, struct webaudio_buffer **buffer);
struct webaudio_buffer *webaudio_buffer_keep(struct webaudio_buffer *buffer);
void webaudio_buffer_release(struct webaudio_buffer *buffer);

/* A waveform of an oscillator, for one rate: tables of one period with fewer and fewer harmonics. */
struct webaudio_wave;

/* The four waveforms of the specification. */
enum webaudio_shape {
	WEBAUDIO_SINE,
	WEBAUDIO_SQUARE,
	WEBAUDIO_SAWTOOTH,
	WEBAUDIO_TRIANGLE
};

int webaudio_wave_shape(double rate, enum webaudio_shape shape, struct webaudio_wave **wave);
int webaudio_wave_custom(double rate, const float *real, const float *imaginary, uint32_t count, int normalize, struct webaudio_wave **wave);
struct webaudio_wave *webaudio_wave_keep(struct webaudio_wave *wave);
void webaudio_wave_release(struct webaudio_wave *wave);

extern const struct webaudio_kind webaudio_kind_buffer_source;	/* parameters: playbackRate, detune */
extern const struct webaudio_kind webaudio_kind_oscillator;	/* parameters: frequency, detune */

/*
 * The three sources.  Times are seconds of the graph's; each call takes the
 * graph's lock.  A start before the current time starts now.
 */
int webaudio_source_start(struct webaudio_node *node, double when);
int webaudio_source_start_at(struct webaudio_node *node, double when, double offset, double duration);	/* a buffer source; duration INFINITY for all */
int webaudio_source_stop(struct webaudio_node *node, double when);
void webaudio_source_set_buffer(struct webaudio_node *node, struct webaudio_buffer *buffer);		/* keeps it; NULL for none */
void webaudio_source_set_loop(struct webaudio_node *node, int loop, double start, double end);
void webaudio_source_set_wave(struct webaudio_node *node, struct webaudio_wave *wave);			/* keeps it */

/* Gives one source that ended since the last call, still held by its owner, or NULL. */
struct webaudio_node *webaudio_graph_ended(struct webaudio_graph *graph);

/*
 * What the sources share (source.c): the state of start and stop, at the
 * head of each source's node.
 */
struct webaudio_source {
	struct webaudio_node node;
	double start;
	double stop;			/* INFINITY until a stop is asked */
	int state;			/* webaudio_source_state */
};

/* Where a source is between its start and its end. */
enum webaudio_source_state {
	WEBAUDIO_SOURCE_IDLE,
	WEBAUDIO_SOURCE_SCHEDULED,
	WEBAUDIO_SOURCE_ENDED
};

/* The frames of a quantum a source sounds in, [first, last), and whether its stop time is within it. */
int webaudio_source_window(const struct webaudio_source *source, const struct webaudio_quantum *quantum, uint32_t *first, uint32_t *last);
void webaudio_source_finish(struct webaudio_source *source);

#endif
