/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoder of a compressed block (RFC 8878): the literals (literals.c),
 * then the sequences, whose three codes are FSE coded, and the execution of
 * the sequences over the frame's history.  The bit streams and the FSE tables
 * that the Huffman literals use as well are here.
 *
 * The Huffman and FSE data are bit streams read from their last byte back to
 * their first.  The block comes from outside and may be anything: every size
 * and every code is checked before it is used, nothing is read outside the
 * block or the history, nothing is written past the block's limit, and every
 * loop is bounded by a size checked before it.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "zstd-private.h"
#include "zstd-entropy.h"

/* The number of codes of each kind of a sequence. */
#define LENGTH_CODES		36U
#define MATCH_CODES		53U
#define OFFSET_CODES		32U

/* The accuracy of the predefined distributions, and the number of offset codes theirs gives. */
#define DEFAULT_LENGTH_LOG	6U
#define DEFAULT_OFFSET_CODES	29U
#define DEFAULT_OFFSET_LOG	5U
#define DEFAULT_MATCH_LOG	6U

/* The length a literals length code stands for, before its extra bits. */
static const uint32_t length_base[LENGTH_CODES] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
	16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096,
	8192, 16384, 32768, 65536
};

/* The number of extra bits of a literals length code. */
static const uint8_t length_bits[LENGTH_CODES] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12,
	13, 14, 15, 16
};

/* The length a match length code stands for, before its extra bits. */
static const uint32_t match_base[MATCH_CODES] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18,
	19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34,
	35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051,
	4099, 8195, 16387, 32771, 65539
};

/* The number of extra bits of a match length code. */
static const uint8_t match_bits[MATCH_CODES] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11,
	12, 13, 14, 15, 16
};

/* The predefined distribution of the literals length codes. */
static const int8_t default_lengths[LENGTH_CODES] = {
	4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1,
	2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1,
	-1, -1, -1, -1
};

/* The predefined distribution of the offset codes. */
static const int8_t default_offsets[DEFAULT_OFFSET_CODES] = {
	1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1
};

/* The predefined distribution of the match length codes. */
static const int8_t default_matches[MATCH_CODES] = {
	1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1,
	-1, -1, -1, -1, -1
};

static uint32_t zstd_forward(const unsigned char *bytes, size_t length, size_t bit, unsigned count);
static int zstd_sequence_table(struct zstd_fse *table, unsigned mode, const int8_t *defaults, unsigned default_count, unsigned default_log, unsigned log_most, unsigned symbol_most, int ready, const unsigned char *bytes, size_t length, size_t *at);
static int zstd_sequences(struct zstd_tables *tables, struct zstd_history *history, const unsigned char *bytes, size_t length, const unsigned char *literals, size_t literal_count, size_t limit);
static int zstd_run_sequences(struct zstd_tables *tables, struct zstd_history *history, struct zstd_back *back, size_t sequences, const unsigned char *literals, size_t literal_count, size_t limit);
static uint32_t zstd_offset(uint32_t *recent, uint64_t value, size_t literal_length);

/*
 * Decodes a compressed block whole: at most limit bytes are added at
 * history->bytes + made, and made moves past them.
 */
int
zstd_block_decode(
	struct zstd_tables *tables,
	struct zstd_history *history,
	const unsigned char *block,
	size_t length,
	size_t limit)
{
	const unsigned char *literals;
	size_t literal_count;
	size_t used;
	int error;

	/* The literals come first. */
	error = zstd_literals_decode(tables, block, length, limit, &literals, &literal_count, &used);
	if (error != 0)
		return error;

	/* The sequences are the rest of the block. */
	error = zstd_sequences(tables, history, block + used, length - used, literals, literal_count, limit);
	if (error != 0)
		return error;

	/* Succeeded: the block's output is in the history. */
	return 0;
}

/*
 * Makes the tables of a decoder.
 */
struct zstd_tables *
zstd_tables_new(void)
{
	struct zstd_tables *tables;

	/* Takes the memory. */
	tables = calloc(1, sizeof(*tables));
	if (tables == NULL)
		return NULL;

	/* Each table has its own cells. */
	tables->lengths.cells = tables->length_cells;
	tables->offsets.cells = tables->offset_cells;
	tables->matches.cells = tables->match_cells;
	zstd_tables_reset(tables);

	/* Succeeded: the tables. */
	return tables;
}

/*
 * Forgets what the blocks of the last frame left behind.
 */
void
zstd_tables_reset(
	struct zstd_tables *tables)
{
	/* No tree and no tables to use again. */
	tables->literal_log = 0;
	tables->ready = 0;

	/* The distances every frame starts from. */
	tables->recent[0] = 1;
	tables->recent[1] = 4;
	tables->recent[2] = 8;
}

/*
 * Frees the tables of a decoder.
 */
void
zstd_tables_free(
	struct zstd_tables *tables)
{
	/* Gives the memory back. */
	free(tables);
}

/*
 * Finds the place of the highest 1 bit of a value that is not 0.
 */
unsigned
zstd_highest_bit(
	uint32_t value)
{
	unsigned place;

	/* Shifts down until the last 1 is at the bottom. */
	place = 0;
	while (value > 1U) {
		value >>= 1;
		place++;
	}

	/* Succeeded: the place. */
	return place;
}

/*
 * Reads a little-endian number of up to 4 bytes.
 */
uint32_t
zstd_le(
	const unsigned char *bytes,
	size_t count)
{
	uint32_t value;
	size_t at;

	/* Puts the bytes in from the highest down. */
	value = 0;
	for (at = count; at > 0; at--)
		value = (value << 8) | bytes[at - 1U];

	/* Succeeded: the number. */
	return value;
}

/*
 * Starts a bit stream at the bit below the highest 1 of its last byte.
 */
int
zstd_back_open(
	struct zstd_back *back,
	const unsigned char *bytes,
	size_t length)
{
	unsigned last;

	/* The last byte holds the mark that ends the stream, so it is not 0. */
	if (length == 0)
		return ZSTD_error_corruption_detected;
	last = bytes[length - 1U];
	if (last == 0)
		return ZSTD_error_corruption_detected;

	/* The bits under the mark are loaded. */
	back->bytes = bytes;
	back->at = length - 1U;
	back->held = last;
	back->count = zstd_highest_bit(last);
	back->past = 0;

	/* Succeeded: the stream is at its first bit. */
	return 0;
}

/*
 * Looks at the next count bits (0 to 32); those past the stream's start are 0.
 */
uint32_t
zstd_back_peek(
	struct zstd_back *back,
	unsigned count)
{
	uint64_t value;
	uint64_t mask;

	/* No bits are no value. */
	if (count == 0)
		return 0;

	/* Loads the bytes before while there is room for them. */
	while (back->count <= 56U && back->at > 0) {
		back->at--;
		back->held = (back->held << 8) | back->bytes[back->at];
		back->count += 8U;
	}

	/* Takes the highest of the unread bits, with zeros below the start. */
	if (back->count >= count)
		value = back->held >> (back->count - count);
	else
		value = back->held << (count - back->count);
	mask = ((uint64_t)1 << count) - 1U;

	/* Succeeded: the bits. */
	return (uint32_t)(value & mask);
}

/*
 * Reads the next count bits (0 to 32), marking the stream once it runs out.
 */
uint32_t
zstd_back_read(
	struct zstd_back *back,
	unsigned count)
{
	uint32_t value;

	/* Looks at them, then moves past them. */
	value = zstd_back_peek(back, count);
	if (count > back->count) {
		back->count = 0;
		back->past = 1;
	} else {
		back->count -= count;
	}

	/* Succeeded: the bits. */
	return value;
}

/*
 * Counts the bits of a stream that are still unread.
 */
size_t
zstd_back_left(
	const struct zstd_back *back)
{
	/* The bytes not loaded and the bits loaded. */
	return back->at * 8U + back->count;
}

/*
 * Reads the description of an FSE distribution: the accuracy and the share of
 * each symbol.  counts gets symbols entries (-1 for "less than 1") and used
 * the bytes the description takes.
 */
int
zstd_read_distribution(
	const unsigned char *bytes,
	size_t length,
	unsigned log_most,
	unsigned symbol_most,
	int16_t *counts,
	unsigned *symbols,
	unsigned *log,
	size_t *used)
{
	uint32_t remaining;
	uint32_t small;
	uint32_t value;
	uint32_t repeat;
	uint32_t repeated;
	size_t bit;
	unsigned width;
	unsigned symbol;
	unsigned accuracy;
	int share;

	/* The accuracy is in the low four bits of the first byte. */
	if (length == 0)
		return ZSTD_error_corruption_detected;
	accuracy = (bytes[0] & 0x0fU) + 5U;
	if (accuracy > log_most)
		return ZSTD_error_corruption_detected;

	/* Shares out the table's size, one symbol after another, until 1 of it remains. */
	bit = 4;
	remaining = ((uint32_t)1 << accuracy) + 1U;
	symbol = 0;
	while (remaining > 1U) {
		if (symbol > symbol_most)
			return ZSTD_error_corruption_detected;

		/* Values that fit one bit less than the rest take one bit less. */
		width = zstd_highest_bit(remaining) + 1U;
		small = ((uint32_t)1 << width) - 1U - remaining;
		value = zstd_forward(bytes, length, bit, width - 1U);
		if (value < small) {
			bit += width - 1U;
		} else {
			value = zstd_forward(bytes, length, bit, width);
			if (value >= (uint32_t)1 << (width - 1U))
				value -= small;
			bit += width;
		}

		/* The share is the value less 1; "less than 1" counts as 1. */
		share = (int)value - 1;
		counts[symbol] = (int16_t)share;
		symbol++;
		if (share < 0)
			remaining -= 1U;
		else
			remaining -= (uint32_t)share;

		/* After a share of 0 come 2-bit counts of further symbols of 0, while they are 3. */
		if (share != 0)
			continue;
		do {
			repeat = zstd_forward(bytes, length, bit, 2U);
			bit += 2U;
			for (repeated = 0; repeated < repeat; repeated++) {
				if (symbol > symbol_most)
					return ZSTD_error_corruption_detected;
				counts[symbol] = 0;
				symbol++;
			}
		} while (repeat == 3U);
	}

	/* The shares must fill the table exactly, within the bytes there are. */
	if (remaining != 1U)
		return ZSTD_error_corruption_detected;
	if ((bit + 7U) / 8U > length)
		return ZSTD_error_corruption_detected;

	*symbols = symbol;
	*log = accuracy;
	*used = (bit + 7U) / 8U;

	/* Succeeded: the distribution. */
	return 0;
}

/*
 * Builds the table of a distribution whose shares add up to 2 to the log.
 */
void
zstd_build_fse(
	struct zstd_fse *table,
	const int16_t *counts,
	unsigned symbols,
	unsigned log)
{
	uint32_t next[SYMBOLS_MOST];
	struct zstd_state *cells;
	uint32_t size;
	uint32_t step;
	uint32_t position;
	uint32_t share;
	uint32_t number;
	int32_t high;
	unsigned symbol;
	unsigned bits;
	uint32_t at;

	cells = table->cells;
	size = (uint32_t)1 << log;

	/* The symbols of "less than 1" get one cell each, from the end back. */
	high = (int32_t)size - 1;
	for (symbol = 0; symbol < symbols; symbol++) {
		if (counts[symbol] < 0) {
			cells[high].symbol = (uint8_t)symbol;
			high--;
		}
	}

	/* The others are spread over the rest with a step that reaches every cell. */
	step = (size >> 1) + (size >> 3) + 3U;
	position = 0;
	for (symbol = 0; symbol < symbols; symbol++) {
		for (at = 0; (int32_t)at < counts[symbol]; at++) {
			cells[position].symbol = (uint8_t)symbol;
			do {
				position = (position + step) & (size - 1U);
			} while ((int32_t)position > high);
		}
	}

	/* Numbers the states of each symbol from its share. */
	for (symbol = 0; symbol < symbols; symbol++) {
		next[symbol] = (uint32_t)counts[symbol];
		if (counts[symbol] < 0)
			next[symbol] = 1;
	}

	/* In state order, each state's number gives the bits it reads and where they start. */
	for (at = 0; at < size; at++) {
		symbol = cells[at].symbol;
		number = next[symbol];
		next[symbol] = number + 1U;
		bits = log - zstd_highest_bit(number);
		share = number << bits;
		cells[at].bits = (uint8_t)bits;
		cells[at].base = (uint16_t)(share - size);
	}

	table->log = log;
}

/* Reads count bits (0 to 16) from the start of a forward stream at bit; bytes past the end read as 0. */
static uint32_t
zstd_forward(
	const unsigned char *bytes,
	size_t length,
	size_t bit,
	unsigned count)
{
	uint32_t value;
	uint32_t one;
	unsigned at;

	/* Gathers the bits from the lowest up. */
	value = 0;
	for (at = 0; at < count; at++) {
		if ((bit + at) / 8U >= length)
			break;
		one = (uint32_t)(bytes[(bit + at) / 8U] >> ((bit + at) % 8U)) & 1U;
		value |= one << at;
	}

	/* Succeeded: the bits. */
	return value;
}

/* Sets up the table of one of the sequence codes as its mode says. */
static int
zstd_sequence_table(
	struct zstd_fse *table,
	unsigned mode,
	const int8_t *defaults,
	unsigned default_count,
	unsigned default_log,
	unsigned log_most,
	unsigned symbol_most,
	int ready,
	const unsigned char *bytes,
	size_t length,
	size_t *at)
{
	int16_t counts[SYMBOLS_MOST];
	size_t used;
	unsigned symbols;
	unsigned symbol;
	unsigned log;
	int error;

	/* The four modes: predefined, one symbol, described, and the last table again. */
	switch (mode) {
	case 0:
		for (symbol = 0; symbol < default_count; symbol++)
			counts[symbol] = defaults[symbol];
		zstd_build_fse(table, counts, default_count, default_log);
		break;
	case 1:
		if (*at >= length)
			return ZSTD_error_corruption_detected;
		symbol = bytes[*at];
		if (symbol > symbol_most)
			return ZSTD_error_corruption_detected;
		table->log = 0;
		table->cells[0].symbol = (uint8_t)symbol;
		table->cells[0].bits = 0;
		table->cells[0].base = 0;
		(*at)++;
		break;
	case 2:
		error = zstd_read_distribution(bytes + *at, length - *at, log_most, symbol_most, counts, &symbols, &log, &used);
		if (error != 0)
			return error;
		zstd_build_fse(table, counts, symbols, log);
		*at += used;
		break;
	default:
		if (ready == 0)
			return ZSTD_error_corruption_detected;
		break;
	}

	/* Succeeded: the table is ready. */
	return 0;
}

/* Reads the sequences section and executes it, with the block's literals. */
static int
zstd_sequences(
	struct zstd_tables *tables,
	struct zstd_history *history,
	const unsigned char *bytes,
	size_t length,
	const unsigned char *literals,
	size_t literal_count,
	size_t limit)
{
	struct zstd_back back;
	size_t sequences;
	size_t at;
	unsigned modes;
	int error;

	/* The number of sequences, in 1, 2 or 3 bytes. */
	if (length == 0)
		return ZSTD_error_corruption_detected;
	sequences = bytes[0];
	at = 1;
	if (sequences == 255U) {
		if (length < 3U)
			return ZSTD_error_corruption_detected;
		sequences = (size_t)zstd_le(bytes + 1, 2U) + 0x7f00U;
		at = 3;
	} else if (sequences > 127U) {
		if (length < 2U)
			return ZSTD_error_corruption_detected;
		sequences = ((sequences - 128U) << 8) + bytes[1];
		at = 2;
	}

	/* Without sequences the block is its literals, and nothing follows. */
	if (sequences == 0) {
		if (at != length)
			return ZSTD_error_corruption_detected;
		if (literal_count > limit)
			return ZSTD_error_corruption_detected;
		if (literal_count != 0)
			memcpy(history->bytes + history->made, literals, literal_count);
		history->made += literal_count;
		return 0;
	}

	/* A byte of modes; its low two bits are not used. */
	if (at >= length)
		return ZSTD_error_corruption_detected;
	modes = bytes[at];
	at++;
	if ((modes & 3U) != 0)
		return ZSTD_error_corruption_detected;

	/* The three tables, in the order of their descriptions: literals lengths, offsets, match lengths. */
	error = zstd_sequence_table(&tables->lengths, modes >> 6, default_lengths, LENGTH_CODES, DEFAULT_LENGTH_LOG,
				    LENGTH_LOG_MOST, LENGTH_CODES - 1U, tables->ready, bytes, length, &at);
	if (error != 0)
		return error;
	error = zstd_sequence_table(&tables->offsets, (modes >> 4) & 3U, default_offsets, DEFAULT_OFFSET_CODES, DEFAULT_OFFSET_LOG,
				    OFFSET_LOG_MOST, OFFSET_CODES - 1U, tables->ready, bytes, length, &at);
	if (error != 0)
		return error;
	error = zstd_sequence_table(&tables->matches, (modes >> 2) & 3U, default_matches, MATCH_CODES, DEFAULT_MATCH_LOG,
				    MATCH_LOG_MOST, MATCH_CODES - 1U, tables->ready, bytes, length, &at);
	if (error != 0)
		return error;

	/* The rest of the block is the bit stream of the sequences. */
	error = zstd_back_open(&back, bytes + at, length - at);
	if (error != 0)
		return error;
	error = zstd_run_sequences(tables, history, &back, sequences, literals, literal_count, limit);
	if (error != 0)
		return error;

	/* A later block may use the tables again. */
	tables->ready = 1;

	/* Succeeded: the block's output is in the history. */
	return 0;
}

/* Decodes each sequence and copies its literals and its match after the history. */
static int
zstd_run_sequences(
	struct zstd_tables *tables,
	struct zstd_history *history,
	struct zstd_back *back,
	size_t sequences,
	const unsigned char *literals,
	size_t literal_count,
	size_t limit)
{
	const struct zstd_state *length_cell;
	const struct zstd_state *offset_cell;
	const struct zstd_state *match_cell;
	unsigned char *out;
	uint64_t value;
	uint32_t length_state;
	uint32_t offset_state;
	uint32_t match_state;
	size_t literal_length;
	size_t match_length;
	size_t taken;
	size_t produced;
	size_t distance;
	size_t reach;
	size_t left;
	size_t at;
	size_t from;
	size_t sequence;

	/* The first states of the three tables. */
	length_state = zstd_back_read(back, tables->lengths.log);
	offset_state = zstd_back_read(back, tables->offsets.log);
	match_state = zstd_back_read(back, tables->matches.log);

	/* One sequence after another, at most as many bytes as the block may make. */
	out = history->bytes + history->made;
	produced = 0;
	taken = 0;
	for (sequence = 0; sequence < sequences; sequence++) {
		length_cell = &tables->lengths.cells[length_state];
		offset_cell = &tables->offsets.cells[offset_state];
		match_cell = &tables->matches.cells[match_state];

		/* The extra bits: offset first, then match length, then literals length. */
		value = (uint64_t)1 << offset_cell->symbol;
		value += zstd_back_read(back, offset_cell->symbol);
		match_length = match_base[match_cell->symbol];
		match_length += zstd_back_read(back, match_bits[match_cell->symbol]);
		literal_length = length_base[length_cell->symbol];
		literal_length += zstd_back_read(back, length_bits[length_cell->symbol]);

		/* The distance of the match, from the repeated ones for the values 1 to 3. */
		distance = zstd_offset(tables->recent, value, literal_length);
		if (distance == 0)
			return ZSTD_error_corruption_detected;

		/* There must be the literals, and room for both copies. */
		if (literal_length > literal_count - taken)
			return ZSTD_error_corruption_detected;
		if (literal_length + match_length > limit - produced)
			return ZSTD_error_corruption_detected;

		/* The literals. */
		if (literal_length != 0)
			memcpy(out + produced, literals + taken, literal_length);
		produced += literal_length;
		taken += literal_length;

		/*
		 * The match reaches back within the window and the frame's output.  made holds at least a window
		 * of that output, so it bounds both.
		 */
		reach = history->made + produced;
		if (reach > history->window)
			reach = history->window;
		if (distance > reach)
			return ZSTD_error_corruption_detected;
		from = history->made + produced - distance;

		/* A match that overlaps what it makes repeats itself, so it goes byte by byte. */
		if (distance >= match_length) {
			memcpy(out + produced, history->bytes + from, match_length);
		} else {
			for (at = 0; at < match_length; at++)
				out[produced + at] = history->bytes[from + at];
		}
		produced += match_length;

		/* The next states: literals length, match length, offset; the last sequence reads none. */
		if (sequence + 1U == sequences)
			break;
		length_state = length_cell->base;
		length_state += zstd_back_read(back, length_cell->bits);
		match_state = match_cell->base;
		match_state += zstd_back_read(back, match_cell->bits);
		offset_state = offset_cell->base;
		offset_state += zstd_back_read(back, offset_cell->bits);
	}

	/* The stream ends exactly at its start. */
	left = zstd_back_left(back);
	if (back->past != 0 || left != 0)
		return ZSTD_error_corruption_detected;

	/* The literals no sequence took go last. */
	if (literal_count - taken > limit - produced)
		return ZSTD_error_corruption_detected;
	if (literal_count != taken)
		memcpy(out + produced, literals + taken, literal_count - taken);
	produced += literal_count - taken;
	history->made += produced;

	/* Succeeded: the block's output. */
	return 0;
}

/*
 * Turns an offset value into a distance and updates the last three distances.
 * Values above 3 are distances of their own; 1 to 3 repeat an earlier one,
 * shifted by one when the sequence has no literals.  0 is returned for the
 * impossible distance 0.
 */
static uint32_t
zstd_offset(
	uint32_t *recent,
	uint64_t value,
	size_t literal_length)
{
	uint32_t distance;
	unsigned which;

	/* A new distance pushes the others back. */
	if (value > 3U) {
		distance = (uint32_t)(value - 3U);
		recent[2] = recent[1];
		recent[1] = recent[0];
		recent[0] = distance;
		return distance;
	}

	/* The repeat meant: 0 to 2 are the three, 3 is the first less 1. */
	which = (unsigned)value - 1U;
	if (literal_length == 0)
		which++;

	/* The first again changes nothing. */
	if (which == 0)
		return recent[0];

	/* Else the distance used moves to the front. */
	if (which == 1U) {
		distance = recent[1];
	} else if (which == 2U) {
		distance = recent[2];
		recent[2] = recent[1];
	} else {
		distance = recent[0] - 1U;
		recent[2] = recent[1];
	}
	recent[1] = recent[0];
	recent[0] = distance;

	/* Succeeded: the distance, which may be 0. */
	return distance;
}
