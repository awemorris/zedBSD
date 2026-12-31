/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the host tests of the Opus decoder share: the public test vectors'
 * packets and reference sound, the comparison of the sound, and a range
 * encoder that makes frames whose symbols are known (RFC 6716 5.1).
 */

#ifndef TESTS_OPUS_VECTOR_H
#define TESTS_OPUS_VECTOR_H

#include <stddef.h>
#include <stdint.h>

/* The room of the frame a writer makes, from each end. */
#define OPUS_WRITER_BYTES	4096U

/*
 * One test vector: the .bit file (a length, the final range and the bytes of
 * each packet) with the place read to, and the .dec file, 48 kHz stereo.
 * frames counts the reference's samples of one channel.
 */
struct opus_vector {
	unsigned char *stream;
	size_t stream_size;
	size_t at;
	short *reference;
	size_t frames;
};

/*
 * A range encoder.  front holds the range coder's bytes in order, back the
 * raw bits' bytes with the frame's last byte first; window keeps the raw
 * bits not yet a byte.  low, range, pending (-1 for no byte) and carried are
 * the encoder's state, and bits counts for tell as the decoder does.
 * overflow is set when the room ran out.
 */
struct opus_writer {
	unsigned char front[OPUS_WRITER_BYTES];
	size_t front_count;
	unsigned char back[OPUS_WRITER_BYTES];
	size_t back_count;
	uint32_t window;
	unsigned window_count;
	uint32_t low;
	uint32_t range;
	int pending;
	unsigned long carried;
	int32_t bits;
	int overflow;
};

/* Reads testvectorNN.bit and .dec of a directory; number is 1 to 12.  Returns 0, or -1. */
int opus_vector_open(struct opus_vector *vector, const char *directory, unsigned number);

/* Gives the next packet and its final range.  Returns 1, or 0 at the end. */
int opus_vector_next(struct opus_vector *vector, const unsigned char **data, size_t *size, uint32_t *range);

/* Gives back what open allocated. */
void opus_vector_close(struct opus_vector *vector);

/* Compares two stereo sounds of the same length: 100 is equal, below 0 fails. */
double opus_vector_quality(const short *reference, const short *mine, size_t frames);

/* Begins a frame. */
void opus_writer_start(struct opus_writer *writer);

/* Encodes the symbol covering low to high of a total of frequencies. */
void opus_writer_encode(struct opus_writer *writer, uint32_t low, uint32_t high, uint32_t total);

/* Encodes a bit that is 1 with probability 1/2^log2. */
void opus_writer_bit(struct opus_writer *writer, int one, unsigned log2);

/* Encodes a symbol of a table as the decoder reads it. */
void opus_writer_symbol(struct opus_writer *writer, const unsigned char *tail, unsigned log2, unsigned symbol);

/* Encodes one of total equally probable values. */
void opus_writer_uniform(struct opus_writer *writer, uint32_t number, uint32_t total);

/* Adds count raw bits (at most 25) at the end of the frame. */
void opus_writer_raw(struct opus_writer *writer, uint32_t number, unsigned count);

/* Gives the whole bits used so far. */
int32_t opus_writer_tell(const struct opus_writer *writer);

/* Gives the bits used so far in eighths. */
int32_t opus_writer_tell8(const struct opus_writer *writer);

/* Ends the frame into out; returns its size, or 0 when it does not fit. */
size_t opus_writer_finish(struct opus_writer *writer, unsigned char *out, size_t room);

#endif
