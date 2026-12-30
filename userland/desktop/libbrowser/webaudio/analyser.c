/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The analyser of Web Audio (effect.h): it gives its input on unchanged and
 * keeps the latest sound, mixed down to one channel by the speakers rules,
 * for a script to read as a wave or as a spectrum.  It is computed whenever
 * something enters it, heard or not; frames in which it was not computed are
 * silence.
 *
 * The computation only writes the ring, each frame at its place.  A read
 * copies the frames it needs with the graph's lock held and works on the copy
 * without it, on the script's thread.  A spectrum is that of the latest
 * fftSize frames under a Blackman window, its sizes smoothed over the calls
 * as the specification says, at most once for each quantum computed.
 */

#include "webaudio/effect.h"
#include "webaudio/fourier.h"
#include "webaudio/node.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Pi, to double precision. */
#define ANALYSER_PI		3.14159265358979323846

/* The frames the ring keeps: the largest transform. */
#define ANALYSER_RING		WEBAUDIO_FOURIER_MOST

/* The smallest transform. */
#define ANALYSER_SIZE_LEAST	32U

/* The settings of a new analyser. */
#define ANALYSER_SIZE		2048U
#define ANALYSER_LEAST		(-100.0)
#define ANALYSER_MOST		(-30.0)
#define ANALYSER_SMOOTHING	0.8

/*
 * An analyser node.  The ring is written by the computation and read with the
 * graph's lock held; the settings and what follows them are the script's
 * alone.
 */
struct analyser_node {
	struct webaudio_node node;
	float *ring;				/* ANALYSER_RING mono frames, each at its frame modulo ANALYSER_RING */
	uint64_t written;			/* the frame after the last one in the ring */
	struct webaudio_bus mono;		/* one quantum mixed down */
	struct webaudio_analysis analysis;
	float *smoothed;			/* half of ANALYSER_RING smoothed sizes, the first size / 2 in use */
	uint64_t measured;			/* the frames computed when the sizes were last worked out */
	int measured_once;			/* measured holds */
};

static int analyser_open(struct webaudio_node *node);
static void analyser_close(struct webaudio_node *node);
static void analyser_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static void analyser_keep(struct analyser_node *analyser, const struct webaudio_bus *input, uint64_t frame);
static void analyser_give(struct webaudio_node *node, const struct webaudio_bus *input);
static uint64_t analyser_copy(struct analyser_node *analyser, double *values, uint32_t count);
static double *analyser_latest(struct analyser_node *analyser);
static int analyser_measure(struct analyser_node *analyser);
static void analyser_smooth(struct analyser_node *analyser, const double *real, const double *imaginary);
static double analyser_decibels(const struct analyser_node *analyser, uint32_t index);
static unsigned char analyser_byte(double value);

const struct webaudio_kind webaudio_kind_analyser = {
	"analyser", 1, 1, sizeof(struct analyser_node), 0, analyser_open, analyser_close, analyser_process, NULL, 0, 1
};

/*
 * Sets the size of the transform, the decibels of the bytes 0 and 255 and the
 * smoothing.  A new size forgets the smoothed sizes.  0, ERANGE for a value
 * out of range, or EINVAL for another kind of node.
 */
int
webaudio_analyser_set(
	struct webaudio_node *node,
	const struct webaudio_analysis *analysis)
{
	struct analyser_node *analyser;
	uint32_t size;

	/* Only an analyser has these. */
	if (node->kind != &webaudio_kind_analyser)
		return EINVAL;
	analyser = (struct analyser_node *)node;

	/* The size is a power of two within the limits. */
	size = analysis->size;
	if (size < ANALYSER_SIZE_LEAST || size > ANALYSER_RING || (size & (size - 1U)) != 0)
		return ERANGE;

	/* The byte 0 is quieter than the byte 255, and the smoothing is from 0 to 1. */
	if (!(analysis->least < analysis->most))
		return ERANGE;
	if (!(analysis->smoothing >= 0.0 && analysis->smoothing <= 1.0))
		return ERANGE;

	/* A new size starts its sizes from 0. */
	if (size != analyser->analysis.size) {
		memset(analyser->smoothed, 0, (size_t)(ANALYSER_RING / 2U) * sizeof(*analyser->smoothed));
		analyser->measured_once = 0;
	}
	analyser->analysis = *analysis;

	/* Succeeded: the next read uses them. */
	return 0;
}

/*
 * Gives the latest size frames, the oldest first, up to count of them; the
 * rest of values is left as it is, and all of it where there is no memory.
 */
void
webaudio_analyser_wave(
	struct webaudio_node *node,
	float *values,
	uint32_t count)
{
	struct analyser_node *analyser;
	double *latest;
	uint32_t index;

	/* Only an analyser has a wave. */
	if (node->kind != &webaudio_kind_analyser)
		return;
	analyser = (struct analyser_node *)node;

	/* A copy of the latest frames. */
	latest = analyser_latest(analyser);
	if (latest == NULL)
		return;

	/* As many as fit. */
	if (count > analyser->analysis.size)
		count = analyser->analysis.size;
	for (index = 0; index < count; index++)
		values[index] = (float)latest[index];
	free(latest);
}

/*
 * Gives the latest size frames as bytes, 128 for 0 and 128 steps for 1, held
 * to 0 to 255.
 */
void
webaudio_analyser_wave_bytes(
	struct webaudio_node *node,
	unsigned char *values,
	uint32_t count)
{
	struct analyser_node *analyser;
	double *latest;
	uint32_t index;

	/* Only an analyser has a wave. */
	if (node->kind != &webaudio_kind_analyser)
		return;
	analyser = (struct analyser_node *)node;

	/* A copy of the latest frames. */
	latest = analyser_latest(analyser);
	if (latest == NULL)
		return;

	/* As many as fit. */
	if (count > analyser->analysis.size)
		count = analyser->analysis.size;
	for (index = 0; index < count; index++)
		values[index] = analyser_byte(128.0 * (1.0 + latest[index]));
	free(latest);
}

/*
 * Gives the smoothed spectrum in decibels, size / 2 values from 0 Hz up, up to
 * count of them.  0, ENOMEM, or EINVAL for another kind of node.
 */
int
webaudio_analyser_spectrum(
	struct webaudio_node *node,
	float *values,
	uint32_t count)
{
	struct analyser_node *analyser;
	uint32_t index;
	int error;

	/* Only an analyser has a spectrum. */
	if (node->kind != &webaudio_kind_analyser)
		return EINVAL;
	analyser = (struct analyser_node *)node;

	/* Works out the sizes of the latest frames. */
	error = analyser_measure(analyser);
	if (error != 0)
		return error;

	/* Each in decibels. */
	if (count > analyser->analysis.size / 2U)
		count = analyser->analysis.size / 2U;
	for (index = 0; index < count; index++)
		values[index] = (float)analyser_decibels(analyser, index);

	/* Succeeded: the spectrum is given. */
	return 0;
}

/*
 * Gives the spectrum as bytes, the least decibels 0 and the most 255.  0,
 * ENOMEM, or EINVAL for another kind of node.
 */
int
webaudio_analyser_spectrum_bytes(
	struct webaudio_node *node,
	unsigned char *values,
	uint32_t count)
{
	struct analyser_node *analyser;
	double step;
	double decibels;
	uint32_t index;
	int error;

	/* Only an analyser has a spectrum. */
	if (node->kind != &webaudio_kind_analyser)
		return EINVAL;
	analyser = (struct analyser_node *)node;

	/* Works out the sizes of the latest frames. */
	error = analyser_measure(analyser);
	if (error != 0)
		return error;

	/* The range from the least to the most, in 255 steps. */
	step = 255.0 / (analyser->analysis.most - analyser->analysis.least);
	if (count > analyser->analysis.size / 2U)
		count = analyser->analysis.size / 2U;
	for (index = 0; index < count; index++) {
		decibels = analyser_decibels(analyser, index);
		values[index] = analyser_byte(step * (decibels - analyser->analysis.least));
	}

	/* Succeeded: the spectrum is given. */
	return 0;
}

/* A new analyser has a silent ring and the specification's settings. */
static int
analyser_open(
	struct webaudio_node *node)
{
	struct analyser_node *analyser;
	int error;

	/* The settings of the specification. */
	analyser = (struct analyser_node *)node;
	analyser->analysis.size = ANALYSER_SIZE;
	analyser->analysis.least = ANALYSER_LEAST;
	analyser->analysis.most = ANALYSER_MOST;
	analyser->analysis.smoothing = ANALYSER_SMOOTHING;

	/* The ring. */
	analyser->ring = calloc(ANALYSER_RING, sizeof(*analyser->ring));
	if (analyser->ring == NULL)
		return ENOMEM;

	/* The smoothed sizes. */
	analyser->smoothed = calloc(ANALYSER_RING / 2U, sizeof(*analyser->smoothed));
	if (analyser->smoothed == NULL) {
		free(analyser->ring);
		return ENOMEM;
	}

	/* One quantum to mix down in. */
	error = webaudio_bus_set(&analyser->mono, 1);
	if (error != 0) {
		free(analyser->ring);
		free(analyser->smoothed);
		return error;
	}

	/* Succeeded: the analyser listens. */
	return 0;
}

/* Frees the ring, the smoothed sizes and the bus. */
static void
analyser_close(
	struct webaudio_node *node)
{
	struct analyser_node *analyser;

	analyser = (struct analyser_node *)node;
	free(analyser->ring);
	free(analyser->smoothed);
	webaudio_bus_release(&analyser->mono);
}

/* Keeps one quantum of the input and gives it on. */
static void
analyser_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	const struct webaudio_bus *input;

	/* Keeps what enters and gives it on. */
	input = &node->inputs[0].bus;
	analyser_keep((struct analyser_node *)node, input, quantum->frame);
	analyser_give(node, input);
}

/* Writes the mono mix of a quantum at its frames, silence in the frames nobody wrote. */
static void
analyser_keep(
	struct analyser_node *analyser,
	const struct webaudio_bus *input,
	uint64_t frame)
{
	uint64_t from;
	uint32_t index;

	/* The frames since the last write went unheard, up to the whole ring. */
	from = analyser->written;
	if (frame > from && frame - from > ANALYSER_RING)
		from = frame - ANALYSER_RING;
	while (from < frame) {
		analyser->ring[from % ANALYSER_RING] = 0.0f;
		from++;
	}

	/* The input mixed down to one channel. */
	analyser->mono.silent = 0;
	webaudio_bus_silence(&analyser->mono);
	webaudio_bus_add(&analyser->mono, input, WEBAUDIO_SPEAKERS);
	for (index = 0; index < WEBAUDIO_QUANTUM; index++)
		analyser->ring[(frame + index) % ANALYSER_RING] = analyser->mono.samples[index];
	analyser->written = frame + WEBAUDIO_QUANTUM;
}

/* Gives the input as the output. */
static void
analyser_give(
	struct webaudio_node *node,
	const struct webaudio_bus *input)
{
	struct webaudio_bus *output;
	int error;

	/* An output that cannot be made is one channel of silence this quantum. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, input->channels);
	if (error != 0) {
		error = webaudio_bus_set(output, 1);
		if (error == 0)
			webaudio_bus_silence(output);
		return;
	}

	/* Silence is silence, else a copy. */
	if (input->silent) {
		webaudio_bus_silence(output);
		return;
	}
	memcpy(output->samples, input->samples, (size_t)input->channels * WEBAUDIO_QUANTUM * sizeof(float));
	output->silent = 0;
}

/*
 * Copies the latest count frames, the oldest first, frames not computed as
 * silence; gives the frames the graph has computed.
 */
static uint64_t
analyser_copy(
	struct analyser_node *analyser,
	double *values,
	uint32_t count)
{
	uint64_t position;
	uint64_t frame;
	uint32_t index;
	uint32_t before;

	/* Holds the graph still while the ring is read. */
	webaudio_graph_lock(analyser->node.graph);

	/* The frames before the graph's first are silence. */
	position = webaudio_graph_position(analyser->node.graph);
	before = 0;
	if (position < count)
		before = count - (uint32_t)position;
	for (index = 0; index < before; index++)
		values[index] = 0.0;

	/* The rest from the ring, silence past what was written. */
	frame = position - (count - before);
	for (index = before; index < count; index++) {
		values[index] = 0.0;
		if (frame < analyser->written)
			values[index] = (double)analyser->ring[frame % ANALYSER_RING];
		frame++;
	}

	webaudio_graph_unlock(analyser->node.graph);

	/* Reports the frames computed. */
	return position;
}

/* Gives a copy of the latest size frames, which the caller frees, or NULL for want of memory. */
static double *
analyser_latest(
	struct analyser_node *analyser)
{
	double *latest;

	latest = malloc((size_t)analyser->analysis.size * sizeof(*latest));
	if (latest == NULL)
		return NULL;
	(void)analyser_copy(analyser, latest, analyser->analysis.size);

	/* Succeeded: the copy is the caller's. */
	return latest;
}

/*
 * Brings the smoothed sizes up to the latest frames, unless they were already
 * worked out since the last quantum.  0 or ENOMEM.
 */
static int
analyser_measure(
	struct analyser_node *analyser)
{
	double *real;
	double *imaginary;
	double angle;
	double window;
	uint64_t position;
	uint32_t size;
	uint32_t index;

	/* The latest frames. */
	size = analyser->analysis.size;
	real = malloc((size_t)size * sizeof(*real));
	if (real == NULL)
		return ENOMEM;

	/* The imaginary half of the transform, 0. */
	imaginary = calloc(size, sizeof(*imaginary));
	if (imaginary == NULL) {
		free(real);
		return ENOMEM;
	}

	/* The sizes of this quantum, once worked out, are kept as they are. */
	position = analyser_copy(analyser, real, size);
	if (analyser->measured_once && analyser->measured == position) {
		free(real);
		free(imaginary);
		return 0;
	}

	/* The Blackman window over the frames. */
	for (index = 0; index < size; index++) {
		angle = 2.0 * ANALYSER_PI * (double)index / (double)size;
		window = 0.42 - 0.5 * cos(angle) + 0.08 * cos(2.0 * angle);
		real[index] *= window;
	}

	/* The transform, and the smoothing of its sizes. */
	webaudio_fourier(real, imaginary, size, 0);
	analyser_smooth(analyser, real, imaginary);
	analyser->measured = position;
	analyser->measured_once = 1;
	free(real);
	free(imaginary);

	/* Succeeded: the sizes are those of the latest frames. */
	return 0;
}

/* Mixes the sizes of a transform into the smoothed ones; one that is not finite is 0. */
static void
analyser_smooth(
	struct analyser_node *analyser,
	const double *real,
	const double *imaginary)
{
	double smoothing;
	double size;
	double value;
	uint32_t index;
	int finite;

	/* Each bin from 0 Hz to below half the rate. */
	smoothing = analyser->analysis.smoothing;
	for (index = 0; index < analyser->analysis.size / 2U; index++) {
		/* The size of the bin, divided by the size of the transform. */
		size = hypot(real[index], imaginary[index]);
		size /= (double)analyser->analysis.size;
		value = smoothing * (double)analyser->smoothed[index] + (1.0 - smoothing) * size;
		finite = isfinite(value);
		if (!finite)
			value = 0.0;
		analyser->smoothed[index] = (float)value;
	}
}

/* The decibels of a smoothed size; 0 is minus infinity. */
static double
analyser_decibels(
	const struct analyser_node *analyser,
	uint32_t index)
{
	double value;
	double decibels;

	value = (double)analyser->smoothed[index];
	if (value <= 0.0)
		return -INFINITY;

	/* Reports the decibels. */
	decibels = 20.0 * log10(value);
	return decibels;
}

/* A value rounded down and held to a byte; not a number is 0. */
static unsigned char
analyser_byte(
	double value)
{
	double step;

	/* Below the first step, or no number at all. */
	if (!(value > 0.0))
		return 0;

	/* Above the last. */
	if (value >= 255.0)
		return 255;

	/* Reports the step the value is in. */
	step = floor(value);
	return (unsigned char)step;
}
