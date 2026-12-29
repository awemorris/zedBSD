/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis residue parser and decoder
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
 * Vorbis I specification section 8 residue 0, 1, and 2 setup header parser
 * and packet decoder.
 */

#include "internal.h"

#include <string.h>

static int residue_pow_le(uint32_t base, uint32_t exp, uint32_t limit);
static int residue_ensure_scratch(struct strato_vorbis *v, size_t min_samples);
static int residue_decode_part(struct strato_vorbis *v, const struct strato_vorbis_residue *r, struct strato_vorbis_bits *b, float **vec, const int *dnd, unsigned ch_bundle, uint32_t actual_size, uint32_t limit_begin, uint32_t partitions_to_read);

/*
 * Reads and validates one Vorbis I residue configuration from bit reader b.
 *
 * Returns 0 on success or a negative error code on malformed input.
 */
int
strato_vorbis_residue_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_residue *r)
{
	uint32_t rtype;
	uint32_t begin;
	uint32_t end;
	uint32_t partition_size;
	uint32_t classifications;
	uint32_t classbook;
	uint32_t low_bits;
	uint32_t bitflag;
	uint32_t high_bits;
	uint32_t book;
	uint32_t i;
	uint32_t j;
	const struct strato_vorbis_codebook *cb;
	int fits;
	int overrun;

	/* Rejects missing state or bit reader pointers. */
	if (v == NULL || b == NULL || r == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Clears the output residue configuration before reading. */
	memset(r, 0, sizeof(*r));

	/* Reads and validates the 16-bit residue type (0, 1, or 2). */
	rtype = strato_vorbis_bits_read(b, 16U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || rtype > 2U)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Reads residue range, partition size, classification count, and classbook. */
	begin = strato_vorbis_bits_read(b, 24U);
	end = strato_vorbis_bits_read(b, 24U);
	partition_size = strato_vorbis_bits_read(b, 24U) + 1U;
	classifications = strato_vorbis_bits_read(b, 6U) + 1U;
	classbook = strato_vorbis_bits_read(b, 8U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Validates classbook index, positive dimensions, and codebook capacity. */
	if (classbook >= (uint32_t)v->codebook_count)
		return STRATO_VORBIS_ERR_CORRUPT;

	cb = &v->codebooks[classbook];
	if (cb->dimensions == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	fits = residue_pow_le(classifications, cb->dimensions, cb->entries);
	if (fits == 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	r->type = (uint16_t)rtype;
	r->begin = begin;
	r->end = end;
	r->partition_size = partition_size;
	r->classifications = (uint8_t)classifications;
	r->classbook = (uint8_t)classbook;

	/* Reads the 8-bit cascade pass mask for each classification. */
	for (i = 0U; i < classifications; i++) {
		low_bits = strato_vorbis_bits_read(b, 3U);
		bitflag = strato_vorbis_bits_read(b, 1U);
		if (bitflag != 0U)
			high_bits = strato_vorbis_bits_read(b, 5U);
		else
			high_bits = 0U;

		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		r->cascade[i] = (uint8_t)((high_bits << 3U) | low_bits);
	}

	/* Reads and validates the VQ codebook index for every enabled pass bit. */
	for (i = 0U; i < classifications; i++) {
		for (j = 0U; j < 8U; j++) {
			r->books[i][j] = -1;
			if ((r->cascade[i] & (1U << j)) == 0U)
				continue;

			book = strato_vorbis_bits_read(b, 8U);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (book >= (uint32_t)v->codebook_count)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (v->codebooks[book].lookup_type == 0U ||
			    v->codebooks[book].dimensions == 0U)
				return STRATO_VORBIS_ERR_CORRUPT;

			r->books[i][j] = (int16_t)book;
		}
	}

	/* Succeeded: residue configuration is loaded and validated. */
	return 0;
}

/*
 * Releases any resources owned by a residue configuration and clears its fields.
 */
void
strato_vorbis_residue_cleanup(
	struct strato_vorbis_residue *r)
{
	/* Allows NULL to be cleaned up safely. */
	if (r == NULL)
		return;

	/* Zeroes inline fields so stale indices cannot be reused. */
	memset(r, 0, sizeof(*r));
}

/*
 * Decodes residue vectors for ch channels at the given blocksize into out.
 *
 * Returns 0 on success (including nominal end-of-packet truncation) or a
 * negative error code on invalid configuration or state.
 */
int
strato_vorbis_residue_decode(
	struct strato_vorbis *v,
	const struct strato_vorbis_residue *r,
	struct strato_vorbis_bits *b,
	float **out,
	const int *do_not_decode,
	unsigned ch,
	unsigned blocksize)
{
	uint32_t half_n;
	uint32_t actual_size;
	uint32_t limit_begin;
	uint32_t limit_end;
	uint32_t n_to_read;
	uint32_t partitions_to_read;
	unsigned c;
	uint32_t idx;
	int any_decode;
	int dnd_single;
	float *vec_single;
	int rc;

	/* Validates stream state, residue config, channel count, and blocksize. */
	if (v == NULL || r == NULL || b == NULL || out == NULL || do_not_decode == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (ch == 0U || blocksize < STRATO_VORBIS_MIN_BLOCKSIZE || (blocksize & 1U) != 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (r->type > 2U || (uint32_t)r->classbook >= (uint32_t)v->codebook_count)
		return STRATO_VORBIS_ERR_CORRUPT;

	half_n = blocksize / 2U;

	/* Zeroes all output channel vectors before decoding active partitions. */
	for (c = 0U; c < ch; c++) {
		if (out[c] == NULL)
			return STRATO_VORBIS_ERR_CORRUPT;

		memset(out[c], 0, (size_t)half_n * sizeof(float));
	}

	/* Format 2 skips decoding only when every channel is marked do-not-decode. */
	if (r->type == 2U) {
		any_decode = 0;
		for (c = 0U; c < ch; c++) {
			if (do_not_decode[c] == 0) {
				any_decode = 1;
				break;
			}
		}

		if (any_decode == 0)
			return 0;

		if (half_n > ((uint32_t)-1) / ch)
			return STRATO_VORBIS_ERR_CORRUPT;

		actual_size = half_n * ch;
	} else {
		actual_size = half_n;
	}

	/* Clamps residue_begin and residue_end to the packet's actual vector size. */
	limit_begin = r->begin < actual_size ? r->begin : actual_size;
	limit_end = r->end < actual_size ? r->end : actual_size;
	if (limit_end <= limit_begin)
		return 0;

	n_to_read = limit_end - limit_begin;
	if (r->partition_size == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	partitions_to_read = n_to_read / r->partition_size;
	if (partitions_to_read == 0U)
		return 0;

	/* Ensures per-stream scratch storage covers the required vector size. */
	rc = residue_ensure_scratch(v, (size_t)actual_size);
	if (rc != 0)
		return rc;

	/* Decodes format 0/1 directly into out, or format 2 via interleaved scratch. */
	if (r->type == 2U) {
		memset(v->residue_temp_buf, 0, (size_t)actual_size * sizeof(float));
		vec_single = v->residue_temp_buf;
		dnd_single = 0;
		rc = residue_decode_part(v,
					 r,
					 b,
					 &vec_single,
					 &dnd_single,
					 1U,
					 actual_size,
					 limit_begin,
					 partitions_to_read);
		if (rc < 0)
			return rc;

		/* Deinterleaves decoded format 2 samples into per-channel output vectors. */
		for (idx = 0U; idx < half_n; idx++) {
			for (c = 0U; c < ch; c++)
				out[c][idx] = v->residue_temp_buf[idx * ch + c];
		}

		/* Succeeded: format 2 residue vectors decoded and deinterleaved. */
		return 0;
	}

	rc = residue_decode_part(v,
				 r,
				 b,
				 out,
				 do_not_decode,
				 ch,
				 actual_size,
				 limit_begin,
				 partitions_to_read);
	if (rc < 0)
		return rc;

	/* Succeeded: format 0 or 1 residue vectors decoded. */
	return 0;
}

/* Returns non-zero if base^exp <= limit without integer overflow. */
static int
residue_pow_le(
	uint32_t base,
	uint32_t exp,
	uint32_t limit)
{
	uint32_t acc;
	uint32_t i;

	/* Zero or one raised to any power never exceeds limit >= 1. */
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

	/* Succeeded: base^exp does not exceed limit. */
	return 1;
}

/* Allocates once or verifies capacity of the per-stream residue scratch buffers. */
static int
residue_ensure_scratch(
	struct strato_vorbis *v,
	size_t min_samples)
{
	size_t cap;

	/* Reuses existing buffers when their capacity already covers min_samples. */
	if (v->residue_class_buf != NULL && v->residue_temp_buf != NULL) {
		if (min_samples <= v->residue_scratch_cap)
			return 0;

		return STRATO_VORBIS_ERR_CORRUPT;
	}

	/* Picks at least STRATO_VORBIS_MAX_BLOCKSIZE so standard 2ch streams fit once. */
	cap = STRATO_VORBIS_MAX_BLOCKSIZE;
	if (min_samples > cap)
		cap = min_samples;

	/* Allocates the partition classification byte array within the 8 MiB limit. */
	v->residue_class_buf = strato_vorbis_alloc(v, cap, sizeof(uint8_t));
	if (v->residue_class_buf == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Allocates the float scratch vector used by format 0 and format 2. */
	v->residue_temp_buf = strato_vorbis_alloc(v, cap, sizeof(float));
	if (v->residue_temp_buf == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	v->residue_scratch_cap = cap;

	/* Succeeded: scratch buffers are ready for residue packet decoding. */
	return 0;
}

/* Decodes partitioned VQ passes for format 0 or format 1 across ch_bundle vectors. */
static int
residue_decode_part(
	struct strato_vorbis *v,
	const struct strato_vorbis_residue *r,
	struct strato_vorbis_bits *b,
	float **vec,
	const int *dnd,
	unsigned ch_bundle,
	uint32_t actual_size,
	uint32_t limit_begin,
	uint32_t partitions_to_read)
{
	const struct strato_vorbis_codebook *classbook;
	const struct strato_vorbis_codebook *vqbook;
	uint32_t classwords;
	unsigned pass;
	uint32_t partition_count;
	unsigned j;
	long sym;
	uint32_t temp;
	uint32_t cw_idx;
	uint32_t i;
	uint32_t cls_idx;
	int16_t book_idx;
	uint32_t offset;
	uint32_t step;
	uint32_t k;
	uint32_t dim_i;
	uint32_t pos;
	int overrun;
	int rc;

	classbook = &v->codebooks[r->classbook];
	classwords = classbook->dimensions;
	if (classwords == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Checks that the classification matrix fits within the preallocated scratch. */
	if ((size_t)ch_bundle > v->residue_scratch_cap / (size_t)partitions_to_read)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Iterates over all 8 possible cascaded VQ passes. */
	for (pass = 0U; pass < 8U; pass++) {
		partition_count = 0U;
		while (partition_count < partitions_to_read) {
			/* Pass 0 reads classification codewords for the next classwords group. */
			if (pass == 0U) {
				for (j = 0U; j < ch_bundle; j++) {
					if (dnd[j] != 0)
						continue;

					sym = strato_codebook_scalar(classbook, b);
					if (sym < 0) {
						overrun = strato_vorbis_bits_overrun(b);
						if (overrun != 0)
							return 0;

						return STRATO_VORBIS_ERR_CORRUPT;
					}

					temp = (uint32_t)sym;
					for (cw_idx = classwords; cw_idx > 0U; cw_idx--) {
						i = cw_idx - 1U;
						if (partition_count + i < partitions_to_read) {
							v->residue_class_buf[(size_t)j * (size_t)partitions_to_read +
									     (size_t)(partition_count + i)] =
								(uint8_t)(temp % (uint32_t)r->classifications);
						}

						temp /= (uint32_t)r->classifications;
					}
				}
			}

			/* Decodes up to classwords partitions for each non-skipped channel. */
			for (i = 0U; i < classwords && partition_count < partitions_to_read; i++, partition_count++) {
				for (j = 0U; j < ch_bundle; j++) {
					if (dnd[j] != 0)
						continue;

					cls_idx = (uint32_t)v->residue_class_buf[(size_t)j * (size_t)partitions_to_read +
										 (size_t)partition_count];
					if (cls_idx >= (uint32_t)r->classifications)
						return STRATO_VORBIS_ERR_CORRUPT;

					book_idx = r->books[cls_idx][pass];
					if (book_idx < 0)
						continue;

					if ((uint32_t)book_idx >= (uint32_t)v->codebook_count)
						return STRATO_VORBIS_ERR_CORRUPT;

					vqbook = &v->codebooks[book_idx];
					if (vqbook->dimensions == 0U ||
					    (r->partition_size % vqbook->dimensions) != 0U)
						return STRATO_VORBIS_ERR_CORRUPT;

					offset = limit_begin + partition_count * r->partition_size;
					if (r->type == 0U) {
						step = r->partition_size / vqbook->dimensions;
						for (k = 0U; k < step; k++) {
							rc = strato_codebook_vector(vqbook,
										    b,
										    v->residue_temp_buf,
										    0);
							if (rc < 0) {
								overrun = strato_vorbis_bits_overrun(b);
								if (overrun != 0)
									return 0;

								return STRATO_VORBIS_ERR_CORRUPT;
							}

							for (dim_i = 0U; dim_i < vqbook->dimensions; dim_i++) {
								pos = offset + k + dim_i * step;
								if (pos < actual_size)
									vec[j][pos] += v->residue_temp_buf[dim_i];
							}
						}
					} else {
						for (k = 0U; k < r->partition_size; k += vqbook->dimensions) {
							if (offset + k + vqbook->dimensions > actual_size)
								return STRATO_VORBIS_ERR_CORRUPT;

							rc = strato_codebook_vector(vqbook,
										    b,
										    &vec[j][offset + k],
										    1);
							if (rc < 0) {
								overrun = strato_vorbis_bits_overrun(b);
								if (overrun != 0)
									return 0;

								return STRATO_VORBIS_ERR_CORRUPT;
							}
						}
					}
				}
			}
		}
	}

	/* Succeeded: all 8 residue passes completed. */
	return 0;
}
