/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The IEEE 802.3 CRC-32, four bits at a time, as zlib's crc32() computes it.
 */

#include "mp1.h"

/*
 * The remainder of each four-bit value for the reflected polynomial
 * 0xEDB88320.  It is constant for the life of the program.
 */
static const uint32_t crc32_table[16] = {
	0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
	0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
	0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
	0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU
};

/*
 * Computes the CRC-32 of a byte range.
 *
 * The value of an empty range is zero.
 */
uint32_t
mp1_crc32(
	const void *data,
	size_t bytes)
{
	const uint8_t *byte;
	uint32_t crc;
	size_t index;

	/* Folds each byte in as two four-bit steps, low half first. */
	byte = data;
	crc = 0xFFFFFFFFU;
	for (index = 0; index < bytes; index++) {
		crc ^= byte[index];
		crc = crc32_table[crc & 15U] ^ (crc >> 4);
		crc = crc32_table[crc & 15U] ^ (crc >> 4);
	}

	/* The result is the complement of the running remainder. */
	return ~crc;
}
