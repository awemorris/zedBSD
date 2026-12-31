/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Changes the rate of a stream of two channels, quantum by quantum, by a
 * windowed sinc filter.  The first frame given is the first one made: the
 * filter looks a few frames ahead, so the newest frames given come out with
 * the frames given after them.  One thread uses one of these at a time.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_RESAMPLE_H
#define KEILAND_BROWSER_WEBAUDIO_RESAMPLE_H

#include <stddef.h>

struct webaudio_resample;

/*
 * Makes the change from one rate to another, both positive numbers, the
 * first at most 64 times the second.  Returns 0, EINVAL or ENOMEM.
 */
int webaudio_resample_create(double from_rate, double to_rate, struct webaudio_resample **resample);
void webaudio_resample_destroy(struct webaudio_resample *resample);

/* Forgets the frames given: the next one given is the first again. */
void webaudio_resample_reset(struct webaudio_resample *resample);

/* The most frames one take of count frames gives. */
size_t webaudio_resample_room(const struct webaudio_resample *resample, size_t count);

/*
 * Takes count frames (at most WEBAUDIO_QUANTUM) of the two channels and
 * writes the frames of the new rate they allow, interleaved, into output
 * (room of webaudio_resample_room(resample, count) frames); returns how many.
 */
size_t webaudio_resample_take(struct webaudio_resample *resample, const float *left, const float *right, size_t count, float *output);

#endif
