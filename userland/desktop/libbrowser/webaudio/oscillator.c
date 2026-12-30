/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The oscillator of Web Audio and its waveforms (source.h).
 *
 * A waveform is its Fourier coefficients, those of the specification for the
 * four shapes, turned into tables of one period with an inverse FFT.  A wave
 * has tables of fewer and fewer harmonics, three to an octave, made the
 * first time each is needed; an oscillator reads the one with the most
 * harmonics that all stay below half the rate, so that nothing folds back.
 * The four shapes are made once a process for each rate and kept; a wave's
 * tables are made under one lock.
 */

#include "webaudio/source.h"
#include "webaudio/param.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The points of a table: one period. */
#define WAVE_SIZE		4096U

/* The most harmonics a table holds. */
#define WAVE_HARMONICS		1024U

/* The tables of fewer harmonics, from the most down to one. */
#define WAVE_LEVELS		28U

/* Pi, to double precision. */
#define WAVE_PI			3.14159265358979323846

/*
 * One waveform at one rate: its coefficients, how much they are scaled by,
 * and the tables made so far.  A custom wave is freed with its last holder;
 * a shape stays for the life of the process.
 */
struct webaudio_wave {
	int references;			/* atomic */
	double rate;
	enum webaudio_shape shape;	/* for the shared ones */
	uint32_t count;			/* the coefficients held: harmonics 0 to count - 1 */
	float *real;			/* the cosine coefficients */
	float *imaginary;		/* the sine coefficients */
	double scale;
	uint32_t harmonics[WAVE_LEVELS];
	float *tables[WAVE_LEVELS];	/* WAVE_SIZE points and the first again */
	struct webaudio_wave *next;	/* the list of shared shapes */
};

/*
 * An oscillator: its wave, its place in the period (0 to 1) and the table it
 * read last.
 */
struct oscillator_node {
	struct webaudio_source source;
	struct webaudio_wave *wave;
	double phase;
	const float *table;		/* of the level, or NULL */
	int level;
	int begun;
};

/*
 * The shared shapes made so far, and the lock that guards them and every
 * wave's tables, for the life of the process.
 */
static struct webaudio_wave *wave_shapes;
static struct wb_static_mutex wave_lock = WB_STATIC_MUTEX_INIT;

static int wave_make(double rate, uint32_t count, struct webaudio_wave **wave);
static void wave_free(struct webaudio_wave *wave);
static void wave_levels(struct webaudio_wave *wave);
static void wave_shape_coefficients(struct webaudio_wave *wave);
static int wave_normalize(struct webaudio_wave *wave);
static int wave_build(const struct webaudio_wave *wave, uint32_t level, float **table);
static void wave_inverse_fft(double *real, double *imaginary);
static const float *wave_table(struct webaudio_wave *wave, uint32_t level);
static int wave_level(const struct webaudio_wave *wave, double frequency, double rate);
static int oscillator_open(struct webaudio_node *node);
static void oscillator_close(struct webaudio_node *node);
static void oscillator_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static double oscillator_frequency(const struct webaudio_param *frequency, int constant_frequency, const struct webaudio_param *detune, int constant_detune, uint32_t frame);
static float oscillator_sample(struct oscillator_node *oscillator, double frequency, double rate);

/* The oscillator's parameters: both a value for each frame. */
static const struct webaudio_param_info oscillator_params[] = {
	{ "frequency", 440.0f, -FLT_MAX, FLT_MAX, 1 },
	{ "detune", 0.0f, -FLT_MAX, FLT_MAX, 1 }
};

const struct webaudio_kind webaudio_kind_oscillator = {
	"oscillator", 0, 1, sizeof(struct oscillator_node), 0, oscillator_open, oscillator_close, oscillator_process, oscillator_params, 2
};

/*
 * Gives the wave of one of the four shapes at a rate, held once more; it is
 * made the first time.
 */
int
webaudio_wave_shape(
	double rate,
	enum webaudio_shape shape,
	struct webaudio_wave **wave)
{
	struct webaudio_wave *made;
	int finite;
	int error;

	*wave = NULL;

	/* A rate that is positive and a shape there is. */
	finite = isfinite(rate);
	if (!finite || rate <= 0.0)
		return EINVAL;
	if (shape != WEBAUDIO_SINE && shape != WEBAUDIO_SQUARE && shape != WEBAUDIO_SAWTOOTH && shape != WEBAUDIO_TRIANGLE)
		return EINVAL;

	error = wb_static_mutex_lock(&wave_lock);
	if (error != 0)
		return error;

	/* Made already. */
	for (made = wave_shapes; made != NULL; made = made->next) {
		if (made->rate == rate && made->shape == shape)
			break;
	}

	/* Made now, and held once by the list, so it is never freed. */
	if (made == NULL) {
		error = wave_make(rate, WAVE_HARMONICS + 1U, &made);
		if (error == 0) {
			made->shape = shape;
			wave_shape_coefficients(made);
			error = wave_normalize(made);
			if (error != 0) {
				wave_free(made);
				made = NULL;
			}
		}
		if (error != 0) {
			wb_static_mutex_unlock(&wave_lock);
			return error;
		}
		(void)webaudio_wave_keep(made);
		made->next = wave_shapes;
		wave_shapes = made;
	}

	(void)webaudio_wave_keep(made);

	wb_static_mutex_unlock(&wave_lock);

	/* Succeeded: the caller holds the wave. */
	*wave = made;
	return 0;
}

/*
 * Makes a wave from a script's coefficients: cosine and sine of each
 * harmonic, the one at index 0 ignored, those past the most left out.
 */
int
webaudio_wave_custom(
	double rate,
	const float *real,
	const float *imaginary,
	uint32_t count,
	int normalize,
	struct webaudio_wave **wave)
{
	struct webaudio_wave *made;
	int finite;
	int error;

	*wave = NULL;

	/* A rate that is positive and coefficients to read. */
	finite = isfinite(rate);
	if (!finite || rate <= 0.0)
		return EINVAL;
	if (real == NULL || imaginary == NULL || count == 0)
		return EINVAL;
	if (count > WAVE_HARMONICS + 1U)
		count = WAVE_HARMONICS + 1U;

	/* A copy of the coefficients. */
	error = wave_make(rate, count, &made);
	if (error != 0)
		return error;
	memcpy(made->real, real, (size_t)count * sizeof(*real));
	memcpy(made->imaginary, imaginary, (size_t)count * sizeof(*imaginary));

	/* Scaled to a greatest value of 1, unless asked not to. */
	if (normalize) {
		error = wb_static_mutex_lock(&wave_lock);
		if (error == 0) {
			error = wave_normalize(made);
			wb_static_mutex_unlock(&wave_lock);
		}
		if (error != 0) {
			wave_free(made);
			return error;
		}
	}

	/* Succeeded: the caller holds the wave. */
	(void)webaudio_wave_keep(made);
	*wave = made;
	return 0;
}

/*
 * Takes one more hold on a wave.
 */
struct webaudio_wave *
webaudio_wave_keep(
	struct webaudio_wave *wave)
{
	(void)portable_atomic_add_fetch(&wave->references, 1, PORTABLE_RELAXED);

	/* The same wave, held once more. */
	return wave;
}

/*
 * Lets go of one hold; a custom wave goes with the last.
 */
void
webaudio_wave_release(
	struct webaudio_wave *wave)
{
	int left;

	/* Nothing held. */
	if (wave == NULL)
		return;

	/* Another holder remains: a shared shape always has the list's. */
	left = portable_atomic_sub_fetch(&wave->references, 1, PORTABLE_ACQ_REL);
	if (left != 0)
		return;

	wave_free(wave);
}

/*
 * Gives an oscillator the wave it reads; NULL leaves it as it is.
 */
void
webaudio_source_set_wave(
	struct webaudio_node *node,
	struct webaudio_wave *wave)
{
	struct oscillator_node *oscillator;
	struct webaudio_wave *old;

	/* Only an oscillator has a wave. */
	if (node->kind != &webaudio_kind_oscillator || wave == NULL)
		return;
	oscillator = (struct oscillator_node *)node;
	(void)webaudio_wave_keep(wave);

	/* The phase goes on; the table is looked up again. */
	webaudio_graph_lock(node->graph);

	old = oscillator->wave;
	oscillator->wave = wave;
	oscillator->table = NULL;

	webaudio_graph_unlock(node->graph);

	/* The one replaced is let go. */
	webaudio_wave_release(old);
}

/* Allocates a wave with that many coefficients, all 0, and no hold yet. */
static int
wave_make(
	double rate,
	uint32_t count,
	struct webaudio_wave **wave)
{
	struct webaudio_wave *made;

	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->rate = rate;
	made->count = count;
	made->scale = 1.0;
	wave_levels(made);

	made->real = calloc(count, sizeof(*made->real));
	if (made->real == NULL) {
		wave_free(made);
		return ENOMEM;
	}
	made->imaginary = calloc(count, sizeof(*made->imaginary));
	if (made->imaginary == NULL) {
		wave_free(made);
		return ENOMEM;
	}

	/* Succeeded: the wave is made. */
	*wave = made;
	return 0;
}

/* Frees a wave, its coefficients and its tables. */
static void
wave_free(
	struct webaudio_wave *wave)
{
	uint32_t level;

	for (level = 0; level < WAVE_LEVELS; level++)
		free(wave->tables[level]);
	free(wave->real);
	free(wave->imaginary);
	free(wave);
}

/* Sets how many harmonics each table holds: 1024 / 2^(k/3), rounded, each once. */
static void
wave_levels(
	struct webaudio_wave *wave)
{
	uint32_t level;
	uint32_t harmonics;
	uint32_t last;
	uint32_t step;

	/* Steps of a third of an octave, skipping the counts that repeat near the end. */
	level = 0;
	last = 0;
	for (step = 0; level < WAVE_LEVELS; step++) {
		harmonics = (uint32_t)floor((double)WAVE_HARMONICS / pow(2.0, (double)step / 3.0) + 0.5);
		if (harmonics == last)
			continue;
		wave->harmonics[level] = harmonics;
		last = harmonics;
		level++;
	}
}

/* Fills the coefficients of a shape, those of the specification. */
static void
wave_shape_coefficients(
	struct webaudio_wave *wave)
{
	uint32_t n;
	double b;
	double x;

	/* The sine coefficient of each harmonic; every cosine coefficient is 0. */
	for (n = 1; n < wave->count; n++) {
		b = 0.0;
		x = (double)n * WAVE_PI;
		switch (wave->shape) {
		case WEBAUDIO_SINE:
			if (n == 1)
				b = 1.0;
			break;
		case WEBAUDIO_SQUARE:
			if ((n & 1U) != 0)
				b = 4.0 / x;
			break;
		case WEBAUDIO_SAWTOOTH:
			b = 2.0 / x;
			if ((n & 1U) == 0)
				b = -b;
			break;
		case WEBAUDIO_TRIANGLE:
			b = 8.0 * sin(x / 2.0) / (x * x);
			break;
		}
		wave->imaginary[n] = (float)b;
	}
}

/* Scales the wave so that its fullest table peaks at 1; the lock is held. */
static int
wave_normalize(
	struct webaudio_wave *wave)
{
	float *table;
	double most;
	double size;
	uint32_t index;
	int error;

	/* The table of the most harmonics, unscaled. */
	error = wave_build(wave, 0, &table);
	if (error != 0)
		return error;

	most = 0.0;
	for (index = 0; index < WAVE_SIZE; index++) {
		size = fabs((double)table[index]);
		if (size > most)
			most = size;
	}

	/* A silent wave stays as it is; the table is scaled with the rest. */
	if (most > 0.0) {
		wave->scale = 1.0 / most;
		for (index = 0; index <= WAVE_SIZE; index++)
			table[index] = (float)((double)table[index] / most);
	}
	wave->tables[0] = table;

	/* Succeeded: the wave is scaled. */
	return 0;
}

/* Makes the table of a level: the sum of its harmonics, by an inverse FFT. */
static int
wave_build(
	const struct webaudio_wave *wave,
	uint32_t level,
	float **table)
{
	double *work;
	double *real;
	double *imaginary;
	float *points;
	uint32_t n;
	uint32_t most;
	uint32_t index;

	/* The spectrum and the table. */
	work = calloc((size_t)WAVE_SIZE * 2U, sizeof(*work));
	if (work == NULL)
		return ENOMEM;
	points = malloc(((size_t)WAVE_SIZE + 1U) * sizeof(*points));
	if (points == NULL) {
		free(work);
		return ENOMEM;
	}
	real = work;
	imaginary = work + WAVE_SIZE;

	/* Each harmonic, halved between its place and the mirror of it, so that the sum is real. */
	most = wave->harmonics[level];
	if (most > wave->count - 1U)
		most = wave->count - 1U;
	for (n = 1; n <= most; n++) {
		real[n] = 0.5 * (double)wave->real[n];
		imaginary[n] = -0.5 * (double)wave->imaginary[n];
		real[WAVE_SIZE - n] = 0.5 * (double)wave->real[n];
		imaginary[WAVE_SIZE - n] = 0.5 * (double)wave->imaginary[n];
	}

	wave_inverse_fft(real, imaginary);

	for (index = 0; index < WAVE_SIZE; index++)
		points[index] = (float)(real[index] * wave->scale);
	points[WAVE_SIZE] = points[0];
	free(work);

	/* Succeeded: the table is made. */
	*table = points;
	return 0;
}

/* The inverse discrete Fourier transform, unscaled, of WAVE_SIZE points in place (radix 2). */
static void
wave_inverse_fft(
	double *real,
	double *imaginary)
{
	uint32_t index;
	uint32_t reversed;
	uint32_t bit;
	uint32_t length;
	uint32_t half;
	uint32_t step;
	uint32_t start;
	uint32_t low;
	uint32_t high;
	double angle;
	double cosine;
	double sine;
	double even;
	double odd;
	double value;

	/* Puts the points in the order of their bits reversed. */
	reversed = 0;
	for (index = 1; index < WAVE_SIZE; index++) {
		bit = WAVE_SIZE >> 1;
		while ((reversed & bit) != 0) {
			reversed ^= bit;
			bit >>= 1;
		}
		reversed |= bit;
		if (index < reversed) {
			value = real[index];
			real[index] = real[reversed];
			real[reversed] = value;
			value = imaginary[index];
			imaginary[index] = imaginary[reversed];
			imaginary[reversed] = value;
		}
	}

	/* Joins the transforms of twice the length, level by level. */
	for (length = 2; length <= WAVE_SIZE; length <<= 1) {
		half = length >> 1;
		angle = 2.0 * WAVE_PI / (double)length;
		for (step = 0; step < half; step++) {
			cosine = cos(angle * (double)step);
			sine = sin(angle * (double)step);
			for (start = 0; start < WAVE_SIZE; start += length) {
				low = start + step;
				high = low + half;
				even = real[high] * cosine - imaginary[high] * sine;
				odd = real[high] * sine + imaginary[high] * cosine;
				real[high] = real[low] - even;
				imaginary[high] = imaginary[low] - odd;
				real[low] += even;
				imaginary[low] += odd;
			}
		}
	}
}

/* Gives a level's table, making it the first time; NULL for want of memory. */
static const float *
wave_table(
	struct webaudio_wave *wave,
	uint32_t level)
{
	float *table;
	int error;

	error = wb_static_mutex_lock(&wave_lock);
	if (error != 0)
		return NULL;

	table = wave->tables[level];
	if (table == NULL) {
		error = wave_build(wave, level, &table);
		if (error != 0)
			table = NULL;
		wave->tables[level] = table;
	}

	wb_static_mutex_unlock(&wave_lock);

	/* Reports the table. */
	return table;
}

/* The level with the most harmonics all below half the rate, or -1 when none is. */
static int
wave_level(
	const struct webaudio_wave *wave,
	double frequency,
	double rate)
{
	double size;
	uint32_t level;

	/* The first level, from the fullest, that fits. */
	size = fabs(frequency);
	for (level = 0; level < WAVE_LEVELS; level++) {
		if ((double)wave->harmonics[level] * size < rate / 2.0)
			return (int)level;
	}

	/* Even the one harmonic folds. */
	return -1;
}

/* A new oscillator plays a sine at 440 Hz. */
static int
oscillator_open(
	struct webaudio_node *node)
{
	struct oscillator_node *oscillator;
	int error;

	oscillator = (struct oscillator_node *)node;
	error = webaudio_wave_shape(webaudio_graph_rate(node->graph), WEBAUDIO_SINE, &oscillator->wave);
	if (error != 0)
		return error;

	/* Succeeded: the oscillator has its wave. */
	return 0;
}

/* Lets the wave go with the node. */
static void
oscillator_close(
	struct webaudio_node *node)
{
	webaudio_wave_release(((struct oscillator_node *)node)->wave);
}

/* Makes one quantum of the wave. */
static void
oscillator_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct oscillator_node *oscillator;
	struct webaudio_param *frequency;
	struct webaudio_param *detune;
	struct webaudio_bus *output;
	uint32_t frame;
	uint32_t first;
	uint32_t last;
	double current;
	double time;
	int constant_frequency;
	int constant_detune;
	int finite;
	int stopping;
	int error;

	/* Both parameters are computed whatever the oscillator does. */
	oscillator = (struct oscillator_node *)node;
	frequency = &node->params[0];
	detune = &node->params[1];
	constant_frequency = webaudio_param_compute(frequency, quantum);
	constant_detune = webaudio_param_compute(detune, quantum);
	stopping = webaudio_source_window(&oscillator->source, quantum, &first, &last);

	/* One channel always fits. */
	output = &node->outputs[0].bus;
	error = webaudio_bus_set(output, 1);
	if (error != 0)
		return;
	webaudio_bus_silence(output);

	if (first < last) {
		/* The phase at the first frame: the part of a frame since the start time has passed. */
		current = oscillator_frequency(frequency, constant_frequency, detune, constant_detune, first);
		if (!oscillator->begun) {
			time = (double)(quantum->frame + first) / quantum->rate;
			oscillator->phase = (time - oscillator->source.start) * current;
			oscillator->phase -= floor(oscillator->phase);
			finite = isfinite(oscillator->phase);
			if (!finite)
				oscillator->phase = 0.0;
			oscillator->begun = 1;
		}

		for (frame = first; frame < last; frame++) {
			if (!constant_frequency || !constant_detune)
				current = oscillator_frequency(frequency, constant_frequency, detune, constant_detune, frame);
			output->samples[frame] = oscillator_sample(oscillator, current, quantum->rate);
		}
		output->silent = 0;
	}

	/* The stop time ends it. */
	if (stopping)
		webaudio_source_finish(&oscillator->source);
}

/* The frequency of a frame: the frequency parameter, detuned in cents. */
static double
oscillator_frequency(
	const struct webaudio_param *frequency,
	int constant_frequency,
	const struct webaudio_param *detune,
	int constant_detune,
	uint32_t frame)
{
	double value;
	double cents;

	value = (double)frequency->values[0];
	if (!constant_frequency)
		value = (double)frequency->values[frame];
	cents = (double)detune->values[0];
	if (!constant_detune)
		cents = (double)detune->values[frame];

	/* 1200 cents are an octave. */
	if (cents != 0.0)
		value *= pow(2.0, cents / 1200.0);

	/* Reports the frequency. */
	return value;
}

/* Reads one sample at the phase and moves the phase on; 0 when nothing fits below half the rate. */
static float
oscillator_sample(
	struct oscillator_node *oscillator,
	double frequency,
	double rate)
{
	const float *table;
	double place;
	double fraction;
	uint32_t index;
	float value;
	int level;
	int finite;

	/* A frequency that is no number stands still and is silent. */
	finite = isfinite(frequency);
	if (!finite)
		return 0.0f;

	/* The table of the level, looked up again only when the level changes. */
	value = 0.0f;
	level = wave_level(oscillator->wave, frequency, rate);
	if (level >= 0) {
		if (oscillator->table == NULL || oscillator->level != level) {
			oscillator->table = wave_table(oscillator->wave, (uint32_t)level);
			oscillator->level = level;
		}
		table = oscillator->table;
		if (table != NULL) {
			place = oscillator->phase * (double)WAVE_SIZE;
			index = (uint32_t)place;
			fraction = place - (double)index;
			if (index >= WAVE_SIZE) {
				index = 0;
				fraction = 0.0;
			}
			value = (float)((double)table[index] + ((double)table[index + 1U] - (double)table[index]) * fraction);
		}
	}

	/* A negative frequency moves backwards. */
	oscillator->phase += frequency / rate;
	oscillator->phase -= floor(oscillator->phase);

	/* Reports the sample. */
	return value;
}
