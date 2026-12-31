/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The second half of the MPEG audio Layer III decoder (mp3-synth.c): the
 * short blocks' reordering, the alias reduction, the inverse transform with
 * its windows and overlap, and the synthesis filter bank.
 */

#ifndef LIBMEDIA_MP3_SYNTH_H
#define LIBMEDIA_MP3_SYNTH_H

#include "mp3-frame.h"

/* The transforms' windows and cosines, made once for each decoder, and the channels' memory. */
struct mp3_synth;

int mp3_synth_create(struct mp3_synth **synth);
void mp3_synth_free(struct mp3_synth *synth);
void mp3_synth_reset(struct mp3_synth *synth);

/* Makes 576 samples of a channel from a granule's lines (which it reorders in place); step is 1, or 2 for one side of a stereo pair. */
void mp3_synth_granule(struct mp3_synth *synth, unsigned channel, struct mp3_channel *lines, unsigned row, int low_rate, float *samples, unsigned step);

#endif
