/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An Opus packet: the byte that says how it is coded and how its frames are
 * packed, and the frames themselves (RFC 6716 3).  Both the usual form and
 * the self-delimited form of Appendix B, in which a packet tells where it
 * ends, are read.
 */

#ifndef LIBMEDIA_OPUS_PACKET_H
#define LIBMEDIA_OPUS_PACKET_H

#include <stddef.h>

/* How a frame is coded. */
#define MEDIA_OPUS_SILK		0U
#define MEDIA_OPUS_HYBRID	1U
#define MEDIA_OPUS_CELT		2U

/* A frame's audio bandwidth: 4, 6, 8, 12 and 20 kHz. */
#define MEDIA_OPUS_NARROW	0U
#define MEDIA_OPUS_MEDIUM	1U
#define MEDIA_OPUS_WIDE		2U
#define MEDIA_OPUS_SUPERWIDE	3U
#define MEDIA_OPUS_FULL		4U

/* The most frames of a packet. */
#define MEDIA_OPUS_FRAMES	48U

/* A packet's frames; samples counts one frame at 48 kHz, samples_total the packet. */
struct media_opus_packet {
	unsigned mode;
	unsigned bandwidth;
	unsigned channels;
	unsigned samples;
	unsigned samples_total;
	unsigned count;
	size_t offset[MEDIA_OPUS_FRAMES];
	size_t length[MEDIA_OPUS_FRAMES];
};

/*
 * Splits a packet into its frames, whose offsets count from the start of
 * data.  A frame may be empty.  Returns 0, or EINVAL for a packet that is
 * not one; then count is 0, and samples_total says how long the packet's
 * sound was to be, or is 0 when that cannot be told.
 */
int media_opus_packet_read(const unsigned char *data, size_t size, struct media_opus_packet *packet);

/*
 * Splits a self-delimited packet, whose last frame's length is written too,
 * from the start of data; bytes may follow it.  As media_opus_packet_read;
 * *used is how many bytes the packet takes, its padding included, or 0 for
 * one that is refused.
 */
int media_opus_packet_delimited(const unsigned char *data, size_t size, struct media_opus_packet *packet, size_t *used);

#endif
