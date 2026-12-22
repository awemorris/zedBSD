/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The block copy and fill the compiler calls for a large structure, for the
 * test application that runs on the host.  The count of the calls lets the
 * application know that its large copies really went through here.
 */

#include <stddef.h>

/* How many times memcpy and memset have been called. */
unsigned long efi_mem_calls;

void *memcpy(void *destination, const void *source, size_t count)
{
	unsigned char *to;
	const unsigned char *from;
	size_t i;

	/* Count the call, so that the application can tell it happened. */
	efi_mem_calls++;

	/* Copy the bytes from the lowest address up. */
	to = destination;
	from = source;
	for (i = 0; i < count; i++) {
		to[i] = from[i];
	}

	return destination;
}

void *memset(void *destination, int value, size_t count)
{
	unsigned char *to;
	size_t i;

	/* Count the call, as memcpy does. */
	efi_mem_calls++;

	/* Fill every byte with the low byte of the value. */
	to = destination;
	for (i = 0; i < count; i++) {
		to[i] = (unsigned char)value;
	}

	return destination;
}
