/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SHA-1 (FIPS 180-4 6.1): the 80 rounds over a schedule of 80 words, and the
 * padding of 5.1.1, which SHA-1 shares with SHA-256.
 */

#include <string.h>

#include "cryc-sha1.h"

/* Where the 64-bit length field starts in the last block (5.1.1). */
#define SHA1_LENGTH_OFFSET	56U

static uint32_t sha1_rotate_left(uint32_t value, unsigned int count);
static void sha1_compress(uint32_t state[5], const uint8_t *block);

/* Rotates a 32-bit word left by count bits (1 to 31). */
static uint32_t
sha1_rotate_left(
	uint32_t value,
	unsigned int count)
{
	return (value << count) | (value >> (32U - count));
}

/* Compresses one 64-byte block into the state (6.1.2). */
static void
sha1_compress(
	uint32_t state[5],
	const uint8_t *block)
{
	uint32_t words[80];
	uint32_t a, b, c, d, e, f, k, next;
	unsigned int index;

	/* The message schedule: 16 words of the block, then each the rotation of an exclusive or of four before it. */
	for (index = 0; index < 16U; index++)
		words[index] = cryc_load_be32(block + (index * 4U));
	for (index = 16U; index < 80U; index++)
		words[index] = sha1_rotate_left(words[index - 3U] ^ words[index - 8U] ^ words[index - 14U] ^ words[index - 16U], 1U);

	/* The 80 rounds, with the function and the constant of each quarter (4.1.1, 4.2.1). */
	a = state[0];
	b = state[1];
	c = state[2];
	d = state[3];
	e = state[4];
	for (index = 0; index < 80U; index++) {
		if (index < 20U) {
			f = (b & c) | (~b & d);
			k = 0x5a827999U;
		} else if (index < 40U) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1U;
		} else if (index < 60U) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8f1bbcdcU;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6U;
		}
		next = sha1_rotate_left(a, 5U) + f + e + k + words[index];
		e = d;
		d = c;
		c = sha1_rotate_left(b, 30U);
		b = a;
		a = next;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;

	/* The schedule holds what was hashed. */
	cryc_wipe(words, sizeof(words));
}

/* Starts a SHA-1 computation. */
void
cryc_sha1_init(
	struct cryc_sha1 *hash)
{
	memset(hash, 0, sizeof(*hash));
	hash->state[0] = 0x67452301U;
	hash->state[1] = 0xefcdab89U;
	hash->state[2] = 0x98badcfeU;
	hash->state[3] = 0x10325476U;
	hash->state[4] = 0xc3d2e1f0U;
}

/* Absorbs size bytes. */
void
cryc_sha1_update(
	struct cryc_sha1 *hash,
	const uint8_t *data,
	size_t size)
{
	size_t room;

	if (size == 0)
		return;
	hash->total += (uint64_t)size;

	/* Completes the block that was left part-filled. */
	if (hash->used != 0) {
		room = CRYC_SHA1_BLOCK - hash->used;
		if (size < room) {
			memcpy(hash->block + hash->used, data, size);
			hash->used += size;
			return;
		}
		memcpy(hash->block + hash->used, data, room);
		sha1_compress(hash->state, hash->block);
		hash->used = 0;
		data += room;
		size -= room;
	}

	/* Whole blocks straight from the data, and the rest kept. */
	while (size >= CRYC_SHA1_BLOCK) {
		sha1_compress(hash->state, data);
		data += CRYC_SHA1_BLOCK;
		size -= CRYC_SHA1_BLOCK;
	}
	if (size != 0) {
		memcpy(hash->block, data, size);
		hash->used = size;
	}
}

/* Pads, writes the digest and wipes the state. */
void
cryc_sha1_final(
	struct cryc_sha1 *hash,
	uint8_t *out)
{
	size_t used;
	size_t index;

	/* A damaged partial-block count is taken as an empty block. */
	used = hash->used;
	if (used >= CRYC_SHA1_BLOCK)
		used = 0;

	/* The one bit, then zeros up to the length field (in a block of its own when there is no room). */
	hash->block[used] = 0x80;
	used++;
	if (used > SHA1_LENGTH_OFFSET) {
		memset(hash->block + used, 0, CRYC_SHA1_BLOCK - used);
		sha1_compress(hash->state, hash->block);
		used = 0;
	}
	memset(hash->block + used, 0, SHA1_LENGTH_OFFSET - used);

	/* The length in bits, 64-bit big-endian, and the last block. */
	cryc_store_be64(hash->block + SHA1_LENGTH_OFFSET, hash->total << 3);
	sha1_compress(hash->state, hash->block);

	/* The digest: the five words of H(N), each big-endian. */
	for (index = 0; index < 5U; index++)
		cryc_store_be32(out + (index * 4U), hash->state[index]);
	cryc_wipe(hash, sizeof(*hash));
}
