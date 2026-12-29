/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests scan-limit bounds, exhausted-scan fast paths, pixel/warning parity
 * on ordinary and damaged JPEG streams, decoder reuse after hitting the scan
 * limit, and custom resync_to_restart callback preservation.
 */

#include <jpeglib.h>

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Dynamic byte buffer for building synthetic JPEG files in memory. */
struct mem_buf {
	uint8_t *data;
	size_t size;
	size_t capacity;
};

/* Error manager with setjmp recovery for testing error/warning paths. */
struct test_err {
	struct jpeg_error_mgr pub;
	jmp_buf jump;
	int failed;
};

/* Decoded image summary: pixel checksum, byte count, dimensions, warnings. */
struct decode_result {
	uint64_t hash;
	size_t bytes;
	JDIMENSION width;
	JDIMENSION height;
	int components;
	long warnings;
	int failed;
};

/* Standard luminance DC Huffman table (ITU-T T.81 K.3.1). */
static const uint8_t std_dc_lum_bits[16] = {
	0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0
};
static const uint8_t std_dc_lum_vals[12] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
};

/* Standard luminance AC Huffman table (ITU-T T.81 K.3.2). */
static const uint8_t std_ac_lum_bits[16] = {
	0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125
};
static const uint8_t std_ac_lum_vals[162] = {
	0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
	0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
	0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
	0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
	0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16,
	0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
	0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
	0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
	0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
	0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
	0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
	0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
	0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
	0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
	0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
	0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
	0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4,
	0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
	0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
	0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
	0xf9, 0xfa
};

/* Standard luminance quantization table (ITU-T T.81 K.1), zigzag order. */
static const uint8_t std_quant_lum[64] = {
	16, 11, 10, 16, 24, 40, 51, 61,
	12, 12, 14, 19, 26, 58, 60, 55,
	14, 13, 16, 24, 40, 57, 69, 56,
	14, 17, 22, 29, 51, 87, 80, 62,
	18, 22, 37, 56, 68, 109, 103, 77,
	24, 35, 55, 64, 81, 104, 113, 92,
	49, 64, 78, 87, 103, 121, 120, 101,
	72, 92, 95, 98, 112, 100, 103, 99
};

static int failures;
static long custom_resync_calls;

/* Appends raw bytes to a dynamic buffer. */
static void
buf_append(
	struct mem_buf *buf,
	const void *bytes,
	size_t len)
{
	size_t need;
	size_t cap;
	uint8_t *grown;

	need = buf->size + len;
	if (need > buf->capacity) {
		cap = buf->capacity ? buf->capacity : 4096U;
		while (cap < need)
			cap *= 2U;
		grown = realloc(buf->data, cap);
		if (grown == NULL) {
			fprintf(stderr, "out of memory\n");
			exit(2);
		}
		buf->data = grown;
		buf->capacity = cap;
	}
	if (len > 0)
		memcpy(buf->data + buf->size, bytes, len);
	buf->size += len;
}

static void
buf_u8(
	struct mem_buf *buf,
	uint8_t v)
{
	buf_append(buf, &v, 1);
}

static void
buf_u16(
	struct mem_buf *buf,
	uint16_t v)
{
	uint8_t b[2];

	b[0] = (uint8_t)(v >> 8);
	b[1] = (uint8_t)(v & 0xffU);
	buf_append(buf, b, 2);
}

static void
emit_soi(
	struct mem_buf *buf)
{
	buf_u8(buf, 0xff);
	buf_u8(buf, 0xd8);
}

static void
emit_eoi(
	struct mem_buf *buf)
{
	buf_u8(buf, 0xff);
	buf_u8(buf, 0xd9);
}

static void
emit_dqt(
	struct mem_buf *buf,
	uint8_t id,
	const uint8_t table[64])
{
	buf_u8(buf, 0xff);
	buf_u8(buf, 0xdb);
	buf_u16(buf, 67);
	buf_u8(buf, id);
	buf_append(buf, table, 64);
}

static void
emit_dht(
	struct mem_buf *buf,
	uint8_t tc_th,
	const uint8_t bits[16],
	const uint8_t *vals,
	size_t nvals)
{
	buf_u8(buf, 0xff);
	buf_u8(buf, 0xc4);
	buf_u16(buf, (uint16_t)(3U + 16U + nvals));
	buf_u8(buf, tc_th);
	buf_append(buf, bits, 16);
	buf_append(buf, vals, nvals);
}

static void
emit_dri(
	struct mem_buf *buf,
	uint16_t interval)
{
	buf_u8(buf, 0xff);
	buf_u8(buf, 0xdd);
	buf_u16(buf, 4);
	buf_u16(buf, interval);
}

static void
emit_sof(
	struct mem_buf *buf,
	uint8_t marker,
	uint16_t width,
	uint16_t height,
	int comps,
	const uint8_t *hs,
	const uint8_t *vs)
{
	int i;

	buf_u8(buf, 0xff);
	buf_u8(buf, marker);
	buf_u16(buf, (uint16_t)(8 + 3 * comps));
	buf_u8(buf, 8);
	buf_u16(buf, height);
	buf_u16(buf, width);
	buf_u8(buf, (uint8_t)comps);
	for (i = 0; i < comps; i++) {
		buf_u8(buf, (uint8_t)(i + 1));
		buf_u8(buf, (uint8_t)((hs[i] << 4) | vs[i]));
		buf_u8(buf, 0);
	}
}

static void
emit_sos(
	struct mem_buf *buf,
	int comps,
	const uint8_t *ids,
	const uint8_t *tbls,
	uint8_t ss,
	uint8_t se,
	uint8_t ah_al)
{
	int i;

	buf_u8(buf, 0xff);
	buf_u8(buf, 0xda);
	buf_u16(buf, (uint16_t)(6 + 2 * comps));
	buf_u8(buf, (uint8_t)comps);
	for (i = 0; i < comps; i++) {
		buf_u8(buf, ids[i]);
		buf_u8(buf, tbls[i]);
	}
	buf_u8(buf, ss);
	buf_u8(buf, se);
	buf_u8(buf, ah_al);
}

/* Simple bit writer with JPEG 0xFF byte stuffing. */
struct bit_writer {
	struct mem_buf *buf;
	uint32_t acc;
	int bits;
};

static void
bw_init(
	struct bit_writer *bw,
	struct mem_buf *buf)
{
	bw->buf = buf;
	bw->acc = 0;
	bw->bits = 0;
}

static void
bw_put(
	struct bit_writer *bw,
	uint32_t val,
	int nbits)
{
	uint8_t byte;

	bw->acc = (bw->acc << nbits) | (val & (((uint32_t)1 << nbits) - 1U));
	bw->bits += nbits;
	while (bw->bits >= 8) {
		bw->bits -= 8;
		byte = (uint8_t)((bw->acc >> bw->bits) & 0xffU);
		buf_u8(bw->buf, byte);
		if (byte == 0xff)
			buf_u8(bw->buf, 0x00);
	}
}

static void
bw_flush(
	struct bit_writer *bw)
{
	uint8_t byte;

	if (bw->bits > 0) {
		int pad = 8 - bw->bits;
		bw->acc = (bw->acc << pad) | (((uint32_t)1 << pad) - 1U);
		byte = (uint8_t)(bw->acc & 0xffU);
		buf_u8(bw->buf, byte);
		if (byte == 0xff)
			buf_u8(bw->buf, 0x00);
		bw->bits = 0;
		bw->acc = 0;
	}
}

/* Huffman encoding table built from bits/vals. */
struct huff_enc {
	uint16_t code[256];
	uint8_t len[256];
};

static void
build_huff_enc(
	struct huff_enc *enc,
	const uint8_t bits[16],
	const uint8_t *vals)
{
	uint16_t code;
	int k;
	int i;
	int j;

	memset(enc, 0, sizeof(*enc));
	code = 0;
	k = 0;
	for (i = 0; i < 16; i++) {
		for (j = 0; j < bits[i]; j++) {
			uint8_t sym = vals[k++];
			enc->code[sym] = code;
			enc->len[sym] = (uint8_t)(i + 1);
			code++;
		}
		code <<= 1;
	}
}

static int
bit_size(
	int v)
{
	int s;
	int mag;

	mag = v < 0 ? -v : v;
	s = 0;
	while (mag > 0) {
		mag >>= 1;
		s++;
	}
	return s;
}

static void
encode_dc(
	struct bit_writer *bw,
	const struct huff_enc *dc,
	int diff)
{
	int s;
	uint32_t bits;

	s = bit_size(diff);
	bw_put(bw, dc->code[s], dc->len[s]);
	if (s > 0) {
		bits = diff >= 0 ? (uint32_t)diff : (uint32_t)(diff + (1 << s) - 1);
		bw_put(bw, bits, s);
	}
}

static void
encode_ac_block_dc_only(
	struct bit_writer *bw,
	const struct huff_enc *ac)
{
	/* EOB = symbol 0x00. */
	bw_put(bw, ac->code[0], ac->len[0]);
}

static void
encode_ac_block_one_ac(
	struct bit_writer *bw,
	const struct huff_enc *ac,
	int run,
	int val)
{
	int s;
	uint8_t sym;
	uint32_t bits;

	s = bit_size(val);
	sym = (uint8_t)((run << 4) | s);
	bw_put(bw, ac->code[sym], ac->len[sym]);
	bits = val >= 0 ? (uint32_t)val : (uint32_t)(val + (1 << s) - 1);
	bw_put(bw, bits, s);
	bw_put(bw, ac->code[0], ac->len[0]);
}

/* Builds a 4096x4096 image with N empty scans. */
static void
build_empty_scan_jpeg(
	struct mem_buf *buf,
	int progressive,
	int dri_one,
	int num_scans)
{
	uint8_t hs[3] = { 1, 1, 1 };
	uint8_t vs[3] = { 1, 1, 1 };
	uint8_t id1[1] = { 1 };
	uint8_t tbl1[1] = { 0x00 };
	int i;

	memset(buf, 0, sizeof(*buf));
	emit_soi(buf);
	emit_dqt(buf, 0, std_quant_lum);
	if (progressive) {
		/* Grayscale 4096x4096 progressive. */
		emit_sof(buf, 0xc2, 4096, 4096, 1, hs, vs);
	} else {
		/*
		 * Three-component 4096x4096 sequential frame where each scan
		 * addresses only component 1, so decoding continues past the
		 * first scan across all N scans.
		 */
		emit_sof(buf, 0xc0, 4096, 4096, 3, hs, vs);
	}
	emit_dht(buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));
	if (dri_one)
		emit_dri(buf, 1);
	for (i = 0; i < num_scans; i++) {
		if (progressive) {
			if (i == 0)
				emit_sos(buf, 1, id1, tbl1, 0, 0, 0);
			else
				emit_sos(buf, 1, id1, tbl1, 1, 63, 0);
		} else {
			emit_sos(buf, 1, id1, tbl1, 0, 63, 0);
		}
	}
	emit_eoi(buf);
}

/* Builds ordinary baseline JPEGs (1 comp gray, 3 comp 4:4:4, 3 comp 4:2:0), optionally with DRI and RST markers. */
static void
build_baseline_jpeg(
	struct mem_buf *buf,
	int width,
	int height,
	int comps,
	int subsampled,
	int dri)
{
	uint8_t hs[3];
	uint8_t vs[3];
	uint8_t ids[3] = { 1, 2, 3 };
	uint8_t tbls[3] = { 0x00, 0x00, 0x00 };
	struct huff_enc dc_enc;
	struct huff_enc ac_enc;
	struct bit_writer bw;
	int max_h;
	int max_v;
	int mcus_x;
	int mcus_y;
	int mx;
	int my;
	int c;
	int vx;
	int hx;
	int pred[3];
	int mcu_idx;
	int rst_num;

	memset(buf, 0, sizeof(*buf));
	build_huff_enc(&dc_enc, std_dc_lum_bits, std_dc_lum_vals);
	build_huff_enc(&ac_enc, std_ac_lum_bits, std_ac_lum_vals);

	if (comps == 1) {
		hs[0] = 1; vs[0] = 1;
		max_h = 1; max_v = 1;
	} else if (subsampled) {
		hs[0] = 2; vs[0] = 2;
		hs[1] = 1; vs[1] = 1;
		hs[2] = 1; vs[2] = 1;
		max_h = 2; max_v = 2;
	} else {
		hs[0] = 1; vs[0] = 1;
		hs[1] = 1; vs[1] = 1;
		hs[2] = 1; vs[2] = 1;
		max_h = 1; max_v = 1;
	}

	emit_soi(buf);
	emit_dqt(buf, 0, std_quant_lum);
	emit_sof(buf, 0xc0, (uint16_t)width, (uint16_t)height, comps, hs, vs);
	emit_dht(buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));
	if (dri > 0)
		emit_dri(buf, (uint16_t)dri);
	emit_sos(buf, comps, ids, tbls, 0, 63, 0);

	mcus_x = (width + max_h * 8 - 1) / (max_h * 8);
	mcus_y = (height + max_v * 8 - 1) / (max_v * 8);
	bw_init(&bw, buf);
	pred[0] = pred[1] = pred[2] = 0;
	mcu_idx = 0;
	rst_num = 0;

	for (my = 0; my < mcus_y; my++) {
		for (mx = 0; mx < mcus_x; mx++) {
			if (dri > 0 && mcu_idx > 0 && (mcu_idx % dri) == 0) {
				bw_flush(&bw);
				buf_u8(buf, 0xff);
				buf_u8(buf, (uint8_t)(0xd0 + rst_num));
				rst_num = (rst_num + 1) & 7;
				pred[0] = pred[1] = pred[2] = 0;
			}
			for (c = 0; c < comps; c++) {
				for (vx = 0; vx < vs[c]; vx++) {
					for (hx = 0; hx < hs[c]; hx++) {
						int target = ((mx + my + c + hx + vx) & 1) ? 10 : -8;
						if (c == 0)
							target += (mx * 3 + my * 2) % 15;
						encode_dc(&bw, &dc_enc, target - pred[c]);
						pred[c] = target;
						if (c == 0)
							encode_ac_block_one_ac(&bw, &ac_enc, 1, 3);
						else
							encode_ac_block_dc_only(&bw, &ac_enc);
					}
				}
			}
			mcu_idx++;
		}
	}
	bw_flush(&bw);
	emit_eoi(buf);
}

/* Builds a valid progressive JPEG (gray, 4:4:4, or 4:2:0) with DC, AC, and refinement scans. */
static void
build_progressive_jpeg(
	struct mem_buf *buf,
	int width,
	int height,
	int comps,
	int subsampled,
	int dri)
{
	uint8_t hs[3];
	uint8_t vs[3];
	uint8_t ids[3] = { 1, 2, 3 };
	uint8_t tbls[3] = { 0x00, 0x00, 0x00 };
	struct huff_enc dc_enc;
	struct huff_enc ac_enc;
	struct bit_writer bw;
	int max_h;
	int max_v;
	int mcus_x;
	int mcus_y;
	int mx;
	int my;
	int c;
	int vx;
	int hx;
	int pred[3];
	int mcu_idx;
	int rst_num;

	memset(buf, 0, sizeof(*buf));
	build_huff_enc(&dc_enc, std_dc_lum_bits, std_dc_lum_vals);
	build_huff_enc(&ac_enc, std_ac_lum_bits, std_ac_lum_vals);

	if (comps == 1) {
		hs[0] = 1; vs[0] = 1;
		max_h = 1; max_v = 1;
	} else if (subsampled) {
		hs[0] = 2; vs[0] = 2;
		hs[1] = 1; vs[1] = 1;
		hs[2] = 1; vs[2] = 1;
		max_h = 2; max_v = 2;
	} else {
		hs[0] = 1; vs[0] = 1;
		hs[1] = 1; vs[1] = 1;
		hs[2] = 1; vs[2] = 1;
		max_h = 1; max_v = 1;
	}

	emit_soi(buf);
	emit_dqt(buf, 0, std_quant_lum);
	emit_sof(buf, 0xc2, (uint16_t)width, (uint16_t)height, comps, hs, vs);
	emit_dht(buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));
	if (dri > 0)
		emit_dri(buf, (uint16_t)dri);

	/* Scan 1: interleaved DC first scan, Al = 1. */
	emit_sos(buf, comps, ids, tbls, 0, 0, 0x01);
	mcus_x = (width + max_h * 8 - 1) / (max_h * 8);
	mcus_y = (height + max_v * 8 - 1) / (max_v * 8);
	bw_init(&bw, buf);
	pred[0] = pred[1] = pred[2] = 0;
	mcu_idx = 0;
	rst_num = 0;
	for (my = 0; my < mcus_y; my++) {
		for (mx = 0; mx < mcus_x; mx++) {
			if (dri > 0 && mcu_idx > 0 && (mcu_idx % dri) == 0) {
				bw_flush(&bw);
				buf_u8(buf, 0xff);
				buf_u8(buf, (uint8_t)(0xd0 + rst_num));
				rst_num = (rst_num + 1) & 7;
				pred[0] = pred[1] = pred[2] = 0;
			}
			for (c = 0; c < comps; c++) {
				for (vx = 0; vx < vs[c]; vx++) {
					for (hx = 0; hx < hs[c]; hx++) {
						int target = ((mx + my + c) & 1) ? 8 : -6;
						encode_dc(&bw, &dc_enc, target - pred[c]);
						pred[c] = target;
					}
				}
			}
			mcu_idx++;
		}
	}
	bw_flush(&bw);

	/* Scan 2: interleaved DC refine scan, Ah = 1, Al = 0. */
	emit_sos(buf, comps, ids, tbls, 0, 0, 0x10);
	bw_init(&bw, buf);
	mcu_idx = 0;
	rst_num = 0;
	for (my = 0; my < mcus_y; my++) {
		for (mx = 0; mx < mcus_x; mx++) {
			if (dri > 0 && mcu_idx > 0 && (mcu_idx % dri) == 0) {
				bw_flush(&bw);
				buf_u8(buf, 0xff);
				buf_u8(buf, (uint8_t)(0xd0 + rst_num));
				rst_num = (rst_num + 1) & 7;
			}
			for (c = 0; c < comps; c++) {
				for (vx = 0; vx < vs[c]; vx++) {
					for (hx = 0; hx < hs[c]; hx++)
						bw_put(&bw, (uint32_t)((mx + c) & 1), 1);
				}
			}
			mcu_idx++;
		}
	}
	bw_flush(&bw);

	/*
	 * Scans 3..: AC first scan (Ss=1, Se=63, Ah=0, Al=0) per component.
	 */
	for (c = 0; c < comps; c++) {
		uint8_t cid = (uint8_t)(c + 1);
		uint8_t ctbl = 0x00;
		int ds_w = (int)(((uint64_t)width * (unsigned)hs[c] + (unsigned)max_h - 1U) / (unsigned)max_h);
		int ds_h = (int)(((uint64_t)height * (unsigned)vs[c] + (unsigned)max_v - 1U) / (unsigned)max_v);
		int bw_blocks = (ds_w + 7) / 8;
		int bh_blocks = (ds_h + 7) / 8;
		int by;
		int bx;

		emit_sos(buf, 1, &cid, &ctbl, 1, 63, 0x00);
		bw_init(&bw, buf);
		mcu_idx = 0;
		rst_num = 0;
		for (by = 0; by < bh_blocks; by++) {
			for (bx = 0; bx < bw_blocks; bx++) {
				if (dri > 0 && mcu_idx > 0 && (mcu_idx % dri) == 0) {
					bw_flush(&bw);
					buf_u8(buf, 0xff);
					buf_u8(buf, (uint8_t)(0xd0 + rst_num));
					rst_num = (rst_num + 1) & 7;
				}
				encode_ac_block_one_ac(&bw, &ac_enc, 0, ((bx + by) & 1) ? 4 : -4);
				mcu_idx++;
			}
		}
		bw_flush(&bw);
	}

	emit_eoi(buf);
}

/* Builds a progressive JPEG with N valid alternating AC refinement scans (up to limit testing). */
static void
build_multi_scan_progressive(
	struct mem_buf *buf,
	int num_scans)
{
	uint8_t hs[1] = { 1 };
	uint8_t vs[1] = { 1 };
	uint8_t id1[1] = { 1 };
	uint8_t tbl1[1] = { 0x00 };
	struct huff_enc dc_enc;
	struct huff_enc ac_enc;
	struct bit_writer bw;
	int i;

	memset(buf, 0, sizeof(*buf));
	build_huff_enc(&dc_enc, std_dc_lum_bits, std_dc_lum_vals);
	build_huff_enc(&ac_enc, std_ac_lum_bits, std_ac_lum_vals);

	emit_soi(buf);
	emit_dqt(buf, 0, std_quant_lum);
	emit_sof(buf, 0xc2, 8, 8, 1, hs, vs);
	emit_dht(buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));

	/* Scan 1: DC Al = 0. */
	emit_sos(buf, 1, id1, tbl1, 0, 0, 0x00);
	bw_init(&bw, buf);
	encode_dc(&bw, &dc_enc, 5);
	bw_flush(&bw);

	/* Scans 2..num_scans: single-coefficient AC scans with Ss=Se cycling over 1..63. */
	for (i = 1; i < num_scans; i++) {
		uint8_t coeff = (uint8_t)(1 + ((i - 1) % 63));
		int round = (i - 1) / 63;
		uint8_t ah_al;
		if (round == 0) {
			/* First scan for this coefficient at Al = 7. */
			ah_al = 0x07;
			emit_sos(buf, 1, id1, tbl1, coeff, coeff, ah_al);
			bw_init(&bw, buf);
			bw_put(&bw, ac_enc.code[0], ac_enc.len[0]);
			bw_flush(&bw);
		} else if (round <= 7) {
			int ah = 8 - round;
			int al = 7 - round;
			ah_al = (uint8_t)((ah << 4) | al);
			emit_sos(buf, 1, id1, tbl1, coeff, coeff, ah_al);
			if (i < 500) {
				bw_init(&bw, buf);
				bw_put(&bw, ac_enc.code[0], ac_enc.len[0]);
				bw_flush(&bw);
			}
		} else {
			/* Beyond Al=0 refinement: same coefficient band repeats. */
			emit_sos(buf, 1, id1, tbl1, coeff, coeff, 0x00);
		}
	}
	emit_eoi(buf);
}

/* Builds a 2-scan sequential image where scan 1 is damaged/empty and scan 2 writes valid YCbCr. */
static void
build_damaged_then_good_sequential(
	struct mem_buf *buf)
{
	uint8_t hs[3] = { 1, 1, 1 };
	uint8_t vs[3] = { 1, 1, 1 };
	uint8_t ids[3] = { 1, 2, 3 };
	uint8_t tbls[3] = { 0x00, 0x00, 0x00 };
	struct huff_enc dc_enc;
	struct huff_enc ac_enc;
	struct bit_writer bw;
	int i;

	memset(buf, 0, sizeof(*buf));
	build_huff_enc(&dc_enc, std_dc_lum_bits, std_dc_lum_vals);
	build_huff_enc(&ac_enc, std_ac_lum_bits, std_ac_lum_vals);

	emit_soi(buf);
	emit_dqt(buf, 0, std_quant_lum);
	emit_sof(buf, 0xc0, 16, 16, 3, hs, vs);
	emit_dht(buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));

	/* Scan 1: component 1 only, truncated halfway (1 block encoded, 3 missing). */
	emit_sos(buf, 1, &ids[0], &tbls[0], 0, 63, 0);
	bw_init(&bw, buf);
	encode_dc(&bw, &dc_enc, 20);
	encode_ac_block_dc_only(&bw, &ac_enc);
	bw_flush(&bw);

	/* Scan 2: overwrites component 1 cleanly and supplies components 2 and 3. */
	emit_sos(buf, 3, ids, tbls, 0, 63, 0);
	bw_init(&bw, buf);
	for (i = 0; i < 4; i++) {
		int c;
		for (c = 0; c < 3; c++) {
			encode_dc(&bw, &dc_enc, (i == 0 && c == 0) ? 10 : 0);
			encode_ac_block_dc_only(&bw, &ac_enc);
		}
	}
	bw_flush(&bw);
	emit_eoi(buf);
}

/* Builds a 2-scan sequential image where scan 1 sets non-zero values and scan 2 is empty. */
static void
build_good_then_empty_sequential(
	struct mem_buf *buf)
{
	uint8_t hs[3] = { 1, 1, 1 };
	uint8_t vs[3] = { 1, 1, 1 };
	uint8_t ids[3] = { 1, 2, 3 };
	uint8_t tbls[3] = { 0x00, 0x00, 0x00 };
	struct huff_enc dc_enc;
	struct huff_enc ac_enc;
	struct bit_writer bw;
	int i;

	memset(buf, 0, sizeof(*buf));
	build_huff_enc(&dc_enc, std_dc_lum_bits, std_dc_lum_vals);
	build_huff_enc(&ac_enc, std_ac_lum_bits, std_ac_lum_vals);

	emit_soi(buf);
	emit_dqt(buf, 0, std_quant_lum);
	emit_sof(buf, 0xc0, 16, 16, 3, hs, vs);
	emit_dht(buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));

	/* Scan 1: component 1 with strong positive DC values. */
	emit_sos(buf, 1, &ids[0], &tbls[0], 0, 63, 0);
	bw_init(&bw, buf);
	for (i = 0; i < 4; i++) {
		encode_dc(&bw, &dc_enc, i == 0 ? 40 : 0);
		encode_ac_block_dc_only(&bw, &ac_enc);
	}
	bw_flush(&bw);

	/* Scan 2: empty scan for component 1 (must overwrite scan 1 with mid-range) + components 2, 3. */
	emit_sos(buf, 3, ids, tbls, 0, 63, 0);
	emit_eoi(buf);
}

static void
test_error_exit(
	j_common_ptr cinfo)
{
	struct test_err *err = (struct test_err *)cinfo->err;

	err->failed = 1;
	longjmp(err->jump, 1);
}

static void
test_emit_nothing(
	j_common_ptr cinfo)
{
	(void)cinfo;
}

static uint64_t
fnv1a_update(
	uint64_t h,
	const uint8_t *data,
	size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		h ^= data[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}

static struct decode_result
decode_memory(
	const uint8_t *data,
	size_t size,
	int quiet_warnings)
{
	struct jpeg_decompress_struct cinfo;
	struct test_err jerr;
	struct decode_result res;
	JSAMPROW row;
	size_t row_bytes;

	memset(&res, 0, sizeof(res));
	res.hash = UINT64_C(14695981039346656037);
	row = NULL;

	cinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = test_error_exit;
	if (quiet_warnings)
		jerr.pub.output_message = test_emit_nothing;
	jerr.failed = 0;

	if (setjmp(jerr.jump) != 0) {
		free(row);
		jpeg_destroy_decompress(&cinfo);
		res.failed = 1;
		return res;
	}

	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, data, (unsigned long)size);
	jpeg_read_header(&cinfo, TRUE);
	jpeg_start_decompress(&cinfo);

	res.width = cinfo.output_width;
	res.height = cinfo.output_height;
	res.components = cinfo.output_components;
	row_bytes = (size_t)cinfo.output_width * (size_t)cinfo.output_components;
	row = malloc(row_bytes);
	if (row == NULL) {
		fprintf(stderr, "out of memory\n");
		exit(2);
	}

	while (cinfo.output_scanline < cinfo.output_height) {
		jpeg_read_scanlines(&cinfo, &row, 1);
		res.hash = fnv1a_update(res.hash, row, row_bytes);
		res.bytes += row_bytes;
	}

	jpeg_finish_decompress(&cinfo);
	res.warnings = jerr.pub.num_warnings;

	free(row);
	jpeg_destroy_decompress(&cinfo);
	return res;
}

static double
now_seconds(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void
check(
	int ok,
	const char *label)
{
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", label);
		failures++;
	}
}

static boolean
custom_resync_callback(
	j_decompress_ptr cinfo,
	int expected_number)
{
	custom_resync_calls++;
	return jpeg_resync_to_restart(cinfo, expected_number);
}

static void
test_custom_resync(void)
{
	struct mem_buf buf;
	struct jpeg_decompress_struct cinfo;
	struct test_err jerr;
	JSAMPROW row;
	uint8_t hs[1] = { 1 };
	uint8_t vs[1] = { 1 };
	uint8_t id1[1] = { 1 };
	uint8_t tbl1[1] = { 0x00 };
	int mcus;

	/* 64x64 grayscale (8x8 = 64 MCUs), DRI = 1, empty progressive scan -> 63 restarts. */
	memset(&buf, 0, sizeof(buf));
	emit_soi(&buf);
	emit_dqt(&buf, 0, std_quant_lum);
	emit_sof(&buf, 0xc2, 64, 64, 1, hs, vs);
	emit_dht(&buf, 0x00, std_dc_lum_bits, std_dc_lum_vals, sizeof(std_dc_lum_vals));
	emit_dht(&buf, 0x10, std_ac_lum_bits, std_ac_lum_vals, sizeof(std_ac_lum_vals));
	emit_dri(&buf, 1);
	emit_sos(&buf, 1, id1, tbl1, 0, 0, 0);
	emit_eoi(&buf);

	custom_resync_calls = 0;
	cinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = test_error_exit;
	jerr.pub.output_message = test_emit_nothing;
	jerr.failed = 0;
	row = malloc(64);
	if (row == NULL)
		exit(2);

	if (setjmp(jerr.jump) != 0) {
		free(row);
		jpeg_destroy_decompress(&cinfo);
		free(buf.data);
		check(0, "custom resync did not fail");
		return;
	}

	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, buf.data, (unsigned long)buf.size);
	jpeg_read_header(&cinfo, TRUE);
	cinfo.src->resync_to_restart = custom_resync_callback;
	jpeg_start_decompress(&cinfo);
	while (cinfo.output_scanline < cinfo.output_height)
		jpeg_read_scanlines(&cinfo, &row, 1);
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);

	mcus = 8 * 8;
	check(custom_resync_calls == (long)(mcus - 1), "custom resync_to_restart called at every restart");

	free(row);
	free(buf.data);
}

static void
test_reuse_after_limit(void)
{
	struct mem_buf limit_img;
	struct mem_buf good_img;
	struct jpeg_decompress_struct cinfo;
	struct test_err jerr;
	struct decode_result expected_good;
	JSAMPROW row;
	uint64_t hash;
	size_t row_bytes;
	long warnings_500;
	long warnings_501;
	struct mem_buf img_500;
	struct decode_result r500;
	struct decode_result r501;

	build_multi_scan_progressive(&img_500, 500);
	build_multi_scan_progressive(&limit_img, 501);
	build_baseline_jpeg(&good_img, 32, 24, 3, 1, 0);

	r500 = decode_memory(img_500.data, img_500.size, 1);
	r501 = decode_memory(limit_img.data, limit_img.size, 1);
	warnings_500 = r500.warnings;
	warnings_501 = r501.warnings;
	check(!r500.failed, "500 scans decodes cleanly");
	check(!r501.failed, "501 scans does not error");
	check(warnings_501 == warnings_500 + 1, "501st scan emits exactly one extra warning");

	expected_good = decode_memory(good_img.data, good_img.size, 1);
	check(!expected_good.failed, "good image decodes");

	cinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = test_error_exit;
	jerr.pub.output_message = test_emit_nothing;
	jerr.failed = 0;

	if (setjmp(jerr.jump) != 0) {
		jpeg_destroy_decompress(&cinfo);
		check(0, "reuse object after limit");
		free(img_500.data);
		free(limit_img.data);
		free(good_img.data);
		return;
	}

	jpeg_create_decompress(&cinfo);

	/* First image: hits the 500-scan limit. */
	jpeg_mem_src(&cinfo, limit_img.data, (unsigned long)limit_img.size);
	jpeg_read_header(&cinfo, TRUE);
	jpeg_start_decompress(&cinfo);
	row_bytes = (size_t)cinfo.output_width * (size_t)cinfo.output_components;
	row = malloc(row_bytes);
	if (row == NULL)
		exit(2);
	while (cinfo.output_scanline < cinfo.output_height)
		jpeg_read_scanlines(&cinfo, &row, 1);
	jpeg_finish_decompress(&cinfo);
	free(row);

	/* Second image on the same object: ordinary 4:2:0 baseline. */
	jpeg_mem_src(&cinfo, good_img.data, (unsigned long)good_img.size);
	jpeg_read_header(&cinfo, TRUE);
	jpeg_start_decompress(&cinfo);
	row_bytes = (size_t)cinfo.output_width * (size_t)cinfo.output_components;
	row = malloc(row_bytes);
	if (row == NULL)
		exit(2);
	hash = UINT64_C(14695981039346656037);
	while (cinfo.output_scanline < cinfo.output_height) {
		jpeg_read_scanlines(&cinfo, &row, 1);
		hash = fnv1a_update(hash, row, row_bytes);
	}
	jpeg_finish_decompress(&cinfo);
	free(row);
	jpeg_destroy_decompress(&cinfo);

	check(hash == expected_good.hash, "reused object decodes next image identically");

	free(img_500.data);
	free(limit_img.data);
	free(good_img.data);
}

int
main(
	int argc,
	char **argv)
{
	static const int counts[4] = { 200, 500, 501, 5000 };
	static const char *const mode_names[3] = { "progressive", "sequential", "sequential-dri1" };
	int dump_ref = 0;
	int skip_bench = 0;
	int m;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dump-ref") == 0)
			dump_ref = 1;
		else if (strcmp(argv[i], "--skip-bench") == 0)
			skip_bench = 1;
	}

	/* Ordinary and damaged images: verify pixel checksums and warning counts. */
	{
		struct mem_buf b_gray, b_444, b_420, b_rst, p_gray, p_444, p_420, trunc_b, trunc_p, dmg, ovw;
		struct decode_result r;

		build_baseline_jpeg(&b_gray, 45, 33, 1, 0, 0);
		build_baseline_jpeg(&b_444, 45, 33, 3, 0, 0);
		build_baseline_jpeg(&b_420, 45, 33, 3, 1, 0);
		build_baseline_jpeg(&b_rst, 45, 33, 3, 1, 3);
		build_progressive_jpeg(&p_gray, 45, 33, 1, 0, 0);
		build_progressive_jpeg(&p_444, 45, 33, 3, 0, 0);
		build_progressive_jpeg(&p_420, 45, 33, 3, 1, 3);
		build_baseline_jpeg(&trunc_b, 45, 33, 3, 1, 3);
		trunc_b.size = trunc_b.size - (trunc_b.size > 300 ? 40 : 10);
		build_progressive_jpeg(&trunc_p, 45, 33, 3, 0, 0);
		trunc_p.size = trunc_p.size - (trunc_p.size > 300 ? 40 : 10);
		build_damaged_then_good_sequential(&dmg);
		build_good_then_empty_sequential(&ovw);

		struct {
			const char *name;
			struct mem_buf *buf;
			uint64_t want_hash;
			long want_warnings;
		} cases[] = {
			{ "baseline-gray", &b_gray, UINT64_C(0x4355e74249c2a088), 0 },
			{ "baseline-444", &b_444, UINT64_C(0x7ad6f3420f9d9487), 0 },
			{ "baseline-420", &b_420, UINT64_C(0xce681bc29e4d14c0), 0 },
			{ "baseline-rst", &b_rst, UINT64_C(0xce681bc29e4d14c0), 0 },
			{ "progressive-gray", &p_gray, UINT64_C(0xd98742ea81b8028f), 0 },
			{ "progressive-444", &p_444, UINT64_C(0x23f98d3b31f7be24), 0 },
			{ "progressive-420", &p_420, UINT64_C(0xbfa949e7d2c7a000), 0 },
			{ "truncated-baseline", &trunc_b, UINT64_C(0xd1f519716506fac7), 3 },
			{ "truncated-progressive", &trunc_p, UINT64_C(0x540d1fa1f976aedd), 2 },
			{ "damaged-then-good", &dmg, UINT64_C(0xe8a03c01951aeb25), 1 },
			{ "good-then-empty", &ovw, UINT64_C(0xfe8e89397b224b23), 1 }
		};
		size_t ncases = sizeof(cases) / sizeof(cases[0]);

		for (i = 0; i < (int)ncases; i++) {
			r = decode_memory(cases[i].buf->data, cases[i].buf->size, dump_ref ? 0 : 1);
			if (dump_ref) {
				printf("REF %-22s hash=0x%016llx warnings=%ld failed=%d\n",
				       cases[i].name,
				       (unsigned long long)r.hash,
				       r.warnings,
				       r.failed);
			} else {
				check(!r.failed, cases[i].name);
				if (cases[i].want_hash != 0) {
					check(r.hash == cases[i].want_hash, cases[i].name);
					check(r.warnings == cases[i].want_warnings, cases[i].name);
				}
			}
			free(cases[i].buf->data);
		}
	}

	if (!dump_ref) {
		test_reuse_after_limit();
		test_custom_resync();
	}

	/* Timing benchmarks for 4096x4096 empty-scan inputs. */
	if (!skip_bench) {
		for (m = 0; m < 3; m++) {
			int progressive = (m == 0);
			int dri_one = (m == 2);
			double t500 = 0.0;

			for (i = 0; i < 4; i++) {
				struct mem_buf buf;
				struct decode_result r;
				double t0;
				double dt;

				build_empty_scan_jpeg(&buf, progressive, dri_one, counts[i]);
				t0 = now_seconds();
				r = decode_memory(buf.data, buf.size, 1);
				dt = now_seconds() - t0;
				printf("BENCH %-16s scans=%-4d bytes=%-7zu time=%.4fs warnings=%ld failed=%d\n",
				       mode_names[m],
				       counts[i],
				       buf.size,
				       dt,
				       r.warnings,
				       r.failed);
				check(!r.failed, mode_names[m]);
				check(r.width == 4096 && r.height == 4096, "4096x4096 output");
				if (!dump_ref) {
					check(dt <= 6.0, "within 6s limit");
					if (counts[i] == 500)
						t500 = dt;
					if (counts[i] >= 501)
						check(dt <= t500 + 0.50, "time does not grow past 500 scans");
				}
				free(buf.data);
			}
		}
	}

	if (failures != 0) {
		printf("libjpeg-scan-limit-host-test: FAIL\n");
		return 1;
	}
	printf("libjpeg-scan-limit-host-test: PASS\n");
	return 0;
}
