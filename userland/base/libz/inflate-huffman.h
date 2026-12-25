/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Huffman decoding tables for the "deflate" compressed data format.
 *
 * Reference: RFC 1951, sections 3.1.1, 3.2.2 and 3.2.5 to 3.2.7.
 *
 * A table is built from the code length of every symbol of an alphabet and is
 * looked up with the next bits of the stream.  The first stage is indexed by
 * at most nine bits.  A longer code goes through a link cell to a section of
 * the second stage.  A code is packed most significant bit first (3.1.1)
 * while the held bits fill from the least significant end, so a table is
 * indexed by the bit-reversed code.
 */

#ifndef LIBZ_INFLATE_HUFFMAN_H
#define LIBZ_INFLATE_HUFFMAN_H

#include <stdint.h>

/*
 * The most symbols an alphabet can have: the literal/length values 0 to 287
 * all take part in the code construction (RFC 1951, 3.2.6).
 */
#define INFLATE_HUFFMAN_SYMBOLS			288

/* The longest code: code lengths run from 0 to 15 (RFC 1951, 3.2.7). */
#define INFLATE_HUFFMAN_CODE_BITS		15

/* The most bits that index the first stage of a table. */
#define INFLATE_HUFFMAN_FIRST_BITS		9

/*
 * The number of cells of a table: 512 for the first stage and 408 for the
 * second stage, which is the most that 288 codes of at most 15 bits can ask
 * for behind a nine-bit first stage, whether or not codes are left over.
 */
#define INFLATE_HUFFMAN_CELLS			920

/*
 * The layout of a cell.
 *
 * An empty cell is zero.  A symbol cell is (symbol << 4 | length), where the
 * length is that of the whole code.  A link cell is
 * (0x8000 | offset << 3 | width): where a second-stage section starts in the
 * cells and how many bits index it.
 */
#define INFLATE_HUFFMAN_CELL_LINK		0x8000u
#define INFLATE_HUFFMAN_CELL_SYMBOL_SHIFT	4
#define INFLATE_HUFFMAN_CELL_LENGTH_MASK	0x000fu
#define INFLATE_HUFFMAN_CELL_OFFSET_SHIFT	3
#define INFLATE_HUFFMAN_CELL_WIDTH_MASK		0x0007u

/* What looking up the held bits can tell. */
enum inflate_huffman_result {
	/* A symbol is decided. */
	INFLATE_HUFFMAN_FOUND,

	/* The held bits do not decide a symbol yet. */
	INFLATE_HUFFMAN_SHORT,

	/* No code matches although 15 bits are held: the stream is corrupt. */
	INFLATE_HUFFMAN_NO_CODE
};

/*
 * The decoding table of one alphabet.
 *
 * The owner keeps it in its own memory and builds it again for each block.  A
 * table that was never built must not be looked up.
 */
struct inflate_huffman {
	/* The number of bits that index the first stage, 0 to 9. */
	uint16_t first_bits;

	/* The first stage, followed by the second-stage sections. */
	uint16_t cells[INFLATE_HUFFMAN_CELLS];
};

/*
 * Builds a decoding table from the code lengths of an alphabet (RFC 1951,
 * 3.2.2).
 *
 * lengths[0] to lengths[symbol_count - 1] are the code lengths of the
 * symbols, 0 to 15, where 0 marks a symbol that is not used.  A nonzero
 * allow_unused accepts a set that leaves some bit patterns without a code,
 * including a set with no code at all.
 *
 * Returns 0 when the table is built.  Returns -1 when there are more than 288
 * symbols, a length is above 15, the lengths ask for more codes than exist,
 * or codes are left over and allow_unused is zero.  After -1 the table is an
 * empty table, in which no symbol is ever found.  Nothing is allocated, and
 * neither pointer may be NULL.
 */
int inflate_huffman_build(struct inflate_huffman *table, const unsigned char *lengths, unsigned int symbol_count, int allow_unused);

/*
 * Looks up the symbol whose code starts the held bits.
 *
 * The low reservoir_fill bits of reservoir, 0 to 32 of them, are stream bits, and bit
 * 0 is the first of the stream (RFC 1951, 3.1.1).  The bits above them may
 * hold anything.  Neither the table nor the input is changed.
 *
 * Returns INFLATE_HUFFMAN_FOUND and writes *symbol (0 to 287) and
 * *code_length (1 to 15); the caller then consumes that many bits.  Returns
 * INFLATE_HUFFMAN_SHORT, only while reservoir_fill is below 15, when more bits
 * are needed to decide.  Returns INFLATE_HUFFMAN_NO_CODE, only with 15 bits
 * or more, when no code matches.  Nothing is written unless the result is
 * INFLATE_HUFFMAN_FOUND.
 */
static inline enum inflate_huffman_result
inflate_huffman_find(
	const struct inflate_huffman *table,
	uint32_t reservoir,
	unsigned int reservoir_fill,
	unsigned int *symbol,
	unsigned int *code_length)
{
	uint32_t index;
	unsigned int cell;
	unsigned int offset;
	unsigned int width;
	unsigned int length;

	/* Reads the first-stage cell that the low bits of the input select. */
	index = reservoir & (((uint32_t)1 << table->first_bits) - 1);
	cell = table->cells[index];

	/* A code longer than the first stage is found through a link. */
	if ((cell & INFLATE_HUFFMAN_CELL_LINK) != 0) {
		/* Reads the cell of the section that the following bits select. */
		offset = (cell & ~INFLATE_HUFFMAN_CELL_LINK) >> INFLATE_HUFFMAN_CELL_OFFSET_SHIFT;
		width = cell & INFLATE_HUFFMAN_CELL_WIDTH_MASK;
		index = (reservoir >> table->first_bits) & (((uint32_t)1 << width) - 1);
		cell = table->cells[offset + index];
	}

	/* Takes the length of the whole code, which is zero in an empty cell. */
	length = cell & INFLATE_HUFFMAN_CELL_LENGTH_MASK;

	/* An empty cell proves a bad stream only when no bit past the input chose it. */
	if (length == 0) {
		/* Some of the bits that could choose the cell have not arrived. */
		if (reservoir_fill < INFLATE_HUFFMAN_CODE_BITS)
			return INFLATE_HUFFMAN_SHORT;

		/* Reports that no code matches the input. */
		return INFLATE_HUFFMAN_NO_CODE;
	}

	/* A code that reaches past the input is not decided yet. */
	if (length > reservoir_fill)
		return INFLATE_HUFFMAN_SHORT;

	/* Hands over the symbol and the number of bits its code takes. */
	*symbol = cell >> INFLATE_HUFFMAN_CELL_SYMBOL_SHIFT;
	*code_length = length;

	/* Succeeded: a symbol is decided. */
	return INFLATE_HUFFMAN_FOUND;
}

#endif
