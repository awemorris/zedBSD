/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The radix 2 fast Fourier transform of Web Audio (fourier.h), by decimation
 * in time: the points are put in the order of their bits reversed, and the
 * transforms of twice the length are joined level by level.  The factors of
 * every level are read from one table of the largest size, made once a
 * process.
 */

#include "webaudio/fourier.h"
#include "base/thread.h"

#include <math.h>

/* Pi, to double precision. */
#define FOURIER_PI		3.14159265358979323846

/*
 * cos and sin of each of the first half of the steps of a full turn, at the
 * largest size.  Filled once under fourier_once, read by every thread after,
 * and kept for the life of the process.
 */
static struct wb_once fourier_once = WB_ONCE_INIT;
static double fourier_cosines[WEBAUDIO_FOURIER_MOST / 2U];
static double fourier_sines[WEBAUDIO_FOURIER_MOST / 2U];

static void fourier_fill(void *argument);
static void fourier_reverse(double *real, double *imaginary, uint32_t size);

/*
 * Transforms the points in place, unscaled.
 *
 * The inverse turns the factors the other way; neither divides by the size.
 */
void
webaudio_fourier(
	double *real,
	double *imaginary,
	uint32_t size,
	int inverse)
{
	uint32_t length;
	uint32_t half;
	uint32_t step;
	uint32_t start;
	uint32_t stride;
	uint32_t low;
	uint32_t high;
	double direction;
	double cosine;
	double sine;
	double even;
	double odd;

	/* The table of factors is made before the first transform. */
	wb_once_run(&fourier_once, fourier_fill, NULL);

	/* The forward transform turns clockwise, the inverse the other way. */
	direction = -1.0;
	if (inverse)
		direction = 1.0;

	/* Puts the points in the order of their bits reversed. */
	fourier_reverse(real, imaginary, size);

	/* Joins the transforms of twice the length, level by level. */
	for (length = 2; length <= size; length <<= 1) {
		half = length >> 1;
		stride = WEBAUDIO_FOURIER_MOST / length;
		for (step = 0; step < half; step++) {
			cosine = fourier_cosines[step * stride];
			sine = direction * fourier_sines[step * stride];
			for (start = 0; start < size; start += length) {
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

/* Fills the table of factors. */
static void
fourier_fill(
	void *argument)
{
	uint32_t index;
	double angle;

	(void)argument;

	/* The angle of one step of the largest transform, times the step. */
	angle = 2.0 * FOURIER_PI / (double)WEBAUDIO_FOURIER_MOST;
	for (index = 0; index < WEBAUDIO_FOURIER_MOST / 2U; index++) {
		fourier_cosines[index] = cos(angle * (double)index);
		fourier_sines[index] = sin(angle * (double)index);
	}
}

/* Puts the points in the order of their places with the bits reversed. */
static void
fourier_reverse(
	double *real,
	double *imaginary,
	uint32_t size)
{
	uint32_t index;
	uint32_t reversed;
	uint32_t bit;
	double value;

	/* Counts up in reversed bits beside the plain count, swapping each pair once. */
	reversed = 0;
	for (index = 1; index < size; index++) {
		bit = size >> 1;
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
}
