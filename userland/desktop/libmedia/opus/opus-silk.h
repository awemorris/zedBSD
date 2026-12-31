/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SILK layer of the Opus decoder: from the symbols of one Opus frame to
 * its sound, 48 kHz stereo, with the state that one frame leaves to the next
 * (RFC 6716 4.2).
 */

#ifndef LIBMEDIA_OPUS_SILK_H
#define LIBMEDIA_OPUS_SILK_H

#include "opus-range.h"

struct media_opus_silk;

/* Makes a decoder at its start.  Returns 0, or ENOMEM. */
int media_opus_silk_create(struct media_opus_silk **silk);

/* Gives the decoder's memory back; NULL is allowed. */
void media_opus_silk_free(struct media_opus_silk *silk);

/* Puts every part of the state at its start. */
void media_opus_silk_reset(struct media_opus_silk *silk);

/*
 * Reads and makes the sound of the SILK layer of one Opus frame.  rate is
 * 8000, 12000 or 16000, channels 1 or 2 and milliseconds 10, 20, 40 or 60.
 * stereo gets milliseconds * 48 frames of two channels, about -1 to 1; a
 * mono stream gives the same sound in both.  coder stays at the end of the
 * layer's symbols.
 */
void media_opus_silk_decode(struct media_opus_silk *silk, struct media_opus_range *coder, unsigned rate, unsigned channels, unsigned milliseconds, float *stereo);

#endif
