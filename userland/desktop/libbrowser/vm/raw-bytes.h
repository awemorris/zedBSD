/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bytes of WebAssembly's memory, which keeps the low byte of a number
 * first on every machine: what the loop of the code units (raw.c) and the
 * loop of their vector instructions (raw-vector.c) read and write it with.
 */

#ifndef KEILAND_BROWSER_VM_RAW_BYTES_H
#define KEILAND_BROWSER_VM_RAW_BYTES_H

#include <stdint.h>
#include <string.h>

/* Whether this machine keeps the low byte first (the compiler folds it). */
static __inline int
raw_little_endian(
	void)
{
	const uint16_t probe = 1U;

	/* The first byte of the number one. */
	return *(const unsigned char *)&probe;
}

/* The 16 bits at a place, little endian, which need not be aligned. */
static __inline uint16_t
raw_load_16(
	const unsigned char *place)
{
	uint16_t value;
	int little;

	/* The bytes, turned on a machine that keeps the high one first. */
	memcpy(&value, place, sizeof(value));
	little = raw_little_endian();
	if (!little)
		value = (uint16_t)((uint32_t)(value >> 8) | ((uint32_t)value << 8));
	return value;
}

/* The 32 bits at a place, little endian. */
static __inline uint32_t
raw_load_32(
	const unsigned char *place)
{
	uint32_t value;
	int little;

	/* The bytes, turned on a machine that keeps the high one first. */
	memcpy(&value, place, sizeof(value));
	little = raw_little_endian();
	if (!little)
		value = (value >> 24) | ((value >> 8) & 0xFF00U) | ((value << 8) & 0xFF0000U) | (value << 24);
	return value;
}

/* The 64 bits at a place, little endian. */
static __inline uint64_t
raw_load_64(
	const unsigned char *place)
{
	uint64_t low;
	uint64_t high;

	/* The two halves, the low one first. */
	low = raw_load_32(place);
	high = raw_load_32(place + 4);
	return low | (high << 32);
}

/* Puts 16 bits at a place, little endian. */
static __inline void
raw_store_16(
	unsigned char *place,
	uint16_t value)
{
	int little;

	/* Turned on a machine that keeps the high byte first. */
	little = raw_little_endian();
	if (!little)
		value = (uint16_t)((uint32_t)(value >> 8) | ((uint32_t)value << 8));
	memcpy(place, &value, sizeof(value));
}

/* Puts 32 bits at a place, little endian. */
static __inline void
raw_store_32(
	unsigned char *place,
	uint32_t value)
{
	int little;

	/* Turned on a machine that keeps the high byte first. */
	little = raw_little_endian();
	if (!little)
		value = (value >> 24) | ((value >> 8) & 0xFF00U) | ((value << 8) & 0xFF0000U) | (value << 24);
	memcpy(place, &value, sizeof(value));
}

/* Puts 64 bits at a place, little endian. */
static __inline void
raw_store_64(
	unsigned char *place,
	uint64_t value)
{
	/* The two halves, the low one first. */
	raw_store_32(place, (uint32_t)value);
	raw_store_32(place + 4, (uint32_t)(value >> 32));
}

#endif
