/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for Vorbis I floor 0 and floor 1 packet decoding, curve
 * synthesis, render_line validation, and full packet decode across all
 * game .ogg files compared against ffprobe packet counts.
 */

#include "vorbis/internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Mathematical constant pi in double precision for floor 0 reference math. */
#define TEST_PI		3.14159265358979323846

/* Accumulating LSb-first bit writer for constructing test Vorbis packets. */
struct bit_writer {
	unsigned char buf[4096];
	size_t byte_pos;
	unsigned bit_pos;
};

/* Memory-backed stream context for strato_ogg_init callbacks. */
struct mem_stream {
	const unsigned char *data;
	size_t size;
	size_t pos;
};

/* Expected audio packet count from ffprobe -count_packets per game .ogg file. */
struct ogg_packet_expect {
	const char *rel_path;
	unsigned long packet_count;
};

/* Counts failed assertions across all test cases. */
static int test_failures;

static void check_cond(int cond, const char *name);
static size_t mem_read_cb(void *context, void *buffer, size_t size);
static unsigned char *read_entire_file(const char *path, size_t *out_size);
static void bw_init(struct bit_writer *w);
static void bw_write(struct bit_writer *w, uint32_t value, unsigned bits);
static void bw_write_msb_code(struct bit_writer *w, uint32_t code, unsigned bits);
static size_t bw_byte_len(const struct bit_writer *w);
static void bw_write_scalar_book2(struct bit_writer *w, uint32_t entries, uint32_t dim);
static void bw_write_vq_book(struct bit_writer *w, uint32_t dim, uint32_t min_packed, uint32_t delta_packed, uint16_t m0, uint16_t m1, uint16_t m2, uint16_t m3);
static void ref_render_line(int x0, int y0, int x1, int y1, int *v, int n);
static double ref_bark(double x);
static void test_render_line_cases(void);
static void test_floor1_decode_and_synth(void);
static void test_floor0_decode_and_synth(void);
static void test_game_ogg_all_packets(const char *game_dir);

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

	/* Runs unit tests for render_line, floor 1, floor 0, and game files. */
	test_render_line_cases();
	test_floor1_decode_and_synth();
	test_floor0_decode_and_synth();
	test_game_ogg_all_packets(game_dir);

	/* Reports overall pass/fail status. */
	if (test_failures != 0) {
		fprintf(stderr, "vorbis-floor-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("vorbis-floor-test: PASS\n");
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

/* Loads an entire file from disk into a malloc'd buffer. */
static unsigned char *
read_entire_file(
	const char *path,
	size_t *out_size)
{
	FILE *fp;
	long sz;
	unsigned char *buf;
	size_t nread;

	fp = fopen(path, "rb");
	if (fp == NULL)
		return NULL;

	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}

	sz = ftell(fp);
	if (sz < 0L || fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}

	buf = malloc((size_t)sz + 1U);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}

	nread = fread(buf, 1U, (size_t)sz, fp);
	fclose(fp);
	if (nread != (size_t)sz) {
		free(buf);
		return NULL;
	}

	*out_size = (size_t)sz;
	return buf;
}

/* Resets the LSb-first bit writer. */
static void
bw_init(
	struct bit_writer *w)
{
	memset(w->buf, 0, sizeof(w->buf));
	w->byte_pos = 0U;
	w->bit_pos = 0U;
}

/* Appends bits LSb-first into the bit writer buffer. */
static void
bw_write(
	struct bit_writer *w,
	uint32_t value,
	unsigned bits)
{
	unsigned i;
	uint32_t bit;

	for (i = 0U; i < bits; i++) {
		if (w->byte_pos >= sizeof(w->buf))
			return;

		bit = (value >> i) & 1U;
		w->buf[w->byte_pos] |= (unsigned char)(bit << w->bit_pos);
		w->bit_pos++;
		if (w->bit_pos == 8U) {
			w->bit_pos = 0U;
			w->byte_pos++;
		}
	}
}

/* Appends an MSb-first Huffman codeword in LSb-first stream bit order. */
static void
bw_write_msb_code(
	struct bit_writer *w,
	uint32_t code,
	unsigned bits)
{
	unsigned i;

	for (i = bits; i > 0U; i--)
		bw_write(w, (code >> (i - 1U)) & 1U, 1U);
}

/* Returns byte length rounded up to cover all written bits. */
static size_t
bw_byte_len(
	const struct bit_writer *w)
{
	if (w->bit_pos != 0U)
		return w->byte_pos + 1U;

	return w->byte_pos;
}

/* Writes a minimal 2-entry scalar codebook (0 -> bit 0, 1 -> bit 1). */
static void
bw_write_scalar_book2(
	struct bit_writer *w,
	uint32_t entries,
	uint32_t dim)
{
	uint32_t i;

	bw_write(w, 0x564342U, 24U);
	bw_write(w, dim, 16U);
	bw_write(w, entries, 24U);
	bw_write(w, 0U, 1U);
	bw_write(w, 0U, 1U);
	for (i = 0U; i < entries; i++)
		bw_write(w, 0U, 5U);

	bw_write(w, 0U, 4U);
}

/* Writes a 2-entry VQ codebook with lookup type 2 and 2 dimensions. */
static void
bw_write_vq_book(
	struct bit_writer *w,
	uint32_t dim,
	uint32_t min_packed,
	uint32_t delta_packed,
	uint16_t m0,
	uint16_t m1,
	uint16_t m2,
	uint16_t m3)
{
	bw_write(w, 0x564342U, 24U);
	bw_write(w, dim, 16U);
	bw_write(w, 2U, 24U);
	bw_write(w, 0U, 1U);
	bw_write(w, 0U, 1U);
	bw_write(w, 0U, 5U);
	bw_write(w, 0U, 5U);
	bw_write(w, 2U, 4U);
	bw_write(w, min_packed, 32U);
	bw_write(w, delta_packed, 32U);
	bw_write(w, 3U, 4U);
	bw_write(w, 0U, 1U);
	bw_write(w, m0, 4U);
	bw_write(w, m1, 4U);
	bw_write(w, m2, 4U);
	bw_write(w, m3, 4U);
}

/* Independent reference render_line matching Vorbis I section 9.2.7. */
static void
ref_render_line(
	int x0,
	int y0,
	int x1,
	int y1,
	int *v,
	int n)
{
	int dy;
	int adx;
	int ady;
	int base;
	int sy;
	int err;
	int x;
	int y;
	int abs_base;

	dy = y1 - y0;
	adx = x1 - x0;
	ady = dy < 0 ? -dy : dy;
	base = dy < 0 ? -((-dy) / adx) : (dy / adx);
	abs_base = base < 0 ? -base : base;
	sy = dy < 0 ? base - 1 : base + 1;
	ady -= abs_base * adx;
	x = x0;
	y = y0;
	err = 0;
	if (x >= 0 && x < n)
		v[x] = y;

	for (x = x0 + 1; x < x1; x++) {
		err += ady;
		if (err >= adx) {
			err -= adx;
			y += sy;
		} else {
			y += base;
		}

		if (x >= 0 && x < n)
			v[x] = y;
	}
}

/* Independent reference Bark scale formula from Vorbis I section 6.2.3. */
static double
ref_bark(
	double x)
{
	return 13.1 * atan(0.00074 * x) +
	       2.24 * atan(0.0000000185 * x * x) +
	       0.0001 * x;
}

/* Verifies strato_vorbis_floor1_render_line across diverse slopes and clipping. */
static void
test_render_line_cases(void)
{
	static const int cases[6][5] = {
		{ 0, 10, 16, 42, 32 },
		{ 0, 100, 16, 20, 32 },
		{ 4, 50, 7, 150, 32 },
		{ 3, 200, 9, 10, 32 },
		{ 10, 77, 25, 77, 32 },
		{ 12, 30, 40, 90, 20 }
	};
	int got[64];
	int ref[64];
	size_t c;
	int i;
	int ok;
	char label[64];

	for (c = 0U; c < 6U; c++) {
		memset(got, 0, sizeof(got));
		memset(ref, 0, sizeof(ref));

		strato_vorbis_floor1_render_line(cases[c][0],
						 cases[c][1],
						 cases[c][2],
						 cases[c][3],
						 got,
						 cases[c][4]);
		ref_render_line(cases[c][0],
				cases[c][1],
				cases[c][2],
				cases[c][3],
				ref,
				cases[c][4]);

		ok = 1;
		for (i = 0; i < 64; i++) {
			if (got[i] != ref[i]) {
				ok = 0;
				break;
			}
		}

		sprintf(label, "render_line_case_%lu", (unsigned long)c);
		check_cond(ok != 0, label);
	}
}

/* Tests floor 1 packet decode, step1/step2 synthesis, zero-diff skip, and EOP. */
static void
test_floor1_decode_and_synth(void)
{
	struct strato_vorbis v;
	struct strato_vorbis_floor fl;
	struct strato_vorbis_floor_data fd;
	struct strato_vorbis_bits b;
	struct bit_writer bw;
	float out[160];
	int expected_iv[128];
	int rc;
	int ok;
	unsigned i;
	struct strato_vorbis_floor1 *f1;

	/* Builds a minimal 2-entry codebook (entries 0 and 1, 1 bit each). */
	memset(&v, 0, sizeof(v));
	v.blocksize_0 = 256U;
	v.blocksize_1 = 256U;
	v.codebooks = strato_vorbis_alloc(&v, 1U, sizeof(*v.codebooks));
	check_cond(v.codebooks != NULL, "f1_cb_alloc");
	if (v.codebooks == NULL)
		return;

	bw_init(&bw);
	bw_write_scalar_book2(&bw, 2U, 1U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_codebook_read(&v, &b, &v.codebooks[0]);
	v.codebook_count = 1U;
	check_cond(rc == 0, "f1_cb_read");

	/* Builds a floor 1 setup with 0 partitions (x_list = {0, 128}, mult=1). */
	bw_init(&bw);
	bw_write(&bw, 1U, 16U);
	bw_write(&bw, 0U, 5U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 7U, 4U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc == 0 && fl.f1.x_list[1] == 128U, "f1_setup_read");

	/* Tests nonzero=0 -> unused and all-zero curve. */
	bw_init(&bw);
	bw_write(&bw, 0U, 1U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
	check_cond(rc == 0 && fd.used == 0, "f1_nonzero_zero");
	for (i = 0U; i < 128U; i++)
		out[i] = 1.0f;

	rc = strato_vorbis_floor_synthesize(&fl, &fd, out, 128U);
	ok = 1;
	for (i = 0U; i < 128U; i++) {
		if (out[i] != 0.0f) {
			ok = 0;
			break;
		}
	}
	check_cond(rc == 0 && ok != 0, "f1_unused_zeros");

	/* Tests EOP mid-packet -> unused (nominal occurrence). */
	bw_init(&bw);
	bw_write(&bw, 1U, 1U);
	bw_write(&bw, 100U, 8U);
	strato_vorbis_bits_init(&b, bw.buf, 1U);
	rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
	check_cond(rc == 0 && fd.used == 0, "f1_eop_unused");

	/* Tests valid active packet + hx < n horizontal extension (n=128, x1=128). */
	bw_init(&bw);
	bw_write(&bw, 1U, 1U);
	bw_write(&bw, 100U, 8U);
	bw_write(&bw, 200U, 8U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
	check_cond(rc == 0 && fd.used == 1, "f1_active_decode");
	rc = strato_vorbis_floor_synthesize(&fl, &fd, out, 128U);
	check_cond(rc == 0, "f1_active_synth");
	memset(expected_iv, 0, sizeof(expected_iv));
	ref_render_line(0, 100, 128, 200, expected_iv, 128);
	check_cond(out[0] > 0.0f && out[127] > out[0], "f1_slope_monotonic");
	strato_vorbis_floor_cleanup(&fl);

	/* Tests step2_flag skip: 3 points (0, 128, 64) with val=0 at x=64, mult=1. */
	bw_init(&bw);
	bw_write(&bw, 1U, 16U);
	bw_write(&bw, 1U, 5U);
	bw_write(&bw, 0U, 4U);
	bw_write(&bw, 0U, 3U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 1U, 8U);
	bw_write(&bw, 0U, 2U);
	bw_write(&bw, 7U, 4U);
	bw_write(&bw, 64U, 7U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_read(&v, &b, &fl);
	check_cond(rc == 0 && fl.f1.values == 3U, "f1_3pt_setup");
	f1 = &fl.f1;
	check_cond(f1->sorted_idx[0] == 0U && f1->sorted_idx[1] == 2U && f1->sorted_idx[2] == 1U,
		   "f1_sorted_idx");
	check_cond(f1->low_neighbor[2] == 0U && f1->high_neighbor[2] == 1U, "f1_neighbors");

	/* Packet with y[0]=10, y[1]=11, y[2]=0 (zero diff -> step2_flag[2]=0). */
	bw_init(&bw);
	bw_write(&bw, 1U, 1U);
	bw_write(&bw, 10U, 8U);
	bw_write(&bw, 11U, 8U);
	bw_write_msb_code(&bw, 0U, 1U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
	check_cond(rc == 0 && fd.used == 1 && fd.f1_y[2] == 0, "f1_zero_diff_decode");

	/* Synthesizes to n=160 (> x1=128) to also verify hx < n horizontal extension. */
	memset(out, 0, sizeof(out));
	rc = strato_vorbis_floor_synthesize(&fl, &fd, out, 160U);
	check_cond(rc == 0, "f1_zero_diff_synth");
	/* Since step2_flag[2]=0, line goes directly from (0,10) to (128,11) then flat to 160. */
	check_cond(fabs((double)out[128] - (double)out[159]) < 1e-7, "f1_tail_extend");
	check_cond(fabs((double)out[64] - (double)out[0]) < 1e-9, "f1_skipped_midpoint");

	strato_vorbis_floor_cleanup(&fl);
	strato_vorbis_setup_cleanup(&v);
}

/* Tests floor 0 setup, bark map cos precompute, packet decode, and LSP synthesis. */
static void
test_floor0_decode_and_synth(void)
{
	struct strato_vorbis v;
	struct strato_vorbis_floor fl;
	struct strato_vorbis_floor_data fd;
	struct strato_vorbis_bits b;
	struct bit_writer bw;
	float out[32];
	double coeffs[4];
	double expected;
	double cos_w;
	double p;
	double q;
	double d;
	double db;
	double scale;
	int32_t mapped;
	int rc;
	unsigned i;
	unsigned order_idx;
	int ok;

	/* Builds one VQ codebook: dim=2, entries=2, min=0.5, delta=0.5 -> {0.5, 1.0} and {1.5, 2.0}. */
	memset(&v, 0, sizeof(v));
	v.blocksize_0 = 64U;
	v.blocksize_1 = 64U;
	v.codebooks = strato_vorbis_alloc(&v, 1U, sizeof(*v.codebooks));
	check_cond(v.codebooks != NULL, "f0_cb_alloc");
	if (v.codebooks == NULL)
		return;

	/* Vorbis float32_unpack: 0.5 = mantissa 1, exp = 787 -> (787<<21) | 1. */
	bw_init(&bw);
	bw_write_vq_book(&bw,
			 2U,
			 (787U << 21U) | 1U,
			 (787U << 21U) | 1U,
			 0U, 1U,
			 1U, 2U);
	strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
	rc = strato_codebook_read(&v, &b, &v.codebooks[0]);
	v.codebook_count = 1U;
	check_cond(rc == 0, "f0_cb_read");

	/* Tests both odd order (3) and even order (4). */
	for (order_idx = 0U; order_idx < 2U; order_idx++) {
		unsigned order;

		order = order_idx == 0U ? 3U : 4U;
		bw_init(&bw);
		bw_write(&bw, 0U, 16U);
		bw_write(&bw, order, 8U);
		bw_write(&bw, 44100U, 16U);
		bw_write(&bw, 64U, 16U);
		bw_write(&bw, 6U, 6U);
		bw_write(&bw, 140U, 8U);
		bw_write(&bw, 0U, 4U);
		bw_write(&bw, 0U, 8U);
		strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
		rc = strato_vorbis_floor_read(&v, &b, &fl);
		check_cond(rc == 0 && fl.f0.bark_map[0] != NULL && fl.f0.cos_table[0] != NULL,
			   "f0_setup_precompute");

		/* Decodes amplitude=20, book=0 (1 bit), two VQ vectors: {0.5, 1.0} then {2.0, 2.5}. */
		bw_init(&bw);
		bw_write(&bw, 20U, 6U);
		bw_write(&bw, 0U, 1U);
		bw_write_msb_code(&bw, 0U, 1U);
		bw_write_msb_code(&bw, 1U, 1U);
		strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
		rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
		check_cond(rc == 0 && fd.used == 1 && fd.amplitude == 20U, "f0_packet_decode");

		rc = strato_vorbis_floor_synthesize(&fl, &fd, out, 32U);
		check_cond(rc == 0, "f0_synthesize");

		coeffs[0] = 0.5;
		coeffs[1] = 1.0;
		coeffs[2] = 2.0;
		coeffs[3] = 2.5;
		scale = 64.0 / ref_bark(0.5 * 44100.0);
		ok = 1;
		for (i = 0U; i < 32U; i++) {
			mapped = (int32_t)floor(ref_bark((44100.0 * (double)i) / 64.0) * scale);
			if (mapped >= 64)
				mapped = 63;

			cos_w = cos(TEST_PI * (double)mapped / 64.0);
			if (order == 3U) {
				d = cos(coeffs[1]) - cos_w;
				p = (1.0 - cos_w * cos_w) * 4.0 * d * d;
				d = cos(coeffs[0]) - cos_w;
				q = 0.25 * 4.0 * d * d;
				d = cos(coeffs[2]) - cos_w;
				q *= 4.0 * d * d;
			} else {
				d = cos(coeffs[1]) - cos_w;
				p = 0.5 * (1.0 - cos_w) * 4.0 * d * d;
				d = cos(coeffs[3]) - cos_w;
				p *= 4.0 * d * d;
				d = cos(coeffs[0]) - cos_w;
				q = 0.5 * (1.0 + cos_w) * 4.0 * d * d;
				d = cos(coeffs[2]) - cos_w;
				q *= 4.0 * d * d;
			}

			db = (20.0 * 140.0) / (63.0 * sqrt(p + q)) - 140.0;
			expected = exp(0.11512925 * db);
			if (fabs((double)out[i] - expected) > expected * 1e-5 + 1e-9) {
				ok = 0;
				break;
			}
		}
		check_cond(ok != 0, order == 3U ? "f0_odd_curve_match" : "f0_even_curve_match");

		/* Tests amplitude == 0 -> unused. */
		bw_init(&bw);
		bw_write(&bw, 0U, 6U);
		strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
		rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
		check_cond(rc == 0 && fd.used == 0, "f0_amp_zero_unused");

		/* Tests reserved booknumber >= number_of_books -> error. */
		bw_init(&bw);
		bw_write(&bw, 20U, 6U);
		bw_write(&bw, 1U, 1U);
		strato_vorbis_bits_init(&b, bw.buf, bw_byte_len(&bw));
		rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
		check_cond(rc < 0, "f0_reserved_book_err");

		/* Tests EOP mid-packet -> unused. */
		bw_init(&bw);
		bw_write(&bw, 20U, 6U);
		strato_vorbis_bits_init(&b, bw.buf, 1U);
		rc = strato_vorbis_floor_decode_packet(&v, &fl, &b, &fd);
		check_cond(rc == 0 && fd.used == 0, "f0_eop_unused");

		strato_vorbis_floor_cleanup(&fl);
	}

	strato_vorbis_setup_cleanup(&v);
}

/* Decodes mode, floor, and residue of every audio packet across all 9 game .ogg files. */
static void
test_game_ogg_all_packets(
	const char *game_dir)
{
	static const struct ogg_packet_expect fixtures[9] = {
		{ "sound/bgm/afternoon2.ogg", 10413UL },
		{ "sound/bgm/start.ogg", 6132UL },
		{ "sound/se/click.ogg", 97UL },
		{ "sound/voice/001.ogg", 168UL },
		{ "sound/voice/002.ogg", 129UL },
		{ "sound/voice/003.ogg", 87UL },
		{ "sound/voice/004.ogg", 125UL },
		{ "sound/voice/005.ogg", 227UL },
		{ "system/choose/button.ogg", 35UL }
	};
	char path[1024];
	char label[128];
	size_t fidx;
	unsigned char *file_buf;
	size_t file_size;
	struct mem_stream ms;
	struct strato_vorbis v;
	const unsigned char *pkt_data;
	size_t pkt_size;
	int64_t granule;
	int last;
	unsigned long pkt_count;
	float *res_buf[2];
	float *floor_buf[2];
	struct strato_vorbis_floor_data fl_data[2];
	int no_residue[2];
	int dnd[2];
	float *res_ptrs[2];
	struct strato_vorbis_bits b;
	uint32_t pkt_type;
	uint32_t mode_num;
	unsigned mode_bits;
	const struct strato_vorbis_mode *mode;
	const struct strato_vorbis_mapping *map;
	unsigned n;
	unsigned half_n;
	unsigned c;
	unsigned s;
	unsigned ch_bundle;
	uint16_t i;
	uint8_t mag;
	uint8_t ang;
	uint8_t submap;
	int ogg_rc;
	int rc;
	int pkt_ok;
	int overrun;

	res_buf[0] = malloc((STRATO_VORBIS_MAX_BLOCKSIZE / 2U) * sizeof(float));
	res_buf[1] = malloc((STRATO_VORBIS_MAX_BLOCKSIZE / 2U) * sizeof(float));
	floor_buf[0] = malloc((STRATO_VORBIS_MAX_BLOCKSIZE / 2U) * sizeof(float));
	floor_buf[1] = malloc((STRATO_VORBIS_MAX_BLOCKSIZE / 2U) * sizeof(float));
	check_cond(res_buf[0] != NULL && res_buf[1] != NULL &&
		   floor_buf[0] != NULL && floor_buf[1] != NULL,
		   "game_buf_alloc");
	if (res_buf[0] == NULL || res_buf[1] == NULL ||
	    floor_buf[0] == NULL || floor_buf[1] == NULL) {
		free(res_buf[0]);
		free(res_buf[1]);
		free(floor_buf[0]);
		free(floor_buf[1]);
		return;
	}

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

		memset(&v, 0, sizeof(v));
		ms.data = file_buf;
		ms.size = file_size;
		ms.pos = 0U;
		check_cond(strato_ogg_init(&v.ogg, mem_read_cb, &ms, &v) == 0, "game_ogg_init");
		check_cond(strato_vorbis_read_headers(&v) == 0, "game_read_headers");

		mode_bits = v.mode_count > 1U ? strato_vorbis_ilog((uint32_t)v.mode_count - 1U) : 0U;
		pkt_count = 0UL;
		pkt_ok = 1;

		/* Decodes mode, floor, and residue of every audio packet until EOF. */
		for (;;) {
			ogg_rc = strato_ogg_packet(&v.ogg, &pkt_data, &pkt_size, &granule, &last);
			if (ogg_rc == 0)
				break;

			if (ogg_rc < 0) {
				pkt_ok = 0;
				break;
			}

			pkt_count++;
			strato_vorbis_bits_init(&b, pkt_data, pkt_size);
			pkt_type = strato_vorbis_bits_read(&b, 1U);
			mode_num = strato_vorbis_bits_read(&b, mode_bits);
			overrun = strato_vorbis_bits_overrun(&b);
			if (overrun != 0 || pkt_type != 0U || mode_num >= (uint32_t)v.mode_count) {
				pkt_ok = 0;
				break;
			}

			mode = &v.modes[mode_num];
			n = mode->blockflag != 0U ? (unsigned)v.blocksize_1 : (unsigned)v.blocksize_0;
			half_n = n / 2U;
			if (mode->blockflag != 0U) {
				(void)strato_vorbis_bits_read(&b, 1U);
				(void)strato_vorbis_bits_read(&b, 1U);
				overrun = strato_vorbis_bits_overrun(&b);
				if (overrun != 0) {
					pkt_ok = 0;
					break;
				}
			}

			map = &v.mappings[mode->mapping];
			for (c = 0U; c < (unsigned)v.channels; c++) {
				submap = map->submaps > 1U ? map->mux[c] : 0U;
				rc = strato_vorbis_floor_decode_packet(&v,
								       &v.floors[map->submap_floor[submap]],
								       &b,
								       &fl_data[c]);
				if (rc != 0) {
					pkt_ok = 0;
					break;
				}

				no_residue[c] = fl_data[c].used == 0 ? 1 : 0;
			}

			if (pkt_ok == 0)
				break;

			for (i = 0U; i < map->coupling_steps; i++) {
				mag = map->coupling_mag[i];
				ang = map->coupling_ang[i];
				if (no_residue[mag] == 0 || no_residue[ang] == 0) {
					no_residue[mag] = 0;
					no_residue[ang] = 0;
				}
			}

			for (s = 0U; s < (unsigned)map->submaps; s++) {
				ch_bundle = 0U;
				for (c = 0U; c < (unsigned)v.channels; c++) {
					submap = map->submaps > 1U ? map->mux[c] : 0U;
					if ((unsigned)submap == s) {
						dnd[ch_bundle] = no_residue[c];
						res_ptrs[ch_bundle] = res_buf[c];
						ch_bundle++;
					}
				}

				rc = strato_vorbis_residue_decode(&v,
								  &v.residues[map->submap_residue[s]],
								  &b,
								  res_ptrs,
								  dnd,
								  ch_bundle,
								  n);
				if (rc != 0) {
					pkt_ok = 0;
					break;
				}
			}

			if (pkt_ok == 0)
				break;

			for (c = 0U; c < (unsigned)v.channels; c++) {
				submap = map->submaps > 1U ? map->mux[c] : 0U;
				rc = strato_vorbis_floor_synthesize(&v.floors[map->submap_floor[submap]],
								    &fl_data[c],
								    floor_buf[c],
								    half_n);
				if (rc != 0) {
					pkt_ok = 0;
					break;
				}

				for (i = 0U; i < (uint16_t)half_n; i++) {
					if (!(floor_buf[c][i] >= 0.0f)) {
						pkt_ok = 0;
						break;
					}
				}

				if (pkt_ok == 0)
					break;
			}

			if (pkt_ok == 0)
				break;
		}

		sprintf(label, "packets_ok_%s", fixtures[fidx].rel_path);
		check_cond(pkt_ok != 0, label);
		sprintf(label, "packet_count_%s_%lu_vs_%lu",
			fixtures[fidx].rel_path, pkt_count, fixtures[fidx].packet_count);
		check_cond(pkt_count == fixtures[fidx].packet_count, label);

		strato_vorbis_setup_cleanup(&v);
		strato_ogg_cleanup(&v.ogg);
		free(file_buf);
	}

	free(res_buf[0]);
	free(res_buf[1]);
	free(floor_buf[0]);
	free(floor_buf[1]);
}
