/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoding of Web Audio's decodeAudioData: the first sound track of a
 * file held in memory, read by mediafile and decoded by libmedia, into a
 * buffer of planar floats at one rate.  It touches only what it is given,
 * so any thread may run it.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_DECODE_H
#define KEILAND_BROWSER_WEBAUDIO_DECODE_H

#include "webaudio/source.h"

#include <stddef.h>

/* The most bytes of floats a decoded file may come to, over all its channels. */
#define WEBAUDIO_DECODE_BYTES_MAX	(512U * 1024U * 1024U)

/*
 * Decodes the first sound track of a file held in memory into a buffer of
 * a rate: 0, EINVAL (not a file it knows, or nothing in it), EFBIG or
 * ENOMEM.  Any thread.  stop (atomic, NULL for none) ends it with ECANCELED.
 */
int webaudio_decode(const unsigned char *bytes, size_t length, double rate, const int *stop, struct webaudio_buffer **buffer);

#endif
