/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CELT layer of Opus (RFC 6716 4.3): a frame of music at 48 kHz, from
 * the range decoder's symbols to stereo sound.  A decoder keeps what one
 * frame passes to the next; it is used by one thread at a time.
 */

#ifndef LIBMEDIA_OPUS_CELT_H
#define LIBMEDIA_OPUS_CELT_H

#include "opus-range.h"

#include <stddef.h>

struct media_opus_celt;

/* Makes a decoder in *celt.  Returns 0, or ENOMEM or another errno value; then *celt is NULL. */
int media_opus_celt_create(struct media_opus_celt **celt);

/* Gives back a decoder; NULL is allowed. */
void media_opus_celt_free(struct media_opus_celt *celt);

/* Forgets the frames before: the next one starts a stream. */
void media_opus_celt_reset(struct media_opus_celt *celt);

/*
 * Decodes one frame of size bytes that coder reads (the caller started it,
 * and in a hybrid frame the SILK layer has read its part).  The frame is
 * 120 << shift samples (shift 0 to 3) of 1 or 2 channels and codes the bands
 * from start (0, or 17 in a hybrid frame) to end (13, 17, 19 or 21).  stereo
 * gets that many frames of two channels, in -1 to 1.  coder ends where the
 * frame's symbols end.
 */
void media_opus_celt_decode(struct media_opus_celt *celt, struct media_opus_range *coder, size_t size, unsigned shift, unsigned channels, unsigned start, unsigned end, float *stereo);

/* Makes a silent frame of 120 << shift samples: what the decoder carried over dies away. */
void media_opus_celt_silence(struct media_opus_celt *celt, unsigned shift, float *stereo);

/*
 * The rising half of the transform's window, 120 samples whose squares and
 * the squares of the reversed half add to one: the cross-fades between Opus's
 * layers use it.  Valid once a decoder was made.
 */
const float *media_opus_celt_window(void);

#endif
