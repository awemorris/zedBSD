/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The range decoder that both layers of Opus read their symbols with, and
 * the raw bits packed backwards from the end of a frame (RFC 6716 4.1).
 * Everything here is exact integer arithmetic: the encoder's state has to be
 * reproduced to the bit.
 */

#ifndef LIBMEDIA_OPUS_RANGE_H
#define LIBMEDIA_OPUS_RANGE_H

#include <stddef.h>
#include <stdint.h>

/* The most raw bits read at once. */
#define MEDIA_OPUS_RAW_MAX	25U

/*
 * The range decoder: the bytes, how far each end was read, and the coder's
 * state.  front and back count the bytes read from each end; no byte at or
 * past size is read, also after media_opus_range_shorten has brought size
 * under front.  range and value are the coder's two numbers, scale is the step of the last find,
 * held is the bit left over from the last byte read, raw keeps the bits
 * read from the end and not yet used (raw_count of them), and bits counts
 * what has been taken in, for tell.
 */
struct media_opus_range {
	const unsigned char *data;
	size_t size;
	size_t front;
	size_t back;
	uint32_t range;
	uint32_t value;
	uint32_t scale;
	unsigned held;
	uint32_t raw;
	unsigned raw_count;
	int32_t bits;
};

/* Begins on a frame's size bytes (data may be NULL when size is 0); the bytes stay the caller's. */
void media_opus_range_start(struct media_opus_range *coder, const unsigned char *data, size_t size);

/* Gives where the next symbol lies in a total of frequencies; media_opus_range_take must follow. */
uint32_t media_opus_range_find(struct media_opus_range *coder, uint32_t total);

/* Takes the symbol covering low to high of the total that find was asked about. */
void media_opus_range_take(struct media_opus_range *coder, uint32_t low, uint32_t high, uint32_t total);

/* Reads a bit that is 1 with probability 1/2^log2. */
int media_opus_range_bit(struct media_opus_range *coder, unsigned log2);

/*
 * Reads a symbol of a context whose frequencies total 1 << log2.  tail holds
 * for each symbol the sum of the frequencies after it, ending with 0.  The
 * first symbol of the table must not have a frequency of 0: a context that
 * starts with such symbols leaves them out and adds their number.
 */
unsigned media_opus_range_symbol(struct media_opus_range *coder, const unsigned char *tail, unsigned log2);

/* Reads one of total equally probable values, 0 to total - 1. */
uint32_t media_opus_range_uniform(struct media_opus_range *coder, uint32_t total);

/* Reads count raw bits (at most MEDIA_OPUS_RAW_MAX) from the end of the frame. */
uint32_t media_opus_range_raw(struct media_opus_range *coder, unsigned count);

/* Gives the whole bits used so far, rounded up. */
int32_t media_opus_range_tell(const struct media_opus_range *coder);

/* Gives the bits used so far in eighths of a bit, rounded up. */
int32_t media_opus_range_tell8(const struct media_opus_range *coder);

/* Shortens the frame to size bytes; only before any raw bit was read. */
void media_opus_range_shorten(struct media_opus_range *coder, size_t size);

#endif
