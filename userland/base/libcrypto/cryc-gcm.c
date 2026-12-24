/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-GCM (NIST SP 800-38D).
 *
 * The section and algorithm numbers in the comments of this file are
 * those of NIST SP 800-38D (November 2007).
 *
 * The GHASH multiplication has two forms, with the same result.  On the
 * machines whose integer multiplication takes the same time for every
 * operand (x86-64, arm64, riscv64) it is a carry-less product made from
 * integer multiplications of numbers with holes in them, with Karatsuba's
 * splitting.  On every other machine it is Algorithm 1 written with 64-bit
 * halves, every "if" of the algorithm being a mask.  Either way no branch
 * and no address depends on the hash subkey or on the data.  The counter
 * mode is that of cryc-aes.h.  A tag is always 16 bytes (t = 128).
 *
 * A key whose AES is in the AES-NI form (struct cryc_aes, impl) also takes
 * its GHASH from the PCLMULQDQ form of cryc-aes-x86.c.  Which form is
 * decided by gcm_ghash, from the impl of the key and nothing else; the
 * exported cryc_gcm_ghash and cryc_gcm_multiply are always the portable
 * ones.
 */

#include <string.h>

#include "cryc-gcm.h"
#include "cryc-aes-x86.h"

/* The largest length in bytes whose length in bits still fits 64 bits: 2^61 - 1 (5.2.1.1, len(A) and len(IV) below 2^64 bits). */
#define GCM_LENGTH_MAX_BYTES	CRYC_U64(0x1fffffffU, 0xffffffffU)

/* The bytes per block the plaintext limit is counted in. */
#define GCM_BLOCK		16U

/* The most plaintext bytes of one call, 2^32 - 2 blocks (5.2.1.1). */
#define GCM_TEXT_MAX_BYTES	((uint64_t)CRYC_GCM_TEXT_MAX_BLOCKS * (uint64_t)GCM_BLOCK)

/* The bytes decrypted into the scratch buffer at a time by cryc_gcm_open (a multiple of 16: only the last chunk is partial). */
#define GCM_OPEN_CHUNK		1024U

/*
 * Whether the multiplication by integer products is used: a machine whose
 * 64-bit integer multiplication is known to take a time that does not
 * depend on its operands.  Others (the 486 and 68k, some PowerPC) keep
 * Algorithm 1 with masks.
 */
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64) || (defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64)
#define GCM_PRODUCTS		1
#else
#define GCM_PRODUCTS		0
#endif

/*
 * The high 64-bit half of the reduction constant R of Algorithm 1: R is
 * 11100001 followed by 120 zero bits.
 *
 * Values referenced: NIST SP 800-38D (November 2007) 6.3, the constant R.
 */
#define GCM_R_HIGH		CRYC_U64(0xe1000000U, 0x00000000U)

#if GCM_PRODUCTS

/* The bits of a 64-bit word at the positions 4m, 4m + 1, 4m + 2 and 4m + 3: the four classes the multiplication by products splits its operands into. */
#define GCM_CLASS0		CRYC_U64(0x11111111U, 0x11111111U)
#define GCM_CLASS1		CRYC_U64(0x22222222U, 0x22222222U)
#define GCM_CLASS2		CRYC_U64(0x44444444U, 0x44444444U)
#define GCM_CLASS3		CRYC_U64(0x88888888U, 0x88888888U)

/*
 * The hash subkey as the words the multiplication by products uses: the
 * high and low halves of H as big-endian integers, their sum (the third
 * operand of Karatsuba's splitting), and the three words with their bits
 * in reverse order.
 */
struct gcm_subkey {
	uint64_t high;
	uint64_t low;
	uint64_t sum;
	uint64_t high_reversed;
	uint64_t low_reversed;
	uint64_t sum_reversed;
};

#endif

/* Checks the sizes of one call; returns 0 or EINVAL. */
static int gcm_check_sizes(size_t iv_size, size_t aad_size, size_t size);

/* Makes the pre-counter block J0 from the IV (7.1, step 2). */
static void gcm_make_j0(const struct cryc_gcm *gcm, const uint8_t *iv, size_t iv_size, uint8_t *j0);

/* Makes the tag over the additional data and the ciphertext (7.1, steps 5 to 8). */
static void gcm_make_tag(const struct cryc_gcm *gcm, const uint8_t *j0, const uint8_t *aad, size_t aad_size, const uint8_t *cipher, size_t size, uint8_t *tag);

/* Adds 1 modulo 2^32 to the last four bytes of a counter block (6.2, inc32). */
static void gcm_inc32(uint8_t *block);

/* Absorbs data into the GHASH state y with the hash subkey of gcm, in the form of the key. */
static void gcm_ghash(const struct cryc_gcm *gcm, uint8_t *y, const uint8_t *data, size_t size);

#if GCM_PRODUCTS

/* Reverses the order of the 64 bits of a word. */
static uint64_t gcm_reverse64(uint64_t word);

/* Makes the low 64 bits of the carry-less product of x and y (the polynomial product, with the 64 coefficients of the lower degrees). */
static uint64_t gcm_product_low64(uint64_t x, uint64_t y);

/* Makes the high 64 bits of the 128-bit carry-less product of x and y, from the reversed operands. */
static uint64_t gcm_product_high64(uint64_t x_reversed, uint64_t y_reversed);

/* Makes the words of the hash subkey h (16 bytes). */
static void gcm_make_subkey(struct gcm_subkey *subkey, const uint8_t *h);

/* Makes y = (y xor block) * H on the two halves of y, as 64-bit big-endian integers. */
static void gcm_absorb(uint64_t *y_high, uint64_t *y_low, const struct gcm_subkey *subkey, uint64_t block_high, uint64_t block_low);

#endif

#if GCM_PRODUCTS

/*
 * Multiplies the 16-byte block x by the 16-byte block y in GF(2^128) (6.3,
 * Algorithm 1) and writes the product to out: GHASH of the one block x with
 * the subkey y, started from zero, is x * y.
 *
 * Both inputs are read before out is written, so out may be x or y.
 */
void
cryc_gcm_multiply(
	uint8_t *out,
	const uint8_t *x,
	const uint8_t *y)
{
	uint8_t state[GCM_BLOCK];

	/* (0 xor x) * y. */
	memset(state, 0, sizeof(state));
	cryc_gcm_ghash(state, y, x, GCM_BLOCK);
	memcpy(out, state, GCM_BLOCK);
	cryc_wipe(state, sizeof(state));
}

/*
 * Absorbs size bytes into the GHASH state y with hash subkey h (6.4,
 * Algorithm 2): for each 16-byte block X_i, y = (y xor X_i) * h.  A last
 * partial block is padded with zeros on the right.
 */
void
cryc_gcm_ghash(
	uint8_t *y,
	const uint8_t *h,
	const uint8_t *data,
	size_t size)
{
	struct gcm_subkey subkey;
	uint8_t block[GCM_BLOCK];
	uint64_t y_high;
	uint64_t y_low;
	size_t offset;
	size_t take;

	/* The subkey and the state as 64-bit big-endian halves. */
	gcm_make_subkey(&subkey, h);
	y_high = cryc_load_be64(y);
	y_low = cryc_load_be64(y + 8);

	/* The whole blocks, straight from the data. */
	for (offset = 0; size - offset >= GCM_BLOCK; offset += GCM_BLOCK)
		gcm_absorb(&y_high, &y_low, &subkey, cryc_load_be64(data + offset), cryc_load_be64(data + offset + 8));

	/* A last short block, padded with zeros on the right. */
	take = size - offset;
	if (take > 0) {
		memset(block, 0, sizeof(block));
		memcpy(block, data + offset, take);
		gcm_absorb(&y_high, &y_low, &subkey, cryc_load_be64(block), cryc_load_be64(block + 8));
	}

	/* Writes the state back. */
	cryc_store_be64(y, y_high);
	cryc_store_be64(y + 8, y_low);

	/* The subkey is made from H and the block holds data. */
	cryc_wipe(&subkey, sizeof(subkey));
	cryc_wipe(block, sizeof(block));
}

#else

/*
 * Multiplies the 16-byte block x by the 16-byte block y in GF(2^128) (6.3,
 * Algorithm 1) and writes the product to out.
 *
 * Both inputs are read before out is written, so out may be x or y.  The
 * product is the sum of the 128 shifted copies of y that the bits of x
 * select; the selection and the reduction by R are masks.
 */
void
cryc_gcm_multiply(
	uint8_t *out,
	const uint8_t *x,
	const uint8_t *y)
{
	uint64_t z_high;
	uint64_t z_low;
	uint64_t v_high;
	uint64_t v_low;
	uint64_t select_mask;
	uint64_t reduce_mask;
	unsigned bit_index;
	unsigned bit;

	/* Z = 0^128 and V = Y, the two registers of the algorithm. */
	z_high = 0;
	z_low = 0;
	v_high = cryc_load_be64(y);
	v_low = cryc_load_be64(y + 8);

	/* The 128 steps, one for each bit x_i of x taken from the leftmost bit of x[0]. */
	for (bit_index = 0; bit_index < 128U; bit_index++) {
		/* All ones when x_i is 1: Z is then replaced by Z xor V. */
		bit = (unsigned)((x[bit_index >> 3] >> (7U - (bit_index & 7U))) & 1U);
		select_mask = (uint64_t)0 - (uint64_t)bit;
		z_high ^= v_high & select_mask;
		z_low ^= v_low & select_mask;

		/* All ones when LSB1(V) is 1: V is then shifted right one bit and R is added. */
		reduce_mask = (uint64_t)0 - (v_low & 1U);
		v_low = (v_low >> 1) | (v_high << 63);
		v_high = v_high >> 1;
		v_high ^= GCM_R_HIGH & reduce_mask;
	}

	/* Writes the product Z. */
	cryc_store_be64(out, z_high);
	cryc_store_be64(out + 8, z_low);
}

/*
 * Absorbs size bytes into the GHASH state y with hash subkey h (6.4,
 * Algorithm 2): for each 16-byte block X_i, y = (y xor X_i) * h.  A last
 * partial block is padded with zeros on the right.
 */
void
cryc_gcm_ghash(
	uint8_t *y,
	const uint8_t *h,
	const uint8_t *data,
	size_t size)
{
	uint8_t block[GCM_BLOCK];
	size_t offset;
	size_t take;
	size_t index;

	/* Each block of the data, the last one maybe partial. */
	for (offset = 0; offset < size; offset += GCM_BLOCK) {
		take = size - offset;
		if (take > GCM_BLOCK)
			take = GCM_BLOCK;

		/* The block, padded with zeros on the right when it is short. */
		memset(block, 0, sizeof(block));
		memcpy(block, data + offset, take);

		/* y = (y xor X_i) * h. */
		for (index = 0; index < GCM_BLOCK; index++)
			y[index] = (uint8_t)(y[index] ^ block[index]);
		cryc_gcm_multiply(y, y, h);
	}

	cryc_wipe(block, sizeof(block));
}

#endif

/*
 * Absorbs size bytes into the GHASH state y, in the form named by impl.
 */
int
cryc_gcm_ghash_impl(
	uint8_t *y,
	const uint8_t *h,
	const uint8_t *data,
	size_t size,
	unsigned impl)
{
	/* The best form for AUTO. */
	if (impl == CRYC_AES_IMPL_AUTO) {
		if (cryc_aesni_available())
			impl = CRYC_AES_IMPL_X86;
		else
			impl = CRYC_AES_IMPL_BITSLICE;
	}

	/* The portable form. */
	if (impl == CRYC_AES_IMPL_BITSLICE) {
		cryc_gcm_ghash(y, h, data, size);
		return 0;
	}

	/* The instructions, on a CPU that has them. */
	if (impl == CRYC_AES_IMPL_X86) {
		if (!cryc_aesni_available())
			return ENOTSUP;
		cryc_aesni_ghash(y, h, data, size);
		return 0;
	}

	/* Not a form. */
	return EINVAL;
}

/*
 * Expands key (16, 24 or 32 bytes) and computes H, in the best form.
 */
int
cryc_gcm_init(
	struct cryc_gcm *gcm,
	const uint8_t *key,
	size_t key_size)
{
	return cryc_gcm_init_impl(gcm, key, key_size, CRYC_AES_IMPL_AUTO);
}

/*
 * Expands key and computes H, in the form impl.
 */
int
cryc_gcm_init_impl(
	struct cryc_gcm *gcm,
	const uint8_t *key,
	size_t key_size,
	unsigned impl)
{
	uint8_t zero[GCM_BLOCK];
	int error;

	/* Starts from an all-zero structure, which is also what every failure leaves. */
	cryc_wipe(gcm, sizeof(*gcm));

	/* Expands the key (a wrong size, a missing key or a form that is not there is an error, with the cipher already wiped). */
	error = cryc_aes_init_impl(&gcm->aes, key, key_size, impl);
	if (error != 0) {
		cryc_wipe(gcm, sizeof(*gcm));
		return error;
	}

	/* H is the block cipher applied to the all-zero block (7.1, step 1). */
	memset(zero, 0, sizeof(zero));
	cryc_aes_encrypt_blocks(&gcm->aes, zero, gcm->h, 1);

	/* Succeeded: the key and H are ready. */
	return 0;
}

/*
 * Encrypts and authenticates (GCM-AE, 7.1, Algorithm 4).
 */
int
cryc_gcm_seal(
	const struct cryc_gcm *gcm,
	const uint8_t *iv,
	size_t iv_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	uint8_t *tag)
{
	uint8_t j0[GCM_BLOCK];
	uint8_t counter[GCM_BLOCK];
	int error;

	/* Refuses an empty IV and a message over the limits, before anything is written. */
	error = gcm_check_sizes(iv_size, aad_size, size);
	if (error != 0)
		return error;

	/* The pre-counter block J0. */
	gcm_make_j0(gcm, iv, iv_size, j0);

	/* The ciphertext: the counter mode starting at inc32(J0) (7.1, steps 3 and 4). */
	memcpy(counter, j0, sizeof(counter));
	gcm_inc32(counter);
	cryc_aes_ctr32_xor(&gcm->aes, counter, in, out, size);

	/* The tag over the additional data and the ciphertext just written. */
	gcm_make_tag(gcm, j0, aad, aad_size, out, size, tag);

	/* Clears the counter blocks from the stack. */
	cryc_wipe(j0, sizeof(j0));
	cryc_wipe(counter, sizeof(counter));

	/* Succeeded: out and tag are written. */
	return 0;
}

/*
 * Checks and decrypts (GCM-AD, 7.2, Algorithm 5).
 *
 * The tag is made from the ciphertext first.  The plaintext is then made a
 * chunk at a time in a scratch buffer and copied to out through a mask that
 * is all ones for a good tag and zero for a bad one, so a forged message
 * leaves nothing but zeros in out and nothing branches on the tag.
 */
int
cryc_gcm_open(
	const struct cryc_gcm *gcm,
	const uint8_t *iv,
	size_t iv_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	const uint8_t *tag)
{
	uint8_t j0[GCM_BLOCK];
	uint8_t counter[GCM_BLOCK];
	uint8_t expected[GCM_BLOCK];
	uint8_t scratch[GCM_OPEN_CHUNK];
	uint64_t good_mask64;
	uint32_t good_mask;
	uint32_t error_value;
	size_t offset;
	size_t take;
	size_t index;
	int equal;
	int error;

	/* Refuses an empty IV and a message over the limits, before anything is written. */
	error = gcm_check_sizes(iv_size, aad_size, size);
	if (error != 0)
		return error;

	/* The pre-counter block J0 and the tag the ciphertext should carry. */
	gcm_make_j0(gcm, iv, iv_size, j0);
	gcm_make_tag(gcm, j0, aad, aad_size, in, size, expected);

	/* All ones when the received tag is the expected one, zero otherwise. */
	equal = cryc_ct_equal(expected, tag, CRYC_GCM_TAG);
	good_mask = (uint32_t)0 - (uint32_t)equal;
	good_mask64 = (uint64_t)0 - (uint64_t)equal;

	/* The plaintext, a chunk at a time, kept only under the mask. */
	memcpy(counter, j0, sizeof(counter));
	gcm_inc32(counter);
	for (offset = 0; offset < size; offset += GCM_OPEN_CHUNK) {
		take = size - offset;
		if (take > GCM_OPEN_CHUNK)
			take = GCM_OPEN_CHUNK;
		cryc_aes_ctr32_xor(&gcm->aes, counter, in + offset, scratch, take);

		/* A word at a time, then the last bytes. */
		for (index = 0; index + 8U <= take; index += 8U)
			cryc_store_le64(out + offset + index, cryc_load_le64(scratch + index) & good_mask64);
		for (; index < take; index++)
			out[offset + index] = (uint8_t)(scratch[index] & (uint8_t)good_mask);
	}

	/* EBADMSG when the mask is zero and 0 when it is all ones, without a branch. */
	error_value = (uint32_t)EBADMSG & ~good_mask;
	error = (int)error_value;

	/* Clears the plaintext and the counter blocks from the stack. */
	cryc_wipe(scratch, sizeof(scratch));
	cryc_wipe(counter, sizeof(counter));
	cryc_wipe(expected, sizeof(expected));
	cryc_wipe(j0, sizeof(j0));

	/* Reports 0 for a good tag and EBADMSG for a bad one. */
	return error;
}

/*
 * Wipes the key and H.
 */
void
cryc_gcm_clear(
	struct cryc_gcm *gcm)
{
	/* The expanded key and H. */
	cryc_wipe(gcm, sizeof(*gcm));
}

/*
 * Checks the sizes of one call.
 *
 * The IV needs one byte or more, the IV and the additional data must have
 * a length in bits that fits 64 bits (7.1 uses it in the last GHASH block),
 * and the message is at most 2^32 - 2 blocks and leaves room for a tag in
 * size_t.
 */
static int
gcm_check_sizes(
	size_t iv_size,
	size_t aad_size,
	size_t size)
{
	/* An empty IV is refused (5.2.1.1: 1 <= len(IV)). */
	if (iv_size == 0)
		return EINVAL;

	/* An IV whose length in bits does not fit 64 bits. */
	if ((uint64_t)iv_size > GCM_LENGTH_MAX_BYTES)
		return EINVAL;

	/* Additional data whose length in bits does not fit 64 bits. */
	if ((uint64_t)aad_size > GCM_LENGTH_MAX_BYTES)
		return EINVAL;

	/* A message over 2^32 - 2 blocks, where the counter would reach J0 again. */
	if ((uint64_t)size > GCM_TEXT_MAX_BYTES)
		return EINVAL;

	/* A message so long that its size plus the tag does not fit size_t. */
	if (size > (size_t)-1 - CRYC_GCM_TAG)
		return EINVAL;

	/* Succeeded: the sizes are in range. */
	return 0;
}

/*
 * Makes the pre-counter block J0 from the IV (7.1, step 2).
 *
 * A 96-bit IV followed by 0^31 and 1 is J0.  Any other IV is absorbed by
 * GHASH, padded with zeros to a block boundary, followed by a block of 64
 * zero bits and the 64-bit length of the IV in bits.
 */
static void
gcm_make_j0(
	const struct cryc_gcm *gcm,
	const uint8_t *iv,
	size_t iv_size,
	uint8_t *j0)
{
	uint8_t length_block[GCM_BLOCK];

	/* The 96-bit IV: the IV, then the 32-bit value 1. */
	if (iv_size == CRYC_GCM_IV) {
		memcpy(j0, iv, CRYC_GCM_IV);
		cryc_store_be32(j0 + CRYC_GCM_IV, 1U);
		return;
	}

	/* Any other length: J0 = GHASH(IV || 0^(s+64) || [len(IV)]64). */
	memset(j0, 0, GCM_BLOCK);
	gcm_ghash(gcm, j0, iv, iv_size);
	memset(length_block, 0, sizeof(length_block));
	cryc_store_be64(length_block + 8, (uint64_t)iv_size * 8U);
	gcm_ghash(gcm, j0, length_block, sizeof(length_block));
}

/*
 * Makes the tag over the additional data and the ciphertext (7.1, steps 5
 * to 8): GHASH of A and C, each padded with zeros to a block boundary,
 * and the two lengths in bits as 64-bit integers, exclusive-ored with the
 * block cipher of J0 (GCTR of one block).
 */
static void
gcm_make_tag(
	const struct cryc_gcm *gcm,
	const uint8_t *j0,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *cipher,
	size_t size,
	uint8_t *tag)
{
	uint8_t state[GCM_BLOCK];
	uint8_t length_block[GCM_BLOCK];
	uint8_t mask[GCM_BLOCK];
	size_t index;

	/* The additional data, then the ciphertext, each padded to a block boundary. */
	memset(state, 0, sizeof(state));
	gcm_ghash(gcm, state, aad, aad_size);
	gcm_ghash(gcm, state, cipher, size);

	/* The block of the two bit lengths, len(A) then len(C). */
	cryc_store_be64(length_block, (uint64_t)aad_size * 8U);
	cryc_store_be64(length_block + 8, (uint64_t)size * 8U);
	gcm_ghash(gcm, state, length_block, sizeof(length_block));

	/* The block cipher of J0, the mask that hides the GHASH value. */
	cryc_aes_encrypt_blocks(&gcm->aes, j0, mask, 1);

	/* T = GCTR(J0, S) = E(J0) xor S, the full 16 bytes. */
	for (index = 0; index < GCM_BLOCK; index++)
		tag[index] = (uint8_t)(state[index] ^ mask[index]);

	/* The GHASH value and the mask are secret until they are the tag. */
	cryc_wipe(state, sizeof(state));
	cryc_wipe(mask, sizeof(mask));
}

/*
 * Absorbs data into the GHASH state y, with the form of the key: the
 * instructions when the AES of the key is in the AES-NI form (the CPU was
 * asked when the key was expanded, not here), the portable form otherwise.
 */
static void
gcm_ghash(
	const struct cryc_gcm *gcm,
	uint8_t *y,
	const uint8_t *data,
	size_t size)
{
	if (gcm->aes.impl == CRYC_AES_IMPL_X86)
		cryc_aesni_ghash(y, gcm->h, data, size);
	else
		cryc_gcm_ghash(y, gcm->h, data, size);
}

/*
 * Adds 1 modulo 2^32 to the last four bytes of a counter block (6.2,
 * inc32).
 */
static void
gcm_inc32(
	uint8_t *block)
{
	uint32_t value;

	/* The last four bytes as a big-endian integer, one more, wrapped. */
	value = cryc_load_be32(block + 12);
	value = value + 1U;
	cryc_store_be32(block + 12, value);
}

#if GCM_PRODUCTS

/*
 * Reverses the order of the 64 bits of a word: swaps of neighbouring
 * fields of 1, 2, 4, 8, 16 and 32 bits.
 */
static uint64_t
gcm_reverse64(
	uint64_t word)
{
	/* Neighbouring bits, pairs, nibbles, bytes and 16-bit fields change places. */
	word = ((word & CRYC_U64(0x55555555U, 0x55555555U)) << 1) | ((word >> 1) & CRYC_U64(0x55555555U, 0x55555555U));
	word = ((word & CRYC_U64(0x33333333U, 0x33333333U)) << 2) | ((word >> 2) & CRYC_U64(0x33333333U, 0x33333333U));
	word = ((word & CRYC_U64(0x0f0f0f0fU, 0x0f0f0f0fU)) << 4) | ((word >> 4) & CRYC_U64(0x0f0f0f0fU, 0x0f0f0f0fU));
	word = ((word & CRYC_U64(0x00ff00ffU, 0x00ff00ffU)) << 8) | ((word >> 8) & CRYC_U64(0x00ff00ffU, 0x00ff00ffU));
	word = ((word & CRYC_U64(0x0000ffffU, 0x0000ffffU)) << 16) | ((word >> 16) & CRYC_U64(0x0000ffffU, 0x0000ffffU));

	/* The two halves change places. */
	return (word << 32) | (word >> 32);
}

/*
 * The low 64 bits of the carry-less product x * y (the product of the two
 * polynomials over GF(2) whose coefficients are the bits), made with
 * integer multiplications.
 *
 * Each operand is split into four parts by the position of its bits mod 4,
 * x0..x3 and y0..y3.  The integer product of two of them puts the
 * coefficient of the position p + q (p and q the positions of two bits)
 * as a sum with carries, and the carry-less product wants the same sum
 * without carries, that is its lowest bit.  A product of x_a and y_b has
 * its terms at positions that are congruent to a + b mod 4.  The number of
 * terms that fall on one position is at most 15 for the positions up to
 * 59, so the sum stays in the 4 bits that start at the position and does
 * not carry into the next position of the same class.  For the positions
 * 60 to 63 up to 16 terms fall on one position, and the carry of the sum
 * goes to bit 64 or higher, which a 64-bit product drops.  So the lowest
 * bit of every position up to 63 is right.  The products of the pairs
 * with the same class of the result are exclusive-ored (the sums are
 * added mod 2 there, which is what the lowest bit needs) and the bits
 * outside the class are then cleared.  This is the low half only: the high
 * half would collect carries into the wrong positions, so it is made by
 * gcm_product_high64 from the reversed operands.
 *
 * Procedure referenced: the construction of a constant-time carry-less
 * multiplication from integer multiplications with holes in the
 * operands, as described in the notes of the BearSSL project on constant-
 * time GHASH (bearssl.org, "Constant-Time Crypto", section on GHASH), and
 * src/hash/ghash_ctmul64.c of BearSSL 0.6, whose steps this product and
 * gcm_absorb are close to: Copyright (c) 2016 Thomas Pornin, MIT License
 * (BearSSL-LICENSE in this directory).
 */
static uint64_t
gcm_product_low64(
	uint64_t x,
	uint64_t y)
{
	uint64_t x0;
	uint64_t x1;
	uint64_t x2;
	uint64_t x3;
	uint64_t y0;
	uint64_t y1;
	uint64_t y2;
	uint64_t y3;
	uint64_t z0;
	uint64_t z1;
	uint64_t z2;
	uint64_t z3;

	/* The parts of the operands: the bits at the positions 0, 1, 2 and 3 mod 4. */
	x0 = x & GCM_CLASS0;
	x1 = x & GCM_CLASS1;
	x2 = x & GCM_CLASS2;
	x3 = x & GCM_CLASS3;
	y0 = y & GCM_CLASS0;
	y1 = y & GCM_CLASS1;
	y2 = y & GCM_CLASS2;
	y3 = y & GCM_CLASS3;

	/* The pairs whose positions add to 0, 1, 2 and 3 mod 4. */
	z0 = (x0 * y0) ^ (x1 * y3) ^ (x2 * y2) ^ (x3 * y1);
	z1 = (x0 * y1) ^ (x1 * y0) ^ (x2 * y3) ^ (x3 * y2);
	z2 = (x0 * y2) ^ (x1 * y1) ^ (x2 * y0) ^ (x3 * y3);
	z3 = (x0 * y3) ^ (x1 * y2) ^ (x2 * y1) ^ (x3 * y0);

	/* Keeps only the lowest bit of each sum, the bit of the class. */
	z0 &= GCM_CLASS0;
	z1 &= GCM_CLASS1;
	z2 &= GCM_CLASS2;
	z3 &= GCM_CLASS3;

	/* The four classes are the product. */
	return z0 | z1 | z2 | z3;
}

/*
 * The high 64 bits of the carry-less product of x and y, given the two
 * operands with their bits in reverse order.  The bit reversal of a
 * 128-bit carry-less product of two 64-bit operands is the product of the
 * reversed operands, shifted by one position (the reversal of 64 bits
 * puts the product of the two top coefficients at the position 0 of the
 * reversed product), so the high 64 bits of the product are the reversal
 * of the low 64 bits of the product of the reversed operands, shifted
 * right by one.  The high half is not taken from an integer
 * multiplication of the operands (the high half of a machine product or an
 * unsigned __int128 product): above the position 63 more than 15 terms
 * fall on one position and the sums would carry into the neighbouring
 * classes.
 */
static uint64_t
gcm_product_high64(
	uint64_t x_reversed,
	uint64_t y_reversed)
{
	/* The low half of the product of the reversed operands, reversed back. */
	return gcm_reverse64(gcm_product_low64(x_reversed, y_reversed)) >> 1;
}

/*
 * Makes the words of the subkey: the halves of H, their sum and the
 * reversals.
 */
static void
gcm_make_subkey(
	struct gcm_subkey *subkey,
	const uint8_t *h)
{
	/* The two halves of H as big-endian integers (the leftmost bit of h[0] is the highest bit). */
	subkey->high = cryc_load_be64(h);
	subkey->low = cryc_load_be64(h + 8);

	/* The sum of the halves, for the middle product of Karatsuba's splitting. */
	subkey->sum = subkey->high ^ subkey->low;

	/* The reversals, for the high halves of the three products. */
	subkey->high_reversed = gcm_reverse64(subkey->high);
	subkey->low_reversed = gcm_reverse64(subkey->low);
	subkey->sum_reversed = gcm_reverse64(subkey->sum);
}

/*
 * y = (y xor block) * H.
 *
 * A 128-bit value is held as two big-endian 64-bit halves, so that the
 * coefficient of x^i of GCM's polynomial (the leftmost bit is x^0) is bit
 * 127 - i.  The product of two 128-bit values is made from three products
 * of 64-bit halves with Karatsuba's splitting (a1 b1, a0 b0 and (a1 + a0)
 * (b1 + b0)), each as a low and a high half.  The coefficient of x^d of
 * the 255-bit result then sits at bit 254 - d, so the 256-bit product
 * v3:v2:v1:v0 (v3 the most significant) is shifted left by one bit to put
 * x^d at bit 255 - d: the high 128 bits (v3:v2) hold the degrees below 128
 * and the low 128 bits (v1:v0), called L, the degrees from 128 up.  The
 * reduction modulo x^128 + x^7 + x^2 + x + 1 replaces x^(128 + k) by
 * x^(k + 7) + x^(k + 2) + x^(k + 1) + x^k: L shifted right by 0, 1, 2
 * and 7 bits is added to the high half.  The terms of L whose image has a
 * degree of 128 or more again (the last bits of L) are added into L first,
 * with the three left shifts by 127, 126 and 121 bits (L2 in the code).
 *
 * Procedure referenced: the splitting of Karatsuba, the reduction by
 * x^128 + x^7 + x^2 + x + 1 of NIST SP 800-38D 6.3, and the reflected
 * form of the product of S. Gueron and M. Kounavis, "Intel Carry-Less
 * Multiplication Instruction and its Usage for Computing the GCM Mode"
 * (Intel white paper, rev. 2.02, 2014), 5.1 to 5.3: the algorithm only.
 */
static void
gcm_absorb(
	uint64_t *y_high,
	uint64_t *y_low,
	const struct gcm_subkey *subkey,
	uint64_t block_high,
	uint64_t block_low)
{
	uint64_t a1;
	uint64_t a0;
	uint64_t a2;
	uint64_t low_low;
	uint64_t low_high;
	uint64_t high_low;
	uint64_t high_high;
	uint64_t mid_low;
	uint64_t mid_high;
	uint64_t v0;
	uint64_t v1;
	uint64_t v2;
	uint64_t v3;

	/* The operand: the state with the block added, and the sum of its halves. */
	a1 = *y_high ^ block_high;
	a0 = *y_low ^ block_low;
	a2 = a0 ^ a1;

	/* The three products of Karatsuba's splitting, each as its low and high 64 bits. */
	low_low = gcm_product_low64(a0, subkey->low);
	low_high = gcm_product_high64(gcm_reverse64(a0), subkey->low_reversed);
	high_low = gcm_product_low64(a1, subkey->high);
	high_high = gcm_product_high64(gcm_reverse64(a1), subkey->high_reversed);
	mid_low = gcm_product_low64(a2, subkey->sum);
	mid_high = gcm_product_high64(gcm_reverse64(a2), subkey->sum_reversed);

	/* The middle product without the two outer ones. */
	mid_low ^= low_low ^ high_low;
	mid_high ^= low_high ^ high_high;

	/* The 256-bit product v3:v2:v1:v0, v3 the most significant. */
	v0 = low_low;
	v1 = low_high ^ mid_low;
	v2 = high_low ^ mid_high;
	v3 = high_high;

	/* The shift left by one bit. */
	v3 = (v3 << 1) | (v2 >> 63);
	v2 = (v2 << 1) | (v1 >> 63);
	v1 = (v1 << 1) | (v0 >> 63);
	v0 = v0 << 1;

	/* L2 = L + L << 127 + L << 126 + L << 121, on the low 128 bits v1:v0 (only v1 changes). */
	v1 ^= (v0 << 63) ^ (v0 << 62) ^ (v0 << 57);

	/* The high 128 bits take L2 + L2 >> 1 + L2 >> 2 + L2 >> 7. */
	v2 ^= v0 ^ (v0 >> 1) ^ (v1 << 63) ^ (v0 >> 2) ^ (v1 << 62) ^ (v0 >> 7) ^ (v1 << 57);
	v3 ^= v1 ^ (v1 >> 1) ^ (v1 >> 2) ^ (v1 >> 7);

	/* The new state. */
	*y_high = v3;
	*y_low = v2;
}

#endif
