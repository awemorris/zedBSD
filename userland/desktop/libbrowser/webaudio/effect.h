/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nodes of Web Audio that shape what goes through them: the delay, which
 * sounds on after its input stops (delay.c), the nodes that move channels,
 * the channel splitter, the channel merger and the stereo panner
 * (channel.c), the biquad filter (biquad.c), the wave shaper, which puts
 * each sample through a curve (shaper.c), the analyser, which keeps the
 * latest sound to measure (analyser.c), the convolver, which puts its input
 * through an impulse response (convolver.c), the IIR filter, whose
 * coefficients the maker gives (iir.c), the panner, which places a sound in
 * space around the graph's listener (panner.c), and the dynamics compressor,
 * which turns loud sound down (compressor.c).
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_EFFECT_H
#define KEILAND_BROWSER_WEBAUDIO_EFFECT_H

#include "webaudio/graph.h"

struct webaudio_buffer;		/* source.h */

extern const struct webaudio_kind webaudio_kind_delay;		/* setting: const double *, the longest delay in seconds; parameter: delayTime */
extern const struct webaudio_kind webaudio_kind_splitter;	/* outputs: 1 to 32 */
extern const struct webaudio_kind webaudio_kind_merger;		/* inputs: 1 to 32 */
extern const struct webaudio_kind webaudio_kind_stereo_panner;	/* parameter: pan */

/* The types of a biquad filter, in the order of the specification's list. */
enum webaudio_filter {
	WEBAUDIO_LOWPASS,
	WEBAUDIO_HIGHPASS,
	WEBAUDIO_BANDPASS,
	WEBAUDIO_LOWSHELF,
	WEBAUDIO_HIGHSHELF,
	WEBAUDIO_PEAKING,
	WEBAUDIO_NOTCH,
	WEBAUDIO_ALLPASS
};

extern const struct webaudio_kind webaudio_kind_biquad;		/* parameters: frequency, detune, Q, gain */

/* Chooses a biquad's type. */
void webaudio_biquad_set_type(struct webaudio_node *node, enum webaudio_filter type);

/* A biquad's magnitude and phase at each frequency in hertz, by its parameters' values now; NaN outside 0 to half the rate. */
void webaudio_biquad_response(struct webaudio_node *node, const float *frequency, float *magnitude, float *phase, uint32_t count);

extern const struct webaudio_kind webaudio_kind_shaper;

/*
 * A wave shaper's curve is copied: at least 2 points, or NULL for none, when
 * the input goes on as it is.  times is how many times the rate the curve is
 * applied at: 1, 2 or 4.  Both give 0, ERANGE, ENOMEM, or EINVAL for another
 * kind of node.
 */
int webaudio_shaper_set_curve(struct webaudio_node *node, const float *curve, uint32_t count);
int webaudio_shaper_set_oversample(struct webaudio_node *node, unsigned times);

extern const struct webaudio_kind webaudio_kind_panner;		/* parameters: positionX, Y, Z, orientationX, Y, Z */

/* How a panner turns a sound down with its distance from the listener. */
enum webaudio_distance {
	WEBAUDIO_DISTANCE_LINEAR,
	WEBAUDIO_DISTANCE_INVERSE,
	WEBAUDIO_DISTANCE_EXPONENTIAL
};

/* How a panner's distance and direction turn it down.  The caller checked the ranges. */
struct webaudio_space {
	enum webaudio_distance model;
	double reference;
	double most;
	double rolloff;
	double inner;			/* degrees */
	double outer;
	double outer_gain;
};

int webaudio_panner_set(struct webaudio_node *node, const struct webaudio_space *space);	/* 0 or EINVAL (another kind) */

extern const struct webaudio_kind webaudio_kind_analyser;

/*
 * How an analyser measures: the frames of its transform (a power of two, 32 to
 * 32768), the decibels of the bytes 0 and 255, and the smoothing of the sizes
 * over calls (0 to 1).
 */
struct webaudio_analysis {
	uint32_t size;
	double least;
	double most;
	double smoothing;
};

/* 0, ERANGE for a value out of range, or EINVAL for another kind of node. */
int webaudio_analyser_set(struct webaudio_node *node, const struct webaudio_analysis *analysis);

/* The latest sound, the oldest first; up to count values are filled, the rest left as they are. */
void webaudio_analyser_wave(struct webaudio_node *node, float *values, uint32_t count);
void webaudio_analyser_wave_bytes(struct webaudio_node *node, unsigned char *values, uint32_t count);

/* The spectrum of the latest sound in decibels, or as bytes; 0, ENOMEM or EINVAL. */
int webaudio_analyser_spectrum(struct webaudio_node *node, float *values, uint32_t count);
int webaudio_analyser_spectrum_bytes(struct webaudio_node *node, unsigned char *values, uint32_t count);

extern const struct webaudio_kind webaudio_kind_convolver;

/*
 * Gives a convolver its impulse response, copied: 1, 2 or 4 channels, scaled
 * to an even loudness when normalize is not 0; NULL for none.  What was
 * sounding stops.  0, EINVAL or ENOMEM (the old response then stays).
 * The spectra are made on the caller's thread.
 */
int webaudio_convolver_set(struct webaudio_node *node, const struct webaudio_buffer *response, int normalize);

/* The coefficients of an IIR filter: the setting of webaudio_node_make.  1 to 20 of each. */
struct webaudio_coefficients {
	const double *forward;		/* b */
	const double *back;		/* a */
	uint32_t forward_count;
	uint32_t back_count;
};

extern const struct webaudio_kind webaudio_kind_iir;

/* An IIR filter's magnitude and phase at each frequency in hertz; NaN outside 0 to half the rate. */
void webaudio_iir_response(struct webaudio_node *node, const float *frequency, float *magnitude, float *phase, uint32_t count);

extern const struct webaudio_kind webaudio_kind_compressor;	/* parameters: threshold, knee, ratio, attack, release */

/* How much a compressor turned the sound down at the end of the last quantum, in decibels: 0 or less. */
float webaudio_compressor_reduction(struct webaudio_node *node);

#endif
