/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Brotli decoder: a whole stream of RFC 7932 decoded into a buffer the
 * caller holds.  The buffer is also the history the stream's backward
 * references read, so no window of its own is kept.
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

/* The bits a code's table is indexed with: a symbol whose code is no longer is found in one step. */
#define BROTLI_ROOT_BITS		9U

/* The size of the code space: a code of L bits takes this shifted right by L (RFC 3.5). */
#define BROTLI_CODE_SPACE		32768U

/* Stands for no symbol at the end of a list of symbols. */
#define BROTLI_NO_SYMBOL		0xffffU

/* The entries that are always enough for the table of a code over an alphabet. */
#define BROTLI_TABLE_ROOM(alphabet)	((1U << BROTLI_ROOT_BITS) + (alphabet))

/* The entries of the tables of the two small codes, whose longest codes have 5 and 4 bits. */
#define BROTLI_LENGTH_ROOM		32U
#define BROTLI_DEPTH_ROOM		16U

/* The symbols of the code the lengths of the code length alphabet's codes are written in: 0 to 5. */
#define BROTLI_DEPTH_ALPHABET		6U

/* The three categories of block types: literals, insert-and-copy lengths and distances. */
#define BROTLI_BLOCK_LITERAL		0U
#define BROTLI_BLOCK_INSERT		1U
#define BROTLI_BLOCK_DISTANCE		2U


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
 * The code lengths gathered while a prefix code is being read: for every
 * length the symbols that have it, listed from the largest down, and how much
 * of the code space they fill.  One instance lives in the decoder's state and
 * is used again for every code.
 */
struct brotli_lengths {
	uint32_t taken;
	unsigned used;
	unsigned longest;
	uint16_t highest[BROTLI_CODE_LENGTH_MAX + 1U];
	uint16_t below[BROTLI_ALPHABET_MAX];
};

/*
 * A prefix code ready for reading (RFC 3.2).  The code is seen as a filling
 * of a space of 32768 places: a code of L bits owns a run of 32768 >> L
 * places, and the runs follow one another in the order of the length and then
 * of the symbol, which is the order of canonical prefix codes.  Codes of up to
 * BROTLI_ROOT_BITS bits are found in the table at once; a longer one is found
 * by comparing with the place where the runs of each length end.  The table
 * belongs to whoever built the code and lives as long as the code.
 */
struct brotli_code {
	const uint16_t *table;
	unsigned mask;
	unsigned size;
	uint16_t end[BROTLI_CODE_LENGTH_MAX + 1U];
	uint16_t rank[BROTLI_CODE_LENGTH_MAX + 1U];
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
	uint16_t type_table[BROTLI_TABLE_ROOM(BROTLI_TYPE_ALPHABET_MAX)];
	uint16_t count_table[BROTLI_TABLE_ROOM(BROTLI_COUNT_ALPHABET)];
};

/*
 * A punctuation byte whose class as the byte before a literal is not the
 * common one of punctuation, in the UTF8 context mode.
 */
struct brotli_mark {
	unsigned char byte;
	unsigned char value;
};

/*
 * Everything one decoding holds: the input, the output and how far it has
 * come, the last distances, the block categories of the meta-block being
 * decoded, its context maps and its prefix codes.  It lives from the start of
 * brotli_decode to its end; the prefix codes (literal_codes, insert_codes,
 * distance_codes and the pool their tables are in) live for one meta-block.
 * The other codes and their tables are inside the structure, and are built
 * again for each use; only the depth code is built once for the stream.
 * The three context tables are filled once, at the start of the stream.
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
	unsigned char utf8_last[256];
	unsigned char utf8_before[256];
	unsigned char signed_class[256];
	unsigned char literal_map[64 * 256];
	unsigned char distance_map[4 * 256];
	struct brotli_code *literal_codes;
	struct brotli_code *insert_codes;
	struct brotli_code *distance_codes;
	uint16_t *pool;
	size_t pool_used;
	struct brotli_code map_code;
	uint16_t map_table[BROTLI_TABLE_ROOM(BROTLI_MAP_ALPHABET_MAX)];
	struct brotli_code length_code;
	uint16_t length_table[BROTLI_LENGTH_ROOM];
	struct brotli_code depth_code;
	uint16_t depth_table[BROTLI_DEPTH_ROOM];
	struct brotli_lengths lengths;
};

/*
 * The order the code lengths of the code length alphabet are written in.
 *
 * Values referenced: RFC 7932, section 3.5.
 */
static const unsigned char brotli_length_order[BROTLI_LENGTH_ALPHABET] = {
	1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15
};

/*
 * The lengths of the codes of the values 0 to 5 in which the code lengths of
 * the code length alphabet are written (the variable-length code).
 *
 * Values referenced: RFC 7932, section 3.5.
 */
static const unsigned char brotli_depth_lengths[BROTLI_DEPTH_ALPHABET] = {
	2, 4, 3, 2, 2, 4
};

/*
 * The punctuation marks whose class in the UTF8 context mode differs from 12,
 * when the mark is the byte just before the literal (the classes behind the
 * RFC's Lut0).
 *
 * Values referenced: RFC 7932, section 7.1.
 */
static const struct brotli_mark brotli_marks[] = {
	{ '"', 16 }, { '\'', 16 }, { '%', 20 },
	{ '(', 24 }, { '<', 24 }, { '[', 24 }, { '{', 24 },
	{ ')', 28 }, { '>', 28 }, { ']', 28 }, { '}', 28 },
	{ ',', 32 }, { ':', 32 }, { ';', 32 },
	{ '.', 36 }, { '=', 40 }
};

/*
 * How many extra bits follow a block count code.
 *
 * Values referenced: RFC 7932, section 6.
 */
static const unsigned char brotli_count_extra[BROTLI_COUNT_ALPHABET] = {
	2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 24
};

/*
 * The smallest block count each block count code stands for.
 *
 * Values referenced: RFC 7932, section 6.
 */
static const uint32_t brotli_count_base[BROTLI_COUNT_ALPHABET] = {
	1, 5, 9, 13, 17, 25, 33, 41, 49, 65, 81, 97, 113, 145, 177, 209, 241, 305, 369, 497, 753, 1265, 2289, 4337,
	8433, 16625
};

/*
 * How many extra bits follow an insert length code.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_insert_extra[24] = {
	0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24
};

/*
 * The smallest insert length each insert length code stands for.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const uint32_t brotli_insert_base[24] = {
	0, 1, 2, 3, 4, 5, 6, 8, 10, 14, 18, 26, 34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210, 22594
};

/*
 * How many extra bits follow a copy length code.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_copy_extra[24] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24
};

/*
 * The smallest copy length each copy length code stands for.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const uint32_t brotli_copy_base[24] = {
	2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 18, 22, 30, 38, 54, 70, 102, 134, 198, 326, 582, 1094, 2118
};

/*
 * Where an insert-and-copy length code puts the insert length code: each
 * cell of 64 codes has the first insert code of its range of eight.  The
 * first two cells also stand for a distance of zero.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_cell_insert[11] = {
	0, 0, 0, 0, 8, 8, 0, 16, 8, 16, 16
};

/*
 * The same for the first copy code of the cell's range of eight.
 *
 * Values referenced: RFC 7932, section 5.
 */
static const unsigned char brotli_cell_copy[11] = {
	0, 8, 0, 8, 0, 8, 16, 0, 16, 8, 16
};

static void brotli_bits_init(struct brotli_bits *bits, const unsigned char *in, size_t size);
static void brotli_bits_fill(struct brotli_bits *bits);
static uint32_t brotli_bits_read(struct brotli_bits *bits, unsigned count);
static size_t brotli_bits_consumed(const struct brotli_bits *bits);
static int brotli_bits_align(struct brotli_bits *bits);
static void brotli_bits_take(struct brotli_bits *bits, unsigned char *destination, size_t length);
static unsigned brotli_code_order(unsigned value);
static void brotli_lengths_begin(struct brotli_lengths *lengths);
static void brotli_lengths_add(struct brotli_lengths *lengths, unsigned symbol, unsigned length);
static void brotli_code_single(struct brotli_code *code, unsigned symbol, uint16_t *table);
static int brotli_code_build(struct brotli_code *code, const struct brotli_lengths *lengths, uint16_t *table);
static int brotli_read_symbol(struct brotli_bits *bits, const struct brotli_code *code);
static unsigned brotli_alphabet_bits(unsigned alphabet);
static int brotli_read_simple_code(struct brotli_state *state, struct brotli_code *code, unsigned alphabet, uint16_t *table);
static int brotli_read_length_code(struct brotli_state *state, unsigned skipped);
static int brotli_read_complex_code(struct brotli_state *state, unsigned skipped, struct brotli_code *code, unsigned alphabet, uint16_t *table);
static int brotli_read_code(struct brotli_state *state, struct brotli_code *code, unsigned alphabet, uint16_t *table);
static unsigned brotli_read_number(struct brotli_bits *bits);
static unsigned brotli_read_window_bits(struct brotli_bits *bits);
static int brotli_read_block_count(struct brotli_bits *bits, const struct brotli_code *code, uint32_t *count);
static int brotli_read_block_header(struct brotli_state *state, unsigned category);
static int brotli_block_switch(struct brotli_bits *bits, struct brotli_block *block);
static int brotli_read_context_map(struct brotli_state *state, unsigned trees, size_t size, unsigned char *map);
static void brotli_restore_recency(unsigned char *map, size_t size, unsigned trees);
static int brotli_read_distance(struct brotli_state *state, unsigned symbol, size_t *distance);
static int brotli_copy_word(struct brotli_state *state, unsigned length, size_t word_id, size_t room);
static void brotli_capitalize(unsigned char *word, size_t length, int every);
static void brotli_fill_contexts(struct brotli_state *state);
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
	unsigned value;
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

	/* Builds the code the lengths of the code length codes are read with. */
	brotli_lengths_begin(&state->lengths);
	for (value = 0; value < BROTLI_DEPTH_ALPHABET; value++)
		brotli_lengths_add(&state->lengths, value, brotli_depth_lengths[value]);
	error = brotli_code_build(&state->depth_code, &state->lengths, state->depth_table);

	/* Fills the tables the literal context modes look up. */
	brotli_fill_contexts(state);

	/* Decodes the stream; the code above fails only if the table of lengths is wrong. */
	if (error == 0)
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
 * Adds whole bytes of the input to the accumulator while it has room for one.
 */
static void
brotli_bits_fill(
	struct brotli_bits *bits)
{
	/* Puts each byte above the bits already held. */
	while (bits->count <= 56U && bits->pos < bits->size) {
		bits->acc |= (uint64_t)bits->in[bits->pos] << bits->count;
		bits->pos++;
		bits->count += 8U;
	}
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

	/* Fills the accumulator from the input. */
	brotli_bits_fill(bits);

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
 * Reverses the order of the 15 bits of a number: a place in the code space
 * gives the bits of the stream that lead to it, and the other way round.
 * The codes of the format are packed with their most significant bit first
 * (RFC 1.5.1), and the stream is read from the least significant bit.
 */
static unsigned
brotli_code_order(
	unsigned value)
{
	unsigned swapped;

	/* Swaps neighbouring bits, then pairs, then groups of four, then the two bytes. */
	swapped = ((value & 0x5555U) << 1) | ((value >> 1) & 0x5555U);
	swapped = ((swapped & 0x3333U) << 2) | ((swapped >> 2) & 0x3333U);
	swapped = ((swapped & 0x0f0fU) << 4) | ((swapped >> 4) & 0x0f0fU);
	swapped = ((swapped & 0x00ffU) << 8) | ((swapped >> 8) & 0x00ffU);

	/* Succeeded: the 16 bits are reversed, and the lowest one, which was never set, is dropped. */
	return swapped >> 1;
}

/*
 * Empties the gathered code lengths.
 */
static void
brotli_lengths_begin(
	struct brotli_lengths *lengths)
{
	unsigned length;

	/* Nothing fills the code space yet. */
	lengths->taken = 0;
	lengths->used = 0;
	lengths->longest = 0;

	/* Starts an empty list of symbols for every length. */
	for (length = 0; length <= BROTLI_CODE_LENGTH_MAX; length++)
		lengths->highest[length] = BROTLI_NO_SYMBOL;
}

/*
 * Notes that a symbol of the alphabet, not noted before, has a code of
 * length bits (1 to 15).  The list of each length runs from the largest
 * symbol down, which adding symbols in rising order gives at once.
 */
static void
brotli_lengths_add(
	struct brotli_lengths *lengths,
	unsigned symbol,
	unsigned length)
{
	unsigned above;
	unsigned head;

	/* Counts the part of the code space the symbol's code takes (RFC 3.5). */
	lengths->taken += BROTLI_CODE_SPACE >> length;
	lengths->used++;

	/* Keeps the longest length seen. */
	if (length > lengths->longest)
		lengths->longest = length;

	/* A symbol larger than every other of its length becomes the head of the list. */
	head = lengths->highest[length];
	if (head == BROTLI_NO_SYMBOL || head < symbol) {
		lengths->below[symbol] = (uint16_t)head;
		lengths->highest[length] = (uint16_t)symbol;
		return;
	}

	/* Walks down to the last symbol larger than the new one. */
	above = head;
	while (lengths->below[above] != BROTLI_NO_SYMBOL && lengths->below[above] > symbol)
		above = lengths->below[above];

	/* Puts the new symbol after it. */
	lengths->below[symbol] = lengths->below[above];
	lengths->below[above] = (uint16_t)symbol;
}

/*
 * Makes the code that has one symbol and reads no bits (RFC 3.4, 3.5): its
 * table has one entry, of width 0.
 */
static void
brotli_code_single(
	struct brotli_code *code,
	unsigned symbol,
	uint16_t *table)
{
	/* Writes the entry: the symbol above a width of 0 bits. */
	table[0] = (uint16_t)(symbol << 4);

	/* A mask of 0 makes every look at the table find that entry. */
	memset(code, 0, sizeof(*code));
	code->table = table;
	code->size = 1;
}

/*
 * Builds the table of a canonical prefix code (RFC 3.2) from the gathered
 * code lengths.  table has BROTLI_TABLE_ROOM entries for the alphabet.
 *
 * Each entry is a width in its low 4 bits and a value above them.  A width of
 * up to BROTLI_ROOT_BITS gives the symbol (the value) and the bits its code
 * has.  A larger width is the shortest length of the codes that start at that
 * entry, and the code is then found by its place in the code space, in the
 * list of symbols that follows the table's first part.  That list holds the
 * symbols with longer codes from the top of the code space down.
 *
 * Procedure referenced: finding a long code by the ranges of its length, from
 * A. Moffat and A. Turpin, "On the Implementation of Minimum Redundancy
 * Prefix Codes", IEEE Transactions on Communications 45(10), 1997.
 *
 * Returns EINVAL unless the lengths fill the code space exactly.
 */
static int
brotli_code_build(
	struct brotli_code *code,
	const struct brotli_lengths *lengths,
	uint16_t *table)
{
	unsigned root;
	unsigned next;
	unsigned position;
	unsigned length;
	unsigned symbol;
	unsigned index;
	unsigned at;

	/* Refuses lengths that leave part of the code space free, or take more than there is. */
	if (lengths->taken != BROTLI_CODE_SPACE)
		return EINVAL;

	/* The first part of the table is indexed by as many bits as the longest code, up to the root bits. */
	root = lengths->longest;
	if (root > BROTLI_ROOT_BITS)
		root = BROTLI_ROOT_BITS;
	memset(code, 0, sizeof(*code));
	code->table = table;
	code->mask = (1U << root) - 1U;
	next = 1U << root;

	/*
	 * Hands out the code space from its top down, the longest codes and the largest symbols first.
	 * A short code is written into every entry whose low bits are the code; a longer one marks its
	 * entry with its length (the shortest code of an entry comes last, so its length stays) and is
	 * listed after the first part of the table.
	 */
	position = BROTLI_CODE_SPACE;
	for (length = lengths->longest; length > 0; length--) {
		code->end[length] = (uint16_t)position;
		code->rank[length] = (uint16_t)next;

		/* Places each symbol of this length. */
		for (symbol = lengths->highest[length]; symbol != BROTLI_NO_SYMBOL; symbol = lengths->below[symbol]) {
			/* Takes the symbol's run of places; the stream bits of its start are its code. */
			position -= BROTLI_CODE_SPACE >> length;
			index = brotli_code_order(position);

			/* Writes the symbol where its length calls for. */
			if (length <= BROTLI_ROOT_BITS) {
				/* Fills every entry whose low bits are the code. */
				for (at = index; at <= code->mask; at += 1U << length)
					table[at] = (uint16_t)((symbol << 4) | length);
			} else {
				table[index & code->mask] = (uint16_t)length;
				table[next] = (uint16_t)symbol;
				next++;
			}
		}
	}

	/* Succeeded: the code is ready, and size says how much of the table it took. */
	code->size = next;
	return 0;
}

/*
 * Reads one symbol written with a code.  Returns the symbol, or -1 when the
 * input ended inside its code.
 */
static int
brotli_read_symbol(
	struct brotli_bits *bits,
	const struct brotli_code *code)
{
	unsigned entry;
	unsigned width;
	unsigned symbol;
	unsigned window;
	unsigned place;

	/* Gets as many bits as the longest code has, as far as the input goes. */
	if (bits->count < BROTLI_CODE_LENGTH_MAX)
		brotli_bits_fill(bits);

	/* Looks up the next bits; those the input does not have are read as zeros. */
	entry = code->table[(unsigned)bits->acc & code->mask];
	width = entry & 0xfU;
	symbol = entry >> 4;

	/* A longer code is found by the run of places its bits lie in. */
	if (width > BROTLI_ROOT_BITS) {
		window = brotli_code_order((unsigned)bits->acc & 0x7fffU);

		/* Passes the lengths whose runs all lie below the bits. */
		while (window >= code->end[width])
			width++;

		/* The symbol's place in the list is its distance below the end of its length's run. */
		place = code->rank[width] + ((code->end[width] - 1U - window) >> (BROTLI_CODE_LENGTH_MAX - width));
		symbol = code->table[place];
	}

	/* Reports the end of the input when the code needs bits that are not there. */
	if (width > bits->count) {
		bits->overrun = 1;
		bits->acc = 0;
		bits->count = 0;
		return -1;
	}

	/* Takes the code's bits. */
	bits->acc >>= width;
	bits->count -= width;

	/* Succeeded: the symbol. */
	return (int)symbol;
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
	uint16_t *table)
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
		brotli_code_single(code, symbols[0], table);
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
	brotli_lengths_begin(&state->lengths);
	for (i = 0; i < count; i++)
		brotli_lengths_add(&state->lengths, symbols[i], shape[i]);
	error = brotli_code_build(code, &state->lengths, table);
	if (error != 0)
		return error;

	/* Succeeded: the code is built. */
	return 0;
}

/*
 * Reads the code the code lengths of a complex prefix code are written in
 * (RFC 3.5): the lengths of the 18 code length symbols' codes, in the order
 * the format gives them, without the first skipped ones.  The code is left
 * in state->length_code.
 */
static int
brotli_read_length_code(
	struct brotli_state *state,
	unsigned skipped)
{
	unsigned i;
	unsigned symbol;
	int length;
	int error;

	/* Reads the lengths until they fill the code space, or all of them are read. */
	brotli_lengths_begin(&state->lengths);
	for (i = skipped; i < BROTLI_LENGTH_ALPHABET; i++) {
		length = brotli_read_symbol(&state->bits, &state->depth_code);
		if (length < 0)
			return EINVAL;

		/* A length of 0 leaves the symbol out of the code. */
		if (length != 0)
			brotli_lengths_add(&state->lengths, brotli_length_order[i], (unsigned)length);

		/* Refuses lengths that take more than the code space has. */
		if (state->lengths.taken > BROTLI_CODE_SPACE)
			return EINVAL;

		/* A full space ends the list: the zeros after it are not written. */
		if (state->lengths.taken == BROTLI_CODE_SPACE)
			break;
	}

	/* A code of one symbol reads no bits, whatever length was written for it. */
	if (state->lengths.used == 1U) {
		symbol = state->lengths.highest[state->lengths.longest];
		brotli_code_single(&state->length_code, symbol, state->length_table);
		return 0;
	}

	/* Builds the code, which refuses none and lengths that leave room in the space. */
	error = brotli_code_build(&state->length_code, &state->lengths, state->length_table);
	if (error != 0)
		return error;

	/* Succeeded: the code lengths can be read. */
	return 0;
}

/*
 * Reads a complex prefix code (RFC 3.5): the lengths of the codes of the
 * alphabet's symbols, written with a code of their own, in which 16 repeats
 * the last nonzero length and 17 repeats a length of zero.
 */
static int
brotli_read_complex_code(
	struct brotli_state *state,
	unsigned skipped,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *table)
{
	unsigned symbol;
	unsigned previous;
	unsigned running;
	unsigned width;
	unsigned i;
	uint32_t tally;
	uint32_t before;
	uint32_t grow;
	uint32_t extra;
	int read;
	int error;

	/* Reads the code of the code lengths, and then gathers the lengths anew. */
	error = brotli_read_length_code(state, skipped);
	if (error != 0)
		return error;
	brotli_lengths_begin(&state->lengths);

	/*
	 * Reads lengths until the code space is full or every symbol has one.
	 * previous is the last nonzero length (8 before there is one), running
	 * the repeat code just read, and tally the repeat count of the run of
	 * that code, less 2.
	 */
	symbol = 0;
	previous = 8;
	running = 0;
	tally = 0;
	while (symbol < alphabet && state->lengths.taken < BROTLI_CODE_SPACE) {
		read = brotli_read_symbol(&state->bits, &state->length_code);
		if (read < 0)
			return EINVAL;

		/* A symbol below 16 is the length of one symbol; 16 and 17 repeat. */
		if (read == 0) {
			symbol++;
			running = 0;
		} else if (read < 16) {
			brotli_lengths_add(&state->lengths, symbol, (unsigned)read);
			previous = (unsigned)read;
			symbol++;
			running = 0;
		} else {
			/* 16 has 2 extra bits and 17 has 3. */
			width = 2;
			if (read == 17)
				width = 3;
			extra = brotli_bits_read(&state->bits, width);
			if (state->bits.overrun != 0)
				return EINVAL;

			/* A repeat code just like the one before it enlarges that run's count instead of starting a new one. */
			if (running != (unsigned)read)
				tally = 0;
			before = tally;
			tally = (tally << width) + 1U + extra;

			/* The symbols added are the growth of the run's count; a new run has its whole count. */
			if (running == (unsigned)read) {
				grow = tally - before;
			} else {
				grow = tally + 2U;
			}

			/* Refuses a repeat that passes the end of the alphabet. */
			if (grow > alphabet - symbol)
				return EINVAL;

			/* A 16 gives the last nonzero length to the symbols, and a 17 leaves them out. */
			if (read == 16) {
				for (i = 0; i < grow; i++)
					brotli_lengths_add(&state->lengths, symbol + i, previous);
			}
			symbol += grow;
			running = (unsigned)read;
		}
	}

	/* Builds the code, which refuses lengths that do not fill the code space exactly. */
	error = brotli_code_build(code, &state->lengths, table);
	if (error != 0)
		return error;

	/* Succeeded: the code is ready. */
	return 0;
}

/*
 * Reads a prefix code over an alphabet, simple or complex as its first two
 * bits say (RFC 3.4, 3.5).  The code's table goes into table, which holds
 * BROTLI_TABLE_ROOM entries for the alphabet.
 */
static int
brotli_read_code(
	struct brotli_state *state,
	struct brotli_code *code,
	unsigned alphabet,
	uint16_t *table)
{
	unsigned selector;
	int error;

	/* Reads which kind of code follows. */
	selector = brotli_bits_read(&state->bits, 2);
	if (state->bits.overrun != 0)
		return EINVAL;

	/* A 1 in the selector is a simple code, and 0, 2 or 3 is a complex code that skips that many lengths. */
	if (selector == 1U) {
		error = brotli_read_simple_code(state, code, alphabet, table);
	} else {
		error = brotli_read_complex_code(state, selector, code, alphabet, table);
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
	error = brotli_read_code(state, &block->type_code, block->types + 2U, block->type_table);
	if (error != 0)
		return error;
	error = brotli_read_code(state, &block->count_code, BROTLI_COUNT_ALPHABET, block->count_table);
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
 * Reads a context map (RFC 7.3): size numbers of trees, each below trees,
 * written with a prefix code of their own, in which some symbols stand for
 * runs of zeros, and then optionally turned back from move-to-front form.
 */
static int
brotli_read_context_map(
	struct brotli_state *state,
	unsigned trees,
	size_t size,
	unsigned char *map)
{
	size_t filled;
	size_t run;
	unsigned runs;
	unsigned flag;
	uint32_t extra;
	int symbol;
	int error;

	/* Reads how many symbols stand for runs: none, or 1 to 16. */
	runs = 0;
	flag = brotli_bits_read(&state->bits, 1);
	if (flag != 0)
		runs = brotli_bits_read(&state->bits, 4) + 1U;

	/* Refuses a map that ran out of input. */
	if (state->bits.overrun != 0)
		return EINVAL;

	/* Reads the code of the map: the value 0, the runs, and the values 1 to trees - 1. */
	error = brotli_read_code(state, &state->map_code, trees + runs, state->map_table);
	if (error != 0)
		return error;

	/* Fills the map. */
	filled = 0;
	while (filled < size) {
		symbol = brotli_read_symbol(&state->bits, &state->map_code);
		if (symbol < 0)
			return EINVAL;

		/* A symbol is a single zero, a run of zeros, or a nonzero value. */
		if (symbol == 0) {
			map[filled] = 0;
			filled++;
		} else if ((unsigned)symbol <= runs) {
			/* Run symbol S stands for 2 to the S zeros, and S bits more. */
			extra = brotli_bits_read(&state->bits, (unsigned)symbol);
			if (state->bits.overrun != 0)
				return EINVAL;

			/* Refuses a run that passes the end of the map. */
			run = ((size_t)1 << symbol) + extra;
			if (run > size - filled)
				return EINVAL;

			/* Writes the zeros. */
			memset(map + filled, 0, run);
			filled += run;
		} else {
			map[filled] = (unsigned char)((unsigned)symbol - runs);
			filled++;
		}
	}

	/* Reads whether the values are positions in a move-to-front list. */
	flag = brotli_bits_read(&state->bits, 1);
	if (state->bits.overrun != 0)
		return EINVAL;
	if (flag != 0)
		brotli_restore_recency(map, size, trees);

	/* Succeeded: the map names a tree below trees for every place. */
	return 0;
}

/*
 * Turns the numbers of a context map that are positions in a list of the
 * trees, most recently used first, back into the trees (RFC 7.3).  Every
 * number is below trees.
 *
 * Procedure referenced: move-to-front, from J. L. Bentley, D. D. Sleator,
 * R. E. Tarjan and V. K. Wei, "A Locally Adaptive Data Compression Scheme",
 * Communications of the ACM 29(4), 1986.
 */
static void
brotli_restore_recency(
	unsigned char *map,
	size_t size,
	unsigned trees)
{
	unsigned char next[256];
	unsigned front;
	unsigned before;
	unsigned chosen;
	unsigned position;
	unsigned step;
	unsigned value;
	size_t i;

	/* The list starts in the order of the values; the last one's link is never followed. */
	for (value = 0; value < trees; value++)
		next[value] = (unsigned char)(value + 1U);
	front = 0;

	/* Replaces each position by the tree at it, and brings that tree to the front. */
	for (i = 0; i < size; i++) {
		position = map[i];

		/* The front tree stays where it is. */
		if (position == 0) {
			map[i] = (unsigned char)front;
			continue;
		}

		/* Walks to the tree before the one asked for. */
		before = front;
		for (step = 1; step < position; step++)
			before = next[before];

		/* Takes the tree out of its place and links it ahead of the front. */
		chosen = next[before];
		next[before] = next[chosen];
		next[chosen] = (unsigned char)front;
		front = chosen;
		map[i] = (unsigned char)chosen;
	}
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

	/*
	 * Puts the range's start, the extra bits, the low bits of the symbol and the direct distances together.
	 * The ranges come in pairs of one width: the first of width w has 2 to the w + 1, less 4, places
	 * before it, and the second follows it 2 to the w further on.  The low npostfix bits of the symbol
	 * are kept apart, as the lowest bits of the distance.
	 */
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
		brotli_capitalize(start, kept, 0);
	} else if (transform->kind == 2U) {
		brotli_capitalize(start, kept, 1);
	}
	start += kept;
	memcpy(start, transform->suffix, transform->suffix_length);
	state->out_pos += total;

	/* Succeeded: the word is in the output. */
	return 0;
}

/*
 * Turns the first character of a dictionary word, or every one, to upper case
 * (RFC 8, FermentFirst and FermentAll).  A character is told from its first
 * byte to take 1, 2 or 3 bytes, and its last byte is the one changed: an
 * ASCII small letter or a second byte loses or gains bit 5, and a third byte
 * is changed by 5.  A character cut off by the end of the word is left as it
 * is; the bytes are not checked to be valid UTF-8.
 */
static void
brotli_capitalize(
	unsigned char *word,
	size_t length,
	int every)
{
	size_t at;
	size_t width;
	unsigned flip;

	/* Goes through the word a character at a time. */
	at = 0;
	while (at < length) {
		/* The first byte tells the width, and what the changed byte is changed by. */
		if (word[at] < 0xc0U) {
			width = 1;
			flip = 0;
			if (word[at] >= 0x61U && word[at] <= 0x7aU)
				flip = 0x20U;
		} else if (word[at] < 0xe0U) {
			width = 2;
			flip = 0x20U;
		} else {
			width = 3;
			flip = 0x05U;
		}

		/* Changes the last byte of a whole character. */
		if (width <= length - at)
			word[at + width - 1U] ^= (unsigned char)flip;

		/* Stops after the first character when only that one is asked for. */
		at += width;
		if (every == 0)
			break;
	}
}

/*
 * Fills the tables that give the context of a literal in the UTF8 and Signed
 * modes (RFC 7.1) from the class of each byte: utf8_last and utf8_before for
 * the last byte and the one before it, and signed_class for either of them.
 * They are the classes behind the RFC's Lut0, Lut1 and Lut2.
 */
static void
brotli_fill_contexts(
	struct brotli_state *state)
{
	unsigned byte;
	unsigned last;
	unsigned before;
	unsigned magnitude;
	unsigned folded;
	size_t i;

	/* Works out the three classes of every byte value. */
	for (byte = 0; byte < 256U; byte++) {
		/*
		 * The UTF8 mode takes a class from the range the byte lies in: from the top, the lead
		 * bytes of longer characters and of two byte ones, continuation bytes, control bytes,
		 * the space, digits, capital letters, small letters, and the punctuation marks between.
		 */
		if (byte >= 0xe0U) {
			last = 2U + (byte & 1U);
			before = 2;
		} else if (byte >= 0xc0U) {
			last = 2U + (byte & 1U);
			before = 0;
		} else if (byte >= 0x80U) {
			last = byte & 1U;
			before = 0;
		} else if (byte < 0x20U || byte == 0x7fU) {
			last = 0;
			before = 0;
		} else if (byte == 0x20U) {
			last = 8;
			before = 0;
		} else if (byte >= 0x30U && byte <= 0x39U) {
			last = 44;
			before = 2;
		} else if (byte >= 0x41U && byte <= 0x5aU) {
			last = 52;
			before = 2;
		} else if (byte >= 0x61U && byte <= 0x7aU) {
			last = 60;
			before = 3;
		} else {
			last = 12;
			before = 1;
		}

		/* Tab, line feed and carriage return count as white space. */
		if (byte == 0x09U || byte == 0x0aU || byte == 0x0dU)
			last = 4;

		/* A vowel has the class 4 below that of the other letters of its case. */
		if (last == 52U || last == 60U) {
			folded = byte | 0x20U;
			if (folded == 'a' ||
			    folded == 'e' ||
			    folded == 'i' ||
			    folded == 'o' ||
			    folded == 'u')
				last -= 4U;
		}

		/* Some marks have a class of their own. */
		for (i = 0; i < sizeof(brotli_marks) / sizeof(brotli_marks[0]); i++) {
			if (brotli_marks[i].byte == byte)
				last = brotli_marks[i].value;
		}

		/* The Signed mode sorts bytes by their size as a signed number, from 0 to 7. */
		if (byte == 0) {
			magnitude = 0;
		} else if (byte < 16U) {
			magnitude = 1;
		} else if (byte < 64U) {
			magnitude = 2;
		} else if (byte < 128U) {
			magnitude = 3;
		} else if (byte < 192U) {
			magnitude = 4;
		} else if (byte < 240U) {
			magnitude = 5;
		} else if (byte < 255U) {
			magnitude = 6;
		} else {
			magnitude = 7;
		}

		/* Records the classes of the byte. */
		state->utf8_last[byte] = (unsigned char)last;
		state->utf8_before[byte] = (unsigned char)before;
		state->signed_class[byte] = (unsigned char)magnitude;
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
				context = state->utf8_last[previous] | state->utf8_before[before_previous];
			} else {
				context = ((unsigned)state->signed_class[previous] << 3) | state->signed_class[before_previous];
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
 * copy length codes and the distance codes (RFC 9.2).  Their tables are in a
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

	/* Works out how many codes of each kind there are, and how many entries the pool needs at most. */
	literal_count = state->literal_trees;
	insert_count = state->block[BROTLI_BLOCK_INSERT].types;
	distance_count = state->distance_trees;
	distance_alphabet = 16U + (size_t)state->ndirect + ((size_t)48 << state->npostfix);
	pool_size = literal_count * BROTLI_TABLE_ROOM((size_t)256U) +
		    insert_count * BROTLI_TABLE_ROOM((size_t)704U) +
		    distance_count * BROTLI_TABLE_ROOM(distance_alphabet);

	/* Gets the array of codes and the pool their tables are in. */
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
		state->pool_used += state->literal_codes[i].size;
	}

	/* Reads the insert-and-copy length codes. */
	for (i = 0; i < insert_count; i++) {
		error = brotli_read_code(state, &state->insert_codes[i], 704, state->pool + state->pool_used);
		if (error != 0)
			return error;
		state->pool_used += state->insert_codes[i].size;
	}

	/* Reads the distance codes. */
	for (i = 0; i < distance_count; i++) {
		error = brotli_read_code(state, &state->distance_codes[i], (unsigned)distance_alphabet, state->pool + state->pool_used);
		if (error != 0)
			return error;
		state->pool_used += state->distance_codes[i].size;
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
