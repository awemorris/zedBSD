/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ChaCha20, Poly1305 and AEAD_CHACHA20_POLY1305 (RFC 8439).
 *
 * The section numbers in the comments of this file are those of RFC 8439
 * (June 2018).  ChaCha20 is additions, exclusive ors and fixed rotations
 * of 32-bit words.  For Poly1305 the accumulator is five 32-bit digits;
 * each block is added, multiplied by the clamped r into eight digits with
 * 64-bit column sums, and folded at 2^130 by adding five times the high
 * part; the final reduction subtracts p through a mask.  The products are
 * of two 32-bit values into 64 bits, whose time does not depend on the
 * values on the machines this is built for (some old ARM cores end such a
 * multiplication early; they are not a target).  No branch and no address
 * depends on a key, a plaintext or an accumulator.
 */

#include <string.h>

#include "cryc-chacha.h"

/* The number of 32-bit words of the ChaCha20 state (2.3). */
#define CHACHA_STATE_WORDS	16U

/* The number of double rounds, a column round then a diagonal round, in the 20 rounds (2.3). */
#define CHACHA_DOUBLE_ROUNDS	10U

/* The index of the state word that holds the block counter, or its low half (2.3). */
#define CHACHA_COUNTER_WORD	12U

/* The 32-bit digits of the accumulator h: four full ones and a small top one (2.5). */
#define POLY1305_DIGITS		5U

/* The 32-bit words of r and of s, 16 bytes each (2.5). */
#define POLY1305_WORDS		4U

/* The 32-bit digits of the product of h + m and r, which is below 2^255. */
#define POLY1305_PRODUCT_DIGITS	8U

/*
 * The clamp of the first word of r: its top four bits are cleared (2.5).
 *
 * Values referenced: RFC 8439 (June 2018), section 2.5, the clamp of r.
 */
#define POLY1305_CLAMP_FIRST	0x0fffffffU

/*
 * The clamp of the other words of r: the top four bits and the low two are
 * cleared (2.5).
 *
 * Values referenced: RFC 8439 (June 2018), section 2.5, the clamp of r.
 */
#define POLY1305_CLAMP_OTHER	0x0ffffffcU

/* 2^130 modulo p = 2^130 - 5, the factor of the part folded back down (2.5). */
#define POLY1305_FOLD		5U

/* The bits of one 32-bit digit within a 64-bit sum. */
#define POLY1305_DIGIT_MASK	0xffffffffU

/* The size of a Poly1305 block in bytes (2.5). */
#define POLY1305_BLOCK		16U

/*
 * The most 64-byte blocks the 32-bit counter of the AEAD can reach when it
 * starts at 1 (2.8, note 1): block 0 makes the Poly1305 key.
 */
#define AEAD_MAX_BLOCKS		0xffffffffU

/*
 * The four constant words that begin every ChaCha20 state.
 *
 * They are read by index (a public value) and never written.
 *
 * Values referenced: RFC 8439 (June 2018) 2.3, the first four words of the
 * state, 0x61707865, 0x3320646e, 0x79622d32 and 0x6b206574.
 */
static const uint32_t chacha_constant[4] = {
	0x61707865U, 0x3320646eU, 0x79622d32U, 0x6b206574U
};

/*
 * Sixteen zero bytes, the longest padding the AEAD message needs (2.8).
 */
static const uint8_t poly1305_zero_padding[POLY1305_BLOCK] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

/* Rotates a 32-bit word left by count bits, count from 1 to 31 (2.1). */
static uint32_t chacha_rotate_left(uint32_t value, unsigned int count);

/* Runs the quarter round on the four state words at the given indices (2.1, 2.2). */
static void chacha_quarter_round(uint32_t *state, unsigned int a, unsigned int b, unsigned int c, unsigned int d);

/* Runs one column round and one diagonal round on the state (2.3). */
static void chacha_double_round(uint32_t *state);

/* Fills the constant words and the key words of a state (2.3). */
static void chacha_load_key(uint32_t *state, const uint8_t *key);

/* Runs the block function on a complete state and serializes the 64-byte result (2.3). */
static void chacha_permute(const uint32_t *state, uint8_t *out);

/* XORs size bytes with the keystream of consecutive blocks, keeping each result byte only where keep_mask has ones (2.4). */
static void chacha_stream(uint32_t *state, int wide_counter, const uint8_t *in, uint8_t *out, size_t size, uint8_t keep_mask);

/* Absorbs whole 16-byte blocks into the accumulator; top is the 2^128 bit of each (2.5). */
static void poly1305_absorb_blocks(struct cryc_poly1305 *mac, const uint8_t *blocks, size_t count, uint32_t top);

/* Multiplies a five-digit value by the four words of r into eight digits. */
static void poly1305_multiply(const uint32_t *value, const uint32_t *multiplier, uint32_t *digits);

/* Folds an eight-digit product at 2^130 back into five digits, modulo p. */
static void poly1305_fold(const uint32_t *digits, uint32_t *total);

/* Reduces the accumulator modulo p, adds s and writes the tag. */
static void poly1305_finish(const uint32_t *total, const uint32_t *pad, uint8_t *tag);

/* Makes the Poly1305 key from block 0 of the keystream and computes the AEAD tag of the ciphertext (2.6, 2.8). */
static void aead_compute_tag(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_size, const uint8_t *ciphertext, size_t size, uint8_t *tag);

/*
 * Computes one ChaCha20 block (2.3, the block function) for key, counter
 * and nonce into out (64 bytes).
 */
void
cryc_chacha20_block(
	const uint8_t *key,
	uint32_t counter,
	const uint8_t *nonce,
	uint8_t *out)
{
	uint32_t state[CHACHA_STATE_WORDS];

	/* Sets up the constants and the key, then the counter and the nonce words. */
	chacha_load_key(state, key);
	state[12] = counter;
	state[13] = cryc_load_le32(nonce);
	state[14] = cryc_load_le32(nonce + 4);
	state[15] = cryc_load_le32(nonce + 8);

	/* Computes the block. */
	chacha_permute(state, out);

	/* The state holds the key. */
	cryc_wipe(state, sizeof(state));
}

/*
 * XORs size bytes of in with the ChaCha20 keystream starting at block
 * counter (2.4) into out.
 *
 * The keystream must not reach counter 2^32; a larger size returns
 * EOVERFLOW and writes nothing.
 */
int
cryc_chacha20_xor(
	const uint8_t *key,
	uint32_t counter,
	const uint8_t *nonce,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	uint32_t state[CHACHA_STATE_WORDS];
	uint64_t blocks_left;
	uint64_t bytes_left;

	/*
	 * Counts the blocks from the counter up to the last one the 32-bit
	 * counter has, 2^32 - counter of them, and the bytes they hold.  The
	 * product is at most 2^38.
	 */
	blocks_left = CRYC_U64(1, 0) - (uint64_t)counter;
	bytes_left = blocks_left * 64U;

	/* Refuses a message that would run the counter past 2^32 - 1. */
	if ((uint64_t)size > bytes_left)
		return EOVERFLOW;

	/* Sets up the state with the counter and the nonce. */
	chacha_load_key(state, key);
	state[12] = counter;
	state[13] = cryc_load_le32(nonce);
	state[14] = cryc_load_le32(nonce + 4);
	state[15] = cryc_load_le32(nonce + 8);

	/* Encrypts or decrypts the bytes. */
	chacha_stream(state, 0, in, out, size, 0xffU);

	/* The state holds the key. */
	cryc_wipe(state, sizeof(state));

	/* Succeeded: out holds the XOR of in with the keystream. */
	return 0;
}

/*
 * XORs size bytes with the keystream of ChaCha20 in its original form with
 * a 64-bit block counter and a 64-bit nonce: state words 12 and 13 are the
 * counter's low and high halves and words 14 and 15 the nonce read little-
 * endian.  The counter is not allowed to wrap past 2^64 - 1.
 */
int
cryc_chacha20_xor64(
	const uint8_t *key,
	uint64_t counter,
	const uint8_t *nonce8,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	uint32_t state[CHACHA_STATE_WORDS];
	uint64_t blocks;
	uint64_t blocks_after_first;
	uint64_t counters_left;

	/* Counts the blocks the bytes need: the whole ones and a part of one. */
	blocks = (uint64_t)size / 64U;
	if (((uint64_t)size % 64U) != 0U)
		blocks++;

	/*
	 * The last block uses counter + blocks - 1.  It must not pass 2^64 - 1,
	 * so the blocks after the first may be at most 2^64 - 1 - counter,
	 * which is the complement of the counter.
	 */
	counters_left = ~counter;
	blocks_after_first = 0;
	if (blocks > 0U)
		blocks_after_first = blocks - 1U;

	/* Refuses a message that would run the counter past 2^64 - 1. */
	if (blocks_after_first > counters_left)
		return EOVERFLOW;

	/* Sets up the state with the two halves of the counter and the nonce. */
	chacha_load_key(state, key);
	state[12] = (uint32_t)(counter & 0xffffffffU);
	state[13] = (uint32_t)(counter >> 32);
	state[14] = cryc_load_le32(nonce8);
	state[15] = cryc_load_le32(nonce8 + 4);

	/* Encrypts or decrypts the bytes. */
	chacha_stream(state, 1, in, out, size, 0xffU);

	/* The state holds the key. */
	cryc_wipe(state, sizeof(state));

	/* Succeeded: out holds the XOR of in with the keystream. */
	return 0;
}

/*
 * Starts Poly1305 with the 32-byte one-time key: r, which is clamped, then
 * s (2.5).
 *
 * Procedure referenced: RFC 8439 (June 2018) 2.5 and 2.5.1, the start: (1)
 * r is the first 16 bytes of the key as a little-endian number, with the
 * clamp applied; (2) s is the last 16 bytes as a little-endian number; (3)
 * the accumulator is zero.
 */
void
cryc_poly1305_init(
	struct cryc_poly1305 *mac,
	const uint8_t *key)
{
	uint32_t word;
	unsigned int index;

	/* r is the first half of the key, little-endian, clamped word by word (2.5.1). */
	word = cryc_load_le32(key);
	mac->multiplier[0] = word & POLY1305_CLAMP_FIRST;
	for (index = 1; index < POLY1305_WORDS; index++) {
		word = cryc_load_le32(key + 4U * index);
		mac->multiplier[index] = word & POLY1305_CLAMP_OTHER;
	}

	/* s is the second half. */
	for (index = 0; index < POLY1305_WORDS; index++)
		mac->pad[index] = cryc_load_le32(key + 16U + 4U * index);

	/* The accumulator starts at zero, with no bytes waiting. */
	memset(mac->total, 0, sizeof(mac->total));
	memset(mac->held, 0, sizeof(mac->held));
	mac->held_size = 0;

	/* The last key word read is part of r. */
	cryc_wipe(&word, sizeof(word));
}

/*
 * Absorbs size bytes of the message, keeping the bytes of an incomplete
 * block until more arrive, so any way of cutting the message gives the
 * same tag.
 */
void
cryc_poly1305_update(
	struct cryc_poly1305 *mac,
	const uint8_t *data,
	size_t size)
{
	size_t take;
	size_t block_count;

	/* Nothing to absorb, and data may then be NULL (the AEAD pads with 0 bytes). */
	if (size == 0)
		return;

	/* Completes a block left over from an earlier call first. */
	if (mac->held_size > 0U) {
		/* As much of the new data as the held block lacks. */
		take = POLY1305_BLOCK - mac->held_size;
		if (take > size)
			take = size;
		memcpy(mac->held + mac->held_size, data, take);
		mac->held_size += (unsigned int)take;
		data += take;
		size -= take;

		/* All the data is held when the block is still short. */
		if (mac->held_size < POLY1305_BLOCK)
			return;

		/* The held block is now whole. */
		poly1305_absorb_blocks(mac, mac->held, 1, 1U);
		mac->held_size = 0;
	}

	/* The whole blocks straight from the data. */
	block_count = size / POLY1305_BLOCK;
	poly1305_absorb_blocks(mac, data, block_count, 1U);
	data += block_count * POLY1305_BLOCK;
	size -= block_count * POLY1305_BLOCK;

	/* The rest waits for more data or for the end. */
	memcpy(mac->held, data, size);
	mac->held_size = (unsigned int)size;
}

/*
 * Absorbs the last partial block, writes the 16-byte tag and wipes *mac.
 */
void
cryc_poly1305_final(
	struct cryc_poly1305 *mac,
	uint8_t *tag)
{
	uint8_t block[POLY1305_BLOCK];

	/* A short last block gets its 0x01 byte and zeros above it, and no 2^128 (2.5). */
	if (mac->held_size > 0U) {
		memset(block, 0, sizeof(block));
		memcpy(block, mac->held, mac->held_size);
		block[mac->held_size] = 0x01U;
		poly1305_absorb_blocks(mac, block, 1, 0U);
	}

	/* Reduces the accumulator and adds s. */
	poly1305_finish(mac->total, mac->pad, tag);

	/* The block and the whole state are secret. */
	cryc_wipe(block, sizeof(block));
	cryc_wipe(mac, sizeof(*mac));
}

/*
 * Encrypts and authenticates with AEAD_CHACHA20_POLY1305 (2.8).
 *
 * Returns 0 or EOVERFLOW.
 */
int
cryc_chacha20_poly1305_seal(
	const uint8_t *key,
	const uint8_t *nonce,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	uint8_t *tag)
{
	uint32_t state[CHACHA_STATE_WORDS];
	uint64_t blocks;

	/* Counts the blocks of the plaintext: the whole ones and a part of one. */
	blocks = (uint64_t)size / 64U;
	if (((uint64_t)size % 64U) != 0U)
		blocks++;

	/* Refuses a message whose blocks 1 and up would pass 2^32 - 1. */
	if (blocks > (uint64_t)AEAD_MAX_BLOCKS)
		return EOVERFLOW;

	/* Encrypts the plaintext with the blocks from 1. */
	chacha_load_key(state, key);
	state[12] = 1;
	state[13] = cryc_load_le32(nonce);
	state[14] = cryc_load_le32(nonce + 4);
	state[15] = cryc_load_le32(nonce + 8);
	chacha_stream(state, 0, in, out, size, 0xffU);
	cryc_wipe(state, sizeof(state));

	/* Authenticates the ciphertext, which is now in out. */
	aead_compute_tag(key, nonce, aad, aad_size, out, size, tag);

	/* Succeeded: out holds the ciphertext and tag the 16-byte tag. */
	return 0;
}

/*
 * Checks and decrypts with AEAD_CHACHA20_POLY1305 (2.8).
 *
 * The tag is computed over the ciphertext and compared in constant time;
 * the decryption writes each byte through a mask that is all ones only when
 * the tag matched, so on a mismatch out is filled with zeros and the
 * plaintext is never stored.  Neither the time nor an address depends on
 * whether the tag matched.
 *
 * Returns 0, EBADMSG or EOVERFLOW.
 */
int
cryc_chacha20_poly1305_open(
	const uint8_t *key,
	const uint8_t *nonce,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	const uint8_t *tag)
{
	uint32_t state[CHACHA_STATE_WORDS];
	uint8_t computed[CRYC_POLY1305_TAG];
	uint64_t blocks;
	uint32_t good;
	uint32_t keep;
	int error;

	/* Counts the blocks of the ciphertext: the whole ones and a part of one. */
	blocks = (uint64_t)size / 64U;
	if (((uint64_t)size % 64U) != 0U)
		blocks++;

	/* Refuses a message whose blocks 1 and up would pass 2^32 - 1. */
	if (blocks > (uint64_t)AEAD_MAX_BLOCKS)
		return EOVERFLOW;

	/* Computes the tag over the ciphertext, which is still in in. */
	aead_compute_tag(key, nonce, aad, aad_size, in, size, computed);

	/*
	 * Compares the tags into a mask: all ones when they are equal, zero
	 * otherwise.  The comparison result is 1 or 0 and never decides a
	 * branch.
	 */
	good = (uint32_t)cryc_ct_equal(computed, tag, CRYC_POLY1305_TAG);
	keep = 0U - good;

	/* Decrypts, storing the plaintext bytes where the tag matched and zero elsewhere. */
	chacha_load_key(state, key);
	state[12] = 1;
	state[13] = cryc_load_le32(nonce);
	state[14] = cryc_load_le32(nonce + 4);
	state[15] = cryc_load_le32(nonce + 8);
	chacha_stream(state, 0, in, out, size, (uint8_t)(keep & 0xffU));
	cryc_wipe(state, sizeof(state));
	cryc_wipe(computed, sizeof(computed));

	/* The error value is EBADMSG exactly when the mask is zero. */
	error = (int)(~keep & (uint32_t)EBADMSG);

	/* Reports 0 for a good tag and EBADMSG for a bad one. */
	return error;
}

/*
 * Rotates a 32-bit word left by count bits, count from 1 to 31 (2.1).
 */
static uint32_t
chacha_rotate_left(
	uint32_t value,
	unsigned int count)
{
	uint32_t rotated;

	/* The bits shifted out on the left come back on the right. */
	rotated = (value << count) | (value >> (32U - count));

	/* Reports the rotated word. */
	return rotated;
}

/*
 * Runs the quarter round on the four state words at the given indices
 * (2.1, 2.2).
 */
static void
chacha_quarter_round(
	uint32_t *state,
	unsigned int a,
	unsigned int b,
	unsigned int c,
	unsigned int d)
{
	/* The first line of the quarter round. */
	state[a] += state[b];
	state[d] ^= state[a];
	state[d] = chacha_rotate_left(state[d], 16);

	/* The second line. */
	state[c] += state[d];
	state[b] ^= state[c];
	state[b] = chacha_rotate_left(state[b], 12);

	/* The third line. */
	state[a] += state[b];
	state[d] ^= state[a];
	state[d] = chacha_rotate_left(state[d], 8);

	/* The fourth line. */
	state[c] += state[d];
	state[b] ^= state[c];
	state[b] = chacha_rotate_left(state[b], 7);
}

/*
 * Runs one column round and one diagonal round on the state (2.3).
 */
static void
chacha_double_round(
	uint32_t *state)
{
	/* The column round: the four columns of the 4 by 4 matrix. */
	chacha_quarter_round(state, 0, 4, 8, 12);
	chacha_quarter_round(state, 1, 5, 9, 13);
	chacha_quarter_round(state, 2, 6, 10, 14);
	chacha_quarter_round(state, 3, 7, 11, 15);

	/* The diagonal round: the four diagonals. */
	chacha_quarter_round(state, 0, 5, 10, 15);
	chacha_quarter_round(state, 1, 6, 11, 12);
	chacha_quarter_round(state, 2, 7, 8, 13);
	chacha_quarter_round(state, 3, 4, 9, 14);
}

/*
 * Fills the constant words and the key words of a state (2.3).
 */
static void
chacha_load_key(
	uint32_t *state,
	const uint8_t *key)
{
	unsigned int index;

	/* Words 0 to 3 are the constants. */
	for (index = 0; index < 4U; index++)
		state[index] = chacha_constant[index];

	/* Words 4 to 11 are the key, eight little-endian words. */
	for (index = 0; index < 8U; index++)
		state[4U + index] = cryc_load_le32(key + 4U * index);
}

/*
 * Runs the block function on a complete state and serializes the 64-byte
 * result (2.3).
 */
static void
chacha_permute(
	const uint32_t *state,
	uint8_t *out)
{
	uint32_t work[CHACHA_STATE_WORDS];
	unsigned int index;

	/* Works on a copy, so the input state can be reused for the next block. */
	for (index = 0; index < CHACHA_STATE_WORDS; index++)
		work[index] = state[index];

	/* Runs the 20 rounds, as ten double rounds. */
	for (index = 0; index < CHACHA_DOUBLE_ROUNDS; index++)
		chacha_double_round(work);

	/* Adds the input state to the result and serializes each word little-endian. */
	for (index = 0; index < CHACHA_STATE_WORDS; index++)
		cryc_store_le32(out + 4U * index, work[index] + state[index]);

	/* The working copy holds key material. */
	cryc_wipe(work, sizeof(work));
}

/*
 * XORs size bytes with the keystream of consecutive blocks, keeping each
 * result byte only where keep_mask has ones (2.4).
 */
static void
chacha_stream(
	uint32_t *state,
	int wide_counter,
	const uint8_t *in,
	uint8_t *out,
	size_t size,
	uint8_t keep_mask)
{
	uint8_t keystream[CRYC_CHACHA20_BLOCK];
	size_t done;
	size_t chunk;
	size_t index;
	uint8_t byte;

	/*
	 * Takes one block at a time.  The callers have checked that the counter
	 * does not pass its limit, so the increment after the last block may
	 * wrap harmlessly.
	 */
	done = 0;
	while (done < size) {
		chacha_permute(state, keystream);

		/* Limits the chunk to one block. */
		chunk = size - done;
		if (chunk > CRYC_CHACHA20_BLOCK)
			chunk = CRYC_CHACHA20_BLOCK;

		/* Combines the keystream with the input; in and out may be the same buffer. */
		for (index = 0; index < chunk; index++) {
			byte = (uint8_t)(in[done + index] ^ keystream[index]);
			out[done + index] = (uint8_t)(byte & keep_mask);
		}

		/* Moves past the bytes taken. */
		done += chunk;

		/* Advances the counter: its low word, and for the 64-bit form its high word on a carry. */
		state[CHACHA_COUNTER_WORD]++;
		if (wide_counter != 0 && state[CHACHA_COUNTER_WORD] == 0U)
			state[CHACHA_COUNTER_WORD + 1U]++;
	}

	/* The keystream is secret. */
	cryc_wipe(keystream, sizeof(keystream));
}

/*
 * Absorbs count 16-byte blocks: h = ((h + m) * r) mod p for each (2.5),
 * where m is the block read little-endian plus top times 2^128.  top is 1
 * for a whole block and 0 for the padded last one, whose 0x01 byte is in
 * the block itself.
 *
 * Before and after each block h is below 37 * 2^125 (so below 2^131, with a
 * top digit of at most 4), not necessarily below p.
 *
 * Procedure referenced: RFC 8439 (June 2018) 2.5, one block: (1) read the
 * block as a little-endian number and set the bit above its last byte; (2)
 * add it to the accumulator; (3) multiply the sum by r; (4) take the
 * product modulo p = 2^130 - 5, here only as far as the bound above.
 */
static void
poly1305_absorb_blocks(
	struct cryc_poly1305 *mac,
	const uint8_t *blocks,
	size_t count,
	uint32_t top)
{
	uint32_t added[POLY1305_DIGITS];
	uint32_t product[POLY1305_PRODUCT_DIGITS];
	const uint8_t *block;
	uint64_t sum;
	uint32_t word;
	size_t block_index;
	unsigned int digit;

	/* One step of the accumulator for each block. */
	for (block_index = 0; block_index < count; block_index++) {
		block = blocks + block_index * POLY1305_BLOCK;

		/* h + m in five digits: below 2^131 since h < 37 * 2^125 and m < 2^129, so the top digit is at most 6. */
		sum = 0;
		for (digit = 0; digit < POLY1305_WORDS; digit++) {
			word = cryc_load_le32(block + 4U * digit);
			sum += (uint64_t)mac->total[digit] + (uint64_t)word;
			added[digit] = (uint32_t)(sum & POLY1305_DIGIT_MASK);
			sum >>= 32;
		}
		added[4] = mac->total[4] + top + (uint32_t)sum;

		/* Times r, then folded back to five digits. */
		poly1305_multiply(added, mac->multiplier, product);
		poly1305_fold(product, mac->total);
	}

	/* The sum and the product are made of the message and the accumulator. */
	cryc_wipe(added, sizeof(added));
	cryc_wipe(product, sizeof(product));
}

/*
 * digits = value * multiplier, the schoolbook product of five digits by four
 * words, one column at a time from the lowest.
 *
 * value[4] is below 2^4 and each word of multiplier below 2^28, so each
 * product is below 2^60, a column of at most four products below 2^62, and
 * the column plus the carry from the one below fits 64 bits.  The whole
 * product is below 2^255, so eight digits hold it and nothing is carried out
 * of the last.
 */
static void
poly1305_multiply(
	const uint32_t *value,
	const uint32_t *multiplier,
	uint32_t *digits)
{
	uint64_t column;

	/* Column 0. */
	column = (uint64_t)value[0] * (uint64_t)multiplier[0];
	digits[0] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 1, with the carry of column 0. */
	column >>= 32;
	column += (uint64_t)value[0] * (uint64_t)multiplier[1];
	column += (uint64_t)value[1] * (uint64_t)multiplier[0];
	digits[1] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 2. */
	column >>= 32;
	column += (uint64_t)value[0] * (uint64_t)multiplier[2];
	column += (uint64_t)value[1] * (uint64_t)multiplier[1];
	column += (uint64_t)value[2] * (uint64_t)multiplier[0];
	digits[2] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 3. */
	column >>= 32;
	column += (uint64_t)value[0] * (uint64_t)multiplier[3];
	column += (uint64_t)value[1] * (uint64_t)multiplier[2];
	column += (uint64_t)value[2] * (uint64_t)multiplier[1];
	column += (uint64_t)value[3] * (uint64_t)multiplier[0];
	digits[3] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 4. */
	column >>= 32;
	column += (uint64_t)value[1] * (uint64_t)multiplier[3];
	column += (uint64_t)value[2] * (uint64_t)multiplier[2];
	column += (uint64_t)value[3] * (uint64_t)multiplier[1];
	column += (uint64_t)value[4] * (uint64_t)multiplier[0];
	digits[4] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 5. */
	column >>= 32;
	column += (uint64_t)value[2] * (uint64_t)multiplier[3];
	column += (uint64_t)value[3] * (uint64_t)multiplier[2];
	column += (uint64_t)value[4] * (uint64_t)multiplier[1];
	digits[5] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 6. */
	column >>= 32;
	column += (uint64_t)value[3] * (uint64_t)multiplier[3];
	column += (uint64_t)value[4] * (uint64_t)multiplier[2];
	digits[6] = (uint32_t)(column & POLY1305_DIGIT_MASK);

	/* Column 7, the last one. */
	column >>= 32;
	column += (uint64_t)value[4] * (uint64_t)multiplier[3];
	digits[7] = (uint32_t)(column & POLY1305_DIGIT_MASK);
}

/*
 * total = L + 5 U, where the product T = L + 2^130 U is split at bit 130:
 * since 2^130 = 5 modulo p, the result is congruent to T.  T is below
 * 2^255, so U is below 2^125 and the result below 2^130 + 5 * 2^125 =
 * 37 * 2^125.
 */
static void
poly1305_fold(
	const uint32_t *digits,
	uint32_t *total)
{
	uint64_t sum;
	uint32_t high;
	unsigned int digit;

	/* The four low digits of L with five times the same digits of U. */
	sum = 0;
	for (digit = 0; digit < POLY1305_WORDS; digit++) {
		/* The digit of U = T >> 130 at 2^(32 digit), made of two digits of T. */
		high = digits[POLY1305_WORDS + digit] >> 2;
		if (digit + 1U < POLY1305_WORDS)
			high |= digits[POLY1305_WORDS + digit + 1U] << 30;

		/* The sum stays below 6 * 2^32. */
		sum += (uint64_t)digits[digit] + (uint64_t)high * (uint64_t)POLY1305_FOLD;
		total[digit] = (uint32_t)(sum & POLY1305_DIGIT_MASK);
		sum >>= 32;
	}

	/* The two bits of L from 2^128 up, plus the carry. */
	total[4] = (digits[4] & 3U) + (uint32_t)sum;
}

/*
 * Writes the tag (h mod p + s) mod 2^128, little-endian, for h below 2^131
 * (a top digit of at most 7), without a branch on h.
 *
 * The bits from 2^130 up are folded down once, giving e congruent to h and
 * below 2^130 + 5 = p + 10.  Then e is at least p exactly when g = e + 5
 * reaches 2^130, and in that case g - 2^130 = e - p, so a mask takes the
 * low digits of g or those of e.
 *
 * Procedure referenced: RFC 8439 (June 2018) 2.5, the end: (1) take the
 * accumulator to its least residue modulo p = 2^130 - 5; (2) add s; (3)
 * write the low 128 bits of the sum, little-endian, as the tag.
 */
static void
poly1305_finish(
	const uint32_t *total,
	const uint32_t *pad,
	uint8_t *tag)
{
	uint32_t folded[POLY1305_DIGITS];
	uint32_t raised[POLY1305_DIGITS];
	uint32_t residue[POLY1305_WORDS];
	uint32_t mask;
	uint64_t sum;
	unsigned int digit;

	/* e = (h mod 2^130) + 5 (h >> 130). */
	sum = (uint64_t)(total[4] >> 2) * (uint64_t)POLY1305_FOLD;
	for (digit = 0; digit < POLY1305_WORDS; digit++) {
		sum += (uint64_t)total[digit];
		folded[digit] = (uint32_t)(sum & POLY1305_DIGIT_MASK);
		sum >>= 32;
	}
	folded[4] = (total[4] & 3U) + (uint32_t)sum;

	/* g = e + 5. */
	sum = POLY1305_FOLD;
	for (digit = 0; digit < POLY1305_WORDS; digit++) {
		sum += (uint64_t)folded[digit];
		raised[digit] = (uint32_t)(sum & POLY1305_DIGIT_MASK);
		sum >>= 32;
	}
	raised[4] = folded[4] + (uint32_t)sum;

	/* All ones when g reached 2^130, which is when e >= p. */
	mask = (uint32_t)0 - (raised[4] >> 2);

	/* h mod p is g - 2^130 under the mask and e otherwise; only its low 128 bits are needed. */
	for (digit = 0; digit < POLY1305_WORDS; digit++)
		residue[digit] = (folded[digit] & ~mask) | (raised[digit] & mask);

	/* Adds s modulo 2^128 and writes the tag, the last carry dropped. */
	sum = 0;
	for (digit = 0; digit < POLY1305_WORDS; digit++) {
		sum += (uint64_t)residue[digit] + (uint64_t)pad[digit];
		cryc_store_le32(tag + 4U * digit, (uint32_t)(sum & POLY1305_DIGIT_MASK));
		sum >>= 32;
	}

	/* The accumulator in its forms, and which one was chosen, are secret. */
	cryc_wipe(folded, sizeof(folded));
	cryc_wipe(raised, sizeof(raised));
	cryc_wipe(residue, sizeof(residue));
	cryc_wipe(&mask, sizeof(mask));
}

/*
 * Makes the Poly1305 key from block 0 of the keystream and computes the
 * AEAD tag of the ciphertext (2.6, 2.8).
 */
static void
aead_compute_tag(
	const uint8_t *key,
	const uint8_t *nonce,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *ciphertext,
	size_t size,
	uint8_t *tag)
{
	uint8_t block[CRYC_CHACHA20_BLOCK];
	uint8_t lengths[16];
	struct cryc_poly1305 mac;
	size_t padding;

	/* Generates the one-time key: the first 32 bytes of block 0. */
	cryc_chacha20_block(key, 0, nonce, block);
	cryc_poly1305_init(&mac, block);
	cryc_wipe(block, sizeof(block));

	/* Absorbs the additional data and zeros up to a multiple of 16 bytes. */
	cryc_poly1305_update(&mac, aad, aad_size);
	padding = (POLY1305_BLOCK - (aad_size % POLY1305_BLOCK)) % POLY1305_BLOCK;
	cryc_poly1305_update(&mac, poly1305_zero_padding, padding);

	/* Absorbs the ciphertext and its padding. */
	cryc_poly1305_update(&mac, ciphertext, size);
	padding = (POLY1305_BLOCK - (size % POLY1305_BLOCK)) % POLY1305_BLOCK;
	cryc_poly1305_update(&mac, poly1305_zero_padding, padding);

	/* Absorbs the two lengths as 64-bit little-endian integers. */
	cryc_store_le64(lengths, (uint64_t)aad_size);
	cryc_store_le64(lengths + 8, (uint64_t)size);
	cryc_poly1305_update(&mac, lengths, sizeof(lengths));

	/* Finishes the tag, which wipes the Poly1305 state. */
	cryc_poly1305_final(&mac, tag);
}
