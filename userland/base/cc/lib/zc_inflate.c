/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One-shot zlib (RFC 1950) / DEFLATE (RFC 1951) decompressor.
 *
 * Decompresses an entire zlib stream into a zc_buf whose final length must
 * match the expected uncompressed size.  Untrusted input is validated at every
 * step: header checksum, block headers, Huffman tree limits, distance bounds,
 * output size limit, trailing bytes, and Adler-32 trailer.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_obj.h"

/* Maximum Huffman code length in DEFLATE (RFC 1951 section 3.2.2). */
#define ZC_INF_MAXBITS		15U
#define ZC_INF_MAXLCODES	286U
#define ZC_INF_MAXDCODES	32U
#define ZC_INF_FIXLCODES	288U
#define ZC_INF_MAXCODES		(ZC_INF_MAXLCODES + ZC_INF_MAXDCODES)

/* Adler-32 prime modulus (RFC 1950 section 9). */
#define ZC_ADLER_MOD		65521U

/*
 * Bitstream reader over the compressed payload (between zlib header and Adler-32 trailer).
 */
struct inf_bits {
	const unsigned char *data;
	size_t pos;
	size_t end;
	uint32_t buf;
	unsigned count;
};

/*
 * Canonical Huffman decoding table for up to 288 symbols.
 */
struct inf_tree {
	uint16_t count[ZC_INF_MAXBITS + 1U];
	uint16_t symbol[ZC_INF_FIXLCODES];
};

static int bits_read(struct inf_bits *bs, unsigned n, uint32_t *out);
static void bits_align_byte(struct inf_bits *bs);
static int tree_build(struct inf_tree *tree, const unsigned char *lengths, unsigned num_symbols);
static int tree_decode(struct inf_bits *bs, const struct inf_tree *tree, unsigned *sym_out);
static int decode_stored(struct inf_bits *bs, size_t expected_size, struct zc_buf *out);
static int decode_huffman_block(struct inf_bits *bs, const struct inf_tree *lit_tree, const struct inf_tree *dist_tree, size_t expected_size, struct zc_buf *out);
static int decode_fixed(struct inf_bits *bs, size_t expected_size, struct zc_buf *out);
static int decode_dynamic(struct inf_bits *bs, size_t expected_size, struct zc_buf *out);
static uint32_t compute_adler32(const unsigned char *data, size_t length);

/*
 * Decompresses a zlib stream into out, requiring the output length to equal expected_size.
 *
 * Returns 0 on success, or -1 on any format, range, size, or checksum error.
 */
int
zc_inflate_zlib(
	const unsigned char *src,
	size_t src_len,
	size_t expected_size,
	struct zc_buf *out)
{
	struct inf_bits bs;
	unsigned cmf;
	unsigned flg;
	uint32_t bfinal;
	uint32_t btype;
	uint32_t stored_adler;
	uint32_t actual_adler;
	int status;

	/* A zlib stream needs at least a 2-byte header and a 4-byte Adler-32 trailer. */
	if (src == NULL || src_len < 6U)
		return -1;
	if (expected_size > ZC_INFLATE_MAX_SIZE)
		return -1;

	/* Validates the zlib header per RFC 1950 section 2.2: CM=8, CINFO<=7, no FDICT, FCHECK%31==0. */
	cmf = src[0];
	flg = src[1];
	if ((cmf & 0x0fU) != 8U)
		return -1;
	if ((cmf >> 4) > 7U)
		return -1;
	if ((flg & 0x20U) != 0)
		return -1;
	if (((cmf << 8) | flg) % 31U != 0)
		return -1;

	/* Resets the output buffer and initializes the bit reader over the DEFLATE payload. */
	zc_buf_reset(out);
	bs.data = src;
	bs.pos = 2U;
	bs.end = src_len - 4U;
	bs.buf = 0;
	bs.count = 0;

	/* Decodes DEFLATE blocks until BFINAL is set. */
	bfinal = 0;
	while (bfinal == 0) {
		status = bits_read(&bs, 1U, &bfinal);
		if (status != 0)
			return -1;
		status = bits_read(&bs, 2U, &btype);
		if (status != 0)
			return -1;

		/* Dispatches by block compression type. */
		if (btype == 0U) {
			status = decode_stored(&bs, expected_size, out);
		} else if (btype == 1U) {
			status = decode_fixed(&bs, expected_size, out);
		} else if (btype == 2U) {
			status = decode_dynamic(&bs, expected_size, out);
		} else {
			status = -1;
		}
		if (status != 0)
			return -1;
	}

	/* Discards remaining bits of the final byte and verifies no trailing bytes precede the trailer. */
	bits_align_byte(&bs);
	if (bs.pos != bs.end)
		return -1;

	/* Output length must match the expected uncompressed size exactly. */
	if (out->length != expected_size)
		return -1;

	/* Verifies the big-endian Adler-32 checksum in the last 4 bytes. */
	stored_adler = ((uint32_t)src[src_len - 4U] << 24) |
		       ((uint32_t)src[src_len - 3U] << 16) |
		       ((uint32_t)src[src_len - 2U] << 8) |
		       (uint32_t)src[src_len - 1U];
	actual_adler = compute_adler32(out->data, out->length);
	if (actual_adler != stored_adler)
		return -1;

	/* Succeeded: out holds the verified uncompressed bytes. */
	return 0;
}

/* Reads n (0..16) LSB-first bits from bs into *out; returns 0 or -1 on truncation. */
static int
bits_read(
	struct inf_bits *bs,
	unsigned n,
	uint32_t *out)
{
	/* Fills the bit buffer until at least n bits are available. */
	while (bs->count < n) {
		if (bs->pos >= bs->end)
			return -1;
		bs->buf |= (uint32_t)bs->data[bs->pos] << bs->count;
		bs->pos++;
		bs->count += 8U;
	}

	/* Extracts the low n bits and advances the buffer. */
	if (n == 0)
		*out = 0;
	else
		*out = bs->buf & (((uint32_t)1U << n) - 1U);
	bs->buf >>= n;
	bs->count -= n;

	/* Succeeded: n bits read. */
	return 0;
}

/* Discards partial bits to the next byte boundary and returns whole buffered bytes to pos. */
static void
bits_align_byte(
	struct inf_bits *bs)
{
	unsigned drop;
	unsigned whole_bytes;

	/* Drops the partial byte first, then puts back any whole bytes still buffered. */
	drop = bs->count & 7U;
	bs->buf >>= drop;
	bs->count -= drop;
	whole_bytes = bs->count / 8U;
	bs->pos -= whole_bytes;
	bs->buf = 0;
	bs->count = 0;
}

/* Builds a canonical Huffman table from symbol code lengths; returns 0 or -1 if over-subscribed. */
static int
tree_build(
	struct inf_tree *tree,
	const unsigned char *lengths,
	unsigned num_symbols)
{
	uint16_t offsets[ZC_INF_MAXBITS + 1U];
	unsigned len;
	unsigned sym;
	int left;

	/* Counts how many symbols have each code length. */
	memset(tree->count, 0, sizeof(tree->count));
	for (sym = 0; sym < num_symbols; sym++) {
		if (lengths[sym] > ZC_INF_MAXBITS)
			return -1;
		tree->count[lengths[sym]]++;
	}

	/* Checks that the code lengths do not over-subscribe the Huffman tree. */
	left = 1;
	for (len = 1U; len <= ZC_INF_MAXBITS; len++) {
		left <<= 1;
		left -= (int)tree->count[len];
		if (left < 0)
			return -1;
	}

	/* Computes starting offsets for each length and sorts symbols into canonical order. */
	offsets[1] = 0;
	for (len = 1U; len < ZC_INF_MAXBITS; len++)
		offsets[len + 1U] = (uint16_t)(offsets[len] + tree->count[len]);
	for (sym = 0; sym < num_symbols; sym++) {
		if (lengths[sym] != 0) {
			tree->symbol[offsets[lengths[sym]]] = (uint16_t)sym;
			offsets[lengths[sym]]++;
		}
	}

	/* Succeeded: canonical table ready. */
	return 0;
}

/* Decodes one symbol from bs using canonical Huffman table tree; returns 0 or -1. */
static int
tree_decode(
	struct inf_bits *bs,
	const struct inf_tree *tree,
	unsigned *sym_out)
{
	uint32_t bit;
	int code;
	int first;
	int index;
	int count;
	unsigned len;
	int status;

	/* Reads one bit at a time in MSB-first canonical order (each bit comes LSB-first from stream). */
	code = 0;
	first = 0;
	index = 0;
	for (len = 1U; len <= ZC_INF_MAXBITS; len++) {
		status = bits_read(bs, 1U, &bit);
		if (status != 0)
			return -1;
		code |= (int)bit;
		count = (int)tree->count[len];
		if (code - count < first) {
			*sym_out = tree->symbol[index + (code - first)];
			return 0;
		}
		index += count;
		first += count;
		first <<= 1;
		code <<= 1;
	}

	/* No valid code matched within 15 bits. */
	return -1;
}

/* Decodes a BTYPE=0 uncompressed (stored) block. */
static int
decode_stored(
	struct inf_bits *bs,
	size_t expected_size,
	struct zc_buf *out)
{
	uint16_t len;
	uint16_t nlen;

	/* Aligns to a byte boundary and reads LEN and NLEN. */
	bits_align_byte(bs);
	if (bs->end - bs->pos < 4U)
		return -1;
	len = (uint16_t)((uint16_t)bs->data[bs->pos] | ((uint16_t)bs->data[bs->pos + 1U] << 8));
	nlen = (uint16_t)((uint16_t)bs->data[bs->pos + 2U] | ((uint16_t)bs->data[bs->pos + 3U] << 8));
	bs->pos += 4U;
	if ((uint16_t)(len ^ nlen) != 0xffffU)
		return -1;

	/* Checks input availability and output size limit before copying. */
	if ((size_t)len > bs->end - bs->pos)
		return -1;
	if ((size_t)len > expected_size - out->length)
		return -1;
	if (len != 0) {
		zc_buf_append(out, bs->data + bs->pos, (size_t)len);
		bs->pos += (size_t)len;
	}

	/* Succeeded: stored block copied. */
	return 0;
}

/* Decodes literals and length-distance pairs until end-of-block (symbol 256). */
static int
decode_huffman_block(
	struct inf_bits *bs,
	const struct inf_tree *lit_tree,
	const struct inf_tree *dist_tree,
	size_t expected_size,
	struct zc_buf *out)
{
	static const uint16_t len_base[29] = {
		3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
		35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
	};
	static const unsigned char len_extra[29] = {
		0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
		3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
	};
	static const uint16_t dist_base[30] = {
		1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
		257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
		8193, 12289, 16385, 24577
	};
	static const unsigned char dist_extra[30] = {
		0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
		7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
	};
	unsigned sym;
	unsigned dsym;
	uint32_t extra;
	size_t match_len;
	size_t dist;
	size_t index;
	unsigned char byte;
	int status;

	/* Loops over symbols until end-of-block (256). */
	for (;;) {
		status = tree_decode(bs, lit_tree, &sym);
		if (status != 0)
			return -1;

		/* Literal byte. */
		if (sym < 256U) {
			if (out->length >= expected_size)
				return -1;
			zc_buf_putc(out, (int)sym);
			continue;
		}

		/* End of block. */
		if (sym == 256U)
			return 0;

		/* Length code 257..285 (286 and 287 are invalid). */
		if (sym > 285U)
			return -1;
		status = bits_read(bs, len_extra[sym - 257U], &extra);
		if (status != 0)
			return -1;
		match_len = (size_t)len_base[sym - 257U] + (size_t)extra;

		/* Distance code 0..29 (30 and 31 are invalid). */
		status = tree_decode(bs, dist_tree, &dsym);
		if (status != 0)
			return -1;
		if (dsym >= 30U)
			return -1;
		status = bits_read(bs, dist_extra[dsym], &extra);
		if (status != 0)
			return -1;
		dist = (size_t)dist_base[dsym] + (size_t)extra;

		/* Validates distance and remaining output capacity, then copies byte by byte (allows overlap). */
		if (dist == 0 || dist > out->length)
			return -1;
		if (match_len > expected_size - out->length)
			return -1;
		for (index = 0; index < match_len; index++) {
			byte = out->data[out->length - dist];
			zc_buf_putc(out, (int)byte);
		}
	}
}

/* Decodes a BTYPE=1 block using the RFC 1951 fixed Huffman tables. */
static int
decode_fixed(
	struct inf_bits *bs,
	size_t expected_size,
	struct zc_buf *out)
{
	unsigned char lit_lens[ZC_INF_FIXLCODES];
	unsigned char dist_lens[ZC_INF_MAXDCODES];
	struct inf_tree lit_tree;
	struct inf_tree dist_tree;
	unsigned sym;
	int status;

	/* Fixed literal/length code lengths per RFC 1951 section 3.2.6. */
	for (sym = 0; sym < 144U; sym++)
		lit_lens[sym] = 8;
	for (; sym < 256U; sym++)
		lit_lens[sym] = 9;
	for (; sym < 280U; sym++)
		lit_lens[sym] = 7;
	for (; sym < ZC_INF_FIXLCODES; sym++)
		lit_lens[sym] = 8;

	/* Fixed distance code lengths are all 5 bits. */
	for (sym = 0; sym < ZC_INF_MAXDCODES; sym++)
		dist_lens[sym] = 5;

	/* Builds both tables and decodes the block. */
	status = tree_build(&lit_tree, lit_lens, ZC_INF_FIXLCODES);
	if (status != 0)
		return -1;
	status = tree_build(&dist_tree, dist_lens, ZC_INF_MAXDCODES);
	if (status != 0)
		return -1;
	status = decode_huffman_block(bs, &lit_tree, &dist_tree, expected_size, out);
	if (status != 0)
		return -1;

	/* Succeeded: fixed Huffman block decoded. */
	return 0;
}

/* Decodes a BTYPE=2 block with dynamic Huffman tables. */
static int
decode_dynamic(
	struct inf_bits *bs,
	size_t expected_size,
	struct zc_buf *out)
{
	static const unsigned char order[19] = {
		16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
	};
	unsigned char cl_lens[19];
	unsigned char lengths[ZC_INF_MAXCODES];
	struct inf_tree cl_tree;
	struct inf_tree lit_tree;
	struct inf_tree dist_tree;
	uint32_t hlit;
	uint32_t hdist;
	uint32_t hclen;
	uint32_t extra;
	unsigned total;
	unsigned index;
	unsigned sym;
	unsigned repeat;
	unsigned char value;
	int status;

	/* Reads table counts: HLIT (257..286), HDIST (1..32), HCLEN (4..19). */
	status = bits_read(bs, 5U, &hlit);
	if (status != 0)
		return -1;
	status = bits_read(bs, 5U, &hdist);
	if (status != 0)
		return -1;
	status = bits_read(bs, 4U, &hclen);
	if (status != 0)
		return -1;
	hlit += 257U;
	hdist += 1U;
	hclen += 4U;
	if (hlit > ZC_INF_MAXLCODES || hdist > ZC_INF_MAXDCODES)
		return -1;

	/* Reads the code-length alphabet lengths in permuted order and builds its table. */
	memset(cl_lens, 0, sizeof(cl_lens));
	for (index = 0; index < hclen; index++) {
		status = bits_read(bs, 3U, &extra);
		if (status != 0)
			return -1;
		cl_lens[order[index]] = (unsigned char)extra;
	}
	status = tree_build(&cl_tree, cl_lens, 19U);
	if (status != 0)
		return -1;

	/* Decodes the combined literal/length and distance code lengths. */
	total = (unsigned)(hlit + hdist);
	index = 0;
	while (index < total) {
		status = tree_decode(bs, &cl_tree, &sym);
		if (status != 0)
			return -1;
		if (sym < 16U) {
			lengths[index] = (unsigned char)sym;
			index++;
			continue;
		}

		/* Repeat codes 16 (previous length), 17 (short zero run), 18 (long zero run). */
		if (sym == 16U) {
			if (index == 0)
				return -1;
			status = bits_read(bs, 2U, &extra);
			if (status != 0)
				return -1;
			value = lengths[index - 1U];
			repeat = 3U + (unsigned)extra;
		} else if (sym == 17U) {
			status = bits_read(bs, 3U, &extra);
			if (status != 0)
				return -1;
			value = 0;
			repeat = 3U + (unsigned)extra;
		} else {
			status = bits_read(bs, 7U, &extra);
			if (status != 0)
				return -1;
			value = 0;
			repeat = 11U + (unsigned)extra;
		}
		if (index + repeat > total)
			return -1;
		while (repeat > 0) {
			lengths[index] = value;
			index++;
			repeat--;
		}
	}

	/* End-of-block symbol (256) must have a non-zero code length. */
	if (lengths[256] == 0)
		return -1;

	/* Builds the literal/length and distance tables and decodes the block. */
	status = tree_build(&lit_tree, lengths, (unsigned)hlit);
	if (status != 0)
		return -1;
	status = tree_build(&dist_tree, lengths + hlit, (unsigned)hdist);
	if (status != 0)
		return -1;
	status = decode_huffman_block(bs, &lit_tree, &dist_tree, expected_size, out);
	if (status != 0)
		return -1;

	/* Succeeded: dynamic Huffman block decoded. */
	return 0;
}

/* Computes the Adler-32 checksum of data[0..length-1] (RFC 1950 section 9). */
static uint32_t
compute_adler32(
	const unsigned char *data,
	size_t length)
{
	uint32_t s1;
	uint32_t s2;
	size_t index;

	/* Accumulates both sums modulo 65521. */
	s1 = 1U;
	s2 = 0U;
	for (index = 0; index < length; index++) {
		s1 = (s1 + data[index]) % ZC_ADLER_MOD;
		s2 = (s2 + s1) % ZC_ADLER_MOD;
	}

	/* Packs s2 in the upper 16 bits and s1 in the lower 16 bits. */
	return (s2 << 16) | s1;
}
