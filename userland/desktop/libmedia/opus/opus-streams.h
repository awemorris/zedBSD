/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Opus streams of one track (RFC 7845 5.1): a packet of the container
 * holds a packet of each stream, and each channel of the header takes one
 * side of one stream.  Every stream is decoded, and the channels are mixed to
 * two.  A decoder is used by one thread at a time.
 */

#ifndef LIBMEDIA_OPUS_STREAMS_H
#define LIBMEDIA_OPUS_STREAMS_H

#include <stddef.h>

struct media_opus_streams;

/*
 * Makes the decoders of a stream with the OpusHead head of size bytes (NULL
 * for a container that gives none: one stereo stream).  Returns 0,
 * MEDIA_PROBLEM_FORMAT for a channel mapping that is broken or not served, or
 * ENOMEM; then *streams is NULL.
 */
int media_opus_streams_create(struct media_opus_streams **streams, const unsigned char *head, size_t size);

/* Gives back the decoders; NULL is allowed. */
void media_opus_streams_free(struct media_opus_streams *streams);

/* Forgets the packets before (a seek). */
void media_opus_streams_reset(struct media_opus_streams *streams);

/*
 * Decodes a container's packet into stereo, which has room for
 * MEDIA_OPUS_SAMPLES frames of two channels.  *samples is how many the packet
 * has.  Returns 0, or EINVAL when the packet's length cannot be told.
 */
int media_opus_streams_decode(struct media_opus_streams *streams, const unsigned char *data, size_t size, float *stereo, size_t *samples);

#endif
