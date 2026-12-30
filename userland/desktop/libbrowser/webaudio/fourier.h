/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The discrete Fourier transform of Web Audio: the oscillator makes the
 * tables of its waveforms with the inverse, and the analyser measures a
 * window of sound with the forward one.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_FOURIER_H
#define KEILAND_BROWSER_WEBAUDIO_FOURIER_H

#include <stdint.h>

/* The most points a transform may have. */
#define WEBAUDIO_FOURIER_MOST	32768U

/*
 * The transform in place, unscaled, of size points (a power of two from 2 to
 * WEBAUDIO_FOURIER_MOST): the inverse when inverse is not 0, else the forward
 * one.
 */
void webaudio_fourier(double *real, double *imaginary, uint32_t size, int inverse);

#endif
