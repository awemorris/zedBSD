/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for Vorbis I codebook parsing, Huffman codeword assignment
 * and decoding (8-bit fast table and binary search), single-entry codebooks,
 * and VQ lookup types 0, 1, and 2.
 */

#include "vorbis/internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Accumulating LSb-first bit writer for constructing test codebooks and streams. */
struct bit_writer {
	unsigned char buf[1024];
	size_t byte_pos;
	unsigned bit_pos;
};

/* Counts failed assertions across all test cases. */
static int test_failures;

static void check_cond(int cond, const char *name);
static int approx_eq(float a, float b);
static void bw_init(struct bit_writer *w);
static void bw_write(struct bit_writer *w, uint32_t value, unsigned bits);
static void bw_write_msb_code(struct bit_writer *w, uint32_t code, unsigned bits);
static size_t bw_byte_len(const struct bit_writer *w);
static uint32_t pack_vorbis_float(int32_t mantissa_signed, int exponent);
static void test_spec_example_tree(void);
static void test_sparse_and_long_codewords(void);
static void test_ordered_lengths(void);
static void test_invalid_trees_and_headers(void);
static void test_single_entry_codebook(void);
static void test_lookup1_and_lookup2(void);
static void test_max_len_32(void);
static void test_alloc_limit_codebook(void);

int
main(void)
{
	/* Exercises specification example, sparse/long trees, and ordered lengths. */
	test_spec_example_tree();
	test_sparse_and_long_codewords();
	test_ordered_lengths();

	/* Exercises malformed headers, invalid trees, and single-entry rules. */
	test_invalid_trees_and_headers();
	test_single_entry_codebook();

	/* Exercises VQ lookup types 1 and 2, sequence_p, max len, and memory limit. */
	test_lookup1_and_lookup2();
	test_max_len_32();
	test_alloc_limit_codebook();

	/* Reports overall pass/fail status. */
	if (test_failures != 0) {
		fprintf(stderr, "vorbis-codebook-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("vorbis-codebook-test: PASS\n");
	return 0;
}

/* Records a failure message if cond is false. */
static void
check_cond(
	int cond,
	const char *name)
{
	/* Prints failing check name without aborting remaining tests. */
	if (cond == 0) {
		fprintf(stderr, "FAIL: %s\n", name);
		test_failures++;
	}
}

/* Checks floating-point equality within a small tolerance. */
static int
approx_eq(
	float a,
	float b)
{
	float diff;

	diff = (float)fabs((double)a - (double)b);
	if (diff <= 1e-5f)
		return 1;

	return 0;
}

/* Initializes a zeroed bit writer. */
static void
bw_init(
	struct bit_writer *w)
{
	memset(w, 0, sizeof(*w));
}

/* Writes bits (0..32) from LSb to MSb into the test bitstream. */
static void
bw_write(
	struct bit_writer *w,
	uint32_t value,
	unsigned bits)
{
	unsigned i;
	uint32_t bit;

	/* Appends one bit at a time in LSb-first order. */
	for (i = 0U; i < bits; i++) {
		if (w->byte_pos >= sizeof(w->buf))
			return;

		bit = (value >> i) & 1U;
		if (bit != 0U)
			w->buf[w->byte_pos] |= (unsigned char)(1U << w->bit_pos);

		w->bit_pos++;
		if (w->bit_pos == 8U) {
			w->bit_pos = 0U;
			w->byte_pos++;
		}
	}
}

/* Writes an MSB-first Huffman codeword bit-by-bit into the LSb-first stream. */
static void
bw_write_msb_code(
	struct bit_writer *w,
	uint32_t code,
	unsigned bits)
{
	unsigned i;
	uint32_t bit;

	/* Emits the most significant codeword bit first so it is read first. */
	for (i = 0U; i < bits; i++) {
		bit = (code >> (bits - 1U - i)) & 1U;
		bw_write(w, bit, 1U);
	}
}

/* Returns the total byte length covering all written bits. */
static size_t
bw_byte_len(
	const struct bit_writer *w)
{
	if (w->bit_pos != 0U)
		return w->byte_pos + 1U;

	return w->byte_pos;
}

/* Encodes mantissa * 2^(exponent - 788) in Vorbis 32-bit float format. */
static uint32_t
pack_vorbis_float(
	int32_t mantissa_signed,
	int exponent)
{
	uint32_t sign;
	uint32_t mant;
	uint32_t exp_bits;

	sign = 0U;
	if (mantissa_signed < 0) {
		sign = 0x80000000U;
		mant = (uint32_t)(-mantissa_signed);
	} else {
		mant = (uint32_t)mantissa_signed;
	}

	exp_bits = ((uint32_t)exponent & 0x3ffU) << 21U;
	return sign | exp_bits | (mant & 0x1fffffU);
}

/* Tests the Vorbis I section 3.2.1 example codeword length list. */
static void
test_spec_example_tree(void)
{
	static const uint8_t lens[8] = { 2U, 4U, 4U, 4U, 4U, 2U, 3U, 3U };
	static const uint32_t codes[8] = { 0x0U, 0x4U, 0x5U, 0x6U, 0x7U, 0x2U, 0x6U, 0x7U };
	static const unsigned seq[12] = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 4U, 0U, 7U, 2U };
	struct bit_writer hdr;
	struct bit_writer data;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	float vec[1];
	unsigned i;
	long sym;
	int rc;

	/* Builds the section 3.2.1 codebook header (8 entries, unordered, dense). */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 8U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	for (i = 0U; i < 8U; i++)
		bw_write(&hdr, (uint32_t)lens[i] - 1U, 5U);
	bw_write(&hdr, 0U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "spec example codebook read");
	check_cond(strato_vorbis_bits_overrun(&b) == 0, "spec example no header overrun");

	/* Encodes a symbol stream using the exact hand-computed codewords. */
	bw_init(&data);
	for (i = 0U; i < 12U; i++)
		bw_write_msb_code(&data, codes[seq[i]], (unsigned)lens[seq[i]]);

	strato_vorbis_bits_init(&b, data.buf, bw_byte_len(&data));
	for (i = 0U; i < 12U; i++) {
		sym = strato_codebook_scalar(&cb, &b);
		check_cond(sym == (long)seq[i], "spec example decoded symbol");
	}

	/* Vector decode must fail on lookup_type 0 codebooks. */
	vec[0] = 0.0f;
	check_cond(strato_codebook_vector(&cb, &b, vec, 0) < 0, "lookup 0 rejects vector decode");

	strato_codebook_cleanup(&cb);
	check_cond(v.mem_used <= STRATO_VORBIS_MAX_ALLOC, "spec example mem_used bounded");
}

/* Tests sparse codebooks with interleaved short and >8-bit codewords. */
static void
test_sparse_and_long_codewords(void)
{
	/* 14 entries where 3 entries (1, 4, 9) are unused; 11 used lengths sum to 1.0. */
	static const uint8_t lens[14] = {
		1U, 0U, 10U, 10U, 0U, 9U, 8U, 7U, 6U, 0U, 5U, 4U, 3U, 2U
	};
	/* Expected MSB-first codewords assigned in entry order for each used entry. */
	static const uint32_t expected_codes[14] = {
		0x000U, 0U, 0x200U, 0x201U, 0U, 0x101U, 0x81U,
		0x41U, 0x21U, 0U, 0x11U, 0x09U, 0x05U, 0x03U
	};
	static const unsigned order[11] = {
		0U, 2U, 3U, 5U, 6U, 7U, 8U, 10U, 11U, 12U, 13U
	};
	struct bit_writer hdr;
	struct bit_writer data;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	unsigned i;
	long sym;
	int rc;

	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 14U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U, 1U);
	for (i = 0U; i < 14U; i++) {
		if (lens[i] == 0U) {
			bw_write(&hdr, 0U, 1U);
		} else {
			bw_write(&hdr, 1U, 1U);
			bw_write(&hdr, (uint32_t)lens[i] - 1U, 5U);
		}
	}
	bw_write(&hdr, 0U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "sparse long codebook read");

	/* Encodes every used entry including 9-bit and 10-bit codewords. */
	bw_init(&data);
	for (i = 0U; i < 11U; i++)
		bw_write_msb_code(&data, expected_codes[order[i]], (unsigned)lens[order[i]]);

	strato_vorbis_bits_init(&b, data.buf, bw_byte_len(&data));
	for (i = 0U; i < 11U; i++) {
		sym = strato_codebook_scalar(&cb, &b);
		check_cond(sym == (long)order[i], "sparse long decoded symbol");
	}

	/* Truncated stream for a 10-bit codeword must fail and set overrun. */
	bw_init(&data);
	bw_write_msb_code(&data, 0x200U >> 1U, 9U);
	strato_vorbis_bits_init(&b, data.buf, 1U);
	sym = strato_codebook_scalar(&cb, &b);
	check_cond(sym < 0, "truncated long codeword fails");
	check_cond(strato_vorbis_bits_overrun(&b) != 0, "truncated long codeword sets overrun");

	strato_codebook_cleanup(&cb);
}

/* Tests ordered codeword length run-length decoding. */
static void
test_ordered_lengths(void)
{
	/* 8 entries: start len 2 -> 2 entries, len 3 -> 2 entries, len 4 -> 4 entries. */
	static const uint32_t codes[8] = { 0x0U, 0x1U, 0x4U, 0x5U, 0xcU, 0xdU, 0xeU, 0xfU };
	static const unsigned lens[8] = { 2U, 2U, 3U, 3U, 4U, 4U, 4U, 4U };
	struct bit_writer hdr;
	struct bit_writer data;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	unsigned i;
	long sym;
	int rc;

	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 8U, 24U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 2U, 4U);
	bw_write(&hdr, 2U, 3U);
	bw_write(&hdr, 4U, 3U);
	bw_write(&hdr, 0U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "ordered codebook read");

	bw_init(&data);
	for (i = 0U; i < 8U; i++)
		bw_write_msb_code(&data, codes[i], lens[i]);

	strato_vorbis_bits_init(&b, data.buf, bw_byte_len(&data));
	for (i = 0U; i < 8U; i++) {
		sym = strato_codebook_scalar(&cb, &b);
		check_cond(sym == (long)i, "ordered codebook decoded symbol");
	}

	/* Ordered run skipping len 2 (count=0): len 1 (1), len 2 (0), len 3 (4). */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 5U, 24U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 1U, 3U);
	bw_write(&hdr, 0U, 3U);
	bw_write(&hdr, 4U, 3U);
	bw_write(&hdr, 0U, 4U);

	strato_codebook_cleanup(&cb);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "ordered codebook with zero-count gap");
	strato_codebook_cleanup(&cb);
}

/* Tests underspecified trees, overspecified trees, bad sync, and invalid lookup. */
static void
test_invalid_trees_and_headers(void)
{
	struct bit_writer hdr;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	unsigned i;

	/* Bad sync pattern. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564343U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 2U, 24U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "bad sync rejected");

	/* Underspecified tree: lengths [2, 2, 2] sum to 3/4 < 1. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 3U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	for (i = 0U; i < 3U; i++)
		bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 0U, 4U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "underspecified tree rejected");

	/* Overspecified tree: lengths [1, 2, 2, 2] sum to 3/2 > 1. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 4U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 0U, 4U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "overspecified tree rejected");

	/* Sparse tree with zero used entries. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 3U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 4U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "all-unused tree rejected");

	/* Ordered run count overflow (> entries). */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 3U, 24U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 2U, 2U);
	bw_write(&hdr, 2U, 1U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "ordered count overflow rejected");

	/* Invalid lookup type 3. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 2U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 3U, 4U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "lookup type 3 rejected");
}

/* Tests single-entry codebooks (used count == 1, length == 1). */
static void
test_single_entry_codebook(void)
{
	struct bit_writer hdr;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	unsigned char dummy[2];
	float vec[2];
	int rc;

	/* Case A: 1 entry of length 1, lookup_type 0. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 1U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 0U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "single entry len 1 read");

	/* Must succeed even on an empty bit buffer and consume zero bits. */
	strato_vorbis_bits_init(&b, dummy, 0U);
	check_cond(strato_codebook_scalar(&cb, &b) == 0, "single entry returns 0 on empty buf");
	check_cond(strato_vorbis_bits_overrun(&b) == 0, "single entry does not overrun");
	strato_codebook_cleanup(&cb);

	/* Case B: sparse 4 entries where only entry 2 is used with length 1, lookup 2. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 2U, 16U);
	bw_write(&hdr, 4U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 1U - 1U, 5U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 2U, 4U);
	bw_write(&hdr, pack_vorbis_float(1, 788), 32U);
	bw_write(&hdr, pack_vorbis_float(2, 788), 32U);
	bw_write(&hdr, 4U - 1U, 4U);
	bw_write(&hdr, 0U, 1U);
	/* 4 entries * 2 dims = 8 multiplicands (entry 2 uses indices 4 and 5). */
	bw_write(&hdr, 0U, 4U);
	bw_write(&hdr, 0U, 4U);
	bw_write(&hdr, 0U, 4U);
	bw_write(&hdr, 0U, 4U);
	bw_write(&hdr, 3U, 4U);
	bw_write(&hdr, 5U, 4U);
	bw_write(&hdr, 0U, 4U);
	bw_write(&hdr, 0U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "sparse single entry len 1 read");

	dummy[0] = 0xa5U;
	strato_vorbis_bits_init(&b, dummy, 1U);
	check_cond(strato_codebook_scalar(&cb, &b) == 2, "sparse single entry returns index 2");
	check_cond(strato_vorbis_bits_left(&b) == 8U, "sparse single entry sinks 0 bits");
	check_cond(strato_codebook_vector(&cb, &b, vec, 0) == 0, "sparse single entry vector ok");
	check_cond(approx_eq(vec[0], 7.0f) && approx_eq(vec[1], 11.0f), "sparse single entry vector values");
	check_cond(strato_vorbis_bits_left(&b) == 8U, "sparse single entry vector sinks 0 bits");
	strato_codebook_cleanup(&cb);

	/* Case C: 1 entry of length 2 is underspecified and must be rejected. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 1U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 0U, 4U);
	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	check_cond(strato_codebook_read(&v, &b, &cb) < 0, "single entry len 2 rejected");
}

/* Tests VQ lookup type 1 and lookup type 2 with and without sequence_p. */
static void
test_lookup1_and_lookup2(void)
{
	struct bit_writer hdr;
	struct bit_writer data;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	float out[3];
	unsigned i;
	int rc;

	/*
	 * Lookup type 1: 9 entries, 2 dims -> lookup1_values(9, 2) = 3.
	 * Use lengths [3, 3, 3, 3, 3, 3, 3, 3, ... wait: 8 entries -> lookup1_values(8, 3) = 2].
	 * Let's test 8 entries (all length 3, codewords 000..111), 3 dims -> lookup1_values(8, 3) = 2.
	 * min = -1.0, delta = 0.5, multiplicands = [1, 4], sequence_p = 1.
	 */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 3U, 16U);
	bw_write(&hdr, 8U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	for (i = 0U; i < 8U; i++)
		bw_write(&hdr, 3U - 1U, 5U);
	bw_write(&hdr, 1U, 4U);
	bw_write(&hdr, pack_vorbis_float(-1, 788), 32U);
	bw_write(&hdr, pack_vorbis_float(1, 787), 32U);
	bw_write(&hdr, 4U - 1U, 4U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 1U, 4U);
	bw_write(&hdr, 4U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "lookup 1 sequence_p read");
	check_cond(cb.lookup_values == 2U, "lookup1_values(8, 3) == 2");

	/*
	 * Entry 5 = 101 in base 2 -> indices (1, 0, 1) -> mults (4, 1, 4).
	 * With min=-1.0, delta=0.5, sequence_p=1:
	 *   v0 = 4*0.5 - 1.0 + 0.0 = 1.0
	 *   v1 = 1*0.5 - 1.0 + 1.0 = 0.5
	 *   v2 = 4*0.5 - 1.0 + 0.5 = 1.5
	 * Entry 2 = 010 in base 2 -> indices (0, 1, 0) -> mults (1, 4, 1).
	 *   v0 = 1*0.5 - 1.0 + 0.0 = -0.5
	 *   v1 = 4*0.5 - 1.0 - 0.5 = 0.5
	 *   v2 = 1*0.5 - 1.0 + 0.5 = 0.0
	 */
	bw_init(&data);
	bw_write_msb_code(&data, 5U, 3U);
	bw_write_msb_code(&data, 2U, 3U);

	strato_vorbis_bits_init(&b, data.buf, bw_byte_len(&data));
	rc = strato_codebook_vector(&cb, &b, out, 0);
	check_cond(rc == 0, "lookup 1 vector assign");
	check_cond(approx_eq(out[0], 1.0f) && approx_eq(out[1], 0.5f) && approx_eq(out[2], 1.5f), "lookup 1 sequence_p assign values");

	rc = strato_codebook_vector(&cb, &b, out, 1);
	check_cond(rc == 0, "lookup 1 vector accumulate");
	check_cond(approx_eq(out[0], 0.5f) && approx_eq(out[1], 1.0f) && approx_eq(out[2], 1.5f), "lookup 1 sequence_p accumulate values");
	strato_codebook_cleanup(&cb);

	/*
	 * Lookup type 2: 4 entries (all len 2), 2 dims, sequence_p = 0.
	 * min = 2.0, delta = 0.25, multiplicands = [0,1, 2,3, 4,5, 6,7].
	 */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 2U, 16U);
	bw_write(&hdr, 4U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	for (i = 0U; i < 4U; i++)
		bw_write(&hdr, 2U - 1U, 5U);
	bw_write(&hdr, 2U, 4U);
	bw_write(&hdr, pack_vorbis_float(2, 788), 32U);
	bw_write(&hdr, pack_vorbis_float(1, 786), 32U);
	bw_write(&hdr, 4U - 1U, 4U);
	bw_write(&hdr, 0U, 1U);
	for (i = 0U; i < 8U; i++)
		bw_write(&hdr, i, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "lookup 2 read");

	bw_init(&data);
	bw_write_msb_code(&data, 3U, 2U);
	bw_write_msb_code(&data, 1U, 2U);
	strato_vorbis_bits_init(&b, data.buf, bw_byte_len(&data));

	rc = strato_codebook_vector(&cb, &b, out, 0);
	check_cond(rc == 0, "lookup 2 vector assign");
	check_cond(approx_eq(out[0], 3.5f) && approx_eq(out[1], 3.75f), "lookup 2 assign values");

	rc = strato_codebook_vector(&cb, &b, out, 1);
	check_cond(rc == 0, "lookup 2 vector accumulate");
	check_cond(approx_eq(out[0], 6.0f) && approx_eq(out[1], 6.5f), "lookup 2 accumulate values");
	/* Non-exact power: 100 entries (28 at len 6, 72 at len 7), 3 dims -> lookup1_values(100, 3) = 4. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 3U, 16U);
	bw_write(&hdr, 100U, 24U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 6U - 1U, 5U);
	bw_write(&hdr, 28U, 7U);
	bw_write(&hdr, 72U, 7U);
	bw_write(&hdr, 1U, 4U);
	bw_write(&hdr, pack_vorbis_float(0, 788), 32U);
	bw_write(&hdr, pack_vorbis_float(1, 788), 32U);
	bw_write(&hdr, 4U - 1U, 4U);
	bw_write(&hdr, 0U, 1U);
	for (i = 0U; i < 4U; i++)
		bw_write(&hdr, i + 10U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "lookup1_values(100, 3) codebook read");
	check_cond(cb.lookup_values == 4U, "lookup1_values(100, 3) == 4");
	strato_codebook_cleanup(&cb);
}

/* Tests maximum 32-bit codeword length across unaligned bit offsets. */
static void
test_max_len_32(void)
{
	struct bit_writer hdr;
	struct bit_writer data;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	unsigned i;
	long sym;
	int rc;

	/* Builds a complete 33-entry tree with lengths [1, 2, ..., 31, 32, 32]. */
	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 33U, 24U);
	bw_write(&hdr, 0U, 1U);
	bw_write(&hdr, 0U, 1U);
	for (i = 1U; i <= 31U; i++)
		bw_write(&hdr, i - 1U, 5U);
	bw_write(&hdr, 32U - 1U, 5U);
	bw_write(&hdr, 32U - 1U, 5U);
	bw_write(&hdr, 0U, 4U);

	memset(&v, 0, sizeof(v));
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc == 0, "max len 32 tree read");

	/* Reads 3 unaligned bits (entry 2: 110) then both 32-bit codewords. */
	bw_init(&data);
	bw_write_msb_code(&data, 0x6U, 3U);
	bw_write_msb_code(&data, 0xfffffffeU, 32U);
	bw_write_msb_code(&data, 0xffffffffU, 32U);
	bw_write_msb_code(&data, 0x0U, 1U);

	strato_vorbis_bits_init(&b, data.buf, bw_byte_len(&data));
	sym = strato_codebook_scalar(&cb, &b);
	check_cond(sym == 2, "max len 32 prefix entry 2");
	sym = strato_codebook_scalar(&cb, &b);
	check_cond(sym == 31, "max len 32 entry 31 (0xfffffffe)");
	sym = strato_codebook_scalar(&cb, &b);
	check_cond(sym == 32, "max len 32 entry 32 (0xffffffff)");
	sym = strato_codebook_scalar(&cb, &b);
	check_cond(sym == 0, "max len 32 trailing entry 0");

	strato_codebook_cleanup(&cb);
}

/* Tests that codebook allocation honors the 8 MiB per-stream budget. */
static void
test_alloc_limit_codebook(void)
{
	struct bit_writer hdr;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_codebook cb;
	int rc;

	bw_init(&hdr);
	bw_write(&hdr, 0x564342U, 24U);
	bw_write(&hdr, 1U, 16U);
	bw_write(&hdr, 4096U, 24U);
	bw_write(&hdr, 1U, 1U);
	bw_write(&hdr, 12U - 1U, 5U);
	bw_write(&hdr, 4096U, 13U);
	bw_write(&hdr, 0U, 4U);

	/* Pre-fills mem_used near 8 MiB so codebook allocation must fail. */
	memset(&v, 0, sizeof(v));
	v.mem_used = STRATO_VORBIS_MAX_ALLOC - 1024U;
	strato_vorbis_bits_init(&b, hdr.buf, bw_byte_len(&hdr));
	rc = strato_codebook_read(&v, &b, &cb);
	check_cond(rc < 0, "8 MiB stream allocation cap enforced");
}
