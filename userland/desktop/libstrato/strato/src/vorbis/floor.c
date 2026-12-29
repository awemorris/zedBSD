/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis floor configuration parser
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
 * Vorbis I specification sections 6 and 7 floor 0 and floor 1 setup header
 * parser and validator.
 */

#include "internal.h"

#include <string.h>

static int floor_read_type0(const struct strato_vorbis *v, struct strato_vorbis_bits *b, struct strato_vorbis_floor0 *f0);
static int floor_read_type1(const struct strato_vorbis *v, struct strato_vorbis_bits *b, struct strato_vorbis_floor1 *f1);

/*
 * Reads and validates one Vorbis I floor configuration from bit reader b.
 *
 * Returns 0 on success or a negative error code on malformed input.
 */
int
strato_vorbis_floor_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor *fl)
{
	uint32_t floor_type;
	int overrun;
	int rc;

	/* Rejects missing state or bit reader pointers. */
	if (v == NULL || b == NULL || fl == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Clears the output structure before reading. */
	memset(fl, 0, sizeof(*fl));

	/* Reads the 16-bit floor type selector from the setup bitstream. */
	floor_type = strato_vorbis_bits_read(b, 16U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Rejects floor types outside Vorbis I (0 and 1). */
	if (floor_type > 1U)
		return STRATO_VORBIS_ERR_CORRUPT;

	fl->type = (uint16_t)floor_type;

	/* Dispatches to the floor 0 or floor 1 configuration parser. */
	if (floor_type == 0U)
		rc = floor_read_type0(v, b, &fl->f0);
	else
		rc = floor_read_type1(v, b, &fl->f1);

	/* Clears partial fields if the type-specific read failed. */
	if (rc != 0) {
		strato_vorbis_floor_cleanup(fl);
		return rc;
	}

	/* Succeeded: floor configuration is loaded and validated. */
	return 0;
}

/*
 * Releases any resources owned by a floor configuration and clears its fields.
 */
void
strato_vorbis_floor_cleanup(
	struct strato_vorbis_floor *fl)
{
	/* Allows NULL to be cleaned up safely. */
	if (fl == NULL)
		return;

	/* Zeroes inline floor fields so stale metadata cannot be reused. */
	memset(fl, 0, sizeof(*fl));
}

/* Reads and validates a floor type 0 setup header per Vorbis I section 6.2.1. */
static int
floor_read_type0(
	const struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor0 *f0)
{
	uint32_t order;
	uint32_t rate;
	uint32_t bark_map_size;
	uint32_t amp_bits;
	uint32_t amp_offset;
	uint32_t num_books;
	uint32_t book;
	uint32_t i;
	int overrun;

	/* Reads the six fixed floor 0 configuration fields. */
	order = strato_vorbis_bits_read(b, 8U);
	rate = strato_vorbis_bits_read(b, 16U);
	bark_map_size = strato_vorbis_bits_read(b, 16U);
	amp_bits = strato_vorbis_bits_read(b, 6U);
	amp_offset = strato_vorbis_bits_read(b, 8U);
	num_books = strato_vorbis_bits_read(b, 4U) + 1U;
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Rejects amplitude bit widths wider than 32 bits for the bit reader. */
	if (amp_bits > 32U)
		return STRATO_VORBIS_ERR_CORRUPT;

	f0->order = (uint8_t)order;
	f0->rate = (uint16_t)rate;
	f0->bark_map_size = (uint16_t)bark_map_size;
	f0->amplitude_bits = (uint8_t)amp_bits;
	f0->amplitude_offset = (uint8_t)amp_offset;
	f0->number_of_books = (uint8_t)num_books;

	/* Reads and bounds-checks every codebook index in floor0_book_list. */
	for (i = 0U; i < num_books; i++) {
		book = strato_vorbis_bits_read(b, 8U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		if (book >= (uint32_t)v->codebook_count)
			return STRATO_VORBIS_ERR_CORRUPT;

		f0->book_list[i] = (uint8_t)book;
	}

	/* Succeeded: floor 0 header parameters are valid. */
	return 0;
}

/* Reads and validates a floor type 1 setup header per Vorbis I section 7.2.2. */
static int
floor_read_type1(
	const struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor1 *f1)
{
	uint32_t partitions;
	int max_class;
	uint32_t cls;
	uint32_t dim;
	uint32_t subclasses;
	uint32_t masterbook;
	uint32_t sub_count;
	uint32_t raw_book;
	uint32_t multiplier;
	uint32_t rangebits;
	uint32_t values;
	uint32_t x_val;
	uint32_t i;
	uint32_t j;
	int overrun;

	/* Reads the partition count (0..31). */
	partitions = strato_vorbis_bits_read(b, 5U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	f1->partitions = (uint8_t)partitions;
	max_class = -1;

	/* Reads the partition class indices and finds the highest class used. */
	for (i = 0U; i < partitions; i++) {
		cls = strato_vorbis_bits_read(b, 4U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		f1->partition_class_list[i] = (uint8_t)cls;
		if ((int)cls > max_class)
			max_class = (int)cls;
	}

	/* Reads each partition class definition from 0 up to maximum_class. */
	f1->class_count = (uint8_t)(max_class + 1);
	for (i = 0U; (int)i <= max_class; i++) {
		dim = strato_vorbis_bits_read(b, 3U) + 1U;
		subclasses = strato_vorbis_bits_read(b, 2U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		f1->class_dimensions[i] = (uint8_t)dim;
		f1->class_subclasses[i] = (uint8_t)subclasses;

		/* Reads and validates the master codebook when subclasses are present. */
		if (subclasses != 0U) {
			masterbook = strato_vorbis_bits_read(b, 8U);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (masterbook >= (uint32_t)v->codebook_count)
				return STRATO_VORBIS_ERR_CORRUPT;

			f1->class_masterbooks[i] = (uint8_t)masterbook;
		}

		/* Reads and validates all 2^subclasses subclass codebook indices. */
		sub_count = 1U << subclasses;
		for (j = 0U; j < sub_count; j++) {
			raw_book = strato_vorbis_bits_read(b, 8U);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (raw_book == 0U) {
				f1->subclass_books[i][j] = -1;
			} else {
				if (raw_book - 1U >= (uint32_t)v->codebook_count)
					return STRATO_VORBIS_ERR_CORRUPT;

				f1->subclass_books[i][j] = (int16_t)(raw_book - 1U);
			}
		}
	}

	/* Reads amplitude multiplier and X coordinate bit width. */
	multiplier = strato_vorbis_bits_read(b, 2U) + 1U;
	rangebits = strato_vorbis_bits_read(b, 4U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	f1->multiplier = (uint8_t)multiplier;
	f1->rangebits = (uint8_t)rangebits;

	/* Initializes the fixed endpoint coordinates 0 and 2^rangebits. */
	f1->x_list[0] = 0U;
	f1->x_list[1] = (uint16_t)(1U << rangebits);
	values = 2U;

	/* Reads per-partition X coordinates while enforcing the 65-value ceiling. */
	for (i = 0U; i < partitions; i++) {
		cls = (uint32_t)f1->partition_class_list[i];
		dim = (uint32_t)f1->class_dimensions[cls];
		for (j = 0U; j < dim; j++) {
			if (values >= STRATO_VORBIS_FLOOR1_MAX_VALUES)
				return STRATO_VORBIS_ERR_CORRUPT;

			x_val = strato_vorbis_bits_read(b, rangebits);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			f1->x_list[values] = (uint16_t)x_val;
			values++;
		}
	}

	f1->values = (uint8_t)values;

	/* Rejects duplicate X coordinates per Vorbis I section 7.2.2. */
	for (i = 0U; i < values; i++) {
		for (j = i + 1U; j < values; j++) {
			if (f1->x_list[i] == f1->x_list[j])
				return STRATO_VORBIS_ERR_CORRUPT;
		}
	}

	/* Succeeded: floor 1 header parameters and unique X list are valid. */
	return 0;
}
