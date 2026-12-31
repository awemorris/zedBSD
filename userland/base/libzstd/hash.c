/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * XXH64 with seed 0, the checksum of a Zstandard frame's content, taken as
 * the output is made (the algorithm as the xxHash specification states it).
 */

#include <string.h>

#include "zstd-private.h"

/* The algorithm's five primes. */
#define PRIME_1		UINT64_C(11400714785074694791)
#define PRIME_2		UINT64_C(14029467366897019727)
#define PRIME_3		UINT64_C(1609587929392839161)
#define PRIME_4		UINT64_C(9650029242287828579)
#define PRIME_5		UINT64_C(2870177450012600261)

/* The bytes the four lanes take in one turn. */
#define STRIPE		32U

static uint64_t hash_rotate(uint64_t value, unsigned bits);
static uint64_t hash_round(uint64_t lane, uint64_t word);
static uint64_t hash_word(const unsigned char *bytes, unsigned count);
static void hash_stripe(struct zstd_hash *hash, const unsigned char *bytes);

/*
 * Starts a checksum with the seed 0.
 */
void
zstd_hash_start(
	struct zstd_hash *hash)
{
	/* The four lanes as the seed leaves them. */
	hash->lane[0] = PRIME_1 + PRIME_2;
	hash->lane[1] = PRIME_2;
	hash->lane[2] = 0;
	hash->lane[3] = (uint64_t)0 - PRIME_1;

	/* Nothing is taken yet. */
	hash->total = 0;
	hash->held = 0;
}

/*
 * Takes more bytes of the content into a checksum.
 */
void
zstd_hash_add(
	struct zstd_hash *hash,
	const unsigned char *bytes,
	size_t length)
{
	size_t used;
	size_t wanted;

	/* An empty piece changes nothing, and may have no address. */
	if (length == 0)
		return;

	/* Counts the piece into the whole length. */
	hash->total += length;
	used = 0;

	/* Fills the stripe an earlier piece left short. */
	if (hash->held != 0) {
		wanted = STRIPE - hash->held;
		if (wanted > length)
			wanted = length;
		memcpy(hash->rest + hash->held, bytes, wanted);
		hash->held += (unsigned)wanted;
		used = wanted;

		/* A still short stripe waits for more. */
		if (hash->held < STRIPE)
			return;

		hash_stripe(hash, hash->rest);
		hash->held = 0;
	}

	/* Takes the whole stripes straight from the piece. */
	while (length - used >= STRIPE) {
		hash_stripe(hash, bytes + used);
		used += STRIPE;
	}

	/* Keeps the tail for the next piece or the end. */
	if (length - used != 0) {
		memcpy(hash->rest, bytes + used, length - used);
		hash->held = (unsigned)(length - used);
	}
}

/*
 * Reports the checksum of everything taken so far; the state is not changed.
 */
uint64_t
zstd_hash_end(
	const struct zstd_hash *hash)
{
	uint64_t value;
	uint64_t word;
	unsigned at;
	unsigned lane;

	/* Joins the lanes, or starts from the short content's value. */
	if (hash->total >= STRIPE) {
		value = hash_rotate(hash->lane[0], 1U);
		value += hash_rotate(hash->lane[1], 7U);
		value += hash_rotate(hash->lane[2], 12U);
		value += hash_rotate(hash->lane[3], 18U);

		/* Folds each lane in once more. */
		for (lane = 0; lane < 4U; lane++) {
			word = hash_round(0, hash->lane[lane]);
			value = (value ^ word) * PRIME_1 + PRIME_4;
		}
	} else {
		value = PRIME_5;
	}

	/* The length is part of the checksum. */
	value += hash->total;

	/* Takes the tail 8 bytes at a time. */
	at = 0;
	while (hash->held - at >= 8U) {
		word = hash_word(hash->rest + at, 8U);
		word = hash_round(0, word);
		value = hash_rotate(value ^ word, 27U) * PRIME_1 + PRIME_4;
		at += 8U;
	}

	/* Then 4 bytes if they are left. */
	if (hash->held - at >= 4U) {
		word = hash_word(hash->rest + at, 4U);
		value = hash_rotate(value ^ (word * PRIME_1), 23U) * PRIME_2 + PRIME_3;
		at += 4U;
	}

	/* Then byte by byte. */
	while (at < hash->held) {
		word = hash->rest[at];
		value = hash_rotate(value ^ (word * PRIME_5), 11U) * PRIME_1;
		at++;
	}

	/* Mixes the high bits into the low ones. */
	value ^= value >> 33;
	value *= PRIME_2;
	value ^= value >> 29;
	value *= PRIME_3;
	value ^= value >> 32;

	/* Succeeded: the checksum. */
	return value;
}

/* Rotates a 64-bit value left by 1 to 63 bits. */
static uint64_t
hash_rotate(
	uint64_t value,
	unsigned bits)
{
	/* Succeeded: the bits that leave the top come back at the bottom. */
	return (value << bits) | (value >> (64U - bits));
}

/* Mixes one word into a lane. */
static uint64_t
hash_round(
	uint64_t lane,
	uint64_t word)
{
	uint64_t mixed;

	/* Adds the word and spreads it over the lane. */
	lane += word * PRIME_2;
	mixed = hash_rotate(lane, 31U);

	/* Succeeded: the lane's next value. */
	return mixed * PRIME_1;
}

/* Reads a little-endian word of 4 or 8 bytes. */
static uint64_t
hash_word(
	const unsigned char *bytes,
	unsigned count)
{
	uint64_t word;
	unsigned at;

	/* Puts the bytes in from the highest down. */
	word = 0;
	for (at = count; at > 0; at--)
		word = (word << 8) | bytes[at - 1U];

	/* Succeeded: the word. */
	return word;
}

/* Mixes one stripe of 32 bytes into the four lanes. */
static void
hash_stripe(
	struct zstd_hash *hash,
	const unsigned char *bytes)
{
	uint64_t word;
	unsigned lane;

	/* Gives each lane its 8 bytes. */
	for (lane = 0; lane < 4U; lane++) {
		word = hash_word(bytes + lane * 8U, 8U);
		hash->lane[lane] = hash_round(hash->lane[lane], word);
	}
}
