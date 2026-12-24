/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boolean entropy decoder of the lossy format and its tree-coded values.
 */

#include "bool.h"

/* The most bits one literal or one magnitude holds. */
#define BOOL_LITERAL_BITS_MAX	24U

/* The range a decoder starts with, and the bits of the window a split is compared with (RFC 6386 7). */
#define BOOL_RANGE_START	255U
#define BOOL_COMPARE_BITS	8U

/* The bits of the window, and where the compared bits sit in it. */
#define BOOL_WINDOW_BITS	64U
#define BOOL_SPLIT_SHIFT	56U

/*
 * For each range, how many doublings bring it to 128 or more: the number of
 * zero bits above the highest set bit of an 8-bit value.  Read on every
 * bool, so it is a table rather than a search.  Entry 0 is never read (a
 * range is at least 1).
 *
 * Procedure referenced: RFC 6386 (November 2011) section 7 (the range is
 * doubled until it is 128 or more).
 */
static const uint8_t bool_doublings[256] = {
	0, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4,
	3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
	2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
	2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static void bool_refill(struct webpc_bool *decoder);
static void bool_update_ended(struct webpc_bool *decoder);

/*
 * Sets ended when the 8 bits of the window about to be compared reach past
 * the last byte (shifts + 8 > 8 * size).  Once set it stays set.
 */
static void
bool_update_ended(
	struct webpc_bool *decoder)
{
	uint64_t window_end;
	uint64_t data_bits;

	/* The first bit after the window and the number of bits the data holds. */
	window_end = decoder->shifts + 8U;
	data_bits = (uint64_t)decoder->size * 8U;

	/* The window needs a bit the data does not have: the decoding has run out. */
	if (window_end > data_bits) {
		decoder->ended = 1;
	}
}

/*
 * Starts a decoder at the first byte of data (size bytes, NULL only when
 * size is 0): range 255, and the window loaded from the first bytes, a byte
 * past the end being 0.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 7.3.
 */
void
webpc_bool_init(
	struct webpc_bool *decoder,
	const uint8_t *data,
	size_t size)
{
	/* Starts with nothing loaded and the full range. */
	decoder->data = data;
	decoder->size = size;
	decoder->next = 0U;
	decoder->window = 0U;
	decoder->held = 0U;
	decoder->range = BOOL_RANGE_START;
	decoder->shifts = 0U;
	decoder->ended = 0;

	/* Loads the first bytes of the partition. */
	bool_refill(decoder);

	/* An empty partition has already run out. */
	bool_update_ended(decoder);
}

/*
 * Decodes one bool whose probability of being 0 is prob / 256 (prob
 * 0..255): the range is divided at split = 1 + (((range - 1) * prob) >> 8),
 * the window chooses a side, and the range is brought back to 128..255.
 * Returns 0 or 1.
 *
 * Procedure referenced: RFC 6386 (November 2011) sections 7.2 and 7.3.
 */
int
webpc_bool_read(
	struct webpc_bool *decoder,
	unsigned prob)
{
	uint64_t boundary;
	uint32_t split;
	uint32_t range;
	unsigned count;
	int bit;

	/* Keeps the 8 compared bits loaded; a shift takes at most 7 of them. */
	if (decoder->held < BOOL_COMPARE_BITS)
		bool_refill(decoder);

	/* Notes a comparison that reaches past the end of the data. */
	bool_update_ended(decoder);

	/* Divides the range in the proportion the probability gives. */
	split = 1U + (((decoder->range - 1U) * (uint32_t)prob) >> 8);
	boundary = (uint64_t)split << BOOL_SPLIT_SHIFT;

	/* The side of the boundary the window is on is the bool, and its width the new range. */
	if (decoder->window >= boundary) {
		bit = 1;
		decoder->window -= boundary;
		range = decoder->range - split;
	} else {
		bit = 0;
		range = split;
	}

	/* Brings the range back to 128..255, taking as many bits of the stream as it doubles. */
	count = bool_doublings[range & 255U];
	decoder->range = range << count;
	decoder->window <<= count;
	decoder->held -= count;
	decoder->shifts += count;

	/* The decoded bool. */
	return bit;
}

/*
 * Decodes an unsigned literal of bits (0..24) bits, most significant first,
 * each with probability 128 (RFC 6386 8, L(n)).
 *
 * Procedure referenced: RFC 6386 (November 2011) section 7.3
 * (read_literal).
 */
uint32_t
webpc_bool_literal(
	struct webpc_bool *decoder,
	unsigned bits)
{
	uint32_t value;
	unsigned count;
	int bit;

	/* A width past 24 is not a width any field has; it is cut to 24. */
	if (bits > BOOL_LITERAL_BITS_MAX) {
		bits = BOOL_LITERAL_BITS_MAX;
	}

	/* Collects the bits from the most significant down. */
	value = 0U;
	for (count = 0U; count < bits; count++) {
		bit = webpc_bool_read(decoder, 128U);
		value = (value << 1) | (uint32_t)bit;
	}

	/* The literal's value. */
	return value;
}

/*
 * Decodes a signed value as the frame header codes one: a magnitude of bits
 * (1..24) bits (L(n)), then a sign bit (L(1), 1 for negative) (RFC 6386 9.3,
 * 9.6, 19.2).
 *
 * Procedure referenced: RFC 6386 (November 2011) sections 9.3 and 19.2
 * (a magnitude, then a sign flag).
 */
int32_t
webpc_bool_signed(
	struct webpc_bool *decoder,
	unsigned bits)
{
	uint32_t magnitude;
	int negative;
	int32_t value;

	/* The magnitude comes first, then the sign. */
	magnitude = webpc_bool_literal(decoder, bits);
	negative = webpc_bool_read(decoder, 128U);

	/* A magnitude of at most 24 bits fits int32_t, so negating it cannot overflow. */
	value = (int32_t)magnitude;
	if (negative) {
		value = -value;
	}

	/* The signed value. */
	return value;
}

/*
 * Decodes a tree-coded value starting at node start (an even index; 0 for
 * the whole tree): at node i a bool with probability probs[i >> 1] chooses
 * tree[i] or tree[i + 1], until the entry chosen is a leaf (0 or less).
 * The leaf's value is its negation.  The trees are the constant ones of
 * vp8-tables.h, whose positive entries only point forward, so the walk
 * ends.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 8.1.
 */
int
webpc_bool_tree(
	struct webpc_bool *decoder,
	const int8_t *tree,
	const uint8_t *probs,
	unsigned start)
{
	unsigned node;
	int entry;
	int bit;

	/* Takes one branch a bool until a leaf is chosen. */
	node = start;
	for (;;) {
		bit = webpc_bool_read(decoder, probs[node >> 1]);
		entry = tree[node + (unsigned)bit];

		/* A leaf ends the walk; anything else is the next node. */
		if (entry <= 0)
			break;
		node = (unsigned)entry;
	}

	/* The value the leaf stands for. */
	return -entry;
}

/*
 * Tells whether the decoder has read past its data: 1 or 0.
 */
int
webpc_bool_ended(
	const struct webpc_bool *decoder)
{
	/* The flag set by webpc_bool_init and webpc_bool_read stays set. */
	return decoder->ended;
}

/*
 * Loads whole bytes under the held bits while they fit.  Once the data is
 * used up the rest of the window is zeros already, so all of it counts.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 7.3 (bytes are
 * taken from the partition in order, most significant bit first).
 */
static void
bool_refill(
	struct webpc_bool *decoder)
{
	uint64_t byte;

	/* Places each byte just below the bits already held. */
	while (decoder->held <= BOOL_WINDOW_BITS - 8U && decoder->next < decoder->size) {
		byte = decoder->data[decoder->next];
		decoder->window |= byte << (BOOL_WINDOW_BITS - 8U - decoder->held);
		decoder->held += 8U;
		decoder->next++;
	}

	/* Past the last byte the stream reads as zeros. */
	if (decoder->next >= decoder->size)
		decoder->held = BOOL_WINDOW_BITS;
}
