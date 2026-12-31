/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The header of an MPEG audio Layer III frame (ISO/IEC 11172-3 2.4.1.3 and
 * ISO/IEC 13818-3 2.4.2.3), read by the file reader and by the decoder.
 */

#ifndef LIBMEDIA_MP3_HEADER_H
#define LIBMEDIA_MP3_HEADER_H

#include <stddef.h>
#include <stdint.h>

/* The size of a frame's header. */
#define MP3_HEADER_SIZE		4U

/* The bits a stream's frames share: the sync, the version, the layer and the rate. */
#define MP3_HEADER_SAME		0xfffe0c00U

/* The largest frame: 320 kbit/s at 32000 Hz (or 160 kbit/s at 8000 Hz), with its padding slot. */
#define MP3_FRAME_MAX		1441U

/*
 * One frame's header.  low_rate says the frame is of MPEG-2 or 2.5 (one
 * granule, not two); row is its line in the tables by rate (0 to 8: 44100,
 * 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000 Hz).  The bit rate
 * is in bits a second.
 */
struct mp3_header {
	uint32_t word;
	int low_rate;
	unsigned row;
	uint32_t rate;
	uint32_t bitrate;
	unsigned channels;
	int mid_side;
	int intensity;
	int crc;
	size_t size;
	size_t side_size;
	unsigned samples;
};

/* Reads a Layer III frame's header.  Returns 0, ENOTSUP for another layer or a free-format frame, or EINVAL for no header. */
int mp3_header_read(const unsigned char *bytes, struct mp3_header *header);

#endif
