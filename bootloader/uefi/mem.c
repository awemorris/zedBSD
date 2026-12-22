/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The block copy and fill that the loader's own C compiler calls.
 *
 * The compiler turns a structure's copy or clearing that is larger than it
 * expands in line into a call of memcpy or memset, and a freestanding loader
 * has no C library to provide them.  The loader built by LLVM expands those
 * in line and does not need this file.
 */

#include <stddef.h>
#include <stdint.h>

void *memset(void *pointer, int value, size_t size);
void *memcpy(void *destination, const void *source, size_t size);

/*
 * Clears bytes.
 *
 * The loop is written byte by byte, so the compiler has nothing here to turn
 * into a call of this same function.
 */
void *
memset(
	void *pointer,
	int value,
	size_t size)
{
	uint8_t *bytes;
	size_t index;

	/* Writes the value to every byte. */
	bytes = pointer;
	for (index = 0; index < size; index++)
		bytes[index] = (uint8_t)value;

	/* Succeeded: the start of the bytes, as the standard function reports. */
	return pointer;
}

/*
 * Copies bytes.
 *
 * The two blocks do not overlap, as the standard function requires.
 */
void *
memcpy(
	void *destination,
	const void *source,
	size_t size)
{
	uint8_t *to;
	const uint8_t *from;
	size_t index;

	/* Copies every byte in order. */
	to = destination;
	from = source;
	for (index = 0; index < size; index++)
		to[index] = from[index];

	/* Succeeded: the destination, as the standard function reports. */
	return destination;
}
