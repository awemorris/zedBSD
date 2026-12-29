/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis LSb bit reader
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
 * Bitpacking reader following Vorbis I specification section 2: bits are
 * consumed from the least-significant bit of each byte upward and packed
 * into the output integer from least-significant bit upward.
 */

#include "bits.h"

static int bits_has_enough(const struct strato_vorbis_bits *b, unsigned count);

/*
 * Initializes a bit reader over data of size bytes.
 */
void
strato_vorbis_bits_init(
	struct strato_vorbis_bits *b,
	const unsigned char *data,
	size_t size)
{
	/* Clears the cursor and records the input slice. */
	b->data = data;
	b->size = size;
	b->byte_pos = 0;
	b->bit_pos = 0;
	b->overrun = 0;

	/* Marks a NULL non-empty slice as already overrun. */
	if (data == NULL && size > 0)
		b->overrun = 1;
}

/*
 * Reads count bits (0 to 32) from LSb to MSb.
 */
uint32_t
strato_vorbis_bits_read(
	struct strato_vorbis_bits *b,
	unsigned count)
{
	uint32_t result;
	unsigned out_shift;
	unsigned avail_in_byte;
	unsigned take;
	unsigned chunk;
	int enough;

	/* Rejects reads after an earlier overrun. */
	if (b->overrun != 0)
		return 0;

	/* Rejects bit counts wider than 32 bits as an overrun. */
	if (count > 32U) {
		b->overrun = 1;
		return 0;
	}

	/* Returns zero immediately when zero bits are requested. */
	if (count == 0U)
		return 0;

	/* Checks that enough unread bits remain before advancing. */
	enough = bits_has_enough(b, count);
	if (enough == 0) {
		b->overrun = 1;
		return 0;
	}

	/* Packs bits across byte boundaries from LSb to MSb. */
	result = 0;
	out_shift = 0;
	while (count > 0U) {
		avail_in_byte = 8U - b->bit_pos;
		take = count;
		if (take > avail_in_byte)
			take = avail_in_byte;

		chunk = ((unsigned)b->data[b->byte_pos] >> b->bit_pos) & ((1U << take) - 1U);
		result |= (uint32_t)chunk << out_shift;

		out_shift += take;
		count -= take;
		b->bit_pos += take;
		if (b->bit_pos == 8U) {
			b->bit_pos = 0;
			b->byte_pos++;
		}
	}

	/* Succeeded: returns the unpacked bit field. */
	return result;
}

/*
 * Returns non-zero if a read has exceeded the buffer or bit limit.
 */
int
strato_vorbis_bits_overrun(
	const struct strato_vorbis_bits *b)
{
	/* Reports whether the reader has entered overrun state. */
	if (b->overrun != 0)
		return 1;

	/* Reports that the reader has not overrun. */
	return 0;
}

/*
 * Returns the number of unread bits remaining, or 0 after overrun.
 */
size_t
strato_vorbis_bits_left(
	const struct strato_vorbis_bits *b)
{
	size_t rem_bytes;

	/* Reports zero bits left once overrun has occurred. */
	if (b->overrun != 0)
		return 0;

	/* Guards against a cursor already at or past the end. */
	if (b->byte_pos >= b->size)
		return 0;

	rem_bytes = b->size - b->byte_pos;

	/* Avoids size_t overflow when computing remaining bits. */
	if (rem_bytes > (((size_t)-1) - 7U) / 8U)
		return (size_t)-1;

	/* Returns remaining whole bytes in bits minus bits already consumed. */
	return rem_bytes * 8U - (size_t)b->bit_pos;
}

/* Checks whether at least count bits remain without overflowing size_t. */
static int
bits_has_enough(
	const struct strato_vorbis_bits *b,
	unsigned count)
{
	size_t rem_bytes;
	unsigned rem_bits;

	/* Fails immediately when already at the end of the buffer. */
	if (b->byte_pos >= b->size)
		return 0;

	rem_bytes = b->size - b->byte_pos;

	/* Five or more whole bytes always cover any request up to 32 bits. */
	if (rem_bytes >= 5U)
		return 1;

	rem_bits = (unsigned)(rem_bytes * 8U) - b->bit_pos;

	/* Compares the exact remaining bits against the requested count. */
	if (rem_bits < count)
		return 0;

	/* Succeeded: enough bits remain in the buffer. */
	return 1;
}
