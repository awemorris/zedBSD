/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis codebook decoder
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * Vorbis I specification section 3 codebook parser, Huffman tree validator,
 * fast 8-bit direct table plus binary-search codeword decoder, and VQ
 * lookup types 0, 1, and 2.
 */

#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* 24-bit Vorbis codebook sync pattern ("BCV") from specification section 3.2.1. */
#define CODEBOOK_SYNC_PATTERN		0x564342U

/* Size of the 8-bit direct Huffman lookup table. */
#define CODEBOOK_FAST_BITS		8U
#define CODEBOOK_FAST_SIZE		256U

/* Maximum Huffman codeword length representable in Vorbis I (5 bits + 1). */
#define CODEBOOK_MAX_LEN		32U

/* Fixed-point scale representing full Kraft sum 1.0 across 32-bit trees. */
#define CODEBOOK_KRAFT_UNIT		((uint64_t)1U << 32)

static unsigned codebook_ilog(uint32_t x);
static float codebook_float32_unpack(uint32_t x);
static int codebook_pow_le(uint32_t base, uint32_t exp, uint32_t limit);
static uint32_t codebook_lookup1_values(uint32_t entries, uint32_t dimensions);
static uint32_t codebook_bitrev32(uint32_t x);
static uint32_t codebook_bitrev_n(uint32_t x, unsigned n);
static uint32_t codebook_peek32(const struct strato_vorbis_bits *b);
static int codebook_entry_cmp(const void *pa, const void *pb);
static void codebook_free_temp(struct strato_vorbis *v, void *ptr, size_t bytes);
static int codebook_read_lengths(struct strato_vorbis_bits *b, uint32_t entries, uint8_t *lengths);
static int codebook_assign_tree(struct strato_vorbis *v, struct strato_vorbis_codebook *cb, const uint8_t *lengths);
static int codebook_read_lookup(struct strato_vorbis *v, struct strato_vorbis_bits *b, struct strato_vorbis_codebook *cb);

/*
 * Reads and validates one Vorbis I codebook from bit reader b.
 *
 * Returns 0 on success or -1 on malformed input or allocation failure.
 */
int
strato_codebook_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_codebook *cb)
{
	uint32_t sync;
	uint32_t dimensions;
	uint32_t entries;
	uint8_t *lengths;
	size_t min_bits;
	size_t bits_avail;
	int overrun;
	int rc;

	/* Rejects invalid caller pointers immediately. */
	if (b == NULL || cb == NULL)
		return -1;

	/* Clears the output codebook so cleanup is safe on any error exit. */
	memset(cb, 0, sizeof(*cb));

	/* Reads and checks the 24-bit codebook sync pattern. */
	sync = strato_vorbis_bits_read(b, 24U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || sync != CODEBOOK_SYNC_PATTERN)
		return -1;

	/* Reads vector dimensions and entry count. */
	dimensions = strato_vorbis_bits_read(b, 16U);
	entries = strato_vorbis_bits_read(b, 24U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return -1;

	/* Rejects an empty codebook before allocating tables. */
	if (entries == 0U)
		return -1;

	/* Rejects entry counts whose length table already exceeds stream bounds. */
	bits_avail = strato_vorbis_bits_left(b);
	min_bits = 1U;
	if (bits_avail < min_bits)
		return -1;

	cb->dimensions = dimensions;
	cb->entries = entries;

	/* Allocates temporary per-entry length storage through the stream budget. */
	lengths = strato_vorbis_alloc(v, (size_t)entries, sizeof(uint8_t));
	if (lengths == NULL) {
		strato_codebook_cleanup(cb);
		return -1;
	}

	/* Reads ordered, sparse, or dense codeword lengths from the bitstream. */
	rc = codebook_read_lengths(b, entries, lengths);
	if (rc != 0) {
		codebook_free_temp(v, lengths, (size_t)entries);
		strato_codebook_cleanup(cb);
		return -1;
	}

	/* Builds and validates the Huffman decode tables from codeword lengths. */
	rc = codebook_assign_tree(v, cb, lengths);
	codebook_free_temp(v, lengths, (size_t)entries);
	if (rc != 0) {
		strato_codebook_cleanup(cb);
		return -1;
	}

	/* Reads and validates VQ lookup parameters and multiplicands. */
	rc = codebook_read_lookup(v, b, cb);
	if (rc != 0) {
		strato_codebook_cleanup(cb);
		return -1;
	}

	/* Succeeded: codebook is ready for scalar and vector decoding. */
	return 0;
}

/*
 * Releases all heap tables owned by a codebook and clears its fields.
 */
void
strato_codebook_cleanup(
	struct strato_vorbis_codebook *cb)
{
	/* Allows NULL to be cleaned up safely. */
	if (cb == NULL)
		return;

	/* Releases optional Huffman and VQ arrays owned by this codebook. */
	free(cb->fast);
	free(cb->sorted);
	free(cb->multiplicands);

	/* Resets all fields to prevent dangling pointers or reuse. */
	memset(cb, 0, sizeof(*cb));
}

/*
 * Decodes the next Huffman symbol from bit reader b.
 *
 * Returns the non-negative entry index on success or -1 on bitstream overrun
 * or invalid codebook state.
 */
long
strato_codebook_scalar(
	const struct strato_vorbis_codebook *cb,
	struct strato_vorbis_bits *b)
{
	int overrun;
	size_t avail;
	uint32_t peek_lsb;
	uint32_t peek_msb;
	uint32_t lo;
	uint32_t hi;
	uint32_t mid;
	const struct strato_vorbis_cb_fast *fast_entry;
	const struct strato_vorbis_cb_entry *cand;
	unsigned shift;

	/* Rejects invalid state or an already overrun bit reader. */
	if (cb == NULL || b == NULL)
		return -1;

	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return -1;

	/* Single-entry codebooks always return their sole entry and consume 0 bits. */
	if (cb->single_entry != 0U)
		return (long)cb->single_index;

	/* Ensures the fast lookup table is present for multi-entry codebooks. */
	if (cb->fast == NULL)
		return -1;

	/* Peeks up to 32 LSb-first bits and queries how many remain unread. */
	avail = strato_vorbis_bits_left(b);
	if (avail == 0U) {
		(void)strato_vorbis_bits_read(b, 1U);
		return -1;
	}

	peek_lsb = codebook_peek32(b);
	fast_entry = &cb->fast[peek_lsb & (CODEBOOK_FAST_SIZE - 1U)];

	/* Checks the 8-bit direct table first for codewords of length 1..8. */
	if (fast_entry->len != 0U) {
		if (avail < (size_t)fast_entry->len) {
			(void)strato_vorbis_bits_read(b, (unsigned)fast_entry->len);
			return -1;
		}

		(void)strato_vorbis_bits_read(b, (unsigned)fast_entry->len);
		return (long)fast_entry->entry;
	}

	/* Falls back to binary search on bit-reversed prefixes for length 9..32. */
	if (cb->sorted == NULL || cb->sorted_count == 0U)
		return -1;

	peek_msb = codebook_bitrev32(peek_lsb);

	/* Finds the largest key not exceeding peek_msb in sorted order. */
	lo = 0U;
	hi = (uint32_t)cb->sorted_count;
	while (lo + 1U < hi) {
		mid = lo + (hi - lo) / 2U;
		if (cb->sorted[mid].key <= peek_msb)
			lo = mid;
		else
			hi = mid;
	}

	cand = &cb->sorted[lo];
	if (cand->key > peek_msb)
		return -1;

	/* Verifies that the candidate prefix matches all len leading bits. */
	shift = CODEBOOK_MAX_LEN - (unsigned)cand->len;
	if (((peek_msb ^ cand->key) >> shift) != 0U)
		return -1;

	/* Fails with bitstream overrun if fewer than cand->len bits remain. */
	if (avail < (size_t)cand->len) {
		(void)strato_vorbis_bits_read(b, (unsigned)cand->len);
		return -1;
	}

	/* Consumes the matched codeword bits from the reader. */
	(void)strato_vorbis_bits_read(b, (unsigned)cand->len);

	/* Succeeded: returns the decoded codebook entry index. */
	return (long)cand->entry;
}

/*
 * Decodes one VQ entry from bit reader b and stores or adds its vector to out.
 *
 * When add is non-zero, each decoded scalar is added to out[i]; otherwise it
 * overwrites out[i].  Returns 0 on success or -1 on error.
 */
int
strato_codebook_vector(
	const struct strato_vorbis_codebook *cb,
	struct strato_vorbis_bits *b,
	float *out,
	int add)
{
	long entry;
	uint32_t lookup_offset;
	uint32_t index_divisor;
	size_t m_off;
	uint32_t i;
	float last;
	float val;

	/* Rejects missing buffers or codebooks without VQ lookup tables. */
	if (cb == NULL || b == NULL || out == NULL)
		return -1;

	if (cb->lookup_type == 0U || cb->dimensions == 0U || cb->multiplicands == NULL)
		return -1;

	/* Decodes the entry index from the bitstream first. */
	entry = strato_codebook_scalar(cb, b);
	if (entry < 0)
		return -1;

	lookup_offset = (uint32_t)entry;
	if (lookup_offset >= cb->entries)
		return -1;

	/* Reconstructs vector elements using lookup type 1 or lookup type 2. */
	last = 0.0f;
	if (cb->lookup_type == 1U) {
		if (cb->lookup_values == 0U)
			return -1;

		index_divisor = 1U;
		for (i = 0U; i < cb->dimensions; i++) {
			m_off = (size_t)((lookup_offset / index_divisor) % (uint32_t)cb->lookup_values);
			val = (float)cb->multiplicands[m_off] * cb->delta_value + cb->min_value + last;

			if (add != 0)
				out[i] += val;
			else
				out[i] = val;

			if (cb->sequence_p != 0U)
				last = val;

			if (i + 1U < cb->dimensions)
				index_divisor *= (uint32_t)cb->lookup_values;
		}
	} else if (cb->lookup_type == 2U) {
		m_off = (size_t)lookup_offset * (size_t)cb->dimensions;
		for (i = 0U; i < cb->dimensions; i++) {
			val = (float)cb->multiplicands[m_off + i] * cb->delta_value + cb->min_value + last;

			if (add != 0)
				out[i] += val;
			else
				out[i] = val;

			if (cb->sequence_p != 0U)
				last = val;
		}
	} else {
		return -1;
	}

	/* Succeeded: decoded vector has been written or accumulated into out. */
	return 0;
}

/* Returns the 1-based bit position of the highest set bit in x (0 if x == 0). */
static unsigned
codebook_ilog(
	uint32_t x)
{
	unsigned bits;

	/* Counts shifts until all set bits are exhausted. */
	bits = 0U;
	while (x > 0U) {
		bits++;
		x >>= 1U;
	}

	/* Succeeded: returns the bit width. */
	return bits;
}

/* Unpacks a Vorbis 32-bit float field per Vorbis I spec section 9.2.2. */
static float
codebook_float32_unpack(
	uint32_t x)
{
	double mantissa;
	int exponent;

	/* Extracts the 21-bit magnitude and applies the sign bit. */
	mantissa = (double)(x & 0x1fffffU);
	if ((x & 0x80000000U) != 0U)
		mantissa = -mantissa;

	/* Extracts the 10-bit biased exponent and scales via ldexp. */
	exponent = (int)((x & 0x7fe00000U) >> 21U);

	/* Succeeded: returns the host float representation. */
	return (float)ldexp(mantissa, exponent - 788);
}

/* Returns non-zero if base^exp <= limit without integer overflow. */
static int
codebook_pow_le(
	uint32_t base,
	uint32_t exp,
	uint32_t limit)
{
	uint32_t acc;
	uint32_t i;

	/* Zero or one raised to any positive power never exceeds limit >= 1. */
	if (base <= 1U) {
		if (base <= limit)
			return 1;

		return 0;
	}

	/* Multiplies step-by-step while checking division bounds before scaling. */
	acc = 1U;
	for (i = 0U; i < exp; i++) {
		if (acc > limit / base)
			return 0;

		acc *= base;
	}

	/* Succeeded: base^exp is at most limit. */
	return 1;
}

/* Computes floor(entries^(1/dimensions)) using exact integer search. */
static uint32_t
codebook_lookup1_values(
	uint32_t entries,
	uint32_t dimensions)
{
	uint32_t lo;
	uint32_t hi;
	uint32_t mid;
	uint32_t ans;
	int fits;

	/* Handles degenerate bounds directly. */
	if (entries == 0U || dimensions == 0U)
		return 0U;

	if (dimensions == 1U)
		return entries;

	/* Caps binary search upper bound for high dimensions since entries < 2^24. */
	lo = 1U;
	if (dimensions >= 24U)
		hi = 1U;
	else
		hi = entries;

	/* Binary searches for the greatest integer r with r^dimensions <= entries. */
	ans = 1U;
	while (lo <= hi) {
		mid = lo + (hi - lo) / 2U;
		fits = codebook_pow_le(mid, dimensions, entries);
		if (fits != 0) {
			ans = mid;
			lo = mid + 1U;
		} else {
			hi = mid - 1U;
		}
	}

	/* Succeeded: returns the lookup1 value count. */
	return ans;
}

/* Reverses all 32 bits of x. */
static uint32_t
codebook_bitrev32(
	uint32_t x)
{
	/* Swaps bit pairs, nibbles, bytes, and halfwords in parallel. */
	x = ((x & 0x55555555U) << 1U) | ((x >> 1U) & 0x55555555U);
	x = ((x & 0x33333333U) << 2U) | ((x >> 2U) & 0x33333333U);
	x = ((x & 0x0f0f0f0fU) << 4U) | ((x >> 4U) & 0x0f0f0f0fU);
	x = ((x & 0x00ff00ffU) << 8U) | ((x >> 8U) & 0x00ff00ffU);
	x = (x << 16U) | (x >> 16U);

	/* Succeeded: returns the bit-reversed 32-bit value. */
	return x;
}

/* Reverses the low n bits of x (1 <= n <= 32). */
static uint32_t
codebook_bitrev_n(
	uint32_t x,
	unsigned n)
{
	uint32_t rev;

	/* Reverses 32 bits and shifts down to align the n-bit result at bit 0. */
	rev = codebook_bitrev32(x);
	return rev >> (32U - n);
}

/* Peeks up to 32 LSb-first unread bits without advancing the bit reader. */
static uint32_t
codebook_peek32(
	const struct strato_vorbis_bits *b)
{
	uint32_t out;
	size_t pos;
	unsigned shift;

	/* Assembles up to 5 bytes starting at byte_pos shifted by bit_pos. */
	out = 0U;
	pos = b->byte_pos;
	shift = b->bit_pos;

	if (pos < b->size)
		out |= (uint32_t)b->data[pos] >> shift;

	if (pos + 1U < b->size)
		out |= (uint32_t)b->data[pos + 1U] << (8U - shift);

	if (pos + 2U < b->size)
		out |= (uint32_t)b->data[pos + 2U] << (16U - shift);

	if (pos + 3U < b->size)
		out |= (uint32_t)b->data[pos + 3U] << (24U - shift);

	if (shift != 0U && pos + 4U < b->size)
		out |= (uint32_t)b->data[pos + 4U] << (32U - shift);

	/* Succeeded: returns the 32-bit LSb-first lookahead window. */
	return out;
}

/* Compares two sorted long-codeword entries by ascending 32-bit key. */
static int
codebook_entry_cmp(
	const void *pa,
	const void *pb)
{
	const struct strato_vorbis_cb_entry *a;
	const struct strato_vorbis_cb_entry *b;

	a = (const struct strato_vorbis_cb_entry *)pa;
	b = (const struct strato_vorbis_cb_entry *)pb;

	/* Orders by unsigned 32-bit left-aligned codeword key. */
	if (a->key < b->key)
		return -1;

	if (a->key > b->key)
		return 1;

	/* Equal keys cannot occur in valid trees. */
	return 0;
}

/* Releases a temporary allocation and refunds its size to the stream budget. */
static void
codebook_free_temp(
	struct strato_vorbis *v,
	void *ptr,
	size_t bytes)
{
	/* Frees the buffer first. */
	free(ptr);

	/* Refunds the temporary charge so cumulative budget reflects live memory. */
	if (v != NULL && v->mem_used >= bytes)
		v->mem_used -= bytes;
}

/* Reads ordered, sparse, or dense codeword lengths for entries symbols. */
static int
codebook_read_lengths(
	struct strato_vorbis_bits *b,
	uint32_t entries,
	uint8_t *lengths)
{
	uint32_t ordered;
	uint32_t sparse;
	uint32_t current_entry;
	uint32_t current_length;
	uint32_t number;
	uint32_t flag;
	uint32_t i;
	uint32_t k;
	unsigned bits;
	size_t avail;
	int overrun;

	/* Reads the ordered flag that selects run-length vs per-entry coding. */
	ordered = strato_vorbis_bits_read(b, 1U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return -1;

	if (ordered != 0U) {
		/* Unpacks length-ordered runs per Vorbis I section 3.2.1. */
		current_entry = 0U;
		current_length = strato_vorbis_bits_read(b, 5U) + 1U;
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return -1;

		while (current_entry < entries) {
			if (current_length > CODEBOOK_MAX_LEN)
				return -1;

			bits = codebook_ilog(entries - current_entry);
			number = strato_vorbis_bits_read(b, bits);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return -1;

			if (number > entries - current_entry)
				return -1;

			for (k = 0U; k < number; k++)
				lengths[current_entry + k] = (uint8_t)current_length;

			current_entry += number;
			current_length++;
		}

		/* Succeeded: all ordered lengths are populated. */
		return 0;
	}

	/* Reads the sparse flag for unordered codeword length lists. */
	sparse = strato_vorbis_bits_read(b, 1U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return -1;

	/* Rejects truncated packets early before iterating large entry counts. */
	avail = strato_vorbis_bits_left(b);
	if (sparse != 0U) {
		if (avail < (size_t)entries)
			return -1;
	} else {
		if (avail / 5U < (size_t)entries)
			return -1;
	}

	/* Reads per-entry codeword lengths (0 denotes unused). */
	for (i = 0U; i < entries; i++) {
		if (sparse != 0U) {
			flag = strato_vorbis_bits_read(b, 1U);
			if (flag != 0U)
				lengths[i] = (uint8_t)(strato_vorbis_bits_read(b, 5U) + 1U);
			else
				lengths[i] = 0U;
		} else {
			lengths[i] = (uint8_t)(strato_vorbis_bits_read(b, 5U) + 1U);
		}

		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return -1;
	}

	/* Succeeded: all unordered lengths are populated. */
	return 0;
}

/* Validates codeword lengths and builds the fast and binary-search Huffman tables. */
static int
codebook_assign_tree(
	struct strato_vorbis *v,
	struct strato_vorbis_codebook *cb,
	const uint8_t *lengths)
{
	uint32_t entries;
	uint32_t used_count;
	uint32_t single_idx;
	size_t long_count;
	size_t long_idx;
	uint64_t marker[CODEBOOK_MAX_LEN + 1U];
	uint64_t kraft;
	uint32_t i;
	uint32_t code;
	uint32_t rev;
	unsigned len;
	unsigned k;
	unsigned hi;
	unsigned repeat;

	entries = cb->entries;
	used_count = 0U;
	single_idx = 0U;
	long_count = 0U;

	/* Counts active entries and entries needing binary search (length > 8). */
	for (i = 0U; i < entries; i++) {
		if (lengths[i] != 0U) {
			used_count++;
			single_idx = i;
			if (lengths[i] > CODEBOOK_FAST_BITS)
				long_count++;
		}
	}

	/* Rejects codebooks with no used entries as underspecified. */
	if (used_count == 0U)
		return -1;

	/* Handles single-entry codebooks when that sole active entry has length 1. */
	if (used_count == 1U) {
		if (lengths[single_idx] != 1U)
			return -1;

		cb->single_entry = 1U;
		cb->single_index = single_idx;
		return 0;
	}

	/* Allocates the 8-bit direct lookup table. */
	cb->fast = strato_vorbis_alloc(v, CODEBOOK_FAST_SIZE, sizeof(*cb->fast));
	if (cb->fast == NULL)
		return -1;

	/* Allocates the binary-search table when any codeword exceeds 8 bits. */
	if (long_count > 0U) {
		cb->sorted = strato_vorbis_alloc(v, long_count, sizeof(*cb->sorted));
		if (cb->sorted == NULL)
			return -1;
	}

	cb->sorted_count = long_count;

	/* Initializes the Huffman codeword assignment markers and Kraft sum. */
	marker[0] = (uint64_t)1U;
	for (k = 1U; k <= CODEBOOK_MAX_LEN; k++)
		marker[k] = (uint64_t)0U;

	kraft = (uint64_t)0U;
	long_idx = 0U;

	/* Assigns the lowest unused binary codeword to each used entry in order. */
	for (i = 0U; i < entries; i++) {
		len = (unsigned)lengths[i];
		if (len == 0U)
			continue;

		if (len > CODEBOOK_MAX_LEN)
			return -1;

		/* Rejects overspecified trees where no codeword of length len remains. */
		if (marker[len] >= ((uint64_t)1U << len))
			return -1;

		code = (uint32_t)marker[len];

		/* Accumulates Kraft sum and rejects overflow past 1.0. */
		kraft += ((uint64_t)1U << (CODEBOOK_MAX_LEN - len));
		if (kraft > CODEBOOK_KRAFT_UNIT)
			return -1;

		/* Advances ancestor and sibling markers for lengths 1..len. */
		for (k = 1U; k <= len; k++) {
			if (marker[k] == ((uint64_t)code >> (len - k))) {
				if ((marker[k] & (uint64_t)1U) == (uint64_t)0U)
					marker[k] = marker[k] + (uint64_t)1U;
				else
					marker[k] = marker[k - 1U] << 1U;
			}
		}

		/* Advances descendant markers that share the newly assigned prefix. */
		for (k = len + 1U; k <= CODEBOOK_MAX_LEN; k++) {
			if ((marker[k] >> (k - len)) == (uint64_t)code)
				marker[k] = marker[k - 1U] << 1U;
		}

		/* Populates either the 8-bit direct table or the sorted long-code array. */
		if (len <= CODEBOOK_FAST_BITS) {
			rev = codebook_bitrev_n(code, len);
			repeat = 1U << (CODEBOOK_FAST_BITS - len);
			for (hi = 0U; hi < repeat; hi++) {
				cb->fast[rev | (hi << len)].entry = i;
				cb->fast[rev | (hi << len)].len = (uint8_t)len;
			}
		} else {
			cb->sorted[long_idx].key = code << (CODEBOOK_MAX_LEN - len);
			cb->sorted[long_idx].entry = i;
			cb->sorted[long_idx].len = (uint8_t)len;
			long_idx++;
		}
	}

	/* Rejects underspecified trees whose Kraft sum is less than 1.0. */
	if (kraft != CODEBOOK_KRAFT_UNIT)
		return -1;

	/* Sorts long codewords in ascending order of left-aligned prefix key. */
	if (long_count > 1U)
		qsort(cb->sorted, long_count, sizeof(*cb->sorted), codebook_entry_cmp);

	/* Succeeded: Huffman decode tables are complete and valid. */
	return 0;
}

/* Reads VQ lookup configuration and multiplicands per Vorbis I section 3.2.1. */
static int
codebook_read_lookup(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_codebook *cb)
{
	uint32_t lookup_type;
	uint32_t min_bits;
	uint32_t delta_bits;
	unsigned value_bits;
	unsigned sequence_p;
	size_t lookup_values;
	size_t avail;
	size_t i;
	int overrun;

	/* Reads the 4-bit VQ lookup type. */
	lookup_type = strato_vorbis_bits_read(b, 4U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return -1;

	if (lookup_type > 2U)
		return -1;

	cb->lookup_type = (unsigned)lookup_type;

	/* Lookup type 0 has no vector parameters. */
	if (lookup_type == 0U)
		return 0;

	/* VQ lookup types 1 and 2 require at least one vector dimension. */
	if (cb->dimensions == 0U)
		return -1;

	/* Unpacks minimum, delta, bit width, and sequential accumulation flag. */
	min_bits = strato_vorbis_bits_read(b, 32U);
	delta_bits = strato_vorbis_bits_read(b, 32U);
	value_bits = (unsigned)strato_vorbis_bits_read(b, 4U) + 1U;
	sequence_p = (unsigned)strato_vorbis_bits_read(b, 1U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return -1;

	cb->min_value = codebook_float32_unpack(min_bits);
	cb->delta_value = codebook_float32_unpack(delta_bits);
	cb->sequence_p = sequence_p;

	/* Computes the number of packed multiplicands while guarding overflow. */
	if (lookup_type == 1U) {
		lookup_values = (size_t)codebook_lookup1_values(cb->entries, cb->dimensions);
	} else {
		if ((size_t)cb->entries > ((size_t)-1) / (size_t)cb->dimensions)
			return -1;

		lookup_values = (size_t)cb->entries * (size_t)cb->dimensions;
	}

	cb->lookup_values = lookup_values;

	/* Rejects truncated packets before allocating large multiplicand arrays. */
	avail = strato_vorbis_bits_left(b);
	if (avail / (size_t)value_bits < lookup_values)
		return -1;

	/* Allocates and reads the multiplicand array within the stream 8 MiB cap. */
	cb->multiplicands = strato_vorbis_alloc(v, lookup_values, sizeof(*cb->multiplicands));
	if (cb->multiplicands == NULL)
		return -1;

	for (i = 0U; i < lookup_values; i++) {
		cb->multiplicands[i] = (uint16_t)strato_vorbis_bits_read(b, value_bits);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return -1;
	}

	/* Succeeded: VQ lookup parameters and multiplicands are loaded. */
	return 0;
}
