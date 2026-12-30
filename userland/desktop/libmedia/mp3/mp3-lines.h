/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines of a granule (mp3-lines.c): the Huffman decoding of the big values
 * and the count1 region, the requantization and the two stereo tools.  Used by
 * mp3-frame.c.
 */

#ifndef LIBMEDIA_MP3_LINES_H
#define LIBMEDIA_MP3_LINES_H

#include "mp3-frame.h"
#include "mp3-tables.h"
#include "userland/desktop/libmedia/bits.h"

/* The inner nodes of all the decoding trees (a tree of n codes has n - 1), and the unused node 0. */
#define MP3_NODES		1400U

/* The values a line can have: 15 and up to 13 linbits, so 0 to 8206. */
#define MP3_POWERS		8207U

/*
 * The decoding trees, made from the tables once for each reader, and the
 * fourth-thirds powers of the values.  A child above zero is another node;
 * below zero it is a leaf, -(symbol) - 1.
 */
struct mp3_math {
	int16_t next[MP3_NODES][2];
	int16_t root[MP3_CODEBOOKS];
	int16_t quad_root[2];
	float power[MP3_POWERS];
};

void mp3_lines_prepare(struct mp3_math *math);
int mp3_lines_huffman(const struct mp3_math *math, struct media_bits *bits, size_t end, const struct mp3_side *side, int32_t *values, unsigned *filled);
void mp3_lines_requantize(const struct mp3_math *math, const struct mp3_header *header, struct mp3_channel *channel, const int32_t *values);
void mp3_lines_stereo(const struct mp3_header *header, struct mp3_channel *left, struct mp3_channel *right, const int32_t *right_values);

#endif
