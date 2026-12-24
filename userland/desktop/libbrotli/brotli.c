/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Brotli decoder: a whole stream of RFC 7932 decoded into a buffer the
 * caller holds.  The buffer is also the history the stream's backward
 * references read, so no window of its own is kept.  The prefix codes are
 * decoded with a table indexed by their first bits, and a code longer than the
 * table is finished one bit at a time along the canonical code (RFC 3.2).
 *
 * Every number read from the stream is checked before it is used as an index
 * or a length, and every failure is EINVAL (an allocation that fails is
 * ENOMEM): the data comes from the network.
 */

#include "brotli.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most symbols of any alphabet: the insert-and-copy lengths. */
#define BROTLI_ALPHABET_MAX		704U

/* The most symbols of a block type code (256 types and two special symbols). */
#define BROTLI_TYPE_ALPHABET_MAX	258U

/* The symbols of a block count code. */
#define BROTLI_COUNT_ALPHABET		26U

/* The symbols of the prefix code the code lengths are written in. */
#define BROTLI_LENGTH_ALPHABET		18U

/* The most symbols of a context map's code: 256 trees and 16 run lengths. */
#define BROTLI_MAP_ALPHABET_MAX		272U

/* The longest code of a prefix code (RFC 3.5). */
#define BROTLI_CODE_LENGTH_MAX		15U

/* The bits of a code that a prefix code's table is indexed by. */
#define BROTLI_TABLE_BITS		8U

/* The three categories of block types: literals, insert-and-copy lengths and distances. */
#define BROTLI_BLOCK_LITERAL		0U
#define BROTLI_BLOCK_INSERT		1U
#define BROTLI_BLOCK_DISTANCE		2U

/* The sum a complete prefix code's lengths make: 32 for the code length code, 32768 for the others. */
#define BROTLI_SPACE_LENGTH_CODE	32
#define BROTLI_SPACE_CODE		32768

/*
 * The bits of the input, taken from the least significant bit of each byte
 * (RFC 1.5.1).  Reading past the end of the input yields zeros and sets
 * overrun, which the callers look at before they trust what they read.
 */
struct brotli_bits {
	const unsigned char *in;
	size_t size;
	size_t pos;
	uint64_t acc;
	unsigned count;
	int overrun;
};

/*
 * A canonical prefix code ready to decode with.  count[n] is how many symbols
 * have a code of n bits, and symbols lists the symbols ordered by length and,
 * within one length, by value, which is the order their codes are assigned in.
 * A code of a single symbol takes no bits (is_single).
 *
 * table is indexed by the next BROTLI_TABLE_BITS bits of the input, the first
 * bit read being the least significant.  An entry holds the symbol shifted up
 * by four and the length of its code below, or zero when the code is longer
 * than the table.  A longer code goes on from long_first, the first code of
 * BROTLI_TABLE_BITS + 1 bits, and long_index, where its symbols start.
 */
struct brotli_code {
	uint16_t count[16];
	uint16_t *symbols;
	unsigned single;
	int is_single;
	int long_first;
	int long_index;
	uint16_t table[1U << BROTLI_TABLE_BITS];
};

/*
 * One category of block types (literals, insert-and-copy lengths or
 * distances) with its position in the sequence of blocks.  A category with
 * one type never switches.
 */
struct brotli_block {
	unsigned types;
	unsigned type;
	unsigned previous_type;
	uint32_t remaining;
	struct brotli_code type_code;
	struct brotli_code count_code;
	uint16_t type_symbols[BROTLI_TYPE_ALPHABET_MAX];
	uint16_t count_symbols[BROTLI_COUNT_ALPHABET];
};

/*
 * Everything one decoding holds: the input, the output and how far it has
 * come, the last distances, the block categories of the meta-block being
 * decoded, its context maps and its prefix codes.  It lives from the start of
 * brotli_decode to its end; the prefix codes (literal_codes, insert_codes,
 * distance_codes and the pool their symbols are in) live for one meta-block.
 */
struct brotli_state {
	struct brotli_bits bits;
	unsigned char *out;
	size_t out_size;
	size_t out_pos;
	size_t window;
	size_t ring[4];
	struct brotli_block block[3];
	unsigned npostfix;
	unsigned ndirect;
	unsigned literal_trees;
	unsigned distance_trees;
	unsigned char context_mode[256];
	unsigned char literal_map[64 * 256];
	unsigned char distance_map[4 * 256];
	struct brotli_code *literal_codes;
	struct brotli_code *insert_codes;
	struct brotli_code *distance_codes;
	uint16_t *pool;
	size_t pool_used;
	struct brotli_code map_code;
	uint16_t map_symbols[BROTLI_MAP_ALPHABET_MAX];
	struct brotli_code length_code;
	uint16_t length_symbols[BROTLI_LENGTH_ALPHABET];
	unsigned char lengths[BROTLI_ALPHABET_MAX];
};

/*
 * The order the code lengths of the code length alphabet are written in
 * (RFC 3.5).
 */
static const unsigned char brotli_length_order[BROTLI_LENGTH_ALPHABET] = {
	1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

/* How many extra bits follow a block count code (RFC 6). */
static const unsigned char brotli_count_extra[BROTLI_COUNT_ALPHABET] = {
	2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 24
};

/* The smallest block count each block count code stands for (RFC 6). */
static const uint32_t brotli_count_base[BROTLI_COUNT_ALPHABET] = {
	1, 5, 9, 13, 17, 25, 33, 41, 49, 65, 81, 97, 113, 145, 177, 209, 241, 305, 369, 497, 753, 1265, 2289, 4337,
	8433, 16625
};

/* How many extra bits follow an insert length code (RFC 5). */
static const unsigned char brotli_insert_extra[24] = {
	0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24
};

/* The smallest insert length each insert length code stands for (RFC 5). */
static const uint32_t brotli_insert_base[24] = {
	0, 1, 2, 3, 4, 5, 6, 8, 10, 14, 18, 26, 34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210, 22594
};

/* How many extra bits follow a copy length code (RFC 5). */
static const unsigned char brotli_copy_extra[24] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24
};

/* The smallest copy length each copy length code stands for (RFC 5). */
static const uint32_t brotli_copy_base[24] = {
	2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 18, 22, 30, 38, 54, 70, 102, 134, 198, 326, 582, 1094, 2118
};

/*
 * Where an insert-and-copy length code puts the insert length code: each
 * cell of 64 codes (RFC 5) has the first insert code of its range of eight.
 * The first two cells also stand for a distance of zero.
 */
static const unsigned char brotli_cell_insert[11] = {
	0, 0, 0, 0, 8, 8, 0, 16, 8, 16, 16
};

/* The same for the first copy code of the cell's range of eight. */
static const unsigned char brotli_cell_copy[11] = {
	0, 8, 0, 8, 0, 8, 16, 0, 16, 8, 16
};

static void brotli_bits_init(struct brotli_bits *bits, const unsigned char *in, size_t size);
static uint32_t brotli_bits_read(struct brotli_bits *bits, unsigned count);
static size_t brotli_bits_consumed(const struct brotli_bits *bits);
static int brotli_bits_align(struct brotli_bits *bits);
static void brotli_bits_take(struct brotli_bits *bits, unsigned char *destination, size_t length);
static int brotli_code_build(struct brotli_code *code, const unsigned char *lengths, unsigned alphabet, uint16_t *storage);
static int brotli_read_symbol(struct brotli_bits *bits, const struct brotli_code *code);
static unsigned brotli_alphabet_bits(unsigned alphabet);
static int brotli_read_simple_code(struct brotli_state *state, struct brotli_code *code, unsigned alphabet, uint16_t *storage);
static int brotli_read_length_code(struct brotli_state *state, unsigned skipped);
static int brotli_read_complex_code(struct brotli_state *state, unsigned skipped, struct brotli_code *code, unsigned alphabet, uint16_t *storage);
static int brotli_read_code(struct brotli_state *state, struct brotli_code *code, unsigned alphabet, uint16_t *storage);
static unsigned brotli_read_number(struct brotli_bits *bits);
static unsigned brotli_read_window_bits(struct brotli_bits *bits);
static int brotli_read_block_count(struct brotli_bits *bits, const struct brotli_code *code, uint32_t *count);
static int brotli_read_block_header(struct brotli_state *state, unsigned category);
static int brotli_block_switch(struct brotli_bits *bits, struct brotli_block *block);
static int brotli_read_context_map(struct brotli_state *state, unsigned trees, size_t size, unsigned char *map);
static int brotli_read_distance(struct brotli_state *state, unsigned symbol, size_t *distance);
static int brotli_copy_word(struct brotli_state *state, unsigned length, size_t word_id, size_t room);
static void brotli_ferment(unsigned char *word, size_t length, int whole);
static int brotli_decode_commands(struct brotli_state *state, size_t length);
static int brotli_read_prefix_codes(struct brotli_state *state);
static int brotli_compressed_block(struct brotli_state *state, size_t length);
static int brotli_skip_metadata(struct brotli_state *state);
static int brotli_stream(struct brotli_state *state);

/*
 * Decodes a whole Brotli stream into out.
 *
 * The stream's pieces (meta-blocks) are decoded one after another until the
 * last one.  The bytes after the stream in in are left alone, and *in_used
 * says where they start.
 */
int
brotli_decode(
	const unsigned char *in,
	size_t in_size,
	unsigned char *out,
	size_t out_size,
	size_t *out_length,
	size_t *in_used)
{
	struct brotli_state *state;
	size_t consumed;
	int error;

	/* Gets the decoder's tables. */
	state = malloc(sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Starts with the first byte of the input and an empty output. */
	memset(state, 0, sizeof(*state));
	brotli_bits_init(&state->bits, in, in_size);
	state->out = out;
	state->out_size = out_size;

	/*
	 * The ring of the last four distances starts as 4, 11, 15, 16 (the last
	 * first), and keeps its values from one meta-block to the next (RFC 4).
	 */
	state->ring[0] = 4;
	state->ring[1] = 11;
	state->ring[2] = 15;
	state->ring[3] = 16;

	/* Decodes the stream. */
	error = brotli_stream(state);

	/* Reports how much was written and read when the stream was good. */
	if (error == 0) {
		/* The bytes of the input the stream took are the whole bytes the bit reader has taken from it. */
		consumed = state->bits.pos - (state->bits.count >> 3);
		*out_length = state->out_pos;
		*in_used = consumed;
	}

	/* Gives the tables back. */
	free(state->literal_codes);
	free(state->pool);
	free(state);

	/* Reports whether the stream was decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the stream is in out. */
	return 0;
}

/*
 * Points a bit reader at the start of the input.
 */
static void
brotli_bits_init(
	struct brotli_bits *bits,
	const unsigned char *in,
	size_t size)
{
	bits->in = in;
	bits->size = size;
	bits->pos = 0;
	bits->acc = 0;
	bits->count = 0;
	bits->overrun = 0;
}

/*
 * Reads a number of bits (up to 32) as an integer, the first bit read being
 * the least significant.  Past the end of the input it sets overrun and
 * gives zero.
 */
static uint32_t
brotli_bits_read(
	struct brotli_bits *bits,
	unsigned count)
{
	uint32_t value;

	/* Reads nothing when nothing is asked for. */
	if (count == 0)
		return 0;

	/* Fills the accumulator with whole bytes while there is room for one. */
	while (bits->count <= 56U && bits->pos < bits->size) {
		bits->acc |= (uint64_t)bits->in[bits->pos] << bits->count;
		bits->pos++;
		bits->count += 8U;
	}

	/* Reports the end of the input: what was asked for is not there. */
	if (bits->count < count) {
		bits->overrun = 1;
		bits->acc = 0;
		bits->count = 0;
		return 0;
	}

	/* Takes the bits from the bottom of the accumulator. */
	value = (uint32_t)(bits->acc & (((uint64_t)1 << count) - 1U));
	bits->acc >>= count;
	bits->count -= count;

	/* Succeeded: the bits as an integer. */
	return value;
}

/*
 * Tells how many bits of the input have been consumed.
 */
static size_t
brotli_bits_consumed(
	const struct brotli_bits *bits)
{
	size_t consumed;

	/* The bytes taken into the accumulator, less the bits still in it. */
	consumed = bits->pos * 8U - bits->count;

	/* Succeeded: the position in bits. */
	return consumed;
}

/*
 * Skips the bits up to the next byte boundary.  Returns 0 when they are all
 * zeros, as the format requires, and EINVAL when one is not or the input
 * ended.
 */
static int
brotli_bits_align(
	struct brotli_bits *bits)
{
	unsigned rest;
	uint32_t padding;

	/* Reads the bits of the byte that is partly used. */
	rest = bits->count & 7U;
	padding = brotli_bits_read(bits, rest);

	/* Refuses a stream that ended, or whose padding is not zero. */
	if (bits->overrun != 0)
		return EINVAL;
	if (padding != 0)
		return EINVAL;

	/* Succeeded: the reader is on a byte boundary. */
	return 0;
}

/*
 * Takes whole bytes from a reader that is on a byte boundary: they are
 * copied to the destination, or dropped when it is NULL.  Past the end of
 * the input it sets overrun.
 */
static void
brotli_bits_take(
	struct brotli_bits *bits,
	unsigned char *destination,
	size_t length)
{
	/* Takes the bytes the accumulator still holds first. */
	while (length > 0 && bits->count >= 8U) {
		if (destination != NULL) {
			*destination = (unsigned char)(bits->acc & 0xffU);
			destination++;
		}
		bits->acc >>= 8;
		bits->count -= 8U;
		length--;
	}

	/* Takes the rest straight from the input. */
	if (length > 0) {
		if (bits->size - bits->pos < length) {
			bits->overrun = 1;
			return;
		}
		if (destination != NULL)
			memcpy(destination, bits->in + bits->pos, length);
		bits->pos += length;
	}
}

/*
 * brotli_code_build() and brotli_read_symbol() below, with struct brotli_code,
 * are an altered version of construct(), decode() and struct huffman of
 * contrib/puff/puff.c 2.3, distributed with zlib 1.3.1.  They are not the
 * original software: they are changed for Brotli's prefix codes, for this
 * decoder's reading of bits, and with a table indexed by the first bits of a
 * code.  The notice of the original:
 *
 * Copyright (C) 2002-2013 Mark Adler, all rights reserved
 * version 2.3, 21 Jan 2013
 *
 * This software is provided 'as-is', without any express or implied
 * warranty.  In no event will the author be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 *
 * Mark Adler    madler@alumni.caltech.edu
 */

/*
 * Builds a prefix code from the length of the code of each symbol (0 for a
 * symbol with none): the symbols are listed by length and value in storage.
 * Altered from puff.c; see the notice above.
 */
static int
brotli_code_build(
	struct brotli_code *code,
	const unsigned char *lengths,
	unsigned alphabet,
	uint16_t *storage)
{
	unsigned offsets[17];
	unsigned symbol;
	unsigned length;
	unsigned first;
	unsigned index;
	unsigned reversed;
	unsigned bit;
	unsigned slot;
	unsigned n;

	/* Starts with no symbol of any length. */
	memset(code, 0, sizeof(*code));
	code->symbols = storage;

	/* Counts the symbols of each length. */
	for (symbol = 0; symbol < alphabet; symbol++) {
		if (lengths[symbol] != 0)
			code->count[lengths[symbol]]++;
	}

	/* Works out where the symbols of each length start in the list. */
	offsets[1] = 0;
	for (length = 1; length < 16U; length++)
		offsets[length + 1] = offsets[length] + code->count[length];

	/* Lists the symbols, the smaller values first within a length. */
	for (symbol = 0; symbol < alphabet; symbol++) {
		length = lengths[symbol];
		if (length != 0) {
			storage[offsets[length]] = (uint16_t)symbol;
			offsets[length]++;
		}
	}

	/*
	 * Fills the table with the codes that fit it: a code of n bits takes every
	 * entry whose low n bits are the code read in the order of the input.  A
	 * code past the last of its length (lengths that overfill the space, which
	 * the callers refuse) is left out, as the walk bit by bit never finds it.
	 */
	first = 0;
	index = 0;
	for (length = 1; length <= BROTLI_TABLE_BITS; length++) {
		for (n = 0; n < code->count[length]; n++) {
			if (first + n >= (1U << length))
				break;
			reversed = 0;
			for (bit = 0; bit < length; bit++)
				reversed |= (((first + n) >> bit) & 1U) << (length - 1U - bit);
			for (slot = reversed; slot < (1U << BROTLI_TABLE_BITS); slot += 1U << length)
				code->table[slot] = (uint16_t)((storage[index + n] << 4) | length);
		}
		index += code->count[length];
		first = (first + code->count[length]) << 1;
	}
	code->long_first = (int)first;
	code->long_index = (int)index;

	/* Succeeded: the code is ready to decode with. */
	return 0;
}

/*
 * Decodes one symbol: a code that fits the table is looked up by the next
 * bits, and a longer one is read on bit by bit, the code being found by
 * counting along the symbols of each length.  Returns the symbol, or -1 for
 * the end of the input or a code no symbol has.  Altered from puff.c; see the
 * notice above brotli_code_build().
 */
static int
brotli_read_symbol(
	struct brotli_bits *bits,
	const struct brotli_code *code)
{
	unsigned length;
	unsigned entry;
	int value;
	int first;
	int index;
	int number;

	/* Takes no bits for a code of one symbol. */
	if (code->is_single != 0)
		return (int)code->single;

	/* Fills the accumulator once, so that the loop below needs not. */
	while (bits->count <= 56U && bits->pos < bits->size) {
		bits->acc |= (uint64_t)bits->in[bits->pos] << bits->count;
		bits->pos++;
		bits->count += 8U;
	}

	/* Looks the code up when the accumulator holds the bits the table is indexed by. */
	value = 0;
	first = 0;
	index = 0;
	length = 1;
	if (bits->count >= BROTLI_TABLE_BITS) {
		entry = code->table[bits->acc & ((1U << BROTLI_TABLE_BITS) - 1U)];
		if (entry != 0) {
			bits->acc >>= entry & 15U;
			bits->count -= entry & 15U;
			return (int)(entry >> 4);
		}

		/* A longer code: its first bits are no code, so they are taken as they are, and the walk goes on after them. */
		for (length = 1; length <= BROTLI_TABLE_BITS; length++) {
			value = (value << 1) | (int)(bits->acc & 1U);
			bits->acc >>= 1;
		}
		bits->count -= BROTLI_TABLE_BITS;
		first = code->long_first;
		index = code->long_index;
	}

	/* Walks the lengths from 1 bit up, tracking the first code of each length. */
	for (; length <= BROTLI_CODE_LENGTH_MAX; length++) {
		/* Takes the next bit of the code, as the less significant end of the value so far. */
		if (bits->count == 0) {
			bits->overrun = 1;
			return -1;
		}
		value = (value << 1) | (int)(bits->acc & 1U);
		bits->acc >>= 1;
		bits->count--;

		/* Finishes when the value is one of the codes of this length. */
		number = (int)code->count[length];
		if (value - number < first)
			return (int)code->symbols[index + (value - first)];

		/* Moves on to the codes of the next length. */
		index += number;
		first += number;
		first <<= 1;
	}

	/* Refuses a code no symbol has. */
	return -1;
}

/*
 * Gives the number of bits a symbol of an alphabet is written in when the
 * alphabet is a simple code's (RFC 3.4): the fewest that hold its largest.
 */
static unsigned
brotli_alphabet_bits(
	unsigned alphabet)
{
	unsigned count;
	unsigned largest;

	/* Counts the bits of the largest symbol's value. */
	count = 0;
	largest = alphabet - 1U;
	while (largest != 0) {
		count++;
		largest >>= 1;
	}

	/* Succeeded: the number of bits. */
	return count;
}

/*
 * Reads a simple prefix code (RFC 3.4): up to four symbols written out, whose
 * code lengths follow from how many there are.
 */
static int
brotli_read_simple_code(
	struct brotli_state *state,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *storage)
{
	static const unsigned char lengths_two[2] = { 1, 1 };
	static const unsigned char lengths_three[3] = { 1, 2, 2 };
	static const unsigned char lengths_four_flat[4] = { 2, 2, 2, 2 };
	static const unsigned char lengths_four_deep[4] = { 1, 2, 3, 3 };
	const unsigned char *shape;
	unsigned symbols[4];
	unsigned count;
	unsigned bits_each;
	unsigned select;
	unsigned i;
	unsigned j;
	int error;

	/* Reads how many symbols there are and the symbols themselves. */
	count = brotli_bits_read(&state->bits, 2) + 1U;
	bits_each = brotli_alphabet_bits(alphabet);
	for (i = 0; i < count; i++) {
		symbols[i] = brotli_bits_read(&state->bits, bits_each);

		/* Refuses a symbol the alphabet does not have. */
		if (symbols[i] >= alphabet)
			return EINVAL;

		/* Refuses a symbol written twice. */
		for (j = 0; j < i; j++) {
			if (symbols[j] == symbols[i])
				return EINVAL;
		}
	}

	/* Reads which shape four symbols' lengths have. */
	select = 0;
	if (count == 4U)
		select = brotli_bits_read(&state->bits, 1);

	/* Refuses a code that ran out of input. */
	if (state->bits.overrun != 0)
		return EINVAL;

	/* A single symbol is a code of no bits. */
	if (count == 1U) {
		memset(code, 0, sizeof(*code));
		code->symbols = storage;
		code->is_single = 1;
		code->single = symbols[0];
		return 0;
	}

	/* Takes the lengths the number of symbols calls for. */
	if (count == 2U) {
		shape = lengths_two;
	} else if (count == 3U) {
		shape = lengths_three;
	} else if (select == 0) {
		shape = lengths_four_flat;
	} else {
		shape = lengths_four_deep;
	}

	/* Gives each symbol its length and builds the code from them. */
	memset(state->lengths, 0, alphabet);
	for (i = 0; i < count; i++)
		state->lengths[symbols[i]] = shape[i];
	error = brotli_code_build(code, state->lengths, alphabet, storage);
	if (error != 0)
		return error;

	/* Succeeded: the code is built. */
	return 0;
}

/*
 * brotli_read_length_code() and brotli_read_complex_code() below follow
 * ReadCodeLengthCodeLengths(), ProcessSingleCodeLength() and
 * ProcessRepeatedCodeLength() of c/dec/decode.c of Brotli 1.1.0, changed for
 * this decoder's reading of bits and its table of code lengths.  The notice
 * of the original:
 *
 * Copyright (c) 2009, 2010, 2013-2016 by the Brotli Authors.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

/*
 * Reads the code that the code lengths of a complex prefix code are written
 * in (RFC 3.5): the length of the code of each of the 18 symbols, in the
 * fixed order, with the first few left out.  Leaves the result in
 * state->length_code.
 */
static int
brotli_read_length_code(
	struct brotli_state *state,
	unsigned skipped)
{
	unsigned char lengths[BROTLI_LENGTH_ALPHABET];
	unsigned i;
	unsigned length;
	unsigned bit;
	unsigned used;
	unsigned only;
	int space;
	int error;

	/* Starts with every symbol unused. */
	memset(lengths, 0, sizeof(lengths));

	/* Reads the lengths until the codes fill the space (a sum of 32). */
	space = BROTLI_SPACE_LENGTH_CODE;
	used = 0;
	only = 0;
	for (i = skipped; i < BROTLI_LENGTH_ALPHABET && space > 0; i++) {
		/* Reads one length in its own variable-length code: 00, 0111, 011, 10, 01, 1111 for 0 to 5. */
		length = brotli_bits_read(&state->bits, 2);
		if (length == 0) {
			length = 0;
		} else if (length == 1U) {
			length = 4;
		} else if (length == 2U) {
			length = 3;
		} else {
			bit = brotli_bits_read(&state->bits, 1);
			if (bit == 0) {
				length = 2;
			} else {
				bit = brotli_bits_read(&state->bits, 1);
				if (bit == 0) {
					length = 1;
				} else {
					length = 5;
				}
			}
		}

		/* Counts the symbol when it has a code, and the space its code takes. */
		lengths[brotli_length_order[i]] = (unsigned char)length;
		if (length != 0) {
			space -= BROTLI_SPACE_LENGTH_CODE >> length;
			used++;
			only = brotli_length_order[i];
		}
	}

	/* Refuses an input that ended. */
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Refuses codes that do not fill the space, unless there is only one symbol. */
	if (used != 1U && space != 0)
		return EINVAL;

	/* Builds the code, which takes no bits when it has one symbol. */
	error = brotli_code_build(&state->length_code, lengths, BROTLI_LENGTH_ALPHABET, state->length_symbols);
	if (error != 0)
		return error;
	if (used == 1U) {
		state->length_code.is_single = 1;
		state->length_code.single = only;
	}

	/* Succeeded: the code of the code lengths is ready. */
	return 0;
}

/*
 * Reads a complex prefix code (RFC 3.5): the code length code, then the
 * length of the code of each symbol of the alphabet, written with it and with
 * repeats of the last length (symbol 16) or of zero (symbol 17).
 */
static int
brotli_read_complex_code(
	struct brotli_state *state,
	unsigned skipped,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *storage)
{
	unsigned symbol;
	unsigned previous;
	unsigned repeat;
	unsigned repeat_symbol;
	unsigned old_repeat;
	unsigned extra;
	unsigned delta;
	unsigned fill;
	unsigned new_length;
	int space;
	int length_symbol;
	int error;

	/* Reads the code the lengths are written in. */
	error = brotli_read_length_code(state, skipped);
	if (error != 0)
		return error;

	/* Reads the lengths, starting from the first symbol, with 8 as the last length there has been. */
	memset(state->lengths, 0, alphabet);
	symbol = 0;
	previous = 8;
	repeat = 0;
	repeat_symbol = 0;
	space = BROTLI_SPACE_CODE;
	while (symbol < alphabet && space > 0) {
		/* Reads the next symbol of the code length code. */
		length_symbol = brotli_read_symbol(&state->bits, &state->length_code);
		if (length_symbol < 0)
			return EINVAL;

		/* A length from 0 to 15 is that symbol's, and ends any run of repeats. */
		if (length_symbol < 16) {
			state->lengths[symbol] = (unsigned char)length_symbol;
			symbol++;
			repeat = 0;
			repeat_symbol = 0;
			if (length_symbol != 0) {
				previous = (unsigned)length_symbol;
				space -= BROTLI_SPACE_CODE >> length_symbol;
			}
			continue;
		}

		/*
		 * Symbol 16 repeats the last length (3 to 6 times, 2 extra bits) and
		 * 17 repeats zero (3 to 10 times, 3 extra bits).  The same symbol
		 * straight after itself makes the repeat count bigger instead of
		 * starting a new one (RFC 3.5).
		 */
		extra = 3;
		new_length = 0;
		if (length_symbol == 16) {
			extra = 2;
			new_length = previous;
		}
		if (repeat_symbol != (unsigned)length_symbol) {
			repeat = 0;
			repeat_symbol = (unsigned)length_symbol;
		}
		old_repeat = repeat;
		if (repeat > 0)
			repeat = (repeat - 2U) << extra;
		repeat += brotli_bits_read(&state->bits, extra) + 3U;
		delta = repeat - old_repeat;

		/* Refuses a repeat that goes past the alphabet. */
		if (symbol + delta > alphabet)
			return EINVAL;

		/* Writes the repeated length over the next symbols. */
		for (fill = 0; fill < delta; fill++)
			state->lengths[symbol + fill] = (unsigned char)new_length;
		symbol += delta;
		if (new_length != 0)
			space -= (int)(delta << (15U - new_length));

		/* Refuses an input that ended in the middle of it. */
		if (state->bits.overrun != 0)
			return EINVAL;
	}

	/* Refuses an input that ended, and codes that do not fill the space exactly. */
	if (state->bits.overrun != 0)
		return EINVAL;
	if (space != 0)
		return EINVAL;

	/* Builds the code from the lengths. */
	error = brotli_code_build(code, state->lengths, alphabet, storage);
	if (error != 0)
		return error;

	/* Succeeded: the code is built. */
	return 0;
}

/*
 * Reads a prefix code over an alphabet, simple or complex as its first two
 * bits say (RFC 3.4, 3.5).  The code's symbols are listed in storage, which
 * holds the alphabet's size.
 */
static int
brotli_read_code(
	struct brotli_state *state,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *storage)
{
	unsigned selector;
	int error;

	/* Reads which kind of code follows. */
	selector = brotli_bits_read(&state->bits, 2);
	if (state->bits.overrun != 0)
		return EINVAL;

	/* A 1 in the selector is a simple code, and 0, 2 or 3 is a complex code that skips that many lengths. */
	if (selector == 1U) {
		error = brotli_read_simple_code(state, code, alphabet, storage);
	} else {
		error = brotli_read_complex_code(state, selector, code, alphabet, storage);
	}

	/* Reports whether the code was read. */
	if (error != 0)
		return error;

	/* Succeeded: the code is ready. */
	return 0;
}

/*
 * Reads a number from 1 to 256 in the variable-length code the numbers of
 * block types and trees are written in (RFC 9.2).
 */
static unsigned
brotli_read_number(
	struct brotli_bits *bits)
{
	unsigned bit;
	unsigned width;
	unsigned value;

	/* A 0 bit is the number 1. */
	bit = brotli_bits_read(bits, 1);
	if (bit == 0)
		return 1;

	/* Three bits give the width of the rest: 0 is the number 2. */
	width = brotli_bits_read(bits, 3);
	if (width == 0)
		return 2;

	/* The rest has that many bits, on top of a leading 1. */
	value = brotli_bits_read(bits, width);

	/* Succeeded: the number, one more than what was written. */
	return value + (1U << width) + 1U;
}

/*
 * Reads the window size from the start of the stream (RFC 9.1) and returns
 * the number of bits of it (10 to 24), or 0 for a size the format does not
 * have.
 */
static unsigned
brotli_read_window_bits(
	struct brotli_bits *bits)
{
	unsigned bit;
	unsigned width;
	unsigned extra;

	/* A 0 bit is 16. */
	bit = brotli_bits_read(bits, 1);
	if (bit == 0)
		return 16;

	/* A nonzero 3-bit number is 17 more than itself. */
	width = brotli_bits_read(bits, 3);
	if (width != 0)
		return 17U + width;

	/* A zero is followed by another number: 0 is 17, 1 is not allowed, the rest are 8 more than themselves. */
	extra = brotli_bits_read(bits, 3);
	if (extra == 0)
		return 17;
	if (extra == 1U)
		return 0;

	/* Succeeded: the number of bits. */
	return 8U + extra;
}

/*
 * Reads a block count with the block count code: a symbol and its extra
 * bits (RFC 6).
 */
static int
brotli_read_block_count(
	struct brotli_bits *bits,
	const struct brotli_code *code,
	uint32_t *count)
{
	int symbol;
	uint32_t extra;

	/* Reads the symbol, which names a range of counts. */
	symbol = brotli_read_symbol(bits, code);
	if (symbol < 0)
		return EINVAL;

	/* Reads where in the range the count is. */
	extra = brotli_bits_read(bits, brotli_count_extra[symbol]);
	if (bits->overrun != 0)
		return EINVAL;

	/* Succeeded: the count. */
	*count = brotli_count_base[symbol] + extra;
	return 0;
}

/*
 * Reads the part of a meta-block header that is about one category of block
 * types (RFC 9.2): the number of types and, when there is more than one, the
 * codes of the switches and the length of the first block.
 */
static int
brotli_read_block_header(
	struct brotli_state *state,
	unsigned category)
{
	struct brotli_block *block;
	int error;

	/* Reads the number of types, and starts with type 0 and 1 as the type before it. */
	block = &state->block[category];
	block->types = brotli_read_number(&state->bits);
	block->type = 0;
	block->previous_type = 1;
	block->remaining = 0;

	/* A category of one type never switches. */
	if (block->types < 2U)
		return 0;

	/* Reads the code the new types are written in, and the code of the block counts. */
	error = brotli_read_code(state, &block->type_code, block->types + 2U, block->type_symbols);
	if (error != 0)
		return error;
	error = brotli_read_code(state, &block->count_code, BROTLI_COUNT_ALPHABET, block->count_symbols);
	if (error != 0)
		return error;

	/* Reads the length of the first block. */
	error = brotli_read_block_count(&state->bits, &block->count_code, &block->remaining);
	if (error != 0)
		return error;

	/* Succeeded: the category is ready for its first block. */
	return 0;
}

/*
 * Starts the next block of a category: reads its type (0 is the type before
 * the current one, 1 is the current one plus one, and the rest are the types
 * from 0 on) and its length (RFC 6).
 */
static int
brotli_block_switch(
	struct brotli_bits *bits,
	struct brotli_block *block)
{
	unsigned next;
	int symbol;
	int error;

	/* Reads which type the new block has. */
	symbol = brotli_read_symbol(bits, &block->type_code);
	if (symbol < 0)
		return EINVAL;

	/* Works out the type from the symbol. */
	if (symbol == 0) {
		next = block->previous_type;
	} else if (symbol == 1) {
		next = block->type + 1U;
		if (next == block->types)
			next = 0;
	} else {
		next = (unsigned)symbol - 2U;
	}
	block->previous_type = block->type;
	block->type = next;

	/* Reads how long the new block is. */
	error = brotli_read_block_count(bits, &block->count_code, &block->remaining);
	if (error != 0)
		return error;

	/* Succeeded: the block has begun. */
	return 0;
}

/*
 * Reads a context map (RFC 7.3): a prefix code over the values and the runs
 * of zeros, the values written with it, and the inverse move-to-front
 * transform when the stream asks for it.
 */
static int
brotli_read_context_map(
	struct brotli_state *state,
	unsigned trees,
	size_t size,
	unsigned char *map)
{
	unsigned char recent[256];
	unsigned run_max;
	unsigned flag;
	unsigned alphabet;
	unsigned run;
	unsigned index;
	unsigned char value;
	size_t i;
	size_t fill;
	int symbol;
	int error;

	/* Reads how many run lengths the code has: 0 for none, or 1 to 16. */
	run_max = 0;
	flag = brotli_bits_read(&state->bits, 1);
	if (flag != 0)
		run_max = brotli_bits_read(&state->bits, 4) + 1U;

	/* Reads the code of the values and runs. */
	alphabet = trees + run_max;
	error = brotli_read_code(state, &state->map_code, alphabet, state->map_symbols);
	if (error != 0)
		return error;

	/* Reads the values: a symbol is a value, or a run of zeros. */
	i = 0;
	while (i < size) {
		symbol = brotli_read_symbol(&state->bits, &state->map_code);
		if (symbol < 0)
			return EINVAL;

		/* A zero is one zero. */
		if (symbol == 0) {
			map[i] = 0;
			i++;
			continue;
		}

		/* A symbol up to the largest run is a run of zeros, as long as 2 to its power plus the bits that follow. */
		if ((unsigned)symbol <= run_max) {
			run = (1U << symbol) + brotli_bits_read(&state->bits, (unsigned)symbol);
			if (state->bits.overrun != 0)
				return EINVAL;

			/* Refuses a run that goes past the end of the map. */
			if (run > size - i)
				return EINVAL;

			for (fill = 0; fill < run; fill++)
				map[i + fill] = 0;
			i += run;
			continue;
		}

		/* The others are the values from 1 on. */
		map[i] = (unsigned char)((unsigned)symbol - run_max);
		i++;
	}

	/* Refuses an input that ended. */
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Reads whether the values are move-to-front positions. */
	flag = brotli_bits_read(&state->bits, 1);
	if (state->bits.overrun != 0)
		return EINVAL;

	/*
	 * Undoes the move-to-front transform: each value is a position in a list
	 * of the values last used.
	 *
	 * This loop is adapted from the code in RFC 7932, section 7.3, Copyright
	 * (c) 2016 IETF Trust and the persons identified as the document authors,
	 * under the BSD 2-Clause license in RFC7932-BSD-2-Clause beside this file.
	 */
	if (flag != 0) {
		for (index = 0; index < 256U; index++)
			recent[index] = (unsigned char)index;
		for (i = 0; i < size; i++) {
			index = map[i];
			value = recent[index];
			map[i] = value;
			while (index > 0) {
				recent[index] = recent[index - 1U];
				index--;
			}
			recent[0] = value;
		}
	}

	/* Succeeded: the map is read. */
	return 0;
}

/*
 * Turns a distance symbol into a distance, reading the extra bits it needs
 * (RFC 4): the first 16 symbols name one of the last four distances, plus or
 * minus a little; the next NDIRECT are the small distances themselves; the
 * rest are a range and a number in it.  A distance of zero or less is
 * EINVAL.
 */
static int
brotli_read_distance(
	struct brotli_state *state,
	unsigned symbol,
	size_t *distance)
{
	unsigned base;
	unsigned step;
	unsigned width;
	unsigned high;
	unsigned low;
	unsigned offset;
	uint32_t extra;
	int64_t value;

	/* The first 16 symbols are about the last distances. */
	if (symbol < 16U) {
		/* Symbols 0 to 3 are the last four distances as they are. */
		if (symbol < 4U) {
			*distance = state->ring[symbol];
			return 0;
		}

		/* The others are the last or the second to last, 1 to 3 more or less: 4, 5 are 1 less and 1 more, and so on. */
		if (symbol < 10U) {
			base = 0;
			step = symbol - 4U;
		} else {
			base = 1;
			step = symbol - 10U;
		}
		value = (int64_t)state->ring[base];
		if ((step & 1U) == 0) {
			value -= (int64_t)(step / 2U + 1U);
		} else {
			value += (int64_t)(step / 2U + 1U);
		}

		/* Refuses a distance of zero or less. */
		if (value <= 0)
			return EINVAL;

		/* Succeeded: the distance. */
		*distance = (size_t)value;
		return 0;
	}

	/* The next NDIRECT symbols are the distances 1 to NDIRECT. */
	if (symbol < 16U + state->ndirect) {
		*distance = (size_t)(symbol - 15U);
		return 0;
	}

	/* The rest have a range chosen by the symbol and the position in it by the extra bits. */
	offset = symbol - state->ndirect - 16U;
	width = 1U + (offset >> (state->npostfix + 1U));
	high = offset >> state->npostfix;
	low = offset & ((1U << state->npostfix) - 1U);
	extra = brotli_bits_read(&state->bits, width);
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Puts the range's start, the extra bits, the low bits of the symbol and the direct distances together. */
	value = (int64_t)(((2U + (high & 1U)) << width) - 4U);
	value = ((value + (int64_t)extra) << state->npostfix) + (int64_t)low + (int64_t)state->ndirect + 1;

	/* Succeeded: the distance. */
	*distance = (size_t)value;
	return 0;
}

/*
 * Turns a word of the static dictionary into bytes (RFC 8): the word and the
 * transformation come out of the word number, and prefix, changed word and
 * suffix are written to the output.  room is how many bytes the meta-block
 * has left.
 */
static int
brotli_copy_word(
	struct brotli_state *state,
	unsigned length,
	size_t word_id,
	size_t room)
{
	const struct brotli_transform *transform;
	const unsigned char *word;
	unsigned char *start;
	size_t index;
	size_t transform_id;
	size_t offset;
	size_t kept;
	size_t skipped;
	size_t total;
	unsigned bits;
	unsigned other;

	/* Refuses lengths the dictionary has no words of. */
	if (length < 4U || length > 24U)
		return EINVAL;
	bits = brotli_dictionary_bits[length];
	if (bits == 0)
		return EINVAL;

	/* Splits the word number into the word and the transformation. */
	index = word_id & (((size_t)1 << bits) - 1U);
	transform_id = word_id >> bits;
	if (transform_id >= 121U)
		return EINVAL;
	transform = &brotli_transforms[transform_id];

	/* Finds the word: the words of the shorter lengths come before it. */
	offset = 0;
	for (other = 4; other < length; other++)
		offset += (size_t)other << brotli_dictionary_bits[other];
	offset += index * length;
	word = brotli_dictionary + offset;

	/* Works out which part of the word the transformation keeps. */
	skipped = 0;
	kept = length;
	if (transform->kind >= 12U) {
		/* Omits the last bytes: all of the word when it is no longer than that. */
		if (length > (size_t)(transform->kind - 11U)) {
			kept = length - (transform->kind - 11U);
		} else {
			kept = 0;
		}
	} else if (transform->kind >= 3U) {
		/* Omits the first bytes: all of the word when it is no longer than that. */
		if (length > (size_t)(transform->kind - 2U)) {
			skipped = transform->kind - 2U;
			kept = length - skipped;
		} else {
			kept = 0;
		}
	}

	/* Refuses a result that does not fit what the meta-block and the output have left. */
	total = (size_t)transform->prefix_length + kept + transform->suffix_length;
	if (total > room)
		return EINVAL;

	/* Writes the prefix, the part of the word, and the suffix. */
	start = state->out + state->out_pos;
	memcpy(start, transform->prefix, transform->prefix_length);
	start += transform->prefix_length;
	memcpy(start, word + skipped, kept);
	if (transform->kind == 1U) {
		brotli_ferment(start, kept, 0);
	} else if (transform->kind == 2U) {
		brotli_ferment(start, kept, 1);
	}
	start += kept;
	memcpy(start, transform->suffix, transform->suffix_length);
	state->out_pos += total;

	/* Succeeded: the word is in the output. */
	return 0;
}

/*
 * Turns the first letter of a word, or every letter of it, to upper case
 * the way the format defines (RFC 8): a lower case ASCII letter is changed, and
 * the letter of a UTF-8 sequence is changed in the byte or two that follow its
 * first byte.
 *
 * It is adapted from the code in RFC 7932, section 8, Copyright (c) 2016 IETF
 * Trust and the persons identified as the document authors, under the BSD
 * 2-Clause license in RFC7932-BSD-2-Clause beside this file.
 */
static void
brotli_ferment(
	unsigned char *word,
	size_t length,
	int whole)
{
	size_t i;
	unsigned char lead;

	/* Goes over the letters of the word, one only unless the whole word is asked for. */
	i = 0;
	while (i < length) {
		lead = word[i];
		if (lead < 192U) {
			/* An ASCII letter. */
			if (lead >= 97U && lead <= 122U)
				word[i] = (unsigned char)(lead ^ 32U);
			i += 1U;
		} else if (lead < 224U) {
			/* A UTF-8 sequence of two bytes. */
			if (i + 1U < length)
				word[i + 1U] = (unsigned char)(word[i + 1U] ^ 32U);
			i += 2U;
		} else {
			/* A UTF-8 sequence of three bytes or more. */
			if (i + 2U < length)
				word[i + 2U] = (unsigned char)(word[i + 2U] ^ 5U);
			i += 3U;
		}

		/* Stops after the first letter when only that is asked for. */
		if (whole == 0)
			break;
	}
}

/*
 * Decodes the commands of one compressed meta-block (RFC 9.3): each is an
 * insert-and-copy length, that many literals, and a distance (explicit or
 * the last one), and ends the meta-block when its length is reached.
 */
static int
brotli_decode_commands(
	struct brotli_state *state,
	size_t length)
{
	struct brotli_block *literal_block;
	struct brotli_block *insert_block;
	struct brotli_block *distance_block;
	unsigned char *out;
	size_t end;
	size_t max_distance;
	size_t distance;
	size_t started;
	size_t position;
	size_t before;
	size_t source;
	size_t word_id;
	uint32_t insert_length;
	uint32_t copy_length;
	uint32_t i;
	unsigned cell;
	unsigned insert_code;
	unsigned copy_code;
	unsigned context;
	unsigned mode;
	unsigned previous;
	unsigned before_previous;
	unsigned tree;
	int symbol;
	int error;
	int push;

	/* The meta-block ends where its length takes it. */
	out = state->out;
	end = state->out_pos + length;
	literal_block = &state->block[BROTLI_BLOCK_LITERAL];
	insert_block = &state->block[BROTLI_BLOCK_INSERT];
	distance_block = &state->block[BROTLI_BLOCK_DISTANCE];

	/* Decodes commands until the meta-block's bytes are all there. */
	while (state->out_pos < end) {
		/* Remembers where the command starts, to see that it moves the stream on. */
		started = state->out_pos;
		before = brotli_bits_consumed(&state->bits);

		/* Starts a new block of insert-and-copy lengths when the last one is used up. */
		if (insert_block->types >= 2U) {
			if (insert_block->remaining == 0) {
				error = brotli_block_switch(&state->bits, insert_block);
				if (error != 0)
					return error;
			}
			insert_block->remaining--;
		}

		/* Reads the insert-and-copy length symbol. */
		symbol = brotli_read_symbol(&state->bits, &state->insert_codes[insert_block->type]);
		if (symbol < 0)
			return EINVAL;

		/* Splits it into an insert length code and a copy length code. */
		cell = (unsigned)symbol >> 6;
		insert_code = brotli_cell_insert[cell] + (((unsigned)symbol >> 3) & 7U);
		copy_code = brotli_cell_copy[cell] + ((unsigned)symbol & 7U);

		/* Reads the extra bits of the two lengths and works them out. */
		insert_length = brotli_insert_base[insert_code] + brotli_bits_read(&state->bits, brotli_insert_extra[insert_code]);
		copy_length = brotli_copy_base[copy_code] + brotli_bits_read(&state->bits, brotli_copy_extra[copy_code]);
		if (state->bits.overrun != 0)
			return EINVAL;

		/* Refuses an insert longer than the meta-block has left. */
		if (insert_length > end - state->out_pos)
			return EINVAL;

		/* Reads the literals, each with the code its two previous bytes and the block type pick. */
		for (i = 0; i < insert_length; i++) {
			/* Starts a new block of literals when the last one is used up. */
			if (literal_block->types >= 2U) {
				if (literal_block->remaining == 0) {
					error = brotli_block_switch(&state->bits, literal_block);
					if (error != 0)
						return error;
				}
				literal_block->remaining--;
			}

			/* Finds the context from the two bytes before this one, in the block type's context mode. */
			position = state->out_pos;
			previous = 0;
			before_previous = 0;
			if (position > 0)
				previous = out[position - 1U];
			if (position > 1U)
				before_previous = out[position - 2U];
			mode = state->context_mode[literal_block->type];
			if (mode == 0) {
				context = previous & 0x3fU;
			} else if (mode == 1U) {
				context = previous >> 2;
			} else if (mode == 2U) {
				context = brotli_context_lut[0][previous] | brotli_context_lut[1][before_previous];
			} else {
				context = (unsigned)(brotli_context_lut[2][previous] << 3) | brotli_context_lut[2][before_previous];
			}

			/* Reads the literal with the tree the context map names. */
			tree = state->literal_map[64U * literal_block->type + context];
			symbol = brotli_read_symbol(&state->bits, &state->literal_codes[tree]);
			if (symbol < 0)
				return EINVAL;
			out[position] = (unsigned char)symbol;
			state->out_pos++;
		}

		/* Ends the meta-block when the literals filled it: the copy length is then of no use. */
		if (state->out_pos == end)
			break;

		/* Reads the distance: the last one again, or one written with the code the copy length and the block type pick. */
		push = 1;
		if (cell < 2U) {
			distance = state->ring[0];
			push = 0;
		} else {
			/* Starts a new block of distances when the last one is used up. */
			if (distance_block->types >= 2U) {
				if (distance_block->remaining == 0) {
					error = brotli_block_switch(&state->bits, distance_block);
					if (error != 0)
						return error;
				}
				distance_block->remaining--;
			}

			/* Picks the tree by the copy length: 2, 3, 4, or more. */
			context = 3;
			if (copy_length < 5U)
				context = copy_length - 2U;
			tree = state->distance_map[4U * distance_block->type + context];

			/* Reads the distance symbol and works the distance out from it. */
			symbol = brotli_read_symbol(&state->bits, &state->distance_codes[tree]);
			if (symbol < 0)
				return EINVAL;
			error = brotli_read_distance(state, (unsigned)symbol, &distance);
			if (error != 0)
				return error;
			if (symbol == 0)
				push = 0;
		}

		/* The furthest back a reference may go is the window, or all of the output so far. */
		max_distance = state->window;
		if (state->out_pos < max_distance)
			max_distance = state->out_pos;

		/* A distance within reach copies from the output, the bytes it writes being readable at once. */
		if (distance <= max_distance) {
			/* Refuses a copy longer than the meta-block has left. */
			if (copy_length > end - state->out_pos)
				return EINVAL;

			source = state->out_pos - distance;
			if (distance >= copy_length) {
				memcpy(out + state->out_pos, out + source, copy_length);
			} else {
				for (i = 0; i < copy_length; i++)
					out[state->out_pos + i] = out[source + i];
			}
			state->out_pos += copy_length;
		} else {
			/* A distance beyond reach names a word of the static dictionary, and is not remembered. */
			push = 0;
			word_id = distance - max_distance - 1U;
			error = brotli_copy_word(state, copy_length, word_id, end - state->out_pos);
			if (error != 0)
				return error;
		}

		/* Remembers the distance among the last four. */
		if (push != 0) {
			state->ring[3] = state->ring[2];
			state->ring[2] = state->ring[1];
			state->ring[1] = state->ring[0];
			state->ring[0] = distance;
		}

		/*
		 * Refuses a command that read no bits and wrote no byte when nothing counts down between
		 * commands: it would be repeated for ever.  A block of insert-and-copy lengths or of distances
		 * that counts its commands makes such a command a step towards the next block switch, which
		 * does read bits.
		 */
		if (insert_block->types < 2U && distance_block->types < 2U &&
		    state->out_pos == started && brotli_bits_consumed(&state->bits) == before)
			return EINVAL;
		if (state->bits.overrun != 0)
			return EINVAL;
	}

	/* Succeeded: the meta-block's bytes are all in the output. */
	return 0;
}

/*
 * Reads the prefix codes of a meta-block: the literal codes, the insert-and-
 * copy length codes and the distance codes (RFC 9.2).  They are listed in a
 * pool of memory that lasts until the meta-block is done.
 */
static int
brotli_read_prefix_codes(
	struct brotli_state *state)
{
	size_t literal_count;
	size_t insert_count;
	size_t distance_count;
	size_t distance_alphabet;
	size_t pool_size;
	size_t i;
	int error;

	/* Works out how many codes of each kind there are, and how many symbols the pool needs. */
	literal_count = state->literal_trees;
	insert_count = state->block[BROTLI_BLOCK_INSERT].types;
	distance_count = state->distance_trees;
	distance_alphabet = 16U + (size_t)state->ndirect + ((size_t)48 << state->npostfix);
	pool_size = literal_count * 256U + insert_count * 704U + distance_count * distance_alphabet;

	/* Gets the array of codes and the pool their symbols are listed in. */
	state->literal_codes = malloc((literal_count + insert_count + distance_count) * sizeof(*state->literal_codes));
	if (state->literal_codes == NULL)
		return ENOMEM;
	state->insert_codes = state->literal_codes + literal_count;
	state->distance_codes = state->insert_codes + insert_count;
	state->pool = malloc(pool_size * sizeof(*state->pool));
	if (state->pool == NULL)
		return ENOMEM;
	state->pool_used = 0;

	/* Reads the literal codes. */
	for (i = 0; i < literal_count; i++) {
		error = brotli_read_code(state, &state->literal_codes[i], 256, state->pool + state->pool_used);
		if (error != 0)
			return error;
		state->pool_used += 256U;
	}

	/* Reads the insert-and-copy length codes. */
	for (i = 0; i < insert_count; i++) {
		error = brotli_read_code(state, &state->insert_codes[i], 704, state->pool + state->pool_used);
		if (error != 0)
			return error;
		state->pool_used += 704U;
	}

	/* Reads the distance codes. */
	for (i = 0; i < distance_count; i++) {
		error = brotli_read_code(state, &state->distance_codes[i], (unsigned)distance_alphabet, state->pool + state->pool_used);
		if (error != 0)
			return error;
		state->pool_used += distance_alphabet;
	}

	/* Succeeded: the codes are ready. */
	return 0;
}

/*
 * Decodes a compressed meta-block of the given length: its header (RFC 9.2)
 * and its commands.
 */
static int
brotli_compressed_block(
	struct brotli_state *state,
	size_t length)
{
	unsigned category;
	unsigned i;
	int error;

	/* Reads the block types of the three categories. */
	for (category = 0; category < 3U; category++) {
		error = brotli_read_block_header(state, category);
		if (error != 0)
			return error;
	}

	/* Reads the distance parameters: the low bits kept apart, and the number of direct distances. */
	state->npostfix = brotli_bits_read(&state->bits, 2);
	state->ndirect = brotli_bits_read(&state->bits, 4) << state->npostfix;

	/* Reads the context mode of each literal block type. */
	for (i = 0; i < state->block[BROTLI_BLOCK_LITERAL].types; i++)
		state->context_mode[i] = (unsigned char)brotli_bits_read(&state->bits, 2);
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Reads the map from a literal block type and context to a tree, or takes tree 0 for all. */
	state->literal_trees = brotli_read_number(&state->bits);
	if (state->literal_trees >= 2U) {
		error = brotli_read_context_map(state, state->literal_trees,
						64U * (size_t)state->block[BROTLI_BLOCK_LITERAL].types,
						state->literal_map);
		if (error != 0)
			return error;
	} else {
		memset(state->literal_map, 0, sizeof(state->literal_map));
	}

	/* Reads the map from a distance block type and context to a tree, or takes tree 0 for all. */
	state->distance_trees = brotli_read_number(&state->bits);
	if (state->distance_trees >= 2U) {
		error = brotli_read_context_map(state, state->distance_trees,
						4U * (size_t)state->block[BROTLI_BLOCK_DISTANCE].types,
						state->distance_map);
		if (error != 0)
			return error;
	} else {
		memset(state->distance_map, 0, sizeof(state->distance_map));
	}

	/* Refuses an input that ended in the header. */
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Reads the prefix codes, and decodes the commands with them. */
	error = brotli_read_prefix_codes(state);
	if (error == 0)
		error = brotli_decode_commands(state, length);

	/* Gives the codes of the meta-block back. */
	free(state->literal_codes);
	free(state->pool);
	state->literal_codes = NULL;
	state->pool = NULL;

	/* Reports whether the meta-block was decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the meta-block's bytes are in the output. */
	return 0;
}

/*
 * Reads the rest of a meta-block that carries metadata (RFC 9.2) and skips
 * it: a reserved bit, the number of bytes the length takes, the length, the
 * padding to a byte boundary, and the metadata.
 */
static int
brotli_skip_metadata(
	struct brotli_state *state)
{
	unsigned reserved;
	unsigned width;
	uint32_t skip;
	int error;

	/* Reads the reserved bit, which must be zero, and how many bytes the length has. */
	reserved = brotli_bits_read(&state->bits, 1);
	width = brotli_bits_read(&state->bits, 2);
	if (reserved != 0)
		return EINVAL;

	/* Reads the length (one less than it is), which has no zero last byte. */
	skip = 0;
	if (width != 0) {
		skip = brotli_bits_read(&state->bits, 8U * width);
		if (state->bits.overrun != 0)
			return EINVAL;
		if (width > 1U && (skip >> (8U * (width - 1U))) == 0)
			return EINVAL;
		skip += 1U;
	}

	/* Skips the padding and then the metadata. */
	error = brotli_bits_align(&state->bits);
	if (error != 0)
		return error;
	brotli_bits_take(&state->bits, NULL, skip);
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Succeeded: the metadata is behind. */
	return 0;
}

/*
 * Decodes a stream: the window size and then meta-blocks up to the last one
 * (RFC 9, 10), each empty, metadata, uncompressed or compressed.
 */
static int
brotli_stream(
	struct brotli_state *state)
{
	unsigned window_bits;
	unsigned last;
	unsigned last_empty;
	unsigned digits;
	unsigned uncompressed;
	size_t length;
	uint32_t value;
	int error;

	/* Reads the window size, which limits how far back a reference may go. */
	window_bits = brotli_read_window_bits(&state->bits);
	if (window_bits == 0)
		return EINVAL;
	state->window = ((size_t)1 << window_bits) - 16U;

	/* Decodes the meta-blocks. */
	last = 0;
	while (last == 0) {
		/* Reads whether it is the last one, and whether that one is empty, which ends the stream. */
		last = brotli_bits_read(&state->bits, 1);
		last_empty = 0;
		if (last != 0)
			last_empty = brotli_bits_read(&state->bits, 1);
		if (state->bits.overrun != 0)
			return EINVAL;
		if (last_empty != 0)
			break;

		/* Reads how many hexadecimal digits the length has: 11 is none, and then the meta-block is metadata. */
		digits = brotli_bits_read(&state->bits, 2);
		if (state->bits.overrun != 0)
			return EINVAL;
		if (digits == 3U) {
			error = brotli_skip_metadata(state);
			if (error != 0)
				return error;
			continue;
		}

		/* Reads the length (one less than it is), whose last digit is not zero when it has five or six. */
		digits += 4U;
		value = brotli_bits_read(&state->bits, 4U * digits);
		if (state->bits.overrun != 0)
			return EINVAL;
		if (digits > 4U && (value >> (4U * (digits - 1U))) == 0)
			return EINVAL;
		length = (size_t)value + 1U;

		/* Refuses a meta-block that does not fit the output. */
		if (length > state->out_size - state->out_pos)
			return EINVAL;

		/* A meta-block that is not the last may be uncompressed: its bytes follow the next byte boundary. */
		uncompressed = 0;
		if (last == 0)
			uncompressed = brotli_bits_read(&state->bits, 1);
		if (state->bits.overrun != 0)
			return EINVAL;
		if (uncompressed != 0) {
			error = brotli_bits_align(&state->bits);
			if (error != 0)
				return error;
			brotli_bits_take(&state->bits, state->out + state->out_pos, length);
			if (state->bits.overrun != 0)
				return EINVAL;
			state->out_pos += length;
			continue;
		}

		/* Decodes a compressed meta-block. */
		error = brotli_compressed_block(state, length);
		if (error != 0)
			return error;
	}

	/* Refuses bits that are not zero in the rest of the last byte. */
	error = brotli_bits_align(&state->bits);
	if (error != 0)
		return error;

	/* Succeeded: the stream is decoded. */
	return 0;
}
