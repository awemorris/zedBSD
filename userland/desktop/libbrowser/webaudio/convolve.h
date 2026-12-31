/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The convolution of Web Audio: a sound put through an impulse response,
 * quantum by quantum, with no delay of its own (convolve.c).  A response is
 * made ready once, away from the sound's thread, and any number of running
 * convolutions may share it.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_CONVOLVE_H
#define KEILAND_BROWSER_WEBAUDIO_CONVOLVE_H

#include <stdint.h>

struct webaudio_response;	/* an impulse response made ready: its spectra, by stages; never changed once made */
struct webaudio_convolve;	/* one running convolution: what came in, and the work under way */

/* Makes ready a response of 1, 2 or 4 channels, each sample times scale.  0, EINVAL or ENOMEM.  Slow: never on the sound's thread. */
int webaudio_response_create(const float *const *samples, uint32_t channels, uint32_t length, double scale, struct webaudio_response **response);
void webaudio_response_destroy(struct webaudio_response *response);
uint32_t webaudio_response_length(const struct webaudio_response *response);

/* Starts a convolution with a response, which must outlive it.  0 or ENOMEM. */
int webaudio_convolve_create(const struct webaudio_response *response, struct webaudio_convolve **convolve);
void webaudio_convolve_destroy(struct webaudio_convolve *convolve);

/*
 * Takes a quantum of input and gives the quantum of output.  left is NULL
 * for silence and right is NULL for mono; apart says that the right of a
 * mono input is silence rather than the left again (the discrete rule).
 * output holds two channels.  Returns the channels given: 1, 2, or 0 when
 * the output is silence.
 */
uint32_t webaudio_convolve_run(struct webaudio_convolve *convolve, const float *left, const float *right, int apart, float *output);

/* Forgets what came in. */
void webaudio_convolve_clear(struct webaudio_convolve *convolve);

#endif
