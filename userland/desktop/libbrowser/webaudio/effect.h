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
 * (channel.c), and the biquad filter (biquad.c).
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_EFFECT_H
#define KEILAND_BROWSER_WEBAUDIO_EFFECT_H

#include "webaudio/graph.h"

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

#endif
