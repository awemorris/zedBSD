/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * QuickXorHash 160-bit circular-XOR implementation (hash.h).
 *
 * Every 160-byte stride lands on identical bit positions, so long inputs are
 * XOR-folded per 160-byte lane before running the 11-bit shift schedule once.
 * Multi-byte integers are serialized explicitly byte-by-byte so the digest is
 * independent of host byte order.
 */

#include "userland/desktop/cloudsync/hash.h"

#include <string.h>

#define QUICKXOR_WIDTH_BYTES	20U
#define QUICKXOR_WIDTH_BITS	160U
#define QUICKXOR_LAST_BITS	32U
#define QUICKXOR_SHIFT_STEP	11U

/*
 * Standard RFC 4648 Base64 alphabet for formatting the 20-byte digest.
 */
static const char quickxor_b64[] =
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void quickxor_apply_bytes(struct cl_quickxor *hash, const uint8_t *data, size_t count, unsigned start_shift);
static void quickxor_store_le64(uint8_t *dst, uint64_t value, size_t byte_count);

/*
 * Initializes an incremental QuickXorHash state to zero.
 */
void
cl_quickxor_begin(
	struct cl_quickxor *hash)
{
	/* Clears all three cells, the starting bit shift, and the byte count. */
	if (hash == NULL)
		return;
	hash->cells[0] = 0ULL;
	hash->cells[1] = 0ULL;
	hash->cells[2] = 0ULL;
	hash->shift = 0U;
	hash->length = 0ULL;
}

/*
 * Mixes a byte span into the incremental QuickXorHash state.
 *
 * Folds 160-byte blocks together before applying the bit rotation so large
 * files need at most 160 bit-shift steps per call.
 */
void
cl_quickxor_add(
	struct cl_quickxor *hash,
	const void *bytes,
	size_t length)
{
	uint64_t acc[QUICKXOR_WIDTH_BYTES];
	uint64_t word;
	uint8_t folded[QUICKXOR_WIDTH_BITS];
	const uint8_t *cursor;
	size_t remaining;
	size_t index;

	/* Ignores empty updates or missing state safely. */
	if (hash == NULL || bytes == NULL || length == 0U)
		return;

	/* Applies short inputs directly without folding overhead. */
	cursor = (const uint8_t *)bytes;
	if (length < QUICKXOR_WIDTH_BITS) {
		quickxor_apply_bytes(hash, cursor, length, hash->shift);
		hash->shift = (hash->shift + QUICKXOR_SHIFT_STEP * (unsigned)length) % QUICKXOR_WIDTH_BITS;
		hash->length += (uint64_t)length;
		return;
	}

	/* Folds every complete 160-byte block into 20 lane-wise 64-bit accumulators. */
	memset(acc, 0, sizeof(acc));
	remaining = length;
	while (remaining >= QUICKXOR_WIDTH_BITS) {
		for (index = 0U; index < QUICKXOR_WIDTH_BYTES; index++) {
			memcpy(&word, cursor + index * 8U, 8U);
			acc[index] ^= word;
		}
		cursor += QUICKXOR_WIDTH_BITS;
		remaining -= QUICKXOR_WIDTH_BITS;
	}

	/* Merges the trailing partial block into the folded 160-byte lane buffer. */
	memcpy(folded, acc, sizeof(folded));
	for (index = 0U; index < remaining; index++)
		folded[index] ^= cursor[index];

	/* Applies all 160 folded bytes once and advances state by total length. */
	quickxor_apply_bytes(hash, folded, QUICKXOR_WIDTH_BITS, hash->shift);
	hash->shift = (hash->shift + QUICKXOR_SHIFT_STEP * (unsigned)(length % QUICKXOR_WIDTH_BITS)) % QUICKXOR_WIDTH_BITS;
	hash->length += (uint64_t)length;
}

/*
 * Finalizes the QuickXorHash digest with the little-endian byte length and
 * encodes the 20-byte result as 28 Base64 characters plus NUL.
 */
void
cl_quickxor_end(
	struct cl_quickxor *hash,
	char text[29])
{
	uint8_t digest[QUICKXOR_WIDTH_BYTES];
	uint64_t total;
	size_t index;
	size_t out_pos;
	unsigned group;

	/* Guards against a null output buffer. */
	if (text == NULL)
		return;
	if (hash == NULL) {
		text[0] = '\0';
		return;
	}

	/* Serializes the 160-bit ring in little-endian order with 32 bits in cell 2. */
	quickxor_store_le64(digest, hash->cells[0], 8U);
	quickxor_store_le64(digest + 8U, hash->cells[1], 8U);
	quickxor_store_le64(digest + 16U, hash->cells[2] & 0xffffffffULL, 4U);

	/* XORs the 64-bit little-endian input length into the last 8 digest bytes. */
	total = hash->length;
	for (index = 0U; index < 8U; index++) {
		digest[12U + index] ^= (uint8_t)(total & 0xffU);
		total >>= 8U;
	}

	/* Encodes six full 3-byte Base64 groups. */
	out_pos = 0U;
	for (index = 0U; index < 18U; index += 3U) {
		group = ((unsigned)digest[index] << 16U) |
			((unsigned)digest[index + 1U] << 8U) |
			(unsigned)digest[index + 2U];
		text[out_pos++] = quickxor_b64[(group >> 18U) & 0x3fU];
		text[out_pos++] = quickxor_b64[(group >> 12U) & 0x3fU];
		text[out_pos++] = quickxor_b64[(group >> 6U) & 0x3fU];
		text[out_pos++] = quickxor_b64[group & 0x3fU];
	}

	/* Encodes the final two bytes with one '=' padding character. */
	group = ((unsigned)digest[18] << 8U) | (unsigned)digest[19];
	text[out_pos++] = quickxor_b64[(group >> 10U) & 0x3fU];
	text[out_pos++] = quickxor_b64[(group >> 4U) & 0x3fU];
	text[out_pos++] = quickxor_b64[(group << 2U) & 0x3fU];
	text[out_pos++] = '=';
	text[out_pos] = '\0';
}

/* XORs up to 160 bytes into the circular 160-bit ring starting at start_shift. */
static void
quickxor_apply_bytes(
	struct cl_quickxor *hash,
	const uint8_t *data,
	size_t count,
	unsigned start_shift)
{
	unsigned cell;
	unsigned offset;
	unsigned cell_bits;
	unsigned next_cell;
	unsigned low;
	size_t index;
	uint8_t byte;

	/* Resolves the initial 64-bit or 32-bit cell and bit offset. */
	cell = start_shift / 64U;
	offset = start_shift % 64U;

	/* Shifts each byte into the ring and wraps across cell boundaries. */
	for (index = 0U; index < count; index++) {
		cell_bits = 64U;
		if (cell == 2U)
			cell_bits = QUICKXOR_LAST_BITS;
		byte = data[index];
		if (offset <= cell_bits - 8U) {
			hash->cells[cell] ^= ((uint64_t)byte << offset);
		} else {
			next_cell = cell + 1U;
			if (cell == 2U)
				next_cell = 0U;
			low = cell_bits - offset;
			hash->cells[cell] ^= ((uint64_t)byte << offset);
			hash->cells[next_cell] ^= ((uint64_t)byte >> low);
		}

		/* Keeps the upper 32 bits of the final 32-bit cell clear. */
		if (cell == 2U)
			hash->cells[2] &= 0xffffffffULL;

		/* Advances the ring position by 11 bits modulo 160. */
		offset += QUICKXOR_SHIFT_STEP;
		while (offset >= cell_bits) {
			offset -= cell_bits;
			if (cell == 2U)
				cell = 0U;
			else
				cell++;
			cell_bits = 64U;
			if (cell == 2U)
				cell_bits = QUICKXOR_LAST_BITS;
		}
	}
}

/* Writes the low byte_count bytes of value in little-endian byte order. */
static void
quickxor_store_le64(
	uint8_t *dst,
	uint64_t value,
	size_t byte_count)
{
	size_t index;

	/* Stores one byte per iteration independent of host endianness. */
	for (index = 0U; index < byte_count; index++) {
		dst[index] = (uint8_t)(value & 0xffU);
		value >>= 8U;
	}
}
