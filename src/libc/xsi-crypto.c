/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * XSI DES bit-array compatibility and byte swapping.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "des-internal.h"

/*
 * The 16 round keys made by the last setkey call.
 *
 * They are shared by every later encrypt call and are zero until setkey runs.
 */
static unsigned char subkeys[16][48];

/*
 * Sets the key that encrypt uses.
 *
 * The 64 bytes of key are bits: a byte that is not zero is a one.
 */
void
setkey(
	const char key[64])
{
	unsigned char bits[64];
	unsigned index;

	/* Reads the key as an array of bits. */
	for (index = 0; index < 64; index++)
		bits[index] = key[index] != 0;

	/* Makes the round keys. */
	__libc_des_schedule(bits, subkeys);

	/* Leaves no key material behind. */
	memset(bits, 0, sizeof(bits));
}

/*
 * Enciphers or deciphers a block of 64 bits, one in each byte, in place.
 *
 * A direction of zero enciphers; anything else deciphers.
 */
void
encrypt(
	char block[64],
	int direction)
{
	unsigned char bits[64];
	unsigned index;

	/* Reads the block as an array of bits. */
	for (index = 0; index < 64; index++)
		bits[index] = block[index] != 0;

	/* Runs the algorithm with the standard expansion table. */
	__libc_des_crypt_block(bits, subkeys, __libc_des_expansion, direction != 0);

	/* Stores the result as an array of bits. */
	for (index = 0; index < 64; index++)
		block[index] = (char)bits[index];

	/* Leaves no data behind. */
	memset(bits, 0, sizeof(bits));
}

void
swab(const void *source, void *destination, ssize_t count)
{
	const unsigned char *from = source;
	unsigned char *to = destination;
	ssize_t index;
	for (index = 0; index + 1 < count; index += 2) {
		to[index] = from[index + 1];
		to[index + 1] = from[index];
	}
}
