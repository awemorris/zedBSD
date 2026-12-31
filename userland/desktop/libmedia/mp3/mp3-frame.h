/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of MPEG audio Layer III frames (ISO/IEC 11172-3 2.4, ISO/IEC
 * 13818-3 2.4): the side information, the main data that reaches back into the
 * frames before, the scalefactors, the Huffman coded lines, their
 * requantization and the stereo tools.  It gives each granule's lines in the
 * order they were coded; the transforms are mp3-synth.c's.
 */

#ifndef LIBMEDIA_MP3_FRAME_H
#define LIBMEDIA_MP3_FRAME_H

#include "mp3-header.h"
#include <stddef.h>
#include <stdint.h>

/* The lines of one channel in a granule. */
#define MP3_LINES		576U

/* The most main data a frame takes from the frames before. */
#define MP3_RESERVOIR_MAX	511U

/* The scalefactors of a channel: up to 39 (13 short bands of three windows) and one more. */
#define MP3_SCALEFACTORS	40U

/* One channel's side information for a granule. */
struct mp3_side {
	unsigned part_bits;
	unsigned big_values;
	unsigned gain;
	unsigned scalefactor_code;
	int window_switching;
	unsigned block_type;	/* 0 normal, 1 start, 2 short, 3 stop */
	int mixed;
	unsigned table[3];
	unsigned subblock_gain[3];
	unsigned region_end[2];	/* the lines where the first and the second region of the big values end */
	int preflag;
	int coarse;		/* the scalefactors' step: 0 half a power of two, 1 a whole one */
	unsigned count1_table;
};

/*
 * One channel of a granule: its side information, its scalefactors (the long
 * bands first, then three for each short band) with the value each may not
 * have as an intensity position, and its lines, in the order they were coded.
 */
struct mp3_channel {
	struct mp3_side side;
	uint8_t scalefactor[MP3_SCALEFACTORS];
	uint8_t refused[MP3_SCALEFACTORS];
	unsigned filled;	/* the lines that may not be zero end here */
	float lines[MP3_LINES];
};

/* The reading of a stream's frames: the main data kept from the frames before, the decoding trees and the powers. */
struct mp3_reader;

/* One frame read: how many granules, and their channels. */
struct mp3_frame {
	struct mp3_header header;
	unsigned granules;
	struct mp3_channel channel[2][2];	/* by granule, then channel */
};

int mp3_reader_create(struct mp3_reader **reader);
void mp3_reader_free(struct mp3_reader *reader);
void mp3_reader_reset(struct mp3_reader *reader);

/*
 * Reads one whole frame.  Returns 0; EAGAIN when it needs main data of frames
 * not seen (its own is kept for the next); EBADMSG for a damaged one (also for
 * bytes that are no header); or ENOTSUP for another layer or a free-format
 * frame.
 */
int mp3_reader_frame(struct mp3_reader *reader, const unsigned char *data, size_t size, struct mp3_frame *frame);

#endif
