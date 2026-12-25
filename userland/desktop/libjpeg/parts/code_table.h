/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lookup table of one Huffman code.
 *
 * A JPEG file gives a code as the number of code words of each length and the
 * symbols in the order of their code words.  This module turns that into a table
 * that is indexed with the next bits of the data, and checks it.  Where the bits
 * that select a value follow its code word closely enough, one lookup gives the
 * value as well.
 */

#ifndef ZJPEG_CODE_TABLE_H
#define ZJPEG_CODE_TABLE_H

#include <stdint.h>

/* The number of code lengths, and so the longest code word in bits. */
#define ZJPEG_CODE_LENGTHS 16

/* The number of symbols a code can have. */
#define ZJPEG_CODE_SYMBOLS 256

/* The number of bits that index the first level of the table. */
#define ZJPEG_CODE_ROOT_BITS 10

/* The number of entries on the first level. */
#define ZJPEG_CODE_ROOT_ENTRIES 1024

/*
 * The number of entries on both levels.
 *
 * The code words beyond the root need at most 256 + 124 + 64 = 444 entries:
 * one for each symbol where all words under a prefix have the same length,
 * 4 + 8 + 16 + 32 + 64 where the length changes under a prefix, and 64 for the
 * last prefix, which need not be full.
 */
#define ZJPEG_CODE_ENTRIES 1472

/*
 * The fields of an entry.
 *
 * An entry of zero belongs to bits that start no code word.
 *
 * DROP is the number of bits the entry accounts for.  It is the length of the
 * code word, and with HAS_VALUE the bits of the value are included.
 *
 * HAS_VALUE says that VALUE holds the finished value.  It is set exactly when
 * the code word and the bits of its value together are no longer than
 * ZJPEG_CODE_ROOT_BITS.  A symbol whose SIZE is zero has the value zero.
 *
 * IS_LINK marks a first-level entry whose code words are longer than
 * ZJPEG_CODE_ROOT_BITS.  SIZE is then the number of further bits that index the
 * second level, 1..6, VALUE is the index in entry[] where that part of the
 * second level begins, and DROP and RUN are zero.
 *
 * SIZE and RUN are the low and the high four bits of the symbol.  Together, as
 * (entry >> ZJPEG_CODE_SIZE_SHIFT) & 0xff, they are the symbol itself.
 *
 * VALUE is a 16-bit number in two's complement.
 */
#define ZJPEG_CODE_DROP_MASK 0x0000001fU
#define ZJPEG_CODE_HAS_VALUE 0x00000040U
#define ZJPEG_CODE_IS_LINK 0x00000080U
#define ZJPEG_CODE_SIZE_SHIFT 8
#define ZJPEG_CODE_RUN_SHIFT 12
#define ZJPEG_CODE_VALUE_SHIFT 16

/*
 * One code, ready for decoding.
 *
 * The first ZJPEG_CODE_ROOT_ENTRIES entries are indexed with the next
 * ZJPEG_CODE_ROOT_BITS bits of the data, the first bit highest.  The second level
 * follows them.  The caller owns the storage; nothing points into it.
 */
struct zjpeg_code_table {
	uint32_t entry[ZJPEG_CODE_ENTRIES];
};

/*
 * Builds the table of one code (ITU-T T.81 (09/92) Annex C; F.1.2.1 and F.1.2.2
 * give what the symbols mean).
 *
 * Input: `counts` holds ZJPEG_CODE_LENGTHS numbers, the first one for the code
 * words of one bit.  `symbols` holds ZJPEG_CODE_SYMBOLS symbols, of which only as
 * many as the counts add up to are looked at.  `highest` is the largest symbol
 * the code may have: 15 for the differences of the DC coefficients, 255 for AC.
 *
 * Returns 0 and fills the whole table, or returns -1 when the code is not
 * usable; the contents of the table are then unspecified.  A code is not usable
 * when it has more than ZJPEG_CODE_SYMBOLS code words, when a length has more
 * code words than the shorter ones leave room for, when a code word consists of
 * ones only, or when a symbol is larger than `highest`.  A code without any code
 * word is usable, and has no code word for any data.
 */
int zjpeg_code_table_build(struct zjpeg_code_table *table, const uint8_t *counts, const uint8_t *symbols, int highest);

/*
 * Gives one of the typical codes of ITU-T T.81 (09/92) K.3, which stand in for a
 * table that a file does not define.
 *
 * `for_ac_coefficients` is zero for the code of the DC differences and nonzero
 * for the AC code; `index` is 0 for luminance and 1 for chrominance.
 * `counts` receives ZJPEG_CODE_LENGTHS numbers and `symbols`
 * ZJPEG_CODE_SYMBOLS symbols, in the form zjpeg_code_table_build() takes; the
 * symbols after the last code word are zero.
 *
 * Returns 0, or -1 without writing anything when there is no such code.
 */
int zjpeg_code_table_typical(int for_ac_coefficients, int index, uint8_t *counts, uint8_t *symbols);

#endif
