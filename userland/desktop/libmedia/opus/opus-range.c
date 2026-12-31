/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The range decoder of Opus and its raw bits (RFC 6716 4.1).  Bytes past the
 * end of the frame read as zeros, from either end, so damaged input ends in
 * wrong symbols and never in a read outside the frame.
 */

#include "opus-range.h"

/* The range is kept above this by taking in bytes. */
#define OPUS_RANGE_FLOOR	0x800000U

/* The bits of value that stay after a byte is taken in. */
#define OPUS_RANGE_VALUE_MASK	0x7fffffffU

static unsigned opus_range_log(uint32_t number);
static unsigned opus_range_byte(struct media_opus_range *coder);
static void opus_range_normalize(struct media_opus_range *coder);

/*
 * Begins decoding the frame.  The first byte gives the first value, and the
 * renormalization then takes in three more.
 *
 * Procedure referenced: RFC 6716 section 4.1.1
 */
void
media_opus_range_start(
	struct media_opus_range *coder,
	const unsigned char *data,
	size_t size)
{
	unsigned first;

	/* Nothing has been read from either end. */
	coder->data = data;
	coder->size = size;
	coder->front = 0;
	coder->back = 0;
	coder->raw = 0;
	coder->raw_count = 0;
	coder->scale = 0;

	/* The first byte's top seven bits start the value; its last bit is held for the next byte. */
	first = opus_range_byte(coder);
	coder->range = 128U;
	coder->value = 127U - (first >> 1);
	coder->held = first & 1U;

	/* Nine bits have been accounted for before the renormalization adds eight a byte. */
	coder->bits = 9;
	opus_range_normalize(coder);
}

/*
 * Gives where the next symbol lies, counted from the low end of a total of
 * frequencies.
 *
 * Procedure referenced: RFC 6716 section 4.1.2
 */
uint32_t
media_opus_range_find(
	struct media_opus_range *coder,
	uint32_t total)
{
	uint32_t step;

	/* The range is divided into total steps; take uses the same step. */
	coder->scale = coder->range / total;
	step = coder->value / coder->scale + 1U;

	/* A value above the last whole step belongs to the first symbol. */
	if (step > total)
		step = total;

	/* Reports the frequency count below the symbol, counted from the low end. */
	return total - step;
}

/*
 * Takes the symbol that covers low to high of the total.
 *
 * Procedure referenced: RFC 6716 section 4.1.2
 */
void
media_opus_range_take(
	struct media_opus_range *coder,
	uint32_t low,
	uint32_t high,
	uint32_t total)
{
	uint32_t above;

	/* The part of the range above the symbol leaves the value. */
	above = coder->scale * (total - high);
	coder->value -= above;

	/* The first symbol also gets what the division left over. */
	if (low != 0U) {
		coder->range = coder->scale * (high - low);
	} else {
		coder->range -= above;
	}

	/* The range is brought back above its floor. */
	opus_range_normalize(coder);
}

/*
 * Reads one bit whose chance of being 1 is 1/2^log2.
 *
 * Procedure referenced: RFC 6716 section 4.1.3.2
 */
int
media_opus_range_bit(
	struct media_opus_range *coder,
	unsigned log2)
{
	uint32_t share;
	int one;

	/* The 1 has the low end of the range, of the size of its share. */
	share = coder->range >> log2;
	one = 0;
	if (coder->value < share)
		one = 1;

	/* The range becomes the share of the bit that was read. */
	if (one != 0) {
		coder->range = share;
	} else {
		coder->value -= share;
		coder->range -= share;
	}

	/* The range is brought back above its floor. */
	opus_range_normalize(coder);

	/* Reports the bit that was read. */
	return one;
}

/*
 * Reads a symbol from a table of the frequencies that follow each symbol.
 *
 * Procedure referenced: RFC 6716 section 4.1.3.3
 */
unsigned
media_opus_range_symbol(
	struct media_opus_range *coder,
	const unsigned char *tail,
	unsigned log2)
{
	uint32_t share;
	uint32_t bottom;
	uint32_t top;
	unsigned symbol;

	/* The share of one frequency; the first symbol's top is the whole range. */
	share = coder->range >> log2;
	top = coder->range;
	bottom = share * tail[0];

	/* Walks down the symbols until the value lies above a symbol's bottom; the last bottom is 0. */
	symbol = 0;
	while (coder->value < bottom) {
		top = bottom;
		symbol++;
		bottom = share * tail[symbol];
	}

	/* The symbol's part of the range is what is left. */
	coder->value -= bottom;
	coder->range = top - bottom;
	opus_range_normalize(coder);

	/* Reports which symbol of the table was read. */
	return symbol;
}

/*
 * Reads one of total equally probable values.  A large total is coded as its
 * top eight bits in the range coder and the rest as raw bits, and a value
 * past the end, which only a damaged stream makes, becomes the last one.
 *
 * Procedure referenced: RFC 6716 section 4.1.5
 */
uint32_t
media_opus_range_uniform(
	struct media_opus_range *coder,
	uint32_t total)
{
	uint32_t number;
	uint32_t top;
	uint32_t low_bits;
	unsigned width;
	unsigned shift;

	/* One value takes no bits. */
	if (total <= 1U)
		return 0;

	/* A small total is one symbol of the range coder. */
	width = opus_range_log(total - 1U);
	if (width <= 8U) {
		number = media_opus_range_find(coder, total);
		media_opus_range_take(coder, number, number + 1U, total);

		/* Reports the value, which was one symbol. */
		return number;
	}

	/* A large total: the top eight bits are a symbol of the range coder. */
	shift = width - 8U;
	top = ((total - 1U) >> shift) + 1U;
	number = media_opus_range_find(coder, top);
	media_opus_range_take(coder, number, number + 1U, top);

	/* The lower bits are raw bits. */
	low_bits = media_opus_range_raw(coder, shift);
	number = (number << shift) | low_bits;

	/* A value out of the range is a damaged frame. */
	if (number >= total)
		number = total - 1U;

	/* Reports the value, inside the range that was asked for. */
	return number;
}

/*
 * Reads raw bits from the end of the frame: the first value's least
 * significant bit is the last byte's least significant bit.
 *
 * Procedure referenced: RFC 6716 section 4.1.4
 */
uint32_t
media_opus_range_raw(
	struct media_opus_range *coder,
	unsigned count)
{
	uint32_t taken;
	uint32_t next;

	/* Takes in bytes until there are enough bits. */
	while (coder->raw_count < count) {
		/* The next byte from the end, or zeros past the start of the frame. */
		next = 0;
		if (coder->back < coder->size) {
			next = coder->data[coder->size - 1U - coder->back];
			coder->back++;
		}

		/* Puts the byte above the bits still unused. */
		coder->raw |= next << coder->raw_count;
		coder->raw_count += 8U;
	}

	/* The low bits are the value, and they are used up. */
	taken = coder->raw & ((1U << count) - 1U);
	coder->raw >>= count;
	coder->raw_count -= count;
	coder->bits += (int32_t)count;

	/* Reports the raw bits that were asked for. */
	return taken;
}

/*
 * Gives the whole bits used so far.
 *
 * Procedure referenced: RFC 6716 section 4.1.6.1
 */
int32_t
media_opus_range_tell(
	const struct media_opus_range *coder)
{
	unsigned width;

	/* The bits taken in, less those still standing in the range. */
	width = opus_range_log(coder->range);

	/* Reports the whole bits used, rounded up. */
	return coder->bits - (int32_t)width;
}

/*
 * Gives the bits used so far in eighths of a bit.
 *
 * Procedure referenced: RFC 6716 section 4.1.6.2
 */
int32_t
media_opus_range_tell8(
	const struct media_opus_range *coder)
{
	uint32_t fraction;
	uint32_t carry;
	unsigned width;
	unsigned step;
	int32_t estimate;

	/* The range's top sixteen bits, a number from 32768 to 65535. */
	width = opus_range_log(coder->range);
	fraction = coder->range >> (width - 16U);
	estimate = (int32_t)width;

	/* Each squaring gives one more bit of the logarithm. */
	for (step = 0; step < 3U; step++) {
		fraction = (fraction * fraction) >> 15;
		carry = fraction >> 16;
		estimate = 2 * estimate + (int32_t)carry;
		fraction >>= carry;
	}

	/* Reports the eighths of a bit used, rounded up. */
	return coder->bits * 8 - estimate;
}

/*
 * Shortens the frame: the bytes from size on belong to something else.  The
 * range coder may already have read past the new end, and reads zeros from
 * here on.
 */
void
media_opus_range_shorten(
	struct media_opus_range *coder,
	size_t size)
{
	/* A frame only gets shorter. */
	if (size < coder->size)
		coder->size = size;
}

/* Gives the number of bits of a number: the place of its highest bit, 0 for 0. */
static unsigned
opus_range_log(
	uint32_t number)
{
	unsigned width;

	/* Counts the shifts that empty the number. */
	width = 0;
	while (number != 0U) {
		number >>= 1;
		width++;
	}

	/* Reports how many bits the number takes. */
	return width;
}

/* Reads the next byte from the front, or 0 past the end. */
static unsigned
opus_range_byte(
	struct media_opus_range *coder)
{
	unsigned next;

	/* The front may already be past a shortened end. */
	next = 0;
	if (coder->front < coder->size) {
		next = coder->data[coder->front];
		coder->front++;
	}

	/* Reports the byte, or 0 past the end of the frame. */
	return next;
}

/*
 * Takes in bytes until the range is above its floor: each new byte's top
 * seven bits follow the bit held from the one before.
 *
 * Procedure referenced: RFC 6716 section 4.1.2.1
 */
static void
opus_range_normalize(
	struct media_opus_range *coder)
{
	unsigned next;
	unsigned symbol;

	/* Each byte widens the range by eight bits. */
	while (coder->range <= OPUS_RANGE_FLOOR) {
		next = opus_range_byte(coder);
		symbol = (coder->held << 7) | (next >> 1);
		coder->held = next & 1U;
		coder->value = ((coder->value << 8) + (255U - symbol)) & OPUS_RANGE_VALUE_MASK;
		coder->range <<= 8;
		coder->bits += 8;
	}
}
