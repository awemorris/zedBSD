/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lookup table of one Huffman code.
 *
 * The code words of a JPEG code are the binary
 * numbers counted up from zero, one bit longer at each new length.  Written in
 * 16 bits and padded with any tail, the code words therefore own consecutive
 * pieces of the 65536 bit strings, one piece after another in symbol order,
 * starting at the bottom.  This module keeps one position in that space while it
 * walks the symbols, and writes each piece into the table.
 */

#include <string.h>

#include "code_table.h"

/* The number of 16-bit strings, which the code words divide among themselves. */
#define CODE_SPACE 0x10000U

/* The bits of a 16-bit string that lie below the index of the first level. */
#define BELOW_ROOT_BITS (ZJPEG_CODE_LENGTHS - ZJPEG_CODE_ROOT_BITS)

/* The four bits of a symbol that give the number of bits of its value. */
#define SYMBOL_SIZE_MASK 0x0f

/* The number of symbols in each typical AC code of T.81 K.3.2. */
#define TYPICAL_AC_SYMBOLS 162

/* The number of symbols in each typical DC code of T.81 K.3.1. */
#define TYPICAL_DC_SYMBOLS 12

/*
 * The counts of code words of the typical codes, for the lengths 1 to 16.
 *
 * The first index is 0 for the DC code and 1 for the AC code, the second 0 for
 * luminance and 1 for chrominance.  A file that leaves a table out is decoded
 * with these.
 *
 * ITU-T T.81 (09/92) K.3.3.1 and K.3.3.2, which state Tables K.3 to K.6 in the
 * form a table-specification segment carries them.
 */
static const uint8_t typical_counts[2][2][ZJPEG_CODE_LENGTHS] = {
	{
		{ 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 }
	},
	{
		{ 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d },
		{ 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77 }
	}
};

/*
 * The symbols of both typical DC codes, in the order of their code words.
 *
 * ITU-T T.81 (09/92) K.3.3.1.
 */
static const uint8_t typical_dc_symbols[TYPICAL_DC_SYMBOLS] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b
};

/*
 * The symbols of the typical AC codes, in the order of their code words.
 *
 * The first is for luminance and the second for chrominance.
 *
 * ITU-T T.81 (09/92) K.3.3.2.
 */
static const uint8_t typical_ac_symbols[2][TYPICAL_AC_SYMBOLS] = {
	{
		0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
		0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
		0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
		0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
		0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
		0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
		0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
		0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
		0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
		0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
		0xf9, 0xfa
	},
	{
		0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
		0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
		0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
		0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
		0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
		0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
		0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
		0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
		0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
		0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
		0xf9, 0xfa
	}
};

static int check_code(const uint8_t *counts, const uint8_t *symbols, int highest);
static void place_short_code(struct zjpeg_code_table *table, uint32_t position, int length, int symbol);
static int open_second_level(struct zjpeg_code_table *table, const uint8_t *counts, uint32_t prefix, uint32_t *next_free);
static void place_long_code(struct zjpeg_code_table *table, uint32_t position, int length, int symbol);
static int owning_length(const uint8_t *counts, uint32_t position);
static int value_of_bits(uint32_t bits, int size);
static uint32_t symbol_entry(int drop, int symbol);
static void fill_entries(uint32_t *entry, uint32_t count, uint32_t contents);

/*
 * Builds the table of one code, whose code words are those of ITU-T T.81
 * (09/92) Annex C.
 */
int
zjpeg_code_table_build(
	struct zjpeg_code_table *table,
	const uint8_t *counts,
	const uint8_t *symbols,
	int highest)
{
	uint32_t position;
	uint32_t prefix;
	uint32_t open_prefix;
	uint32_t next_free;
	int length;
	int remaining;
	int symbol;
	int used;
	int error;

	/* Refuses an unusable code before anything is written. */
	error = check_code(counts, symbols, highest);
	if (error != 0)
		return -1;

	/* Makes every entry one that starts no code word. */
	memset(table->entry, 0, sizeof(table->entry));

	/*
	 * Walks the code words in their order, each one taking the next piece of
	 * the 16-bit strings.  No second level is open yet, which the prefix past
	 * the last entry of the first level stands for.
	 */
	position = 0;
	used = 0;
	open_prefix = ZJPEG_CODE_ROOT_ENTRIES;
	next_free = ZJPEG_CODE_ROOT_ENTRIES;
	for (length = 1; length <= ZJPEG_CODE_LENGTHS; length++) {
		for (remaining = counts[length - 1]; remaining > 0; remaining--) {
			/* Takes the next symbol, whose code word has this length. */
			symbol = symbols[used];

			/* Writes the entries of the code word on the level it belongs to. */
			if (length <= ZJPEG_CODE_ROOT_BITS) {
				place_short_code(table, position, length, symbol);
			} else {
				prefix = position >> BELOW_ROOT_BITS;

				/* Code words under one prefix follow one another, so a new prefix opens once. */
				if (prefix != open_prefix) {
					error = open_second_level(table, counts, prefix, &next_free);
					if (error != 0)
						return -1;

					/* Remembers the prefix that is open now. */
					open_prefix = prefix;
				}

				/* Writes the entries of the code word on the second level. */
				place_long_code(table, position, length, symbol);
			}

			/* Moves on to the symbol and the piece after this one. */
			used++;
			position += CODE_SPACE >> length;
		}
	}

	/* Succeeded: the table describes the whole code. */
	return 0;
}

/*
 * Copies one of the typical codes of T.81 K.3 to the caller's arrays.
 */
int
zjpeg_code_table_typical(
	int for_ac_coefficients,
	int index,
	uint8_t *counts,
	uint8_t *symbols)
{
	const uint8_t *source;
	size_t source_count;
	int kind;

	/* Refuses an index below that of the luminance code. */
	if (index < 0)
		return -1;

	/* Refuses an index above that of the chrominance code. */
	if (index > 1)
		return -1;

	/* Chooses the symbols of the wanted class. */
	if (for_ac_coefficients != 0) {
		kind = 1;
		source = typical_ac_symbols[index];
		source_count = TYPICAL_AC_SYMBOLS;
	} else {
		kind = 0;
		source = typical_dc_symbols;
		source_count = TYPICAL_DC_SYMBOLS;
	}

	/* Copies the counts, and the symbols followed by zeros. */
	memcpy(counts, typical_counts[kind][index], ZJPEG_CODE_LENGTHS);
	memset(symbols, 0, ZJPEG_CODE_SYMBOLS);
	memcpy(symbols, source, source_count);

	/* Succeeded: the arrays hold the code. */
	return 0;
}

/*
 * Tells whether a code is usable: not too many symbols, room for every code word
 * with the all-ones word left free, and no symbol above the limit.
 */
static int
check_code(
	const uint8_t *counts,
	const uint8_t *symbols,
	int highest)
{
	uint32_t space;
	uint32_t total;
	uint32_t i;
	int length;

	/* Adds up the symbols and the 16-bit strings their code words take. */
	total = 0;
	space = 0;
	for (length = 1; length <= ZJPEG_CODE_LENGTHS; length++) {
		total += counts[length - 1];
		space += (uint32_t)counts[length - 1] * (CODE_SPACE >> length);

		/* Stops as soon as there are more symbols than a code can have. */
		if (total > ZJPEG_CODE_SYMBOLS)
			return -1;
	}

	/*
	 * The pieces follow one another from zero, so a word of ones only, or a
	 * word that does not fit its length, exists exactly when they reach the
	 * end of the space (T.81 Annex C keeps the all-ones word free).
	 */
	if (space >= CODE_SPACE)
		return -1;

	/* Refuses a symbol above the limit of this kind of code. */
	for (i = 0; i < total; i++) {
		if ((int)symbols[i] > highest)
			return -1;
	}

	/* Succeeded: the code is usable. */
	return 0;
}

/*
 * Writes the first-level entries of a code word of at most ZJPEG_CODE_ROOT_BITS
 * bits.  Where the bits of its value also fit, each setting of them gets its own
 * run of entries that already holds the value.
 */
static void
place_short_code(
	struct zjpeg_code_table *table,
	uint32_t position,
	int length,
	int symbol)
{
	uint32_t first;
	uint32_t run;
	uint32_t bits;
	uint32_t contents;
	int size;
	int value;

	/* Finds the first entry of the code word and the number of its value bits. */
	first = position >> BELOW_ROOT_BITS;
	size = symbol & SYMBOL_SIZE_MASK;

	/* A value that does not fit is read after the code word, by the caller. */
	if (length + size > ZJPEG_CODE_ROOT_BITS) {
		contents = symbol_entry(length, symbol);
		fill_entries(&table->entry[first], 1U << (ZJPEG_CODE_ROOT_BITS - length), contents);
		return;
	}

	/*
	 * The value bits follow the code word, and the bits after them do not
	 * matter.  A symbol of size zero has one setting and the value zero.
	 */
	run = 1U << (ZJPEG_CODE_ROOT_BITS - length - size);
	for (bits = 0; bits < (1U << size); bits++) {
		value = value_of_bits(bits, size);
		contents = symbol_entry(length + size, symbol);
		contents |= ZJPEG_CODE_HAS_VALUE;
		contents |= ((uint32_t)value & 0xffffU) << ZJPEG_CODE_VALUE_SHIFT;
		fill_entries(&table->entry[first + bits * run], run, contents);
	}
}

/*
 * Reserves the second-level entries of one prefix and links the first level to
 * them.  The table is sized for every usable code, so failing is only a guard.
 */
static int
open_second_level(
	struct zjpeg_code_table *table,
	const uint8_t *counts,
	uint32_t prefix,
	uint32_t *next_free)
{
	uint32_t last;
	uint32_t count;
	uint32_t link;
	int further;

	/*
	 * Code words get longer as the position rises, so the longest one under the
	 * prefix is the one that owns the last string under it.
	 */
	last = ((prefix + 1U) << BELOW_ROOT_BITS) - 1U;
	further = owning_length(counts, last) - ZJPEG_CODE_ROOT_BITS;
	count = 1U << further;

	/* Never writes beyond the end of the table. */
	if (*next_free + count > ZJPEG_CODE_ENTRIES)
		return -1;

	/* Writes the bridge to the entries that were reserved. */
	link = ZJPEG_CODE_IS_LINK;
	link |= (uint32_t)further << ZJPEG_CODE_SIZE_SHIFT;
	link |= *next_free << ZJPEG_CODE_VALUE_SHIFT;
	table->entry[prefix] = link;
	*next_free += count;

	/* Succeeded: the prefix has its second level. */
	return 0;
}

/*
 * Writes the second-level entries of a code word longer than
 * ZJPEG_CODE_ROOT_BITS bits, whose prefix is already open.
 */
static void
place_long_code(
	struct zjpeg_code_table *table,
	uint32_t position,
	int length,
	int symbol)
{
	uint32_t link;
	uint32_t base;
	uint32_t offset;
	uint32_t count;
	int further;

	/* Reads the size and the place of the second level from the bridge. */
	link = table->entry[position >> BELOW_ROOT_BITS];
	further = (int)((link >> ZJPEG_CODE_SIZE_SHIFT) & 0x0fU);
	base = link >> ZJPEG_CODE_VALUE_SHIFT;

	/* Finds the run of strings under the prefix that begin with the code word. */
	offset = (position & ((1U << BELOW_ROOT_BITS) - 1U)) >> (BELOW_ROOT_BITS - further);
	count = 1U << (ZJPEG_CODE_ROOT_BITS + further - length);

	/* Writes the symbol in each of them. */
	fill_entries(&table->entry[base + offset], count, symbol_entry(length, symbol));
}

/*
 * Gives the length of the code word that owns a 16-bit string, or the longest
 * length in use when the string lies above every code word.
 */
static int
owning_length(
	const uint8_t *counts,
	uint32_t position)
{
	uint32_t end;
	int longest;
	int length;

	/* Raises the end of the used space one length at a time. */
	end = 0;
	longest = 0;
	for (length = 1; length <= ZJPEG_CODE_LENGTHS; length++) {
		if (counts[length - 1] != 0) {
			longest = length;
			end += (uint32_t)counts[length - 1] * (CODE_SPACE >> length);

			/* The string lies inside the code words of this length. */
			if (position < end)
				return length;
		}
	}

	/* Succeeded: the string is above all code words. */
	return longest;
}

/*
 * Turns the bits that follow a code word into the value they stand for
 * (T.81 F.1.2.1 and Table F.2).
 */
static int
value_of_bits(
	uint32_t bits,
	int size)
{
	/* No bits stand for the value zero. */
	if (size == 0)
		return 0;

	/* A leading one marks a positive value, which is the bits themselves. */
	if (bits >= (1U << (size - 1)))
		return (int)bits;

	/* Succeeded: a leading zero marks a negative value. */
	return (int)bits - (int)(1U << size) + 1;
}

/*
 * Makes an entry that names a symbol and accounts for some bits.  The symbol's
 * low four bits land in the SIZE field and its high four in the RUN field.
 */
static uint32_t
symbol_entry(
	int drop,
	int symbol)
{
	uint32_t contents;

	contents = (uint32_t)drop;
	contents |= (uint32_t)symbol << ZJPEG_CODE_SIZE_SHIFT;

	/* Succeeded: the entry without a value. */
	return contents;
}

/* Writes the same contents into a run of entries. */
static void
fill_entries(
	uint32_t *entry,
	uint32_t count,
	uint32_t contents)
{
	uint32_t i;

	/* Fills the run. */
	for (i = 0; i < count; i++)
		entry[i] = contents;
}
