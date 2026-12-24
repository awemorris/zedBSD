/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the entropy-coded data of a Huffman-coded scan.
 *
 * The bits of the file's bytes are gathered in a 64-bit reservoir, the next one
 * highest.  A code word of at most 16 bits and the at most 15 bits of its value
 * make 31 bits, so the reservoir is topped up only when it holds fewer than 32,
 * and one top-up serves a whole symbol.
 *
 * Bytes are moved into the reservoir in groups while none of the next eight is
 * FF, and otherwise one at a time, which is where stuffed zeros and markers are
 * handled (ITU-T T.81 (09/92) B.1.1.5 and F.1.2.3).  Once the data of an
 * interval has ended, zero bits stand for what is missing and are only counted;
 * whether any of them were used is asked once for each MCU.
 */

#include "entropy_scan.h"

/* The number of bits of the reservoir. */
#define RESERVOIR_BITS 64

/* The reservoir is topped up when it holds fewer bits than this. */
#define REFILL_BELOW 32

/* The number of bytes that are looked at together for the byte FF. */
#define GROUP_BYTES 8

/* The byte that starts a marker, and is followed by 00 when it is data. */
#define MARKER_PREFIX 0xff

/* What take_input_byte() gives when the input has no byte left. */
#define NO_BYTE (-1)

/*
 * A count of zero bits past which the number of them no longer matters: it is
 * more than the reservoir holds, so it still says that some were used.
 */
#define MISSING_LIMIT (RESERVOIR_BITS + 1)

/* The number of bits dropped for bits that start no code word. */
#define BAD_CODE_BITS 17

/* The number of coefficients of a block. */
#define BLOCK_COEFFICIENTS 64

/* The four bits of a symbol's run, or of its size. */
#define NIBBLE_MASK 0x0fU

/* The run that, with a size of zero, means sixteen zeros and not the end of the block. */
#define SIXTEEN_ZEROS_RUN 15

/*
 * The place in natural order (8 * v + u) of each zigzag index.
 *
 * The indices walk the diagonals u + v = 0 to 14 in turn, the direction
 * changing at each diagonal (ITU-T T.81 (09/92) Figure A.6).  It is constant,
 * so any number of threads may read it.
 */
static const uint8_t natural_of_zigzag[BLOCK_COEFFICIENTS] = {
	/* The diagonals 0 to 3. */
	0,
	1, 8,
	16, 9, 2,
	3, 10, 17, 24,

	/* The diagonals 4 to 7. */
	32, 25, 18, 11, 4,
	5, 12, 19, 26, 33, 40,
	48, 41, 34, 27, 20, 13, 6,
	7, 14, 21, 28, 35, 42, 49, 56,

	/* The diagonals 8 to 11. */
	57, 50, 43, 36, 29, 22, 15,
	23, 30, 37, 44, 51, 58,
	59, 52, 45, 38, 31,
	39, 46, 53, 60,

	/* The diagonals 12 to 14. */
	61, 54, 47,
	55, 62,
	63
};

static inline uint64_t load_group(const uint8_t *bytes);
static inline int group_has_prefix(uint64_t group);
static inline void refill(struct zjpeg_entropy_reader *reader);
static void refill_bytewise(struct zjpeg_entropy_reader *reader);
static int take_input_byte(struct zjpeg_entropy_reader *reader);
static void pad_with_zeros(struct zjpeg_entropy_reader *reader);
static inline void skip_bits(struct zjpeg_entropy_reader *reader, int count);
static inline uint32_t take_bits(struct zjpeg_entropy_reader *reader, int count);
static inline uint32_t find_long_entry(const struct zjpeg_entropy_reader *reader, const struct zjpeg_code_table *codes, uint32_t link);
static void skip_bad_code(struct zjpeg_entropy_reader *reader);
static inline uint32_t next_symbol(struct zjpeg_entropy_reader *reader, const struct zjpeg_code_table *codes, int *value);
static uint32_t finish_symbol(struct zjpeg_entropy_reader *reader, const struct zjpeg_code_table *codes, uint32_t entry, int *value);
static inline int extend_value(uint32_t bits, int size);
static inline int wrap_to_int16(uint32_t number);
static int read_bit(void *owner);
static int read_bits(void *owner, int count);
static int read_code(void *owner);

/*
 * Starts a scan.
 *
 * The reader takes a copy of the input and holds no bits yet.
 */
void
zjpeg_entropy_begin(
	struct zjpeg_entropy_reader *reader,
	const struct zjpeg_entropy_input *input)
{
	/* Keeps the caller's input. */
	reader->input = *input;

	/* Starts the first interval, for which no marker has been met. */
	zjpeg_entropy_begin_interval(reader, 0);

	/* No AC scan has asked for a bit source yet. */
	reader->band_codes = NULL;
}

/*
 * Ends an interval and drops the bits that are left.
 *
 * Returns the marker that ended the data, or zero when the reader has not come
 * to one.
 */
int
zjpeg_entropy_end_interval(
	struct zjpeg_entropy_reader *reader)
{
	/* Drops the bits of the interval, the padding included. */
	reader->reservoir = 0;
	reader->held = 0;
	reader->missing = 0;

	/* Gives the marker the data stopped at. */
	return reader->marker;
}

/*
 * Starts the next interval.
 *
 * A marker other than zero was found where the interval's data should be, so the
 * interval has no data and ends with the same marker.  Only a marker taken from
 * the data (zero) makes the data present again; a marker left standing leaves the
 * exhausted state as the interval before left it.
 */
void
zjpeg_entropy_begin_interval(
	struct zjpeg_entropy_reader *reader,
	int marker)
{
	/* Holds no bits of the interval yet, and none were made up. */
	reader->reservoir = 0;
	reader->held = 0;
	reader->missing = 0;

	/* Takes bytes from the input again, unless a marker stands where they would be. */
	reader->marker = marker;
	if (marker == 0) {
		reader->ended = 0;
		reader->exhausted = 0;
	} else {
		reader->ended = 1;
	}
}

/*
 * Ends one MCU, or one block of a scan with a single component.
 *
 * Reports the data as ended the first time an MCU used bits that were missing.
 */
int
zjpeg_entropy_end_unit(
	struct zjpeg_entropy_reader *reader)
{
	/* Has told about this interval already, or it had no data to begin with. */
	if (reader->exhausted != 0)
		return 1;

	/* The made-up bits lie behind the real ones, so more of them than are held means some were used. */
	if (reader->missing > reader->held) {
		/* The state is complete before the owner, who may not return, hears of it. */
		reader->exhausted = 1;
		reader->input.report(reader->input.owner, ZJPEG_ENTROPY_DATA_ENDS);
	}

	/* Tells the caller whether to stop decoding this interval. */
	return reader->exhausted;
}

/*
 * Decodes one block of a sequential scan.
 *
 * Follows ITU-T T.81 (09/92) F.2.2.1 for the DC coefficient and F.2.2.2 for the
 * AC coefficients.
 */
int
zjpeg_entropy_sequential_block(
	struct zjpeg_entropy_reader *reader,
	const struct zjpeg_code_table *dc_codes,
	const struct zjpeg_code_table *ac_codes,
	int *previous,
	int16_t *coefficient)
{
	uint64_t reservoir;
	uint32_t entry;
	int difference;
	int value;
	int index;
	int position;
	int highest;
	int held;
	int drop;
	int run;
	int size;

	/* Adds the DC difference to the last DC coefficient, in 16 bits. */
	next_symbol(reader, dc_codes, &difference);
	*previous = wrap_to_int16((uint32_t)(*previous + difference));
	coefficient[0] = (int16_t)*previous;

	/*
	 * Reads the runs of zeros and the values that follow them.  The reservoir
	 * is worked on in local copies, which go back into the reader around
	 * every call that reads them and at the end.
	 */
	highest = 0;
	index = 1;
	reservoir = reader->reservoir;
	held = reader->held;
	while (index < BLOCK_COEFFICIENTS) {
		/* Makes sure the whole of a symbol is in the reservoir. */
		if (held < REFILL_BELOW) {
			reader->reservoir = reservoir;
			reader->held = held;
			refill(reader);
			reservoir = reader->reservoir;
			held = reader->held;
		}

		/* Looks the next bits up, as next_symbol() does. */
		entry = ac_codes->entry[reservoir >> (RESERVOIR_BITS - ZJPEG_CODE_ROOT_BITS)];
		if ((entry & ZJPEG_CODE_HAS_VALUE) != 0) {
			/* The entry holds the whole symbol and its value. */
			drop = (int)(entry & ZJPEG_CODE_DROP_MASK);
			reservoir <<= drop;
			held -= drop;
			value = wrap_to_int16(entry >> ZJPEG_CODE_VALUE_SHIFT);
		} else {
			/* Reads the rest of the symbol. */
			reader->reservoir = reservoir;
			reader->held = held;
			entry = finish_symbol(reader, ac_codes, entry, &value);
			reservoir = reader->reservoir;
			held = reader->held;
		}

		/* Takes the symbol apart into its run of zeros and its size. */
		run = (int)((entry >> ZJPEG_CODE_RUN_SHIFT) & NIBBLE_MASK);
		size = (int)((entry >> ZJPEG_CODE_SIZE_SHIFT) & NIBBLE_MASK);

		/* A size of zero stores nothing. */
		if (size == 0) {
			/* Every run but that of sixteen zeros ends the block. */
			if (run != SIXTEEN_ZEROS_RUN)
				break;

			/* Passes sixteen zeros. */
			index += 16;
			continue;
		}

		/* Passes the zeros; a damaged run stores at the last coefficient. */
		index += run;
		position = index;
		if (position > BLOCK_COEFFICIENTS - 1)
			position = BLOCK_COEFFICIENTS - 1;

		/* Stores the value, which is at most 15 bits long and so fits. */
		coefficient[natural_of_zigzag[position]] = (int16_t)value;
		highest = position;

		/* Goes on after the coefficient. */
		index++;
	}

	/* Puts the reservoir back into the reader. */
	reader->reservoir = reservoir;
	reader->held = held;

	/* Tells how far the block reaches. */
	return highest;
}

/*
 * Decodes the DC coefficient of one block in its first progressive scan.
 *
 * Follows ITU-T T.81 (09/92) G.1.2.1: the difference is coded as in a
 * sequential scan and the coefficient is the sum at the bit position `shift`.
 */
void
zjpeg_entropy_dc_first(
	struct zjpeg_entropy_reader *reader,
	const struct zjpeg_code_table *dc_codes,
	int shift,
	int *previous,
	int16_t *coefficient)
{
	int difference;

	/* Adds the difference to the last value, in 16 bits. */
	next_symbol(reader, dc_codes, &difference);
	*previous = wrap_to_int16((uint32_t)(*previous + difference));

	/* Stores the value moved up to its bit position; unsigned arithmetic wraps without overflow. */
	coefficient[0] = (int16_t)wrap_to_int16((uint32_t)*previous << shift);
}

/*
 * Adds one bit of precision to the DC coefficient of one block.
 *
 * Follows ITU-T T.81 (09/92) G.1.2.1: the bit is in the data as it is.
 */
void
zjpeg_entropy_dc_refine(
	struct zjpeg_entropy_reader *reader,
	int shift,
	int16_t *coefficient)
{
	uint32_t pattern;
	int bit;

	/* Takes the next bit of the data; a zero changes nothing. */
	bit = read_bit(reader);
	if (bit == 0)
		return;

	/* Sets the bit of this scan in the two's complement pattern. */
	pattern = (uint32_t)coefficient[0];
	pattern |= (uint32_t)1 << shift;
	coefficient[0] = (int16_t)wrap_to_int16(pattern);
}

/*
 * Makes the reader the bit source of an AC scan.
 *
 * The band decoder asks the reader for single bits, for the bits of a value and
 * for the symbols of the AC code.
 */
void
zjpeg_entropy_band_source(
	struct zjpeg_entropy_reader *reader,
	const struct zjpeg_code_table *ac_codes,
	struct zjpeg_bit_source *source)
{
	/* Keeps the code the symbols are read with. */
	reader->band_codes = ac_codes;

	/* Hands the band decoder the reader and the three ways to read from it. */
	source->owner = reader;
	source->read_bit = read_bit;
	source->read_bits = read_bits;
	source->read_code = read_code;
}

/* Puts eight bytes together, the first one highest. */
static inline uint64_t
load_group(
	const uint8_t *bytes)
{
	uint64_t group;

	/* Builds the number byte by byte, so that neither byte order nor alignment matters. */
	group = (uint64_t)bytes[0] << 56;
	group |= (uint64_t)bytes[1] << 48;
	group |= (uint64_t)bytes[2] << 40;
	group |= (uint64_t)bytes[3] << 32;
	group |= (uint64_t)bytes[4] << 24;
	group |= (uint64_t)bytes[5] << 16;
	group |= (uint64_t)bytes[6] << 8;
	group |= (uint64_t)bytes[7];

	/* The eight bytes in the order of the data. */
	return group;
}

/*
 * Tells whether one of the eight bytes of a group is FF.
 *
 * An FF byte of the group is a zero byte of its complement.  Taking one from
 * each byte of the complement turns the lowest zero byte into FF, whose top bit
 * the group's byte there has too.  Without a zero byte nothing borrows, and no
 * byte can then have its top bit set in both numbers.
 */
static inline int
group_has_prefix(
	uint64_t group)
{
	uint64_t marks;

	/* Leaves a top bit set only when some byte of the complement is zero. */
	marks = (~group - UINT64_C(0x0101010101010101)) & group & UINT64_C(0x8080808080808080);
	if (marks != 0)
		return 1;

	/* Every byte of the group is data as it stands. */
	return 0;
}

/*
 * Tops the reservoir up to more than 56 bits, with zeros once the data has
 * ended.  The reservoir holds fewer than REFILL_BELOW bits on entry.
 */
static inline void
refill(
	struct zjpeg_entropy_reader *reader)
{
	uint64_t group;
	int has_prefix;
	int count;

	/* Takes whole bytes together when the next eight are all plain data. */
	if (reader->ended == 0 && reader->input.left >= GROUP_BYTES) {
		group = load_group(reader->input.next);
		has_prefix = group_has_prefix(group);
		if (has_prefix == 0) {
			/* Keeps the bytes that fit and places them behind the bits held. */
			count = (RESERVOIR_BITS - reader->held) / 8;
			group >>= RESERVOIR_BITS - 8 * count;
			group <<= RESERVOIR_BITS - reader->held - 8 * count;

			/* Takes those bytes off the input. */
			reader->reservoir |= group;
			reader->held += 8 * count;
			reader->input.next += count;
			reader->input.left -= (size_t)count;
			return;
		}
	}

	/* Goes through the bytes one at a time: a marker, stuffing or the end of a piece is near. */
	refill_bytewise(reader);
}

/*
 * Tops the reservoir up one byte at a time, removing stuffed zeros and stopping
 * at a marker (ITU-T T.81 (09/92) B.1.1.5 and F.1.2.3).
 */
static void
refill_bytewise(
	struct zjpeg_entropy_reader *reader)
{
	int byte;

	/* Adds a byte for as long as a whole one fits. */
	while (reader->held <= RESERVOIR_BITS - 8) {
		/* Once the data has ended, only zeros are left to add. */
		if (reader->ended != 0) {
			pad_with_zeros(reader);
			return;
		}

		/* Takes the next byte; without one the data ends here. */
		byte = take_input_byte(reader);
		if (byte == NO_BYTE) {
			reader->ended = 1;
			continue;
		}

		/* A run of FF bytes is followed by 00 when it stands for one FF of data. */
		if (byte == MARKER_PREFIX) {
			/* Passes the rest of the run. */
			do {
				byte = take_input_byte(reader);
			} while (byte == MARKER_PREFIX);

			/* The input ran out inside the run, which is not data. */
			if (byte == NO_BYTE) {
				reader->ended = 1;
				continue;
			}

			/* Any byte but 00 names a marker, which ends the data. */
			if (byte != 0) {
				reader->marker = byte;
				reader->ended = 1;
				continue;
			}

			/* The stuffed zero goes, and one FF of data remains. */
			byte = MARKER_PREFIX;
		}

		/* Places the byte behind the bits held. */
		reader->reservoir |= (uint64_t)byte << (RESERVOIR_BITS - 8 - reader->held);
		reader->held += 8;
	}
}

/* Takes one byte off the input, asking the owner for more when none is at hand. */
static int
take_input_byte(
	struct zjpeg_entropy_reader *reader)
{
	int given;
	int byte;

	/* Asks for the next piece of the input. */
	if (reader->input.left == 0) {
		given = reader->input.more(reader->input.owner, &reader->input.next, &reader->input.left);
		if (given == 0) {
			reader->input.left = 0;
			return NO_BYTE;
		}

		/* A piece without bytes means the same as no piece. */
		if (reader->input.left == 0)
			return NO_BYTE;
	}

	/* Moves past the byte. */
	byte = *reader->input.next;
	reader->input.next++;
	reader->input.left--;

	/* Succeeded: the byte is now the reader's. */
	return byte;
}

/*
 * Fills the reservoir with zeros that stand for missing data.  The reservoir
 * keeps the bits below the held ones at zero, so only the counts change.
 */
static void
pad_with_zeros(
	struct zjpeg_entropy_reader *reader)
{
	/* Counts the zeros added behind the interval's own bits. */
	reader->missing += RESERVOIR_BITS - reader->held;
	reader->held = RESERVOIR_BITS;

	/* Keeps the count small: past the limit it only says that zeros were used. */
	if (reader->missing > MISSING_LIMIT)
		reader->missing = MISSING_LIMIT;
}

/* Drops the next `count` bits, 0..63, which the reservoir holds. */
static inline void
skip_bits(
	struct zjpeg_entropy_reader *reader,
	int count)
{
	/* The bits that move in at the bottom are zero. */
	reader->reservoir <<= count;
	reader->held -= count;
}

/* Gives the next `count` bits, 1..32, which the reservoir holds, and drops them. */
static inline uint32_t
take_bits(
	struct zjpeg_entropy_reader *reader,
	int count)
{
	uint32_t bits;

	/* Reads the top of the reservoir and moves past it. */
	bits = (uint32_t)(reader->reservoir >> (RESERVOIR_BITS - count));
	skip_bits(reader, count);

	/* The first bit is the highest of the number. */
	return bits;
}

/* Looks up the second level of the table, for a code word longer than the first level's index. */
static inline uint32_t
find_long_entry(
	const struct zjpeg_entropy_reader *reader,
	const struct zjpeg_code_table *codes,
	uint32_t link)
{
	uint32_t base;
	uint32_t offset;
	int further;

	/* Reads where this part of the second level is and how many bits index it. */
	further = (int)((link >> ZJPEG_CODE_SIZE_SHIFT) & NIBBLE_MASK);
	base = link >> ZJPEG_CODE_VALUE_SHIFT;

	/* Indexes it with the bits that follow those of the first level. */
	offset = (uint32_t)((reader->reservoir << ZJPEG_CODE_ROOT_BITS) >> (RESERVOIR_BITS - further));

	/* The entry of the code word, or zero when there is none. */
	return codes->entry[base + offset];
}

/*
 * Drops the bits of a code word the table does not have and tells the owner.
 * The caller treats it as the symbol zero.
 */
static void
skip_bad_code(
	struct zjpeg_entropy_reader *reader)
{
	/* The state is complete before the owner, who may not return, hears of it. */
	skip_bits(reader, BAD_CODE_BITS);
	reader->input.report(reader->input.owner, ZJPEG_ENTROPY_BAD_CODE);
}

/*
 * Reads one symbol and the value that follows it.
 *
 * The result holds the symbol's run and size in the fields of a table entry,
 * and *value is its value, zero for a size of zero.  Most symbols are settled
 * by the first lookup.
 */
static inline uint32_t
next_symbol(
	struct zjpeg_entropy_reader *reader,
	const struct zjpeg_code_table *codes,
	int *value)
{
	uint32_t entry;

	/* Makes sure the whole of a symbol is in the reservoir. */
	if (reader->held < REFILL_BELOW)
		refill(reader);

	/* Looks the next bits up in the first level. */
	entry = codes->entry[reader->reservoir >> (RESERVOIR_BITS - ZJPEG_CODE_ROOT_BITS)];

	/* A short code word with a short value is finished at once. */
	if ((entry & ZJPEG_CODE_HAS_VALUE) != 0) {
		skip_bits(reader, (int)(entry & ZJPEG_CODE_DROP_MASK));
		*value = wrap_to_int16(entry >> ZJPEG_CODE_VALUE_SHIFT);
		return entry;
	}

	/* Reads the rest of the symbol. */
	entry = finish_symbol(reader, codes, entry, value);

	/* The symbol, with its value in *value. */
	return entry;
}

/* Reads a symbol whose first-level entry does not already hold its value. */
static uint32_t
finish_symbol(
	struct zjpeg_entropy_reader *reader,
	const struct zjpeg_code_table *codes,
	uint32_t entry,
	int *value)
{
	uint32_t bits;
	int size;

	/* A long code word continues in the second level. */
	if ((entry & ZJPEG_CODE_IS_LINK) != 0)
		entry = find_long_entry(reader, codes, entry);

	/* Bits that start no code word count as the symbol zero. */
	if (entry == 0) {
		*value = 0;
		skip_bad_code(reader);
		return 0;
	}

	/* Passes the code word. */
	skip_bits(reader, (int)(entry & ZJPEG_CODE_DROP_MASK));

	/* Reads the bits of the value, of which there are none for a size of zero. */
	*value = 0;
	size = (int)((entry >> ZJPEG_CODE_SIZE_SHIFT) & NIBBLE_MASK);
	if (size != 0) {
		bits = take_bits(reader, size);
		*value = extend_value(bits, size);
	}

	/* The symbol, with its value in *value. */
	return entry;
}

/*
 * Turns the `size` bits that follow a code word, 1..15, into the value they
 * stand for (ITU-T T.81 (09/92) F.1.2.1 and Table F.2).
 */
static inline int
extend_value(
	uint32_t bits,
	int size)
{
	/* A leading one marks a positive value, sent as it is. */
	if (bits >= (1U << (size - 1)))
		return (int)bits;

	/* A leading zero marks a negative value, counted up from the lowest of its size. */
	return (int)bits - (int)(1U << size) + 1;
}

/* Keeps the low 16 bits of a number and reads them as two's complement. */
static inline int
wrap_to_int16(
	uint32_t number)
{
	uint32_t low;

	/* The upper half of the range stands for the negative numbers. */
	low = number & 0xffffU;
	if (low >= 0x8000U)
		return (int)low - 0x10000;

	/* A number that is positive as it is. */
	return (int)low;
}

/* Gives the band decoder the next bit. */
static int
read_bit(
	void *owner)
{
	struct zjpeg_entropy_reader *reader;
	uint32_t bit;

	/* Takes one bit, topping the reservoir up first. */
	reader = owner;
	if (reader->held < REFILL_BELOW)
		refill(reader);
	bit = take_bits(reader, 1);

	/* The bit, 0 or 1. */
	return (int)bit;
}

/* Gives the band decoder the next `count` bits, 1..15. */
static int
read_bits(
	void *owner,
	int count)
{
	struct zjpeg_entropy_reader *reader;
	uint32_t bits;

	/* Takes the bits, topping the reservoir up first. */
	reader = owner;
	if (reader->held < REFILL_BELOW)
		refill(reader);
	bits = take_bits(reader, count);

	/* The bits, the first one highest. */
	return (int)bits;
}

/*
 * Gives the band decoder the next symbol of the AC code.  The bits of the
 * symbol's value stay in the reservoir for the band decoder to read.
 */
static int
read_code(
	void *owner)
{
	struct zjpeg_entropy_reader *reader;
	uint32_t entry;
	int length;

	/* Makes sure the whole of a code word is in the reservoir. */
	reader = owner;
	if (reader->held < REFILL_BELOW)
		refill(reader);

	/* Finds the entry of the code word on whichever level it is. */
	entry = reader->band_codes->entry[reader->reservoir >> (RESERVOIR_BITS - ZJPEG_CODE_ROOT_BITS)];
	if ((entry & ZJPEG_CODE_IS_LINK) != 0)
		entry = find_long_entry(reader, reader->band_codes, entry);

	/* Bits that start no code word count as the symbol zero. */
	if (entry == 0) {
		skip_bad_code(reader);
		return 0;
	}

	/* Takes the value's bits back out of the count where the entry includes them. */
	length = (int)(entry & ZJPEG_CODE_DROP_MASK);
	if ((entry & ZJPEG_CODE_HAS_VALUE) != 0)
		length -= (int)((entry >> ZJPEG_CODE_SIZE_SHIFT) & NIBBLE_MASK);

	/* Passes the code word only. */
	skip_bits(reader, length);

	/* The symbol, its run in the upper four bits and its size in the lower. */
	return (int)((entry >> ZJPEG_CODE_SIZE_SHIFT) & 0xffU);
}
