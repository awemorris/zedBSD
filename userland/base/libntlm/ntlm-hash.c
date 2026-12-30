/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MD4 (RFC 1320), MD5 (RFC 1321), HMAC-MD5 (RFC 2104) and RC4, the functions
 * NTLM is built from.
 *
 * MD4, MD5 and RC4 are weak and are here only for NTLM.  They are not part of
 * libcrypto, so that no other program is offered them.
 *
 * RC4 indexes its state with secret bytes, as the algorithm is defined; the
 * hashes take the same steps for every input.  Each function wipes its
 * working copies of the input.
 */

#include <string.h>

#include "userland/base/libcrypto/cryc.h"
#include "userland/base/libntlm/ntlm.h"

/* The bytes of a block of MD4 and MD5. */
#define HASH_BLOCK		64U

/* The bytes of a block that precede the length in the last block. */
#define HASH_LENGTH_AT		56U

/*
 * The state of an MD5 that is fed in pieces: the chaining words, the bytes
 * that do not yet fill a block and how many bytes have been fed.
 */
struct md5_state {
	uint32_t word[4];
	uint8_t block[HASH_BLOCK];
	size_t used;
	uint64_t total;
};

/* Rotates a word left. */
static uint32_t rotate_left(uint32_t value, unsigned count);

/* Reads a little-endian 32-bit word. */
static uint32_t load_word(const uint8_t *bytes);

/* Writes a little-endian 32-bit word. */
static void store_word(uint8_t *bytes, uint32_t value);

/* Compresses one block into the MD4 words. */
static void md4_compress(uint32_t *word, const uint8_t *block);

/* Compresses one block into the MD5 words. */
static void md5_compress(uint32_t *word, const uint8_t *block);

/* Starts an MD5. */
static void md5_start(struct md5_state *state);

/* Feeds bytes to an MD5. */
static void md5_feed(struct md5_state *state, const uint8_t *data, size_t size);

/* Pads an MD5, writes the digest and wipes the state. */
static void md5_finish(struct md5_state *state, uint8_t *digest);

/*
 * Makes the MD4 digest (16 bytes) of data.
 */
void
ntlm_md4(
	const uint8_t *data,
	size_t size,
	uint8_t *digest)
{
	uint32_t word[4];
	uint8_t block[HASH_BLOCK];
	uint64_t bits;
	size_t offset;
	size_t rest;
	unsigned index;

	/* The initial words of RFC 1320. */
	word[0] = 0x67452301U;
	word[1] = 0xefcdab89U;
	word[2] = 0x98badcfeU;
	word[3] = 0x10325476U;

	/* Every whole block of the data. */
	for (offset = 0U; size - offset >= HASH_BLOCK; offset += HASH_BLOCK)
		md4_compress(word, data + offset);

	/* The last block holds the rest, the padding byte and, if there is room, the length in bits. */
	memset(block, 0, sizeof(block));
	rest = size - offset;
	if (rest != 0U)
		memcpy(block, data + offset, rest);
	block[rest] = 0x80U;

	/* When the length does not fit, the padding takes a block of its own. */
	if (rest >= HASH_LENGTH_AT) {
		md4_compress(word, block);
		memset(block, 0, sizeof(block));
	}

	bits = (uint64_t)size * 8U;
	store_word(block + HASH_LENGTH_AT, (uint32_t)bits);
	store_word(block + HASH_LENGTH_AT + 4U, (uint32_t)(bits >> 32));
	md4_compress(word, block);

	/* The digest is the words in little-endian order. */
	for (index = 0U; index < 4U; index++)
		store_word(digest + index * 4U, word[index]);

	/* The words and the block may hold a password. */
	cryc_wipe(word, sizeof(word));
	cryc_wipe(block, sizeof(block));
}

/*
 * Makes the MD5 digest (16 bytes) of the parts one after the other.
 */
void
ntlm_md5(
	const struct ntlm_part *parts,
	size_t count,
	uint8_t *digest)
{
	struct md5_state state;
	size_t index;

	/* Feeds each part in turn. */
	md5_start(&state);
	for (index = 0U; index < count; index++)
		md5_feed(&state, parts[index].data, parts[index].size);

	md5_finish(&state, digest);
}

/*
 * Makes the HMAC-MD5 (16 bytes) of the parts under key.
 */
void
ntlm_hmac_md5(
	const uint8_t *key,
	size_t key_size,
	const struct ntlm_part *parts,
	size_t count,
	uint8_t *mac)
{
	struct md5_state state;
	uint8_t pad_key[HASH_BLOCK];
	uint8_t pad[HASH_BLOCK];
	uint8_t inner[16];
	size_t index;

	/* A key longer than a block is replaced by its digest, a shorter one is padded with zeros. */
	memset(pad_key, 0, sizeof(pad_key));
	if (key_size > HASH_BLOCK) {
		md5_start(&state);
		md5_feed(&state, key, key_size);
		md5_finish(&state, pad_key);
	} else if (key_size != 0U) {
		memcpy(pad_key, key, key_size);
	}

	/* The inner digest is over the key XOR 0x36 and the message. */
	for (index = 0U; index < HASH_BLOCK; index++)
		pad[index] = (uint8_t)(pad_key[index] ^ 0x36U);
	md5_start(&state);
	md5_feed(&state, pad, sizeof(pad));
	for (index = 0U; index < count; index++)
		md5_feed(&state, parts[index].data, parts[index].size);
	md5_finish(&state, inner);

	/* The outer digest is over the key XOR 0x5c and the inner digest. */
	for (index = 0U; index < HASH_BLOCK; index++)
		pad[index] = (uint8_t)(pad_key[index] ^ 0x5cU);
	md5_start(&state);
	md5_feed(&state, pad, sizeof(pad));
	md5_feed(&state, inner, sizeof(inner));
	md5_finish(&state, mac);

	/* Clears the key material. */
	cryc_wipe(pad_key, sizeof(pad_key));
	cryc_wipe(pad, sizeof(pad));
	cryc_wipe(inner, sizeof(inner));
}

/*
 * Starts an RC4 key stream from key.
 */
void
ntlm_rc4_init(
	struct ntlm_rc4 *rc4,
	const uint8_t *key,
	size_t key_size)
{
	unsigned index;
	uint8_t j;
	uint8_t swap;

	/* The identity permutation. */
	for (index = 0U; index < 256U; index++)
		rc4->state[index] = (uint8_t)index;
	rc4->i = 0U;
	rc4->j = 0U;

	/* Without a key the permutation stays. */
	if (key_size == 0U)
		return;

	/* Mixes the key into the permutation. */
	j = 0U;
	for (index = 0U; index < 256U; index++) {
		j = (uint8_t)(j + rc4->state[index] + key[index % key_size]);
		swap = rc4->state[index];
		rc4->state[index] = rc4->state[j];
		rc4->state[j] = swap;
	}
}

/*
 * XORs size bytes of in with the key stream into out, which may be in.
 */
void
ntlm_rc4_xor(
	struct ntlm_rc4 *rc4,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	size_t index;
	uint8_t swap;

	/* One byte of the key stream for each byte. */
	for (index = 0U; index < size; index++) {
		rc4->i = (uint8_t)(rc4->i + 1U);
		rc4->j = (uint8_t)(rc4->j + rc4->state[rc4->i]);
		swap = rc4->state[rc4->i];
		rc4->state[rc4->i] = rc4->state[rc4->j];
		rc4->state[rc4->j] = swap;
		out[index] = (uint8_t)(in[index] ^ rc4->state[(uint8_t)(rc4->state[rc4->i] + rc4->state[rc4->j])]);
	}
}

/* Rotates a word left by count bits (1 to 31). */
static uint32_t
rotate_left(
	uint32_t value,
	unsigned count)
{
	/* The bits that leave at the top come back at the bottom. */
	return (value << count) | (value >> (32U - count));
}

/* Reads a little-endian 32-bit word. */
static uint32_t
load_word(
	const uint8_t *bytes)
{
	/* The first byte is the lowest. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Writes a little-endian 32-bit word. */
static void
store_word(
	uint8_t *bytes,
	uint32_t value)
{
	/* The first byte is the lowest. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* The three rounds of MD4 (RFC 1320 3.4). */
static void
md4_compress(
	uint32_t *word,
	const uint8_t *block)
{
	static const unsigned shift1[4] = { 3U, 7U, 11U, 19U };
	static const unsigned shift2[4] = { 3U, 5U, 9U, 13U };
	static const unsigned shift3[4] = { 3U, 9U, 11U, 15U };
	static const unsigned order2[16] = { 0U, 4U, 8U, 12U, 1U, 5U, 9U, 13U, 2U, 6U, 10U, 14U, 3U, 7U, 11U, 15U };
	static const unsigned order3[16] = { 0U, 8U, 4U, 12U, 2U, 10U, 6U, 14U, 1U, 9U, 5U, 13U, 3U, 11U, 7U, 15U };
	uint32_t x[16];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t mixed;
	uint32_t next;
	unsigned index;

	/* The 16 words of the block. */
	for (index = 0U; index < 16U; index++)
		x[index] = load_word(block + index * 4U);

	a = word[0];
	b = word[1];
	c = word[2];
	d = word[3];

	/* Round 1. */
	for (index = 0U; index < 16U; index++) {
		mixed = (b & c) | ((~b) & d);
		next = rotate_left(a + mixed + x[index], shift1[index % 4U]);
		a = d;
		d = c;
		c = b;
		b = next;
	}

	/* Round 2. */
	for (index = 0U; index < 16U; index++) {
		mixed = (b & c) | (b & d) | (c & d);
		next = rotate_left(a + mixed + x[order2[index]] + 0x5a827999U, shift2[index % 4U]);
		a = d;
		d = c;
		c = b;
		b = next;
	}

	/* Round 3. */
	for (index = 0U; index < 16U; index++) {
		mixed = b ^ c ^ d;
		next = rotate_left(a + mixed + x[order3[index]] + 0x6ed9eba1U, shift3[index % 4U]);
		a = d;
		d = c;
		c = b;
		b = next;
	}

	word[0] += a;
	word[1] += b;
	word[2] += c;
	word[3] += d;

	/* The words may hold a password. */
	cryc_wipe(x, sizeof(x));
}

/* The 64 steps of MD5 (RFC 1321 3.4). */
static void
md5_compress(
	uint32_t *word,
	const uint8_t *block)
{
	static const uint32_t constant[64] = {
		0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
		0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
		0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
		0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
		0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
		0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
		0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
		0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
		0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
		0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
		0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
		0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
		0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
		0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
		0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
		0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U
	};
	static const unsigned shift[16] = { 7U, 12U, 17U, 22U, 5U, 9U, 14U, 20U, 4U, 11U, 16U, 23U, 6U, 10U, 15U, 21U };
	uint32_t x[16];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t mixed;
	uint32_t next;
	unsigned from;
	unsigned index;
	unsigned round;

	/* The 16 words of the block. */
	for (index = 0U; index < 16U; index++)
		x[index] = load_word(block + index * 4U);

	a = word[0];
	b = word[1];
	c = word[2];
	d = word[3];

	/* Each step of the four rounds, each round with its own function and order of the words. */
	for (index = 0U; index < 64U; index++) {
		round = index / 16U;
		if (round == 0U) {
			mixed = (b & c) | ((~b) & d);
			from = index;
		} else if (round == 1U) {
			mixed = (d & b) | ((~d) & c);
			from = (5U * index + 1U) % 16U;
		} else if (round == 2U) {
			mixed = b ^ c ^ d;
			from = (3U * index + 5U) % 16U;
		} else {
			mixed = c ^ (b | (~d));
			from = (7U * index) % 16U;
		}
		next = d;
		d = c;
		c = b;
		b = b + rotate_left(a + mixed + constant[index] + x[from], shift[round * 4U + index % 4U]);
		a = next;
	}

	word[0] += a;
	word[1] += b;
	word[2] += c;
	word[3] += d;

	/* The words may hold a password or a key. */
	cryc_wipe(x, sizeof(x));
}

/* Sets the initial words of RFC 1321. */
static void
md5_start(
	struct md5_state *state)
{
	state->word[0] = 0x67452301U;
	state->word[1] = 0xefcdab89U;
	state->word[2] = 0x98badcfeU;
	state->word[3] = 0x10325476U;
	state->used = 0U;
	state->total = 0U;
}

/* Feeds bytes, compressing each block as it fills.  data may be NULL only when size is 0. */
static void
md5_feed(
	struct md5_state *state,
	const uint8_t *data,
	size_t size)
{
	size_t take;

	/* Copies into the block and compresses it when it is full. */
	state->total += (uint64_t)size;
	while (size != 0U) {
		take = HASH_BLOCK - state->used;
		if (take > size)
			take = size;
		memcpy(state->block + state->used, data, take);
		state->used += take;
		data += take;
		size -= take;

		/* A full block goes into the words. */
		if (state->used == HASH_BLOCK) {
			md5_compress(state->word, state->block);
			state->used = 0U;
		}
	}
}

/* Pads the message with 0x80, zeros and the length in bits, then writes the digest. */
static void
md5_finish(
	struct md5_state *state,
	uint8_t *digest)
{
	uint64_t bits;
	unsigned index;

	/* The padding byte, after which the block may have no room for the length. */
	bits = state->total * 8U;
	state->block[state->used] = 0x80U;
	state->used++;
	if (state->used > HASH_LENGTH_AT) {
		memset(state->block + state->used, 0, HASH_BLOCK - state->used);
		md5_compress(state->word, state->block);
		state->used = 0U;
	}

	/* Zeros up to the length, which ends the last block. */
	memset(state->block + state->used, 0, HASH_LENGTH_AT - state->used);
	store_word(state->block + HASH_LENGTH_AT, (uint32_t)bits);
	store_word(state->block + HASH_LENGTH_AT + 4U, (uint32_t)(bits >> 32));
	md5_compress(state->word, state->block);

	/* The digest is the words in little-endian order. */
	for (index = 0U; index < 4U; index++)
		store_word(digest + index * 4U, state->word[index]);

	cryc_wipe(state, sizeof(*state));
}
