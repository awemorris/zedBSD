/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Construction of the Huffman decoding tables of inflate (RFC 1951, 3.2.2).
 *
 * All codes of one length are consecutive and follow the symbol order, and
 * shorter codes precede longer ones, so the lengths alone give every code.
 * A table is filled in passes over the lengths, with two arrays indexed by a
 * code length as the only working arrays.
 */

#include "inflate-huffman.h"

/* The code space: a code of length n takes 2^(15 - n) of its 2^15 units. */
#define INFLATE_HUFFMAN_SPACE		((uint32_t)1 << INFLATE_HUFFMAN_CODE_BITS)

/* The size of an array indexed by a code length, 0 to 15. */
#define INFLATE_HUFFMAN_LENGTHS		(INFLATE_HUFFMAN_CODE_BITS + 1)

static void set_empty(struct inflate_huffman *table);
static int count_lengths(const unsigned char *lengths, unsigned int symbol_count, unsigned int *counts, unsigned int *longest, uint32_t *taken_space);
static void set_first_codes(const unsigned int *counts, unsigned int *next_codes);
static unsigned int take_code(unsigned int *next_codes, unsigned int length);
static int reserve_second_stages(struct inflate_huffman *table, const unsigned char *lengths, unsigned int symbol_count, const unsigned int *counts, unsigned int *next_codes, unsigned int first_bits);
static void fill_codes(struct inflate_huffman *table, const unsigned char *lengths, unsigned int symbol_count, const unsigned int *counts, unsigned int *next_codes, unsigned int first_bits);
static void fill_cells(uint16_t *cells, unsigned int start, unsigned int step, unsigned int end, unsigned int cell);

/*
 * Builds a decoding table from the code lengths of an alphabet.
 *
 * The arguments, the refusals and the state after a refusal are stated with
 * the declaration in the header.
 */
int
inflate_huffman_build(
	struct inflate_huffman *table,
	const unsigned char *lengths,
	unsigned int symbol_count,
	int allow_unused)
{
	unsigned int counts[INFLATE_HUFFMAN_LENGTHS];
	unsigned int next_codes[INFLATE_HUFFMAN_LENGTHS];
	unsigned int longest;
	unsigned int first_bits;
	uint32_t taken_space;
	int error;

	/* Empties the table first, so that every refusal leaves it empty. */
	set_empty(table);

	/* Refuses an alphabet larger than the table is sized for. */
	if (symbol_count > INFLATE_HUFFMAN_SYMBOLS)
		return -1;

	/* Counts the codes of each length, refusing a length above 15. */
	error = count_lengths(lengths,
			      symbol_count,
			      counts,
			      &longest,
			      &taken_space);
	if (error != 0)
		return -1;

	/* Refuses lengths that ask for more codes than exist. */
	if (taken_space > INFLATE_HUFFMAN_SPACE)
		return -1;

	/* Refuses left-over codes unless the caller accepts them (RFC 1951, 3.2.7). */
	if (taken_space < INFLATE_HUFFMAN_SPACE && allow_unused == 0)
		return -1;

	/* Succeeded: with no code at all, the empty table is the result. */
	if (longest == 0)
		return 0;

	/* Sizes the first stage by the longest code. */
	first_bits = longest;

	/* A code past the limit of the first stage goes through the second. */
	if (first_bits > INFLATE_HUFFMAN_FIRST_BITS)
		first_bits = INFLATE_HUFFMAN_FIRST_BITS;

	/* Empties the first stage, so that a pattern without a code stays empty. */
	fill_cells(table->cells, 0, 1, 1u << first_bits, 0);

	/* Codes longer than the first stage need their sections reserved first. */
	if (longest > first_bits) {
		/* Reserves the sections and links them from the first stage. */
		error = reserve_second_stages(table,
					      lengths,
					      symbol_count,
					      counts,
					      next_codes,
					      first_bits);
		if (error != 0) {
			set_empty(table);
			return -1;
		}
	}

	/* Writes the symbol cells of both stages. */
	fill_codes(table,
		   lengths,
		   symbol_count,
		   counts,
		   next_codes,
		   first_bits);

	/* Publishes the width of the first stage, which makes the table usable. */
	table->first_bits = (uint16_t)first_bits;

	/* Succeeded: the table decodes the given code. */
	return 0;
}

/* Makes a table in which no symbol is ever found. */
static void
set_empty(
	struct inflate_huffman *table)
{
	/* A first stage of one empty cell matches nothing. */
	table->first_bits = 0;
	table->cells[0] = 0;
}

/* Counts the codes of each length and adds up the code space they take. */
static int
count_lengths(
	const unsigned char *lengths,
	unsigned int symbol_count,
	unsigned int *counts,
	unsigned int *longest,
	uint32_t *taken_space)
{
	unsigned int symbol;
	unsigned int length;

	/* Starts every count at zero; the count of length 0 stays zero. */
	for (length = 0; length < INFLATE_HUFFMAN_LENGTHS; length++)
		counts[length] = 0;

	/* Takes in the length of every symbol. */
	*longest = 0;
	*taken_space = 0;
	for (symbol = 0; symbol < symbol_count; symbol++) {
		/* Refuses a length before it is used as an index. */
		length = lengths[symbol];
		if (length > INFLATE_HUFFMAN_CODE_BITS)
			return -1;

		/* A symbol that is not used takes no part (RFC 1951, 3.2.7). */
		if (length == 0)
			continue;

		/* Counts the code (RFC 1951, 3.2.2, step 1) and its share of the space. */
		counts[length]++;
		*taken_space += (uint32_t)1 << (INFLATE_HUFFMAN_CODE_BITS - length);

		/* Keeps the longest length, which sizes the stages. */
		if (length > *longest)
			*longest = length;
	}

	/* Succeeded: every length is in range and counted. */
	return 0;
}

/* Sets the smallest code of every length. */
static void
set_first_codes(
	const unsigned int *counts,
	unsigned int *next_codes)
{
	unsigned int code;
	unsigned int length;

	/* Derives each smallest code from the length below it (RFC 1951, 3.2.2, step 2). */
	code = 0;
	next_codes[0] = 0;
	for (length = 1; length < INFLATE_HUFFMAN_LENGTHS; length++) {
		code = (code + counts[length - 1]) << 1;
		next_codes[length] = code;
	}
}

/* Takes the next code of a length and returns it with its bits reversed. */
static unsigned int
take_code(
	unsigned int *next_codes,
	unsigned int length)
{
	unsigned int reversed;

	/* Takes the code and moves the counter to the following one (RFC 1951, 3.2.2, step 3). */
	reversed = next_codes[length];
	next_codes[length]++;

	/* Reverses 16 bits, because a code is packed from its top bit (RFC 1951, 3.1.1). */
	reversed = ((reversed & 0x5555u) << 1) | ((reversed >> 1) & 0x5555u);
	reversed = ((reversed & 0x3333u) << 2) | ((reversed >> 2) & 0x3333u);
	reversed = ((reversed & 0x0f0fu) << 4) | ((reversed >> 4) & 0x0f0fu);
	reversed = ((reversed & 0x00ffu) << 8) | ((reversed >> 8) & 0x00ffu);

	/* Moves the reversed code down to the low bits. */
	reversed >>= 16 - length;

	/* Reports the code in the order in which the stream holds it. */
	return reversed;
}

/* Gives every first-stage cell that leads to long codes its own section. */
static int
reserve_second_stages(
	struct inflate_huffman *table,
	const unsigned char *lengths,
	unsigned int symbol_count,
	const unsigned int *counts,
	unsigned int *next_codes,
	unsigned int first_bits)
{
	unsigned int first_size;
	unsigned int next_free;
	unsigned int symbol;
	unsigned int length;
	unsigned int reversed;
	unsigned int index;
	unsigned int width;
	unsigned int size;
	unsigned int link;

	/* Starts the codes of every length from the smallest one. */
	set_first_codes(counts, next_codes);

	/* Marks each first-stage cell with the longest code tail behind it. */
	first_size = 1u << first_bits;
	for (symbol = 0; symbol < symbol_count; symbol++) {
		/* Only a code longer than the first stage needs a section. */
		length = lengths[symbol];
		if (length <= first_bits)
			continue;

		/* Takes the code to learn which first-stage cell it goes through. */
		reversed = take_code(next_codes, length);
		index = reversed & (first_size - 1);

		/* The section must be wide enough for its longest code. */
		if (table->cells[index] < length - first_bits)
			table->cells[index] = (uint16_t)(length - first_bits);
	}

	/* Places the sections one after another behind the first stage. */
	next_free = first_size;
	for (index = 0; index < first_size; index++) {
		/* A cell without a mark leads to no long code. */
		width = table->cells[index];
		if (width == 0)
			continue;

		/* Keeps every write inside the cells, which their number already ensures. */
		size = 1u << width;
		if (size > INFLATE_HUFFMAN_CELLS - next_free)
			return -1;

		/* Links the cell to its section, which starts empty. */
		link = INFLATE_HUFFMAN_CELL_LINK | (next_free << INFLATE_HUFFMAN_CELL_OFFSET_SHIFT) | width;
		table->cells[index] = (uint16_t)link;
		fill_cells(table->cells, next_free, 1, next_free + size, 0);
		next_free += size;
	}

	/* Succeeded: every long code has a section to be written in. */
	return 0;
}

/* Writes the cells of every used symbol. */
static void
fill_codes(
	struct inflate_huffman *table,
	const unsigned char *lengths,
	unsigned int symbol_count,
	const unsigned int *counts,
	unsigned int *next_codes,
	unsigned int first_bits)
{
	unsigned int first_size;
	unsigned int symbol;
	unsigned int length;
	unsigned int reversed;
	unsigned int cell;
	unsigned int link;
	unsigned int offset;
	unsigned int width;

	/* Starts the codes of every length from the smallest one again. */
	set_first_codes(counts, next_codes);

	/* Assigns the codes in symbol order (RFC 1951, 3.2.2, step 3). */
	first_size = 1u << first_bits;
	for (symbol = 0; symbol < symbol_count; symbol++) {
		/* A length of zero gets no code. */
		length = lengths[symbol];
		if (length == 0)
			continue;

		/* Takes the code of the symbol and forms its cell. */
		reversed = take_code(next_codes, length);
		cell = (symbol << INFLATE_HUFFMAN_CELL_SYMBOL_SHIFT) | length;

		/* A short code is written in the first stage, a long one in its section. */
		if (length <= first_bits) {
			/* Writes every index whose low bits are the code. */
			fill_cells(table->cells,
				   reversed,
				   1u << length,
				   first_size,
				   cell);
		} else {
			/* Finds the section that the first bits of the code lead to. */
			link = table->cells[reversed & (first_size - 1)];
			offset = (link & ~INFLATE_HUFFMAN_CELL_LINK) >> INFLATE_HUFFMAN_CELL_OFFSET_SHIFT;
			width = link & INFLATE_HUFFMAN_CELL_WIDTH_MASK;

			/* Writes every index whose low bits are the rest of the code. */
			fill_cells(table->cells + offset,
				   reversed >> first_bits,
				   1u << (length - first_bits),
				   1u << width,
				   cell);
		}
	}
}

/* Writes one cell value at every step from the start up to the end. */
static void
fill_cells(
	uint16_t *cells,
	unsigned int start,
	unsigned int step,
	unsigned int end,
	unsigned int cell)
{
	unsigned int index;

	/* Repeats the value for every setting of the bits above the step. */
	for (index = start; index < end; index += step)
		cells[index] = (uint16_t)cell;
}
