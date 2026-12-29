/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for Vorbis I identification, comment, and setup header
 * parsing, floor 0/1 setup, residue 0/1/2 decoding, real-file validation
 * against expected metadata, and single-byte header mutation resilience.
 */

#include "vorbis/internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Accumulating LSb-first bit writer for constructing test Vorbis packets. */
struct bit_writer {
	unsigned char buf[16384];
	size_t byte_pos;
	unsigned bit_pos;
};

/* Memory-backed stream context for strato_ogg_init callbacks. */
struct mem_stream {
	const unsigned char *data;
	size_t size;
	size_t pos;
};

/* Expected metadata for a single game .ogg fixture. */
struct ogg_expect {
	const char *rel_path;
	int channels;
	uint32_t rate;
	uint32_t comment_count;
};

/* Counts failed assertions across all test cases. */
static int test_failures;

static void check_cond(int cond, const char *name);
static int approx_eq(float a, float b);
static size_t mem_read_cb(void *context, void *buffer, size_t size);
static unsigned char *read_entire_file(const char *path, size_t *out_size);
static void bw_init(struct bit_writer *w);
static void bw_write(struct bit_writer *w, uint32_t value, unsigned bits);
static void bw_write_bytes(struct bit_writer *w, const void *data, size_t len);
static void bw_write_u32_le(struct bit_writer *w, uint32_t v);
static void bw_write_msb_code(struct bit_writer *w, uint32_t code, unsigned bits);
static size_t bw_byte_len(const struct bit_writer *w);
static void bw_write_header_prefix(struct bit_writer *w, unsigned type);
static void bw_write_valid_id(struct bit_writer *w, uint32_t ch, uint32_t rate, uint32_t bs0_exp, uint32_t bs1_exp);
static void bw_write_scalar_book2(struct bit_writer *w, uint32_t entries, uint32_t dim);
static void bw_write_vq_book2(struct bit_writer *w, uint32_t dim, uint16_t m0, uint16_t m1, uint16_t m2, uint16_t m3);
static void bw_write_minimal_setup(struct bit_writer *w, int bad_kind);
static void test_id_header_edges(void);
static void test_comment_header_edges(void);
static void test_setup_floor_mapping_mode_edges(void);
static void test_residue_setup_and_decode(void);
static void test_game_ogg_files(const char *game_dir);

int
main(
	int argc,
	char **argv)
{
	const char *game_dir;

	/* Uses caller-supplied game directory or the default tree path. */
	game_dir = "userland/desktop/suika3/suika3/game";
	if (argc > 1 && argv[1] != NULL)
		game_dir = argv[1];

	/* Runs synthetic header, floor, mapping, mode, and residue unit tests. */
	test_id_header_edges();
	test_comment_header_edges();
	test_setup_floor_mapping_mode_edges();
	test_residue_setup_and_decode();

	/* Validates all game .ogg headers and mutates every header byte. */
	test_game_ogg_files(game_dir);

	/* Reports overall pass/fail status. */
	if (test_failures != 0) {
		fprintf(stderr, "vorbis-setup-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("vorbis-setup-test: PASS\n");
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

/* Checks floating-point equality within a tight tolerance. */
static int
approx_eq(
	float a,
	float b)
{
	float diff;

	diff = (float)fabs((double)a - (double)b);
	if (diff <= 1e-4f)
		return 1;

	return 0;
}

/* Memory read callback for Ogg packet extraction. */
static size_t
mem_read_cb(
	void *context,
	void *buffer,
	size_t size)
{
	struct mem_stream *ms;
	size_t avail;
	size_t take;

	ms = (struct mem_stream *)context;
	if (ms->pos >= ms->size)
		return 0;

	avail = ms->size - ms->pos;
	take = size < avail ? size : avail;
	memcpy(buffer, ms->data + ms->pos, take);
	ms->pos += take;

	/* Succeeded: returns byte count copied into buffer. */
	return take;
}

/* Reads an entire binary file into a malloc buffer. */
static unsigned char *
read_entire_file(
	const char *path,
	size_t *out_size)
{
	FILE *fp;
	long fsize;
	unsigned char *buf;
	size_t nread;

	/* Opens the fixture file in binary mode. */
	fp = fopen(path, "rb");
	if (fp == NULL)
		return NULL;

	/* Queries total byte length. */
	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}

	fsize = ftell(fp);
	if (fsize <= 0L || fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}

	/* Allocates and reads the entire file. */
	buf = malloc((size_t)fsize);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}

	nread = fread(buf, 1U, (size_t)fsize, fp);
	fclose(fp);
	if (nread != (size_t)fsize) {
		free(buf);
		return NULL;
	}

	*out_size = nread;

	/* Succeeded: returns caller-owned file buffer. */
	return buf;
}

/* Initializes the test bit writer to an empty buffer. */
static void
bw_init(
	struct bit_writer *w)
{
	memset(w->buf, 0, sizeof(w->buf));
	w->byte_pos = 0U;
	w->bit_pos = 0U;
}

/* Appends bits (0..32) LSb-first into the bit writer buffer. */
static void
bw_write(
	struct bit_writer *w,
	uint32_t value,
	unsigned bits)
{
	unsigned i;
	uint32_t bit;

	/* Writes each bit from LSb to MSb. */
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

/* Appends raw bytes via bw_write. */
static void
bw_write_bytes(
	struct bit_writer *w,
	const void *data,
	size_t len)
{
	const unsigned char *p;
	size_t i;

	p = (const unsigned char *)data;
	for (i = 0U; i < len; i++)
		bw_write(w, (uint32_t)p[i], 8U);
}

/* Appends a 32-bit little-endian integer. */
static void
bw_write_u32_le(
	struct bit_writer *w,
	uint32_t v)
{
	bw_write(w, v, 32U);
}

/* Writes an MSb-first Huffman codeword in Vorbis LSb stream order. */
static void
bw_write_msb_code(
	struct bit_writer *w,
	uint32_t code,
	unsigned bits)
{
	unsigned i;
	uint32_t bit;

	/* Emits codeword bits from MSb down to LSb. */
	for (i = 0U; i < bits; i++) {
		bit = (code >> (bits - 1U - i)) & 1U;
		bw_write(w, bit, 1U);
	}
}

/* Returns the byte length covering all written bits. */
static size_t
bw_byte_len(
	const struct bit_writer *w)
{
	if (w->bit_pos == 0U)
		return w->byte_pos;

	return w->byte_pos + 1U;
}

/* Writes the 1-byte packet type and 6-byte "vorbis" signature. */
static void
bw_write_header_prefix(
	struct bit_writer *w,
	unsigned type)
{
	bw_write(w, type, 8U);
	bw_write_bytes(w, "vorbis", 6U);
}

/* Writes a complete identification header packet. */
static void
bw_write_valid_id(
	struct bit_writer *w,
	uint32_t ch,
	uint32_t rate,
	uint32_t bs0_exp,
	uint32_t bs1_exp)
{
	bw_init(w);
	bw_write_header_prefix(w, 1U);
	bw_write_u32_le(w, 0U);
	bw_write(w, ch, 8U);
	bw_write_u32_le(w, rate);
	bw_write_u32_le(w, 0U);
	bw_write_u32_le(w, 128000U);
	bw_write_u32_le(w, 0U);
	bw_write(w, bs0_exp, 4U);
	bw_write(w, bs1_exp, 4U);
	bw_write(w, 1U, 1U);
}

/* Writes a 2-entry (or 4-entry) uniform scalar codebook with lookup_type 0. */
static void
bw_write_scalar_book2(
	struct bit_writer *w,
	uint32_t entries,
	uint32_t dim)
{
	uint32_t i;
	uint32_t len_val;

	/* Writes sync, dimensions, entries, and dense equal-length Huffman codes. */
	bw_write(w, 0x564342U, 24U);
	bw_write(w, dim, 16U);
	bw_write(w, entries, 24U);
	bw_write(w, 0U, 1U);
	bw_write(w, 0U, 1U);

	len_val = (entries == 2U) ? 0U : 1U;
	for (i = 0U; i < entries; i++)
		bw_write(w, len_val, 5U);

	/* Selects lookup_type 0 (scalar only). */
	bw_write(w, 0U, 4U);
}

/* Writes a 2-entry VQ codebook (lookup_type 2) with 4-bit multiplicands. */
static void
bw_write_vq_book2(
	struct bit_writer *w,
	uint32_t dim,
	uint16_t m0,
	uint16_t m1,
	uint16_t m2,
	uint16_t m3)
{
	/* Writes sync, dimensions, 2 entries, and length-1 codes ('0', '1'). */
	bw_write(w, 0x564342U, 24U);
	bw_write(w, dim, 16U);
	bw_write(w, 2U, 24U);
	bw_write(w, 0U, 1U);
	bw_write(w, 0U, 1U);
	bw_write(w, 0U, 5U);
	bw_write(w, 0U, 5U);

	/* Configures lookup_type 2 with min=0.0, delta=1.0, 4-bit multiplicands. */
	bw_write(w, 2U, 4U);
	bw_write(w, 0U, 32U);
	/* Packs 1.0 in Vorbis float32 format: sign=0, exp=788, mant=1 -> (788<<21)|1. */
	bw_write(w, (788U << 21U) | 1U, 32U);
	bw_write(w, 3U, 4U);
	bw_write(w, 0U, 1U);

	if (dim == 2U) {
		bw_write(w, m0, 4U);
		bw_write(w, m1, 4U);
		bw_write(w, m2, 4U);
		bw_write(w, m3, 4U);
	} else {
		bw_write(w, m0, 4U);
		bw_write(w, m1, 4U);
	}
}

/* Tests identification header validation and error stickiness. */
static void
test_id_header_edges(void)
{
	struct bit_writer bw;
	struct strato_vorbis v;
	unsigned char buf[64];
	int rc;

	/* Accepts valid stereo 44100 Hz id header with blocksize 256 / 2048. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 2U, 44100U, 8U, 11U);
	rc = strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc == 0, "id_valid_stereo");
	check_cond(v.channels == 2U && v.rate == 44100U, "id_valid_fields");
	check_cond(v.blocksize_0 == 256U && v.blocksize_1 == 2048U, "id_valid_blocksizes");
	strato_vorbis_setup_cleanup(&v);

	/* Rejects 0 channels as corrupt. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 0U, 44100U, 8U, 11U);
	rc = strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc < 0 && v.error != 0, "id_zero_channels");
	strato_vorbis_setup_cleanup(&v);

	/* Rejects >= 3 channels as unsupported negative return, and enforces sticky error. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 6U, 48000U, 8U, 11U);
	rc = strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc == STRATO_VORBIS_ERR_UNSUPPORTED, "id_6ch_unsupported");
	bw_write_valid_id(&bw, 2U, 44100U, 8U, 11U);
	rc = strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc < 0, "id_sticky_error");
	strato_vorbis_setup_cleanup(&v);

	/* Rejects non-zero version, zero rate, invalid blocksizes, and zero framing bit. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 2U, 44100U, 8U, 11U);
	bw.buf[7] = 1U;
	check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) < 0, "id_bad_version");
	strato_vorbis_setup_cleanup(&v);

	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 0U, 8U, 11U);
	check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) < 0, "id_zero_rate");
	strato_vorbis_setup_cleanup(&v);

	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 5U, 11U);
	check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) < 0, "id_bs0_too_small");
	strato_vorbis_setup_cleanup(&v);

	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 8U, 14U);
	check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) < 0, "id_bs1_too_large");
	strato_vorbis_setup_cleanup(&v);

	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 11U, 8U);
	check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) < 0, "id_bs0_gt_bs1");
	strato_vorbis_setup_cleanup(&v);

	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 8U, 11U);
	memcpy(buf, bw.buf, bw_byte_len(&bw));
	buf[29] &= 0xfeU;
	check_cond(strato_vorbis_read_id_header(&v, buf, bw_byte_len(&bw)) < 0, "id_bad_framing");
	check_cond(strato_vorbis_read_id_header(&v, buf, 10U) < 0, "id_truncated");
	strato_vorbis_setup_cleanup(&v);
}

/* Tests comment header parsing, NUL truncation, length bounds, and 64 KiB cap. */
static void
test_comment_header_edges(void)
{
	struct bit_writer bw;
	struct strato_vorbis v;
	unsigned char oversized_hdr[32];
	int rc;

	/* Accepts empty user comment list. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 8U, 11U);
	check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) == 0, "cmt_prep_id");

	bw_init(&bw);
	bw_write_header_prefix(&bw, 3U);
	bw_write_u32_le(&bw, 3U);
	bw_write_bytes(&bw, "abc", 3U);
	bw_write_u32_le(&bw, 0U);
	bw_write(&bw, 1U, 1U);
	rc = strato_vorbis_read_comment_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc == 0 && v.comment_count == 0U && strcmp(v.vendor, "abc") == 0, "cmt_zero_list");
	strato_vorbis_setup_cleanup(&v);

	/* Truncates strings at embedded NUL bytes. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 8U, 11U);
	(void)strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	bw_init(&bw);
	bw_write_header_prefix(&bw, 3U);
	bw_write_u32_le(&bw, 5U);
	bw_write_bytes(&bw, "ab\0cd", 5U);
	bw_write_u32_le(&bw, 1U);
	bw_write_u32_le(&bw, 7U);
	bw_write_bytes(&bw, "K=V\0XYZ", 7U);
	bw_write(&bw, 1U, 1U);
	rc = strato_vorbis_read_comment_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc == 0 && strcmp(v.vendor, "ab") == 0, "cmt_embedded_nul_vendor");
	check_cond(v.comment_count == 1U && strcmp(v.comments[0], "K=V") == 0, "cmt_embedded_nul_item");
	strato_vorbis_setup_cleanup(&v);

	/* Rejects length exceeding remaining packet bytes or 64 KiB cap. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 8U, 11U);
	(void)strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	memcpy(oversized_hdr, "\x03vorbis", 7U);
	oversized_hdr[7] = 0x01U;
	oversized_hdr[8] = 0x00U;
	oversized_hdr[9] = 0x01U;
	oversized_hdr[10] = 0x00U;
	oversized_hdr[11] = 'x';
	rc = strato_vorbis_read_comment_header(&v, oversized_hdr, 16U);
	check_cond(rc < 0, "cmt_vendor_len_oob");
	strato_vorbis_setup_cleanup(&v);

	/* Rejects missing framing bit. */
	memset(&v, 0, sizeof(v));
	bw_write_valid_id(&bw, 1U, 44100U, 8U, 11U);
	(void)strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw));
	bw_init(&bw);
	bw_write_header_prefix(&bw, 3U);
	bw_write_u32_le(&bw, 1U);
	bw_write_bytes(&bw, "v", 1U);
	bw_write_u32_le(&bw, 0U);
	bw_write(&bw, 0U, 1U);
	rc = strato_vorbis_read_comment_header(&v, bw.buf, bw_byte_len(&bw));
	check_cond(rc < 0, "cmt_bad_framing");
	strato_vorbis_setup_cleanup(&v);
}

/* Tests floor 0/1, mapping, and mode edge validation in setup headers. */
static void
test_setup_floor_mapping_mode_edges(void)
{
	struct bit_writer bw;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_floor fl;
	int rc;
	unsigned i;

	/* Floor 0 valid and out-of-range book. */
	memset(&v, 0, sizeof(v));
	v.codebook_count = 2U;
	bw_init(&bw);
	bw_write(&bw, 0U, 16U);
	bw_write(&bw, 8U, 8U);
	bw_write(&bw, 44100U, 16U);
	bw_write(&bw, 128U, 16U);
	bw_write(&bw, 6U, 6U);
	bw_write(&bw, 115U, 8U);
	bw_write(&bw, 1U, 4U);
	bw_write(&bw, 0U, 8U);
	bw_write(&bw, 1U, 8U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc == 0 && fl.type == 0U && fl.f0.number_of_books == 2U, "floor0_valid");
	strato_vorbis_floor_cleanup(&fl);

	bw.buf[9] = 9U;
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc < 0, "floor0_oob_book");

	/* Floor 1 with 0 partitions (2 fixed X endpoints) succeeds. */
	bw_init(&bw);
	bw_write(&bw, 1U, 16U);
	bw_write(&bw, 0U, 5U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 8U, 4U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc == 0 && fl.f1.values == 2U && fl.f1.x_list[1] == 256U, "floor1_zero_partitions");
	strato_vorbis_floor_cleanup(&fl);

	/* Floor 1 rejects duplicate X values. */
	bw_init(&bw);
	bw_write(&bw, 1U, 16U);
	bw_write(&bw, 1U, 5U);
	bw_write(&bw, 0U, 4U);
	bw_write(&bw, 0U, 3U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 0U, 8U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 4U, 4U);
	bw_write(&bw, 0U, 4U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc < 0, "floor1_duplicate_x");

	/* Floor 1 rejects > 65 X values. */
	bw_init(&bw);
	bw_write(&bw, 1U, 16U);
	bw_write(&bw, 9U, 5U);
	for (i = 0U; i < 9U; i++)
		bw_write(&bw, 0U, 4U);

	bw_write(&bw, 7U, 3U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 0U, 8U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 7U, 4U);
	for (i = 0U; i < 72U; i++)
		bw_write(&bw, i + 1U, 7U);

	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc < 0, "floor1_over_65_values");

	/* Tests full minimal setup header and rejects non-zero reserved/window/transform/coupling mag==ang. */
	for (i = 0U; i <= 9U; i++) {
		memset(&v, 0, sizeof(v));
		bw_write_valid_id(&bw, 2U, 44100U, 6U, 7U);
		check_cond(strato_vorbis_read_id_header(&v, bw.buf, bw_byte_len(&bw)) == 0, "setup_prep_id");
		bw_init(&bw);
		bw_write_header_prefix(&bw, 3U);
		bw_write_u32_le(&bw, 0U);
		bw_write_u32_le(&bw, 0U);
		bw_write(&bw, 1U, 1U);
		check_cond(strato_vorbis_read_comment_header(&v, bw.buf, bw_byte_len(&bw)) == 0, "setup_prep_cmt");

		bw_write_minimal_setup(&bw, (int)i);
		rc = strato_vorbis_read_setup_header(&v, bw.buf, bw_byte_len(&bw));
		if (i == 0U)
			check_cond(rc == 0 && v.mapping_count == 1U && v.mode_count == 1U, "setup_minimal_valid");
		else
			check_cond(rc < 0 && v.error != 0, "setup_rejects_bad_field");

		strato_vorbis_setup_cleanup(&v);
	}
}

/* Builds a minimal setup packet, optionally injecting one invalid field by bad_kind. */
static void
bw_write_minimal_setup(
	struct bit_writer *w,
	int bad_kind)
{
	bw_init(w);
	bw_write_header_prefix(w, 5U);
	bw_write(w, 1U, 8U);
	bw_write_scalar_book2(w, 2U, 1U);
	bw_write_vq_book2(w, 2U, 1U, 2U, 3U, 4U);
	bw_write(w, 0U, 6U);
	bw_write(w, bad_kind == 1 ? 1U : 0U, 16U);
	bw_write(w, 0U, 6U);
	bw_write(w, 1U, 16U);
	bw_write(w, 0U, 5U);
	bw_write(w, 0U, 2U);
	bw_write(w, 8U, 4U);
	bw_write(w, 0U, 6U);
	bw_write(w, 0U, 16U);
	bw_write(w, 0U, 24U);
	bw_write(w, 32U, 24U);
	bw_write(w, 3U, 24U);
	bw_write(w, 0U, 6U);
	bw_write(w, 0U, 8U);
	bw_write(w, 1U, 3U);
	bw_write(w, 0U, 1U);
	bw_write(w, 1U, 8U);
	bw_write(w, 0U, 6U);
	bw_write(w, bad_kind == 2 ? 1U : 0U, 16U);
	bw_write(w, bad_kind == 5 ? 1U : 0U, 1U);
	if (bad_kind == 5)
		bw_write(w, 1U, 4U);

	bw_write(w, 1U, 1U);
	bw_write(w, 0U, 8U);
	bw_write(w, 0U, 1U);
	bw_write(w, bad_kind == 3 ? 0U : 1U, 1U);
	bw_write(w, bad_kind == 4 ? 1U : 0U, 2U);
	if (bad_kind == 5) {
		bw_write(w, 2U, 4U);
		bw_write(w, 0U, 4U);
	}

	bw_write(w, 0U, 8U);
	bw_write(w, 0U, 8U);
	bw_write(w, 0U, 8U);
	if (bad_kind == 5) {
		bw_write(w, 0U, 8U);
		bw_write(w, 0U, 8U);
		bw_write(w, 0U, 8U);
	}

	bw_write(w, 0U, 6U);
	bw_write(w, 0U, 1U);
	bw_write(w, bad_kind == 6 ? 1U : 0U, 16U);
	bw_write(w, bad_kind == 7 ? 1U : 0U, 16U);
	bw_write(w, bad_kind == 8 ? 1U : 0U, 8U);
	bw_write(w, bad_kind == 9 ? 0U : 1U, 1U);
}

/* Tests residue 0, 1, and 2 header validation and packet decoding. */
static void
test_residue_setup_and_decode(void)
{
	struct bit_writer bw;
	struct strato_vorbis v;
	struct strato_vorbis_bits b;
	struct strato_vorbis_residue res;
	float ch0[32];
	float ch1[32];
	float *out[2];
	int dnd[2];
	int rc;

	/* Sets up 2 codebooks: book 0 = 4-entry dim-2 classbook; book 1 = 2-entry dim-2 VQ book. */
	memset(&v, 0, sizeof(v));
	v.codebook_count = 2U;
	v.codebooks = strato_vorbis_alloc(&v, 2U, sizeof(*v.codebooks));
	check_cond(v.codebooks != NULL, "res_alloc_cb");

	bw_init(&bw);
	bw_write_scalar_book2(&bw, 4U, 2U);
	bw_write_vq_book2(&bw, 2U, 1U, 2U, 5U, 7U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	check_cond(strato_codebook_read(&v, &b, &v.codebooks[0]) == 0, "res_cb0_read");
	check_cond(strato_codebook_read(&v, &b, &v.codebooks[1]) == 0, "res_cb1_read");

	/* Format 0: partition_size=4, begin=0, end=12 (3 partitions -> non-divisible by classbook dim=2!). */
	bw_init(&bw);
	bw_write(&bw, 0U, 16U);
	bw_write(&bw, 0U, 24U);
	bw_write(&bw, 12U, 24U);
	bw_write(&bw, 3U, 24U);
	bw_write(&bw, 1U, 6U);
	bw_write(&bw, 0U, 8U);
	bw_write(&bw, 0U, 3U);
	bw_write(&bw, 0U, 1U);
	bw_write(&bw, 1U, 3U);
	bw_write(&bw, 0U, 1U);
	bw_write(&bw, 1U, 8U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_residue_read(&v, &b, &res);
	check_cond(rc == 0, "res0_header_read");

	/* Encodes 2 channels (ch1 marked do_not_decode) with 3 partitions (class 1, 1, 0). */
	bw_init(&bw);
	/* Batch 0 (parts 0,1): class0=1, class1=1 -> temp = 1*2 + 1 = 3 ('11' MSB). */
	bw_write_msb_code(&bw, 3U, 2U);
	/* Part 0 (class 1, step=2): k=0 entry 0 (1,2), k=1 entry 1 (5,7). */
	bw_write(&bw, 0U, 1U);
	bw_write(&bw, 1U, 1U);
	/* Part 1 (class 1, step=2): k=0 entry 1 (5,7), k=1 entry 0 (1,2). */
	bw_write(&bw, 1U, 1U);
	bw_write(&bw, 0U, 1U);
	/* Batch 1 (part 2 only, dim=2): class0=0, padded=1 -> temp = 0*2 + 1 = 1 ('01' MSB). */
	bw_write_msb_code(&bw, 1U, 2U);
	/* Part 2 is class 0 (cascade=0), so 0 bits read. */
	out[0] = ch0;
	out[1] = ch1;
	dnd[0] = 0;
	dnd[1] = 1;
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_residue_decode(&v, &res, &b, out, dnd, 2U, 64U);
	check_cond(rc == 0, "res0_decode_ok");
	check_cond(approx_eq(ch0[0], 1.0f) && approx_eq(ch0[1], 5.0f) &&
		   approx_eq(ch0[2], 2.0f) && approx_eq(ch0[3], 7.0f), "res0_part0_interleaved");
	check_cond(approx_eq(ch0[4], 5.0f) && approx_eq(ch0[5], 1.0f) &&
		   approx_eq(ch0[6], 7.0f) && approx_eq(ch0[7], 2.0f), "res0_part1_interleaved");
	check_cond(approx_eq(ch0[8], 0.0f) && approx_eq(ch1[0], 0.0f) && approx_eq(ch1[4], 0.0f),
		   "res0_dnd_and_class0");

	/* Format 1: sequential decode, plus end clamped to half_n=32 when res.end=100. */
	res.type = 1U;
	res.begin = 28U;
	res.end = 100U;
	res.partition_size = 4U;
	bw_init(&bw);
	bw_write_msb_code(&bw, 2U, 2U);
	bw_write(&bw, 0U, 1U);
	bw_write(&bw, 1U, 1U);
	dnd[0] = 0;
	dnd[1] = 1;
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_residue_decode(&v, &res, &b, out, dnd, 2U, 64U);
	check_cond(rc == 0, "res1_decode_ok");
	check_cond(approx_eq(ch0[28], 1.0f) && approx_eq(ch0[29], 2.0f) &&
		   approx_eq(ch0[30], 5.0f) && approx_eq(ch0[31], 7.0f), "res1_clamped_end");

	/* Format 2: skips only when ALL channels have do_not_decode != 0. */
	res.type = 2U;
	res.begin = 0U;
	res.end = 4U;
	res.partition_size = 4U;
	dnd[0] = 1;
	dnd[1] = 1;
	bw_init(&bw);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_residue_decode(&v, &res, &b, out, dnd, 2U, 64U);
	check_cond(rc == 0 && approx_eq(ch0[0], 0.0f) && approx_eq(ch1[0], 0.0f), "res2_all_dnd_skip");

	/* Format 2: when ch1 is do_not_decode=1 but ch0 is 0, decodes and deinterleaves both. */
	dnd[0] = 0;
	dnd[1] = 1;
	bw_init(&bw);
	bw_write_msb_code(&bw, 2U, 2U);
	bw_write(&bw, 0U, 1U);
	bw_write(&bw, 1U, 1U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_residue_decode(&v, &res, &b, out, dnd, 2U, 64U);
	check_cond(rc == 0, "res2_partial_dnd_decodes");
	check_cond(approx_eq(ch0[0], 1.0f) && approx_eq(ch1[0], 2.0f) &&
		   approx_eq(ch0[1], 5.0f) && approx_eq(ch1[1], 7.0f), "res2_deinterleaved");

	/* Format 1 truncated mid-packet stops cleanly at EOP with rc == 0. */
	res.type = 1U;
	res.begin = 0U;
	res.end = 8U;
	res.partition_size = 4U;
	bw_init(&bw);
	bw_write_msb_code(&bw, 3U, 2U);
	bw_write(&bw, 0U, 1U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	/* Truncates bitstream before second partition VQ bits; only 1 byte was written. */
	b.size = 1U;
	dnd[0] = 0;
	dnd[1] = 1;
	rc = strato_vorbis_residue_decode(&v, &res, &b, out, dnd, 2U, 64U);
	check_cond(rc == 0 && approx_eq(ch0[0], 1.0f) && approx_eq(ch0[1], 2.0f), "res1_eop_stops_cleanly");

	/* Rejects zero-dimension classbook and classifications^dim > entries. */
	v.codebooks[0].dimensions = 0U;
	bw_init(&bw);
	bw_write(&bw, 0U, 16U);
	bw_write(&bw, 0U, 24U);
	bw_write(&bw, 4U, 24U);
	bw_write(&bw, 3U, 24U);
	bw_write(&bw, 0U, 6U);
	bw_write(&bw, 0U, 8U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	check_cond(strato_vorbis_residue_read(&v, &b, &res) < 0, "res_zero_classbook_dim");

	strato_vorbis_setup_cleanup(&v);
}

/* Validates all 9 game .ogg headers and runs 1-byte mutation across every header byte. */
static void
test_game_ogg_files(
	const char *game_dir)
{
	static const struct ogg_expect fixtures[9] = {
		{ "sound/bgm/afternoon2.ogg", 1, 48000U, 2U },
		{ "sound/bgm/start.ogg", 1, 44100U, 2U },
		{ "sound/se/click.ogg", 2, 48000U, 6U },
		{ "sound/voice/001.ogg", 1, 44100U, 1U },
		{ "sound/voice/002.ogg", 1, 44100U, 1U },
		{ "sound/voice/003.ogg", 1, 44100U, 1U },
		{ "sound/voice/004.ogg", 1, 44100U, 1U },
		{ "sound/voice/005.ogg", 1, 44100U, 1U },
		{ "system/choose/button.ogg", 2, 44100U, 6U }
	};
	char path[1024];
	char label[128];
	size_t fidx;
	unsigned char *file_buf;
	size_t file_size;
	struct mem_stream ms;
	struct strato_vorbis v;
	unsigned char *hdr_copy[3];
	size_t hdr_len[3];
	const unsigned char *pkt_data;
	size_t pkt_size;
	int64_t granule;
	int last;
	int h;
	size_t bpos;
	unsigned char *mut;
	struct strato_vorbis mv;
	int rc;

	/* Iterates over all 9 game .ogg fixtures. */
	for (fidx = 0U; fidx < 9U; fidx++) {
		if (strlen(game_dir) + 1U + strlen(fixtures[fidx].rel_path) >= sizeof(path)) {
			check_cond(0, "game_path_fits");
			continue;
		}

		sprintf(path, "%s/%s", game_dir, fixtures[fidx].rel_path);
		file_buf = read_entire_file(path, &file_size);
		sprintf(label, "load_%s", fixtures[fidx].rel_path);
		check_cond(file_buf != NULL, label);
		if (file_buf == NULL)
			continue;

		/* Extracts the 3 raw header packets cleanly first. */
		memset(&v, 0, sizeof(v));
		ms.data = file_buf;
		ms.size = file_size;
		ms.pos = 0U;
		check_cond(strato_ogg_init(&v.ogg, mem_read_cb, &ms, &v) == 0, "game_ogg_init");

		for (h = 0; h < 3; h++) {
			hdr_copy[h] = NULL;
			hdr_len[h] = 0U;
			rc = strato_ogg_packet(&v.ogg, &pkt_data, &pkt_size, &granule, &last);
			check_cond(rc == 1 && pkt_size > 0U, "game_ogg_header_pkt");
			if (rc == 1 && pkt_size > 0U) {
				hdr_copy[h] = malloc(pkt_size);
				if (hdr_copy[h] != NULL) {
					memcpy(hdr_copy[h], pkt_data, pkt_size);
					hdr_len[h] = pkt_size;
				}
			}
		}

		strato_ogg_cleanup(&v.ogg);

		/* Also verifies integrated strato_vorbis_read_headers from the Ogg stream. */
		memset(&v, 0, sizeof(v));
		ms.data = file_buf;
		ms.size = file_size;
		ms.pos = 0U;
		check_cond(strato_ogg_init(&v.ogg, mem_read_cb, &ms, &v) == 0, "game_full_ogg_init");
		check_cond(strato_vorbis_read_headers(&v) == 0, "game_read_headers_ok");
		check_cond((int)v.channels == fixtures[fidx].channels, "game_full_channels_match");
		check_cond(v.rate == fixtures[fidx].rate, "game_full_rate_match");
		check_cond(v.comment_count == fixtures[fidx].comment_count, "game_full_comment_match");
		strato_vorbis_setup_cleanup(&v);
		strato_ogg_cleanup(&v.ogg);

		free(file_buf);

		if (hdr_copy[0] == NULL || hdr_copy[1] == NULL || hdr_copy[2] == NULL) {
			for (h = 0; h < 3; h++)
				free(hdr_copy[h]);

			continue;
		}

		/* Parses the 3 headers through a fresh stream and checks metadata vs ffprobe. */
		memset(&v, 0, sizeof(v));
		ms.data = NULL;
		ms.size = 0U;
		ms.pos = 0U;
		check_cond(strato_vorbis_read_id_header(&v, hdr_copy[0], hdr_len[0]) == 0, "game_id_ok");
		check_cond(strato_vorbis_read_comment_header(&v, hdr_copy[1], hdr_len[1]) == 0, "game_cmt_ok");
		check_cond(strato_vorbis_read_setup_header(&v, hdr_copy[2], hdr_len[2]) == 0, "game_setup_ok");
		check_cond((int)v.channels == fixtures[fidx].channels, "game_channels_match");
		check_cond(v.rate == fixtures[fidx].rate, "game_rate_match");
		check_cond(v.comment_count == fixtures[fidx].comment_count, "game_comment_count_match");
		check_cond(v.mem_used <= STRATO_VORBIS_MAX_ALLOC, "game_mem_within_limit");
		strato_vorbis_setup_cleanup(&v);

		/* Mutates every single byte of each of the 3 header packets (zero crashes/leaks). */
		for (h = 0; h < 3; h++) {
			mut = malloc(hdr_len[h]);
			check_cond(mut != NULL, "mut_alloc");
			if (mut == NULL)
				continue;

			for (bpos = 0U; bpos < hdr_len[h]; bpos++) {
				memcpy(mut, hdr_copy[h], hdr_len[h]);
				mut[bpos] ^= 0x5aU;

				memset(&mv, 0, sizeof(mv));
				if (h == 0) {
					rc = strato_vorbis_read_id_header(&mv, mut, hdr_len[h]);
				} else if (h == 1) {
					rc = strato_vorbis_read_id_header(&mv, hdr_copy[0], hdr_len[0]);
					if (rc == 0)
						rc = strato_vorbis_read_comment_header(&mv, mut, hdr_len[h]);
				} else {
					rc = strato_vorbis_read_id_header(&mv, hdr_copy[0], hdr_len[0]);
					if (rc == 0)
						rc = strato_vorbis_read_comment_header(&mv, hdr_copy[1], hdr_len[1]);
					if (rc == 0)
						rc = strato_vorbis_read_setup_header(&mv, mut, hdr_len[h]);
				}

				if (rc < 0)
					check_cond(mv.error != 0, "mut_sets_sticky_error");

				check_cond(mv.mem_used <= STRATO_VORBIS_MAX_ALLOC, "mut_mem_within_limit");
				strato_vorbis_setup_cleanup(&mv);
			}

			free(mut);
		}

		for (h = 0; h < 3; h++)
			free(hdr_copy[h]);
	}
}
