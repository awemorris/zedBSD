/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SHA-256 for the kernel.
 *
 * Declared in kern/sha256.h.  The hash is the one of FIPS 180-4: a message is
 * padded to a whole number of 64-byte blocks, and each block is folded into
 * eight 32-bit words of state by 64 rounds.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <kern/sha256.h>

/*
 * The most bytes one hash may take: its length in bits must fit in 64 bits,
 * so the byte count may not pass 2^61 - 1.
 */
#define SHA256_LENGTH_MAX 0x1fffffffffffffffULL

/* The number of rounds, and so of round constants, in one block. */
#define SHA256_ROUNDS 64U

/* The offset in the last block where the 64-bit bit length is stored. */
#define SHA256_LENGTH_OFFSET 56U

/*
 * The round constants: the first 32 bits of the fractional parts of the cube
 * roots of the first 64 primes.
 *
 * Values referenced: FIPS 180-4 section 4.2.2 (SHA-224 and SHA-256 constants).
 */
static const uint32_t sha256_round_constants[SHA256_ROUNDS] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/*
 * The initial state of a hash: the first 32 bits of the fractional parts of
 * the square roots of the first eight primes.
 *
 * Values referenced: FIPS 180-4 section 5.3.3 (SHA-256 initial hash value).
 */
static const uint32_t sha256_initial_state[8] = {
	0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
	0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
};

static uint32_t sha256_rotate_right(uint32_t value, unsigned int count);
static uint32_t sha256_load_be32(const uint8_t *bytes);
static void sha256_store_be32(uint8_t *bytes, uint32_t value);
static void sha256_compress(uint32_t state[8], const uint8_t *block);
static void sha256_clear(void *memory, size_t length);

/*
 * Starts a hash.
 *
 * The state is the FIPS 180-4 initial value and no bytes have been fed.
 */
void
kern_sha256_init(
	struct kern_sha256_context *context)
{
	unsigned int index;

	/* Ignores a missing context. */
	if (context == NULL)
		return;

	/* Loads the initial state. */
	for (index = 0; index < 8; index++)
		context->state[index] = sha256_initial_state[index];

	/* Starts with an empty partial block. */
	context->length = 0;
	context->used = 0;
	for (index = 0; index < KERN_SHA256_BLOCK_SIZE; index++)
		context->block[index] = 0;
}

/*
 * Feeds bytes into a hash.
 *
 * Whole blocks are compressed as they complete; the rest waits in the
 * context.  A call that would pass the length limit changes nothing.
 */
int
kern_sha256_update(
	struct kern_sha256_context *context,
	const void *bytes,
	size_t length)
{
	const uint8_t *input;
	uint64_t room;
	size_t take;

	/* Refuses a missing context. */
	if (context == NULL)
		return EINVAL;

	/* Refuses a missing buffer that is supposed to hold bytes. */
	if (bytes == NULL && length != 0)
		return EINVAL;

	/* Refuses bytes that would take the total past the limit. */
	room = SHA256_LENGTH_MAX - context->length;
	if ((uint64_t)length > room)
		return EOVERFLOW;

	/* Counts the bytes now, so the loop below may consume the input. */
	context->length += (uint64_t)length;
	input = (const uint8_t *)bytes;

	/* Folds every complete block into the state and keeps the rest. */
	while (length != 0) {
		/* Compresses a whole block straight from the input when no bytes wait. */
		if (context->used == 0 && length >= KERN_SHA256_BLOCK_SIZE) {
			sha256_compress(context->state, input);
			input += KERN_SHA256_BLOCK_SIZE;
			length -= KERN_SHA256_BLOCK_SIZE;
			continue;
		}

		/* Tops up the partial block with as much input as fits. */
		take = KERN_SHA256_BLOCK_SIZE - context->used;
		if (take > length)
			take = length;
		while (take != 0) {
			context->block[context->used] = *input;
			context->used++;
			input++;
			length--;
			take--;
		}

		/* Compresses the partial block once it is full. */
		if (context->used == KERN_SHA256_BLOCK_SIZE) {
			sha256_compress(context->state, context->block);
			context->used = 0;
		}
	}

	/* Succeeded: the bytes are part of the hash. */
	return 0;
}

/*
 * Finishes a hash and writes the digest.
 *
 * The message is padded with a one bit, zeros and its length in bits; the
 * context is wiped afterwards so no partial message stays behind.
 */
int
kern_sha256_final(
	struct kern_sha256_context *context,
	uint8_t digest[KERN_SHA256_DIGEST_SIZE])
{
	uint64_t bit_length;
	unsigned int index;

	/* Refuses a missing context or digest buffer. */
	if (context == NULL)
		return EINVAL;
	if (digest == NULL)
		return EINVAL;

	/* Keeps the message length in bits before the padding changes the block. */
	bit_length = context->length * 8U;

	/* Appends the one bit that ends the message. */
	context->block[context->used] = 0x80U;
	context->used++;

	/* Starts a new block when the length no longer fits behind the message. */
	if (context->used > SHA256_LENGTH_OFFSET) {
		while (context->used < KERN_SHA256_BLOCK_SIZE) {
			context->block[context->used] = 0;
			context->used++;
		}
		sha256_compress(context->state, context->block);
		context->used = 0;
	}

	/* Zero-fills up to the place of the length. */
	while (context->used < SHA256_LENGTH_OFFSET) {
		context->block[context->used] = 0;
		context->used++;
	}

	/* Stores the length in bits, most significant byte first. */
	for (index = 0; index < 8; index++)
		context->block[SHA256_LENGTH_OFFSET + index] =
			(uint8_t)(bit_length >> (56U - 8U * index));

	/* Folds the last block into the state. */
	sha256_compress(context->state, context->block);

	/* Writes the eight state words, most significant byte first. */
	for (index = 0; index < 8; index++)
		sha256_store_be32(digest + 4U * index, context->state[index]);

	/* Wipes the context. */
	sha256_clear(context, sizeof(*context));

	/* Succeeded: the digest holds the hash of every byte fed. */
	return 0;
}

/*
 * Hashes one buffer.
 *
 * It is init, update and final in one call.
 */
int
kern_sha256(
	const void *bytes,
	size_t length,
	uint8_t digest[KERN_SHA256_DIGEST_SIZE])
{
	struct kern_sha256_context context;
	int error;

	/* Refuses a missing digest buffer before any work is done. */
	if (digest == NULL)
		return EINVAL;

	/* Starts the hash. */
	kern_sha256_init(&context);

	/* Feeds the whole buffer. */
	error = kern_sha256_update(&context, bytes, length);
	if (error != 0)
		return error;

	/* Pads and writes the digest. */
	error = kern_sha256_final(&context, digest);
	if (error != 0)
		return error;

	/* Succeeded: the digest of the buffer is written. */
	return 0;
}

/* Rotates a 32-bit word right by count bits (1 to 31). */
static uint32_t
sha256_rotate_right(
	uint32_t value,
	unsigned int count)
{
	uint32_t rotated;

	/* Moves the low bits to the top and the rest down. */
	rotated = (value >> count) | (value << (32U - count));

	/* Reports the rotated word. */
	return rotated;
}

/* Reads a big-endian 32-bit word. */
static uint32_t
sha256_load_be32(
	const uint8_t *bytes)
{
	uint32_t value;

	/* Joins the four bytes, most significant first. */
	value = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
		((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];

	/* Reports the word. */
	return value;
}

/* Writes a 32-bit word as four big-endian bytes. */
static void
sha256_store_be32(
	uint8_t *bytes,
	uint32_t value)
{
	/* Stores the bytes, most significant first. */
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

/*
 * Folds one 64-byte block into the state.
 *
 * Procedure referenced: FIPS 180-4 section 6.2.2 (SHA-256 hash computation)
 * and the functions of section 4.1.2.
 */
static void
sha256_compress(
	uint32_t state[8],
	const uint8_t *block)
{
	uint32_t schedule[SHA256_ROUNDS];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;
	uint32_t small_sigma0;
	uint32_t small_sigma1;
	uint32_t big_sigma0;
	uint32_t big_sigma1;
	uint32_t choose;
	uint32_t majority;
	uint32_t temp1;
	uint32_t temp2;
	unsigned int round;

	/* Reads the block as the first sixteen words of the message schedule. */
	for (round = 0; round < 16; round++)
		schedule[round] = sha256_load_be32(block + 4U * round);

	/* Expands the schedule to 64 words. */
	for (round = 16; round < SHA256_ROUNDS; round++) {
		small_sigma0 = sha256_rotate_right(schedule[round - 15], 7) ^
			sha256_rotate_right(schedule[round - 15], 18) ^
			(schedule[round - 15] >> 3);
		small_sigma1 = sha256_rotate_right(schedule[round - 2], 17) ^
			sha256_rotate_right(schedule[round - 2], 19) ^
			(schedule[round - 2] >> 10);
		schedule[round] = small_sigma1 + schedule[round - 7] +
			small_sigma0 + schedule[round - 16];
	}

	/* Starts the working variables from the state. */
	a = state[0];
	b = state[1];
	c = state[2];
	d = state[3];
	e = state[4];
	f = state[5];
	g = state[6];
	h = state[7];

	/* Runs the 64 rounds. */
	for (round = 0; round < SHA256_ROUNDS; round++) {
		big_sigma1 = sha256_rotate_right(e, 6) ^
			sha256_rotate_right(e, 11) ^ sha256_rotate_right(e, 25);
		choose = (e & f) ^ ((~e) & g);
		temp1 = h + big_sigma1 + choose +
			sha256_round_constants[round] + schedule[round];
		big_sigma0 = sha256_rotate_right(a, 2) ^
			sha256_rotate_right(a, 13) ^ sha256_rotate_right(a, 22);
		majority = (a & b) ^ (a & c) ^ (b & c);
		temp2 = big_sigma0 + majority;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	/* Adds the working variables into the state. */
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;

	/* Wipes the schedule, which is derived from the message. */
	sha256_clear(schedule, sizeof(schedule));
}

/*
 * Zeroes memory in a way the compiler may not drop.
 *
 * The bytes written are volatile so a wipe of a dying object is kept.
 */
static void
sha256_clear(
	void *memory,
	size_t length)
{
	volatile uint8_t *bytes;
	size_t index;

	/* Writes zero over every byte. */
	bytes = (volatile uint8_t *)memory;
	for (index = 0; index < length; index++)
		bytes[index] = 0;
}
