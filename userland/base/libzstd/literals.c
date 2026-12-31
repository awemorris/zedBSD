/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The literals section of a compressed block (RFC 8878): stored as they are,
 * one byte repeated, or Huffman coded with a tree of their own or the last
 * one, in 1 stream or in 4.  Every size is checked before it is used.
 */

#include <stdint.h>
#include <string.h>

#include "zstd-private.h"
#include "zstd-entropy.h"

/* The accuracy of the table of the weights, its highest symbol, and the most literal symbols there are. */
#define WEIGHT_LOG_MOST		6U
#define WEIGHT_SYMBOL_MOST	12U
#define LITERAL_SYMBOLS		256U

static int zstd_huffman_literals(struct zstd_tables *tables, const unsigned char *block, size_t length, size_t limit, size_t *count, size_t *used);
static int zstd_weights_fse(const unsigned char *bytes, size_t length, uint8_t *weights, unsigned *count);
static int zstd_huffman_tree(struct zstd_tables *tables, const unsigned char *bytes, size_t length, size_t *used);
static int zstd_huffman_build(struct zstd_tables *tables, uint8_t *weights, unsigned count);
static int zstd_huffman_stream(const struct zstd_tables *tables, const unsigned char *bytes, size_t length, unsigned char *out, size_t count);

/*
 * Reads the literals section: literals points at the count literals (in the
 * block itself when they are stored as they are) and used is the bytes of the
 * section.
 */
int
zstd_literals_decode(
	struct zstd_tables *tables,
	const unsigned char *block,
	size_t length,
	size_t limit,
	const unsigned char **literals,
	size_t *count,
	size_t *used)
{
	size_t header;
	size_t size;
	uint32_t value;
	unsigned type;
	unsigned format;
	int error;

	/* The kind and the form of the sizes are in the first byte. */
	if (length == 0)
		return ZSTD_error_corruption_detected;
	type = block[0] & 3U;
	format = (block[0] >> 2) & 3U;

	/* Huffman coded literals are decoded into the tables' room. */
	if (type >= 2U) {
		error = zstd_huffman_literals(tables, block, length, limit, count, used);
		if (error != 0)
			return error;
		*literals = tables->literals;
		return 0;
	}

	/* Stored and repeated literals: 5, 12 or 20 bits of length. */
	header = 1;
	if (format == 1U)
		header = 2;
	else if (format == 3U)
		header = 3;
	if (header > length)
		return ZSTD_error_corruption_detected;
	value = zstd_le(block, header);
	if (header == 1U)
		size = value >> 3;
	else
		size = value >> 4;
	if (size > limit)
		return ZSTD_error_corruption_detected;

	/* Stored literals stay where they are. */
	if (type == 0) {
		if (size > length - header)
			return ZSTD_error_corruption_detected;
		*literals = block + header;
		*count = size;
		*used = header + size;
		return 0;
	}

	/* A repeated literal is one byte of the block. */
	if (header >= length)
		return ZSTD_error_corruption_detected;
	memset(tables->literals, block[header], size);
	*literals = tables->literals;
	*count = size;
	*used = header + 1U;

	/* Succeeded: the literals. */
	return 0;
}

/* Reads Huffman weights that are FSE coded, with two states that take turns. */
static int
zstd_weights_fse(
	const unsigned char *bytes,
	size_t length,
	uint8_t *weights,
	unsigned *count)
{
	struct zstd_state cells[1U << WEIGHT_LOG_MOST];
	struct zstd_fse table;
	struct zstd_back back;
	int16_t counts[SYMBOLS_MOST];
	uint32_t state;
	uint32_t other;
	uint32_t next;
	size_t used;
	size_t left;
	unsigned symbols;
	unsigned log;
	unsigned number;
	int error;

	/* The table of the weights comes first. */
	error = zstd_read_distribution(bytes, length, WEIGHT_LOG_MOST, WEIGHT_SYMBOL_MOST, counts, &symbols, &log, &used);
	if (error != 0)
		return error;
	table.cells = cells;
	zstd_build_fse(&table, counts, symbols, log);

	/* The two states start at the head of the bit stream. */
	error = zstd_back_open(&back, bytes + used, length - used);
	if (error != 0)
		return error;
	state = zstd_back_read(&back, log);
	other = zstd_back_read(&back, log);
	if (back.past != 0)
		return ZSTD_error_corruption_detected;

	/* Each state in turn gives a weight and steps, until the stream cannot step it; then the other gives its last. */
	number = 0;
	for (;;) {
		if (number >= LITERAL_SYMBOLS - 1U)
			return ZSTD_error_corruption_detected;
		weights[number] = cells[state].symbol;
		number++;

		left = zstd_back_left(&back);
		if (cells[state].bits > left) {
			if (number >= LITERAL_SYMBOLS - 1U)
				return ZSTD_error_corruption_detected;
			weights[number] = cells[other].symbol;
			number++;
			break;
		}

		next = zstd_back_read(&back, cells[state].bits);
		state = cells[state].base + next;

		/* The other state takes the next turn. */
		next = state;
		state = other;
		other = next;
	}

	*count = number;

	/* Succeeded: the weights. */
	return 0;
}

/* Reads a Huffman tree description and builds its table; used is the bytes it takes. */
static int
zstd_huffman_tree(
	struct zstd_tables *tables,
	const unsigned char *bytes,
	size_t length,
	size_t *used)
{
	uint8_t weights[LITERAL_SYMBOLS];
	size_t taken;
	unsigned header;
	unsigned count;
	unsigned at;
	int error;

	/* The first byte says how the weights are written. */
	if (length == 0)
		return ZSTD_error_corruption_detected;
	header = bytes[0];

	/* From 128 up, 4 bits each, the first in the high half. */
	if (header >= 128U) {
		count = header - 127U;
		taken = 1U + (count + 1U) / 2U;
		if (taken > length)
			return ZSTD_error_corruption_detected;
		for (at = 0; at < count; at++) {
			if ((at & 1U) == 0)
				weights[at] = bytes[1U + at / 2U] >> 4;
			else
				weights[at] = bytes[1U + at / 2U] & 0x0fU;
		}
	} else {
		/* Below, FSE coded in that many bytes. */
		taken = 1U + header;
		if (taken > length)
			return ZSTD_error_corruption_detected;
		error = zstd_weights_fse(bytes + 1, header, weights, &count);
		if (error != 0)
			return error;
	}

	/* The table the streams are decoded by. */
	error = zstd_huffman_build(tables, weights, count);
	if (error != 0)
		return error;
	*used = taken;

	/* Succeeded: the tree. */
	return 0;
}

/*
 * Makes the decoding table of the weights of the symbols 0 to count - 1; the
 * next symbol's weight completes them to a power of 2.  weights has room for
 * one more.
 */
static int
zstd_huffman_build(
	struct zstd_tables *tables,
	uint8_t *weights,
	unsigned count)
{
	uint32_t total;
	uint32_t rest;
	uint32_t at;
	uint32_t cells;
	uint16_t entry;
	unsigned log;
	unsigned symbol;
	unsigned weight;
	unsigned ones;
	uint32_t cell;

	/* Each weight fills 2 to the (weight - 1) cells of the table. */
	total = 0;
	for (symbol = 0; symbol < count; symbol++) {
		if (weights[symbol] > HUFFMAN_LOG_MOST)
			return ZSTD_error_corruption_detected;
		if (weights[symbol] != 0)
			total += (uint32_t)1 << (weights[symbol] - 1U);
	}

	/* The table is the next power of 2, at most 2 to the 11. */
	if (total == 0)
		return ZSTD_error_corruption_detected;
	log = zstd_highest_bit(total) + 1U;
	if (log > HUFFMAN_LOG_MOST)
		return ZSTD_error_corruption_detected;

	/* What is left for the last symbol is one power of 2. */
	rest = ((uint32_t)1 << log) - total;
	if ((rest & (rest - 1U)) != 0)
		return ZSTD_error_corruption_detected;
	weights[count] = (uint8_t)(zstd_highest_bit(rest) + 1U);
	count++;

	/* The longest codes come in pairs. */
	ones = 0;
	for (symbol = 0; symbol < count; symbol++) {
		if (weights[symbol] == 1U)
			ones++;
	}

	/* Fewer than two, or an odd number, is no tree. */
	if (ones < 2U || (ones & 1U) != 0)
		return ZSTD_error_corruption_detected;

	/* Fills the table from the lowest weight up, the symbols in their order. */
	at = 0;
	for (weight = 1; weight <= log; weight++) {
		for (symbol = 0; symbol < count; symbol++) {
			if (weights[symbol] != weight)
				continue;
			entry = (uint16_t)(symbol | ((log + 1U - weight) << 8));
			cells = (uint32_t)1 << (weight - 1U);
			for (cell = 0; cell < cells; cell++) {
				tables->literal[at] = entry;
				at++;
			}
		}
	}

	tables->literal_log = log;

	/* Succeeded: the table of the tree. */
	return 0;
}

/* Decodes one Huffman stream of exactly count symbols, which uses its bits exactly. */
static int
zstd_huffman_stream(
	const struct zstd_tables *tables,
	const unsigned char *bytes,
	size_t length,
	unsigned char *out,
	size_t count)
{
	struct zstd_back back;
	uint32_t index;
	unsigned entry;
	unsigned size;
	size_t left;
	size_t at;
	int error;

	/* Starts the stream. */
	error = zstd_back_open(&back, bytes, length);
	if (error != 0)
		return error;

	/* Each symbol takes the bits of its code, found by the next bits of the longest code's length. */
	for (at = 0; at < count; at++) {
		index = zstd_back_peek(&back, tables->literal_log);
		entry = tables->literal[index];
		size = entry >> 8;
		left = zstd_back_left(&back);
		if (size > left)
			return ZSTD_error_corruption_detected;
		(void)zstd_back_read(&back, size);
		out[at] = (unsigned char)entry;
	}

	/* No bit is left over. */
	left = zstd_back_left(&back);
	if (left != 0)
		return ZSTD_error_corruption_detected;

	/* Succeeded: the symbols. */
	return 0;
}

/* Reads Huffman coded literals, with a new tree or the last one, in 1 stream or in 4. */
static int
zstd_huffman_literals(
	struct zstd_tables *tables,
	const unsigned char *block,
	size_t length,
	size_t limit,
	size_t *count,
	size_t *used)
{
	const unsigned char *at;
	unsigned char *out;
	uint64_t value;
	size_t header;
	size_t size;
	size_t packed;
	size_t left;
	size_t tree;
	size_t quarter;
	size_t streams[3];
	size_t byte;
	unsigned bits;
	unsigned type;
	unsigned format;
	unsigned stream;
	int error;

	/* The two sizes are 10, 14 or 18 bits each. */
	type = block[0] & 3U;
	format = (block[0] >> 2) & 3U;
	header = 3;
	bits = 10;
	if (format == 2U) {
		header = 4;
		bits = 14;
	} else if (format == 3U) {
		header = 5;
		bits = 18;
	}
	if (header > length)
		return ZSTD_error_corruption_detected;
	value = 0;
	for (byte = header; byte > 0; byte--)
		value = (value << 8) | block[byte - 1U];
	value >>= 4;
	size = (size_t)(value & (((uint64_t)1 << bits) - 1U));
	packed = (size_t)(value >> bits);

	/* Neither may pass the block. */
	if (size > limit)
		return ZSTD_error_corruption_detected;
	if (packed > length - header)
		return ZSTD_error_corruption_detected;
	at = block + header;
	left = packed;

	/* A new tree, or the tree of the last block that had one. */
	if (type == 2U) {
		error = zstd_huffman_tree(tables, at, left, &tree);
		if (error != 0)
			return error;
		at += tree;
		left -= tree;
	} else if (tables->literal_log == 0) {
		return ZSTD_error_corruption_detected;
	}

	*count = size;
	*used = header + packed;
	out = tables->literals;

	/* The first form is a single stream. */
	if (format == 0) {
		error = zstd_huffman_stream(tables, at, left, out, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* Else the lengths of the first three streams, in 2 bytes each. */
	if (left < 6U)
		return ZSTD_error_corruption_detected;
	for (stream = 0; stream < 3U; stream++)
		streams[stream] = zstd_le(at + stream * 2U, 2U);
	at += 6;
	left -= 6;
	if (streams[0] + streams[1] + streams[2] > left)
		return ZSTD_error_corruption_detected;

	/* Each of the first three makes a quarter, rounded up; the last makes the rest. */
	quarter = (size + 3U) / 4U;
	if (quarter * 3U > size)
		return ZSTD_error_corruption_detected;
	for (stream = 0; stream < 3U; stream++) {
		error = zstd_huffman_stream(tables, at, streams[stream], out, quarter);
		if (error != 0)
			return error;
		at += streams[stream];
		left -= streams[stream];
		out += quarter;
	}

	/* The fourth has the bytes that are left. */
	error = zstd_huffman_stream(tables, at, left, out, size - quarter * 3U);
	if (error != 0)
		return error;

	/* Succeeded: the literals. */
	return 0;
}
