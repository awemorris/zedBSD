/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Opus decoder: from a packet to 48 kHz stereo sound.  It splits the
 * packet into its frames, runs the SILK and CELT layers of each, joins them
 * where the coding mode changes, and fills in lost or broken frames
 * (RFC 6716).  A decoder is used by one thread at a time.
 */

#ifndef LIBMEDIA_OPUS_FRAME_H
#define LIBMEDIA_OPUS_FRAME_H

#include <stddef.h>
#include <stdint.h>

struct media_opus;
struct media_opus_packet;

/* The most samples of one packet: 120 ms at 48 kHz. */
#define MEDIA_OPUS_SAMPLES	5760U

/* Makes a decoder at the start of a stream in *opus.  Returns 0, or ENOMEM or another errno value; then *opus is NULL. */
int media_opus_create(struct media_opus **opus);

/* Gives back a decoder; NULL is allowed. */
void media_opus_free(struct media_opus *opus);

/* Forgets the packets before: the next one starts a stream. */
void media_opus_reset(struct media_opus *opus);

/*
 * Decodes a packet of size bytes into stereo, which has room for
 * MEDIA_OPUS_SAMPLES frames of two channels, in -1 to 1.  *samples is how
 * many frames the packet has.  range (NULL not to ask) receives the final
 * state of the range decoder of the packet's last frame, 0 for a lost one.
 * A broken packet whose length can be told is filled in; returns 0, or
 * EINVAL when nothing can be made of the packet.
 */
int media_opus_decode(struct media_opus *opus, const unsigned char *data, size_t size, float *stereo, size_t *samples, uint32_t *range);

/*
 * Decodes the frames of a packet already split from data, as
 * media_opus_decode does: stereo receives packet->samples_total frames.
 */
void media_opus_decode_split(struct media_opus *opus, const unsigned char *data, const struct media_opus_packet *packet, float *stereo, uint32_t *range);

/* Fills in samples frames (at most MEDIA_OPUS_SAMPLES) of a packet that was lost or broken from the sound before it. */
void media_opus_fill(struct media_opus *opus, float *stereo, size_t samples);

#endif
