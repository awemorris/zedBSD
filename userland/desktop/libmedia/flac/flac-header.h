/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The description of a FLAC stream (its STREAMINFO), the header of a frame and
 * the frames' checksum, as RFC 9639 sections 8.2 and 9 give them.  The
 * container reader (mediafile/flac.c) cuts the stream into frames with them,
 * and the decoder reads the same.
 */

#ifndef LIBMEDIA_FLAC_HEADER_H
#define LIBMEDIA_FLAC_HEADER_H

#include <stddef.h>
#include <stdint.h>

/* The bytes of STREAMINFO, the most bytes of a frame's header, and the most channels. */
#define FLAC_STREAMINFO_SIZE	34U
#define FLAC_HEADER_MAX		16U
#define FLAC_CHANNELS_MAX	8U

/* The stream's description (STREAMINFO).  total is 0 when it is not known; md5 is of the decoded samples, all zero when not known. */
struct flac_stream {
	unsigned block_min;
	unsigned block_max;
	uint32_t frame_max;
	uint32_t rate;
	unsigned channels;
	unsigned bits;
	uint64_t total;
	uint8_t md5[16];
};

/* A frame's header.  number is of the first sample; assignment is the four bits as coded. */
struct flac_header {
	uint64_t number;
	unsigned samples;
	uint32_t rate;
	unsigned channels;
	unsigned assignment;
	unsigned bits;
	int variable;
	size_t size;
};

int flac_stream_read(const unsigned char *bytes, struct flac_stream *stream);

/* Reads and checks (its CRC-8 too) a frame's header.  Returns 0; EAGAIN when size is too little; EINVAL for no header or one that does not fit the stream. */
int flac_header_read(const unsigned char *bytes, size_t size, const struct flac_stream *stream, struct flac_header *header);

/* Carries the frames' CRC-16 on over size bytes; it starts from 0. */
uint16_t flac_crc16(uint16_t crc, const unsigned char *bytes, size_t size);

#endif
