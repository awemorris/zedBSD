/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test writer of deflate streams (RFC 1951): bits packed as 3.1.1 says,
 * codes built from their lengths as 3.2.2 says, blocks of every type, and
 * the output each stream must give, made byte by byte beside the stream.
 */

#ifndef LIBZ_TEST_BITS_H
#define LIBZ_TEST_BITS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A stream being written, and the output it must decode to. */
struct test_stream {
	/* The bytes of the stream and the bits written into them. */
	unsigned char *bytes;
	size_t capacity;
	size_t bit_count;

	/* The output expected. */
	unsigned char *out;
	size_t out_capacity;
	size_t out_length;

	/* The codes of the block being written. */
	unsigned int literal_codes[288];
	unsigned char literal_lengths[288];
	unsigned int distance_codes[32];
	unsigned char distance_lengths[32];
};

/* The lengths of the code-length code every test description is written with: 13 of 4 and 6 of 5. */
static const unsigned char test_description_lengths[19] = {
	4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5
};

/* The order of the lengths of the code-length code (RFC 1951, 3.2.7). */
static const unsigned char test_length_order[19] = {
	16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

/* Returns a pseudo-random number from a seed it advances (a 64-bit xorshift). */
static inline uint32_t
test_random(
	uint64_t *seed)
{
	uint64_t value;

	/* The three shifts of the xorshift generator. */
	value = *seed;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*seed = value;

	/* Succeeded: the upper half is the better mixed one. */
	return (uint32_t)(value >> 32);
}

/* Stops the test with a message when memory or a limit fails. */
static inline void
test_stop(
	const char *what)
{
	/* Nothing sensible can follow. */
	fprintf(stderr, "test setup failed: %s\n", what);
	exit(2);
}

/* Starts an empty stream. */
static inline void
stream_init(
	struct test_stream *stream)
{
	memset(stream, 0, sizeof(*stream));
}

/* Releases a stream's buffers. */
static inline void
stream_free(
	struct test_stream *stream)
{
	free(stream->bytes);
	free(stream->out);
	memset(stream, 0, sizeof(*stream));
}

/* The number of bytes the stream takes, the last one possibly partial. */
static inline size_t
stream_length(
	const struct test_stream *stream)
{
	return (stream->bit_count + 7) / 8;
}

/* Appends one bit (3.1.1: from the low end of each byte). */
static inline void
put_bit(
	struct test_stream *stream,
	unsigned int bit)
{
	size_t capacity;
	unsigned char *bytes;

	/* Grows the buffer, keeping new bytes zero. */
	if (stream->bit_count / 8 >= stream->capacity) {
		capacity = stream->capacity * 2 + 64;
		bytes = realloc(stream->bytes, capacity);
		if (bytes == NULL)
			test_stop("memory");
		memset(bytes + stream->capacity, 0, capacity - stream->capacity);
		stream->bytes = bytes;
		stream->capacity = capacity;
	}

	/* Sets the bit at the end. */
	if (bit != 0)
		stream->bytes[stream->bit_count / 8] |= (unsigned char)(1u << (stream->bit_count % 8));
	stream->bit_count++;
}

/* Appends a data element, least significant bit first. */
static inline void
put_bits(
	struct test_stream *stream,
	uint32_t value,
	unsigned int count)
{
	unsigned int at;

	/* Bit after bit from the bottom. */
	for (at = 0; at < count; at++)
		put_bit(stream, (value >> at) & 1u);
}

/* Appends a Huffman code, most significant bit first. */
static inline void
put_code(
	struct test_stream *stream,
	unsigned int code,
	unsigned int length)
{
	unsigned int at;

	/* Bit after bit from the top. */
	for (at = length; at > 0; at--)
		put_bit(stream, (code >> (at - 1)) & 1u);
}

/* Pads with zero bits to the next byte boundary. */
static inline void
put_align(
	struct test_stream *stream)
{
	while (stream->bit_count % 8 != 0)
		put_bit(stream, 0);
}

/* Appends whole bytes. */
static inline void
put_bytes(
	struct test_stream *stream,
	const unsigned char *bytes,
	size_t count)
{
	size_t at;

	for (at = 0; at < count; at++)
		put_bits(stream, bytes[at], 8);
}

/* Appends one byte to the expected output. */
static inline void
expect_byte(
	struct test_stream *stream,
	unsigned char byte)
{
	size_t capacity;
	unsigned char *out;

	/* Grows the buffer when it is full. */
	if (stream->out_length == stream->out_capacity) {
		capacity = stream->out_capacity * 2 + 256;
		out = realloc(stream->out, capacity);
		if (out == NULL)
			test_stop("memory");
		stream->out = out;
		stream->out_capacity = capacity;
	}

	stream->out[stream->out_length] = byte;
	stream->out_length++;
}

/* Appends a copy to the expected output one byte at a time, when it is possible. */
static inline void
expect_copy(
	struct test_stream *stream,
	size_t length,
	size_t distance)
{
	size_t at;

	/* A copy from before the start is left out: the stream is broken there. */
	if (distance > stream->out_length)
		return;
	for (at = 0; at < length; at++)
		expect_byte(stream, stream->out[stream->out_length - distance]);
}

/* The Adler-32 of a buffer, computed the plain way (RFC 1950, 2.2). */
static inline uint32_t
test_adler(
	const unsigned char *bytes,
	size_t count)
{
	uint32_t low;
	uint32_t high;
	size_t at;

	/* Two sums modulo 65521. */
	low = 1;
	high = 0;
	for (at = 0; at < count; at++) {
		low = (low + bytes[at]) % 65521u;
		high = (high + low) % 65521u;
	}

	return (high << 16) | low;
}

/* Gives the codes of a set of lengths (RFC 1951, 3.2.2, the three steps). */
static inline void
test_codes(
	const unsigned char *lengths,
	unsigned int count,
	unsigned int *codes)
{
	unsigned int length_count[16];
	unsigned int next[16];
	unsigned int code;
	unsigned int bits;
	unsigned int symbol;

	/* Step 1: how many codes of each length. */
	memset(length_count, 0, sizeof(length_count));
	for (symbol = 0; symbol < count; symbol++)
		length_count[lengths[symbol]]++;
	length_count[0] = 0;

	/* Step 2: the smallest code of each length. */
	code = 0;
	next[0] = 0;
	for (bits = 1; bits < 16; bits++) {
		code = (code + length_count[bits - 1]) << 1;
		next[bits] = code;
	}

	/* Step 3: the codes in symbol order. */
	for (symbol = 0; symbol < count; symbol++) {
		codes[symbol] = 0;
		if (lengths[symbol] != 0) {
			codes[symbol] = next[lengths[symbol]];
			next[lengths[symbol]]++;
		}
	}
}

/* Writes the zlib wrapper's two bytes. */
static inline void
put_wrapper(
	struct test_stream *stream,
	unsigned int method,
	unsigned int flags)
{
	put_bits(stream, method, 8);
	put_bits(stream, flags, 8);
}

/* Ends a zlib stream: the boundary and the Adler-32, highest byte first. */
static inline void
put_trailer(
	struct test_stream *stream)
{
	uint32_t sum;

	sum = test_adler(stream->out, stream->out_length);
	put_align(stream);
	put_bits(stream, sum >> 24, 8);
	put_bits(stream, (sum >> 16) & 0xffu, 8);
	put_bits(stream, (sum >> 8) & 0xffu, 8);
	put_bits(stream, sum & 0xffu, 8);
}

/* Writes a stored block (3.2.4) holding the given bytes. */
static inline void
put_stored(
	struct test_stream *stream,
	unsigned int final_block,
	const unsigned char *data,
	size_t count)
{
	size_t at;

	/* The three bits, the boundary, LEN, NLEN and the bytes. */
	put_bits(stream, final_block, 1);
	put_bits(stream, 0, 2);
	put_align(stream);
	put_bits(stream, (uint32_t)count, 16);
	put_bits(stream, (uint32_t)(~count & 0xffffu), 16);
	put_bytes(stream, data, count);
	for (at = 0; at < count; at++)
		expect_byte(stream, data[at]);
}

/* Sets the codes of the block being written from its lengths. */
static inline void
set_codes(
	struct test_stream *stream,
	const unsigned char *literal_lengths,
	unsigned int literal_count,
	const unsigned char *distance_lengths,
	unsigned int distance_count)
{
	memset(stream->literal_lengths, 0, sizeof(stream->literal_lengths));
	memset(stream->distance_lengths, 0, sizeof(stream->distance_lengths));
	memcpy(stream->literal_lengths, literal_lengths, literal_count);
	memcpy(stream->distance_lengths, distance_lengths, distance_count);
	test_codes(stream->literal_lengths, 288, stream->literal_codes);
	test_codes(stream->distance_lengths, 32, stream->distance_codes);
}

/* Starts a block of the fixed codes (3.2.6). */
static inline void
put_fixed(
	struct test_stream *stream,
	unsigned int final_block)
{
	unsigned char literal_lengths[288];
	unsigned char distance_lengths[32];
	unsigned int symbol;

	put_bits(stream, final_block, 1);
	put_bits(stream, 1, 2);

	/* The lengths of 3.2.6. */
	for (symbol = 0; symbol < 288; symbol++) {
		if (symbol < 144)
			literal_lengths[symbol] = 8;
		else if (symbol < 256)
			literal_lengths[symbol] = 9;
		else if (symbol < 280)
			literal_lengths[symbol] = 7;
		else
			literal_lengths[symbol] = 8;
	}
	for (symbol = 0; symbol < 32; symbol++)
		distance_lengths[symbol] = 5;
	set_codes(stream, literal_lengths, 288, distance_lengths, 32);
}

/*
 * Starts a described block: the three bits, the counts, and the lengths of
 * the code-length code, the first cl_count of which are stored.
 */
static inline void
put_description_head(
	struct test_stream *stream,
	unsigned int final_block,
	unsigned int literal_count,
	unsigned int distance_count,
	const unsigned char *cl_lengths,
	unsigned int cl_count)
{
	unsigned int at;

	put_bits(stream, final_block, 1);
	put_bits(stream, 2, 2);
	put_bits(stream, literal_count - 257, 5);
	put_bits(stream, distance_count - 1, 5);
	put_bits(stream, cl_count - 4, 4);
	for (at = 0; at < cl_count; at++)
		put_bits(stream, cl_lengths[test_length_order[at]], 3);
}

/* Writes one item of a description made with test_description_lengths. */
static inline void
put_item(
	struct test_stream *stream,
	unsigned int symbol,
	unsigned int extra)
{
	unsigned int codes[19];

	test_codes(test_description_lengths, 19, codes);
	put_code(stream, codes[symbol], test_description_lengths[symbol]);
	if (symbol == 16)
		put_bits(stream, extra, 2);
	if (symbol == 17)
		put_bits(stream, extra, 3);
	if (symbol == 18)
		put_bits(stream, extra, 7);
}

/* Writes a whole description, every length as its own item. */
static inline void
put_dynamic(
	struct test_stream *stream,
	unsigned int final_block,
	const unsigned char *literal_lengths,
	unsigned int literal_count,
	const unsigned char *distance_lengths,
	unsigned int distance_count)
{
	unsigned int at;

	put_description_head(stream, final_block, literal_count, distance_count, test_description_lengths, 19);
	for (at = 0; at < literal_count; at++)
		put_item(stream, literal_lengths[at], 0);
	for (at = 0; at < distance_count; at++)
		put_item(stream, distance_lengths[at], 0);
	set_codes(stream, literal_lengths, literal_count, distance_lengths, distance_count);
}

/* Writes the code of a literal/length symbol of the current block. */
static inline void
put_symbol(
	struct test_stream *stream,
	unsigned int symbol)
{
	put_code(stream, stream->literal_codes[symbol], stream->literal_lengths[symbol]);
}

/* Writes a literal and expects its byte. */
static inline void
put_literal(
	struct test_stream *stream,
	unsigned int byte)
{
	put_symbol(stream, byte);
	expect_byte(stream, (unsigned char)byte);
}

/* Writes the end of the block. */
static inline void
put_end(
	struct test_stream *stream)
{
	put_symbol(stream, 256);
}

/* The first length and extra bit count of length code 257 + index (3.2.5). */
static inline void
length_of_code(
	unsigned int index,
	unsigned int *first,
	unsigned int *extra)
{
	unsigned int at;
	unsigned int value;

	/* 285 stands for 258 alone. */
	if (index == 28) {
		*first = 258;
		*extra = 0;
		return;
	}

	/* Eight codes without extra bits, then fours with 1 to 5. */
	value = 3;
	for (at = 0; at < index; at++) {
		if (at < 8)
			value += 1;
		else
			value += 1u << ((at - 4) / 4);
	}
	*first = value;
	*extra = 0;
	if (index >= 8)
		*extra = (index - 4) / 4;
}

/* The first distance and extra bit count of distance code index (3.2.5). */
static inline void
distance_of_code(
	unsigned int index,
	unsigned int *first,
	unsigned int *extra)
{
	unsigned int at;
	unsigned int value;

	/* Four codes without extra bits, then pairs with 1 to 13. */
	value = 1;
	for (at = 0; at < index; at++) {
		if (at < 4)
			value += 1;
		else
			value += 1u << ((at - 2) / 2);
	}
	*first = value;
	*extra = 0;
	if (index >= 4)
		*extra = (index - 2) / 2;
}

/* Writes the code of a distance symbol and its extra value. */
static inline void
put_distance_code(
	struct test_stream *stream,
	unsigned int symbol,
	unsigned int extra_value)
{
	unsigned int first;
	unsigned int extra;

	put_code(stream, stream->distance_codes[symbol], stream->distance_lengths[symbol]);
	distance_of_code(symbol, &first, &extra);
	put_bits(stream, extra_value, extra);
}

/* Writes a length and a distance and expects the copy. */
static inline void
put_match(
	struct test_stream *stream,
	unsigned int length,
	unsigned int distance)
{
	unsigned int code;
	unsigned int first;
	unsigned int extra;

	/* The highest length code whose first length is not past the length. */
	for (code = 28; code > 0; code--) {
		length_of_code(code, &first, &extra);
		if (first <= length)
			break;
	}
	length_of_code(code, &first, &extra);
	put_symbol(stream, 257 + code);
	put_bits(stream, length - first, extra);

	/* The highest distance code whose first distance is not past the distance. */
	for (code = 29; code > 0; code--) {
		distance_of_code(code, &first, &extra);
		if (first <= distance)
			break;
	}
	distance_of_code(code, &first, &extra);
	put_distance_code(stream, code, distance - first);
	expect_copy(stream, length, distance);
}

#endif
