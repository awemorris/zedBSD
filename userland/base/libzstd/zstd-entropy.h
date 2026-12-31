/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the two parts of a compressed block's decoder share: the bit streams
 * and FSE tables (block.c), and the tables kept from block to block, whose
 * Huffman part literals.c fills.
 */

#ifndef LIBZSTD_ZSTD_ENTROPY_H
#define LIBZSTD_ZSTD_ENTROPY_H

#include <stddef.h>
#include <stdint.h>

#include "zstd-private.h"

/* The longest Huffman code. */
#define HUFFMAN_LOG_MOST	11U

/* The finest tables of the three codes of a sequence. */
#define LENGTH_LOG_MOST		9U
#define OFFSET_LOG_MOST		8U
#define MATCH_LOG_MOST		9U

/* The most symbols any FSE distribution has (the match length codes). */
#define SYMBOLS_MOST		53U

/*
 * A bit stream read from its end back.  The count low bits of held are those
 * loaded and not yet read, the next one highest; at bytes are not loaded yet.
 * past is set once more bits are read than the stream holds.
 */
struct zstd_back {
	const unsigned char *bytes;
	size_t at;
	uint64_t held;
	unsigned count;
	int past;
};

/* One cell of an FSE table: the symbol of a state, and how the next state is read. */
struct zstd_state {
	uint8_t symbol;
	uint8_t bits;
	uint16_t base;
};

/* An FSE table of 2 to the log cells; a log of 0 is the one symbol of cells[0]. */
struct zstd_fse {
	unsigned log;
	struct zstd_state *cells;
};

/*
 * What a compressed block leaves for the next one of the frame, and the
 * room it is decoded in.  zstd_tables_reset starts a frame.
 */
struct zstd_tables {
	/* The Huffman table by the next literal_log bits: symbol, and its length shifted by 8.  A log of 0 is no tree. */
	uint16_t literal[1U << HUFFMAN_LOG_MOST];
	unsigned literal_log;

	/* The tables of the sequences, which a later block may use again once ready is set. */
	struct zstd_fse lengths;
	struct zstd_fse offsets;
	struct zstd_fse matches;
	struct zstd_state length_cells[1U << LENGTH_LOG_MOST];
	struct zstd_state offset_cells[1U << OFFSET_LOG_MOST];
	struct zstd_state match_cells[1U << MATCH_LOG_MOST];
	int ready;

	/* The last three distances, newest first; 1, 4, 8 at a frame's start. */
	uint32_t recent[3];

	/* The literals of the block being decoded. */
	unsigned char literals[ZSTD_BLOCK_MAX + 8U];
};

/*
 * Reads the literals section of a block: literals points at the count
 * literals (in the block itself when they are stored as they are) and used is
 * the bytes of the section.  At most limit literals.  0 or a ZSTD_ErrorCode.
 */
int zstd_literals_decode(struct zstd_tables *tables, const unsigned char *block, size_t length, size_t limit, const unsigned char **literals, size_t *count, size_t *used);

/* The place of the highest 1 bit of a value that is not 0. */
unsigned zstd_highest_bit(uint32_t value);

/* Reads a little-endian number of up to 4 bytes. */
uint32_t zstd_le(const unsigned char *bytes, size_t count);

/* Starts a bit stream at the end of its bytes; 0 or a ZSTD_ErrorCode. */
int zstd_back_open(struct zstd_back *back, const unsigned char *bytes, size_t length);

/* The next count bits (0 to 32) without reading them; those past the stream's start are 0. */
uint32_t zstd_back_peek(struct zstd_back *back, unsigned count);

/* Reads the next count bits (0 to 32), marking the stream once it runs out. */
uint32_t zstd_back_read(struct zstd_back *back, unsigned count);

/* How many bits of a stream are still unread. */
size_t zstd_back_left(const struct zstd_back *back);

/*
 * Reads the description of an FSE distribution of symbols 0 to symbol_most
 * at most, with a table of at most 2 to the log_most.  counts (SYMBOLS_MOST
 * entries) gets the shares, -1 for "less than 1"; 0 or a ZSTD_ErrorCode.
 */
int zstd_read_distribution(const unsigned char *bytes, size_t length, unsigned log_most, unsigned symbol_most, int16_t *counts, unsigned *symbols, unsigned *log, size_t *used);

/* Builds the table of a distribution whose shares add up to 2 to the log, into table->cells. */
void zstd_build_fse(struct zstd_fse *table, const int16_t *counts, unsigned symbols, unsigned log);

#endif
