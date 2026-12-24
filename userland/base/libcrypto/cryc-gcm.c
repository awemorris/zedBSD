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
 * operand (x86-64, arm64, riscv64) it is made of integer products: a block
 * is read as a big-endian 128-bit integer, whose carry-less product with H
 * read the same way holds the coefficients of the product in reverse
 * order; the low 126 bits of H are cut into six 21-bit pieces and the data
 * into pieces of 43, 43 and 42 bits, each split into the three classes of
 * its bit positions modulo 3; the integer product of two classes keeps
 * every column count below 8, so its parity bits are the carry-less
 * product, and the 18 piece products, with the two top bits of H as masks,
 * are combined with exclusive ors and reduced by the polynomial of 6.3.
 * On every other machine it is Algorithm 1 written with 64-bit halves,
 * every "if" of the algorithm being a mask.  Either way no branch and no
 * address depends on the hash subkey or on the data.  The counter mode is
 * that of cryc-aes.h.  A tag is always 16 bytes (t = 128).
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
 * Algorithm 1 with masks.  A build of the tests may set GCM_PRODUCTS itself
 * to choose the form.
 */
#ifndef GCM_PRODUCTS
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64) || (defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64)
#define GCM_PRODUCTS		1
#else
#define GCM_PRODUCTS		0
#endif
#endif

/*
 * The high 64-bit half of the reduction constant R of Algorithm 1: R is
 * 11100001 followed by 120 zero bits.
 *
 * Values referenced: NIST SP 800-38D (November 2007) 6.3, the constant R.
 */
#define GCM_R_HIGH		CRYC_U64(0xe1000000U, 0x00000000U)

#if GCM_PRODUCTS

/*
 * The integer-product form reads a block as a big-endian 128-bit integer,
 * held as two uint64_t with the low word first: word 1 is the first eight
 * bytes and word 0 the last eight.  Bit t of that integer is the coefficient
 * of u^(127 - t), the mirror of the order of 6.3, so no bit of a block has to
 * be moved.  The carry-less product of two such integers holds in bit t the
 * coefficient of u^(254 - t) of the polynomial product, and only the
 * reduction by the modulus of 6.3 depends on that order.
 */

/* The bits of one word of a block integer. */
#define GCM_WORD_BITS		64U

/* The words of a block integer, 128 bits. */
#define GCM_FIELD_WORDS		2U

/*
 * The spacing of the bit positions of one class.  With 3, the column counts
 * of an integer product of two classes fit the 3 bits up to the next column
 * of the same class.
 */
#define GCM_SPACING		3U

/* The pieces the low 126 bits of H are cut into, 21 bits each (6 x 21 = 126). */
#define GCM_KEY_PIECES		6U

/*
 * The bits of a piece of H.  Each class of a 21-bit piece has 7 bits, so a
 * column of one integer product counts at most 7 bit pairs, which fits 3
 * bits.  22 bits would allow 8 and lose the parity.
 */
#define GCM_KEY_PIECE_BITS	21U

/* The mask of a piece of H. */
#define GCM_KEY_PIECE_MASK	0x1fffffU

/*
 * The bits of a full piece of data (the third has 42).  A piece of 43 bits
 * times a piece of 21 keeps an integer product of their classes within 64
 * bits.
 */
#define GCM_DATA_PIECE_BITS	43U

/* The mask of a full piece of data. */
#define GCM_DATA_PIECE_MASK	CRYC_U64(0x7ffU, 0xffffffffU)

/* The bit positions 0, 3, 6, ..., 63: those congruent to 0 modulo 3. */
#define GCM_RESIDUE_0		CRYC_U64(0x92492492U, 0x49249249U)

/* The bit positions congruent to 1 modulo 3. */
#define GCM_RESIDUE_1		CRYC_U64(0x24924924U, 0x92492492U)

/* The bit positions congruent to 2 modulo 3. */
#define GCM_RESIDUE_2		CRYC_U64(0x49249249U, 0x24924924U)

/*
 * The hash subkey prepared for the multiplication: its low 126 bits, in the
 * mirror order, cut into six 21-bit pieces, each split into the three
 * classes of its bit positions modulo 3, and its two top bits, 126 and 127,
 * as masks.  It lives for one GHASH call.
 */
struct gcm_spread_key {
	uint64_t class_word[GCM_KEY_PIECES][GCM_SPACING];
	uint64_t top_mask[2];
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

/* Reads a 16-byte block as a big-endian 128-bit integer. */
static void gcm_load_mirror(const uint8_t *block, uint64_t *mirror);

/* Writes such an integer back as a 16-byte block. */
static void gcm_store_mirror(const uint64_t *mirror, uint8_t *block);

/* Cuts and splits the hash subkey for the multiplication. */
static void gcm_spread_key(const uint64_t *subkey, struct gcm_spread_key *key);

/* Multiplies a block integer by the prepared hash subkey, in the field of 6.3. */
static void gcm_mirror_multiply(const struct gcm_spread_key *key, const uint64_t *value, uint64_t *product);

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

	/* Absorbs the one block x into a zero state, (0 xor x) * y, and hands the state out. */
	memset(state, 0, sizeof(state));
	cryc_gcm_ghash(state, y, x, GCM_BLOCK);
	memcpy(out, state, GCM_BLOCK);
	cryc_wipe(state, sizeof(state));
}

/*
 * Absorbs size bytes into the GHASH state y with hash subkey h (6.4,
 * Algorithm 2): for each 16-byte block X_i, y = (y xor X_i) * h.  A last
 * partial block is padded with zeros on the right (7.1, step 5).
 *
 * data may be NULL only when size is 0.  Constant time in h, y and the
 * data; the time depends on size.
 *
 * Procedure referenced: NIST SP 800-38D (November 2007) 6.4, Algorithm 2
 * (GHASH): the data is taken as 128-bit blocks X_1 to X_m (the padding of
 * 7.1, step 5, fills a short last one); Y starts at the caller's y (the
 * zero block for a new hash); for each i, Y = (Y xor X_i) * H with the
 * product of 6.3; the last Y is the result.
 */
void
cryc_gcm_ghash(
	uint8_t *y,
	const uint8_t *h,
	const uint8_t *data,
	size_t size)
{
	struct gcm_spread_key key;
	uint64_t subkey[GCM_FIELD_WORDS];
	uint64_t state[GCM_FIELD_WORDS];
	uint64_t input[GCM_FIELD_WORDS];
	uint8_t block[GCM_BLOCK];
	size_t offset;

	/* No data leaves y unchanged, and data may then be NULL. */
	if (size == 0)
		return;

	/* Prepares the hash subkey once for all the blocks. */
	gcm_load_mirror(h, subkey);
	gcm_spread_key(subkey, &key);

	/* Takes the state into mirror order, where it stays until the last block is absorbed. */
	gcm_load_mirror(y, state);

	/* Each whole block, read straight from the data: state = (state xor X_i) * H. */
	for (offset = 0; size - offset >= GCM_BLOCK; offset += GCM_BLOCK) {
		gcm_load_mirror(data + offset, input);
		state[0] ^= input[0];
		state[1] ^= input[1];
		gcm_mirror_multiply(&key, state, state);
	}

	/* A last partial block, padded with zeros on the right. */
	if (offset < size) {
		memset(block, 0, sizeof(block));
		memcpy(block, data + offset, size - offset);
		gcm_load_mirror(block, input);
		state[0] ^= input[0];
		state[1] ^= input[1];
		gcm_mirror_multiply(&key, state, state);
	}

	/* Publishes the new state. */
	gcm_store_mirror(state, y);

	/* Every one of these holds H, the state or the data. */
	cryc_wipe(&key, sizeof(key));
	cryc_wipe(subkey, sizeof(subkey));
	cryc_wipe(state, sizeof(state));
	cryc_wipe(input, sizeof(input));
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
	uint64_t iv_bytes;
	uint64_t aad_bytes;
	uint64_t text_bytes;

	/* The sizes as 64-bit numbers, the type of the limits, also where size_t has 32 bits. */
	iv_bytes = (uint64_t)iv_size;
	aad_bytes = (uint64_t)aad_size;
	text_bytes = (uint64_t)size;

	/* An empty IV is refused (5.2.1.1: 1 <= len(IV)). */
	if (iv_size == 0)
		return EINVAL;

	/* An IV whose length in bits does not fit 64 bits. */
	if (iv_bytes > GCM_LENGTH_MAX_BYTES)
		return EINVAL;

	/* Additional data whose length in bits does not fit 64 bits. */
	if (aad_bytes > GCM_LENGTH_MAX_BYTES)
		return EINVAL;

	/* A message over 2^32 - 2 blocks, where the counter would reach J0 again. */
	if (text_bytes > GCM_TEXT_MAX_BYTES)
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
 * Reads a 16-byte block as a big-endian 128-bit integer, low word first.
 */
static void
gcm_load_mirror(
	const uint8_t *block,
	uint64_t *mirror)
{
	/* The last eight bytes are the low word. */
	mirror[0] = cryc_load_be64(block + 8);
	mirror[1] = cryc_load_be64(block);
}

/*
 * Writes a block integer back as 16 bytes, the reverse of gcm_load_mirror.
 */
static void
gcm_store_mirror(
	const uint64_t *mirror,
	uint8_t *block)
{
	/* The high word first. */
	cryc_store_be64(block, mirror[1]);
	cryc_store_be64(block + 8, mirror[0]);
}

/*
 * Prepares the hash subkey, given as a block integer: its low 126 bits as
 * six pieces of 21 bits, each split into its three classes, and bits 126 and
 * 127 as masks of all ones or zero.
 */
static void
gcm_spread_key(
	const uint64_t *subkey,
	struct gcm_spread_key *key)
{
	uint64_t piece;
	unsigned int piece_index;
	unsigned int position;
	unsigned int word;
	unsigned int shift;

	/* Piece i stands at bit 21 i; the one at bit 63 takes its upper bits from the next word. */
	for (piece_index = 0; piece_index < GCM_KEY_PIECES; piece_index++) {
		/* The word the piece starts in, and its bit there, moved down to bit 0. */
		position = GCM_KEY_PIECE_BITS * piece_index;
		word = position / GCM_WORD_BITS;
		shift = position % GCM_WORD_BITS;
		piece = subkey[word] >> shift;

		/* A piece that runs past its word takes its upper bits from the next one (the choice depends on i only). */
		if (shift > GCM_WORD_BITS - GCM_KEY_PIECE_BITS)
			piece |= subkey[word + 1U] << (GCM_WORD_BITS - shift);

		/* The three classes of the piece. */
		piece &= GCM_KEY_PIECE_MASK;
		key->class_word[piece_index][0] = piece & GCM_RESIDUE_0;
		key->class_word[piece_index][1] = piece & GCM_RESIDUE_1;
		key->class_word[piece_index][2] = piece & GCM_RESIDUE_2;
	}

	/* The two top bits, each as a mask made without a branch. */
	key->top_mask[0] = (uint64_t)0 - ((subkey[1] >> 62) & 1U);
	key->top_mask[1] = (uint64_t)0 - (subkey[1] >> 63);
}

/*
 * value * H in the field of 6.3, with value, H and the product held as
 * big-endian block integers (the mirror order).  value is read before
 * product is written, so they may be the same array.
 *
 * First the carry-less product of the two 128-bit integers, 255 bits in
 * wide_0 to wide_3.  The data is cut into pieces of 43, 43 and 42 bits and
 * the low 126 bits of H into six pieces of 21 bits.  A class of a data piece
 * (the bits at positions congruent to it modulo 3) times a class of a piece
 * of H is an ordinary integer product: the factors are below 2^43 and 2^21,
 * so it is exact in 64 bits.  Its bits can only be at positions congruent to
 * the sum of the two classes modulo 3, and the number of bit pairs that add
 * up to one position is at most the size of a class of the 21-bit piece, 7.
 * That count fits the 3 bits up to the next position of the class, so the
 * integer carries never reach it and the bit at that position is the parity
 * of the count, the coefficient of the carry-less product.  The three
 * products whose classes add to r modulo 3 are XORed (not added, so the
 * counts stay apart), only the positions of class r are kept, and the three
 * classes together are the carry-less product of the two pieces.  Piece i of
 * H times data piece k stands at offset 21 i + 43 k, at most 191, and has at
 * most 63 bits.  Bits 126 and 127 of H are in no piece: the data shifted by
 * 126 and 127 is added under a mask of each.  The 18 products are written
 * out with constant shifts, so that no loop and no call is left among them.
 *
 * Then the reduction.  In the mirror order the terms of degree 0 to 127 of
 * the polynomial product are wide >> 127, and those of degree 128 up, a
 * polynomial of degree at most 126 to be multiplied by u^128, are the low
 * 127 bits of wide shifted up by one.  Since u^128 = 1 + u + u^2 + u^7 and
 * multiplying by u^k is a shift down by k here, they are XORed in at those
 * four shifts.  The bits that leave the low end are terms of degree 128 up
 * again, at most 6 of them, and are folded once more in the same way.
 *
 * The steps of this function, its own way of computing that product: (1)
 * start the unreduced 255-bit product with the two top bits of H; (2) for
 * each of the three pieces of the value, XOR in its carry-less product with
 * each of the six pieces of H at the sum of their bit positions; (3) replace
 * the terms of degree 128 up by their multiple of u^7 + u^2 + u + 1, twice.
 *
 * Procedure referenced: NIST SP 800-38D (November 2007) 6.3, the product
 * X * H in GF(2^128) modulo u^128 + u^7 + u^2 + u + 1.
 *
 * Procedure referenced: the idea of making a carry-less product from
 * integer multiplications of operands whose bits are spaced apart:
 * T. Pornin, BearSSL 0.6, src/hash/ghash_ctmul64.c (bmul64), and
 * src/hash/ghash_ctmul.c (the comment near the top of the file, on taking
 * the bits three apart).
 */
static void
gcm_mirror_multiply(
	const struct gcm_spread_key *key,
	const uint64_t *value,
	uint64_t *product)
{
	uint64_t low;
	uint64_t high;
	uint64_t piece;
	uint64_t data_0;
	uint64_t data_1;
	uint64_t data_2;
	uint64_t class_0;
	uint64_t class_1;
	uint64_t class_2;
	uint64_t part;
	uint64_t wide_0;
	uint64_t wide_1;
	uint64_t wide_2;
	uint64_t wide_3;
	uint64_t above_0;
	uint64_t above_1;
	uint64_t below_0;
	uint64_t below_1;
	uint64_t folded_0;
	uint64_t folded_1;
	uint64_t overflow;

	/* The two words of the value. */
	low = value[0];
	high = value[1];

	/* The unreduced product starts as the data times the top bits 126 and 127 of H. */
	wide_0 = 0;
	wide_1 = ((low << 62) & key->top_mask[0]) ^ ((low << 63) & key->top_mask[1]);
	wide_2 = (((low >> 2) | (high << 62)) & key->top_mask[0]) ^ (((low >> 1) | (high << 63)) & key->top_mask[1]);
	wide_3 = ((high >> 2) & key->top_mask[0]) ^ ((high >> 1) & key->top_mask[1]);

	/* Data piece 0, bits 0 to 42, and its three classes. */
	piece = low & GCM_DATA_PIECE_MASK;
	data_0 = piece & GCM_RESIDUE_0;
	data_1 = piece & GCM_RESIDUE_1;
	data_2 = piece & GCM_RESIDUE_2;

	/* Data piece 0 times piece 0 of H, at offset 0. */
	class_0 = (key->class_word[0][0] * data_0) ^ (key->class_word[0][1] * data_2) ^ (key->class_word[0][2] * data_1);
	class_1 = (key->class_word[0][0] * data_1) ^ (key->class_word[0][1] * data_0) ^ (key->class_word[0][2] * data_2);
	class_2 = (key->class_word[0][0] * data_2) ^ (key->class_word[0][1] * data_1) ^ (key->class_word[0][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_0 ^= part;

	/* Data piece 0 times piece 1 of H, at offset 21. */
	class_0 = (key->class_word[1][0] * data_0) ^ (key->class_word[1][1] * data_2) ^ (key->class_word[1][2] * data_1);
	class_1 = (key->class_word[1][0] * data_1) ^ (key->class_word[1][1] * data_0) ^ (key->class_word[1][2] * data_2);
	class_2 = (key->class_word[1][0] * data_2) ^ (key->class_word[1][1] * data_1) ^ (key->class_word[1][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_0 ^= part << 21;
	wide_1 ^= part >> 43;

	/* Data piece 0 times piece 2 of H, at offset 42. */
	class_0 = (key->class_word[2][0] * data_0) ^ (key->class_word[2][1] * data_2) ^ (key->class_word[2][2] * data_1);
	class_1 = (key->class_word[2][0] * data_1) ^ (key->class_word[2][1] * data_0) ^ (key->class_word[2][2] * data_2);
	class_2 = (key->class_word[2][0] * data_2) ^ (key->class_word[2][1] * data_1) ^ (key->class_word[2][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_0 ^= part << 42;
	wide_1 ^= part >> 22;

	/* Data piece 0 times piece 3 of H, at offset 63. */
	class_0 = (key->class_word[3][0] * data_0) ^ (key->class_word[3][1] * data_2) ^ (key->class_word[3][2] * data_1);
	class_1 = (key->class_word[3][0] * data_1) ^ (key->class_word[3][1] * data_0) ^ (key->class_word[3][2] * data_2);
	class_2 = (key->class_word[3][0] * data_2) ^ (key->class_word[3][1] * data_1) ^ (key->class_word[3][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_0 ^= part << 63;
	wide_1 ^= part >> 1;

	/* Data piece 0 times piece 4 of H, at offset 84. */
	class_0 = (key->class_word[4][0] * data_0) ^ (key->class_word[4][1] * data_2) ^ (key->class_word[4][2] * data_1);
	class_1 = (key->class_word[4][0] * data_1) ^ (key->class_word[4][1] * data_0) ^ (key->class_word[4][2] * data_2);
	class_2 = (key->class_word[4][0] * data_2) ^ (key->class_word[4][1] * data_1) ^ (key->class_word[4][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 20;
	wide_2 ^= part >> 44;

	/* Data piece 0 times piece 5 of H, at offset 105. */
	class_0 = (key->class_word[5][0] * data_0) ^ (key->class_word[5][1] * data_2) ^ (key->class_word[5][2] * data_1);
	class_1 = (key->class_word[5][0] * data_1) ^ (key->class_word[5][1] * data_0) ^ (key->class_word[5][2] * data_2);
	class_2 = (key->class_word[5][0] * data_2) ^ (key->class_word[5][1] * data_1) ^ (key->class_word[5][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 41;
	wide_2 ^= part >> 23;

	/* Data piece 1, bits 43 to 85, and its three classes. */
	piece = ((low >> GCM_DATA_PIECE_BITS) | (high << (GCM_WORD_BITS - GCM_DATA_PIECE_BITS))) & GCM_DATA_PIECE_MASK;
	data_0 = piece & GCM_RESIDUE_0;
	data_1 = piece & GCM_RESIDUE_1;
	data_2 = piece & GCM_RESIDUE_2;

	/* Data piece 1 times piece 0 of H, at offset 43. */
	class_0 = (key->class_word[0][0] * data_0) ^ (key->class_word[0][1] * data_2) ^ (key->class_word[0][2] * data_1);
	class_1 = (key->class_word[0][0] * data_1) ^ (key->class_word[0][1] * data_0) ^ (key->class_word[0][2] * data_2);
	class_2 = (key->class_word[0][0] * data_2) ^ (key->class_word[0][1] * data_1) ^ (key->class_word[0][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_0 ^= part << 43;
	wide_1 ^= part >> 21;

	/* Data piece 1 times piece 1 of H, at offset 64. */
	class_0 = (key->class_word[1][0] * data_0) ^ (key->class_word[1][1] * data_2) ^ (key->class_word[1][2] * data_1);
	class_1 = (key->class_word[1][0] * data_1) ^ (key->class_word[1][1] * data_0) ^ (key->class_word[1][2] * data_2);
	class_2 = (key->class_word[1][0] * data_2) ^ (key->class_word[1][1] * data_1) ^ (key->class_word[1][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part;

	/* Data piece 1 times piece 2 of H, at offset 85. */
	class_0 = (key->class_word[2][0] * data_0) ^ (key->class_word[2][1] * data_2) ^ (key->class_word[2][2] * data_1);
	class_1 = (key->class_word[2][0] * data_1) ^ (key->class_word[2][1] * data_0) ^ (key->class_word[2][2] * data_2);
	class_2 = (key->class_word[2][0] * data_2) ^ (key->class_word[2][1] * data_1) ^ (key->class_word[2][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 21;
	wide_2 ^= part >> 43;

	/* Data piece 1 times piece 3 of H, at offset 106. */
	class_0 = (key->class_word[3][0] * data_0) ^ (key->class_word[3][1] * data_2) ^ (key->class_word[3][2] * data_1);
	class_1 = (key->class_word[3][0] * data_1) ^ (key->class_word[3][1] * data_0) ^ (key->class_word[3][2] * data_2);
	class_2 = (key->class_word[3][0] * data_2) ^ (key->class_word[3][1] * data_1) ^ (key->class_word[3][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 42;
	wide_2 ^= part >> 22;

	/* Data piece 1 times piece 4 of H, at offset 127. */
	class_0 = (key->class_word[4][0] * data_0) ^ (key->class_word[4][1] * data_2) ^ (key->class_word[4][2] * data_1);
	class_1 = (key->class_word[4][0] * data_1) ^ (key->class_word[4][1] * data_0) ^ (key->class_word[4][2] * data_2);
	class_2 = (key->class_word[4][0] * data_2) ^ (key->class_word[4][1] * data_1) ^ (key->class_word[4][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 63;
	wide_2 ^= part >> 1;

	/* Data piece 1 times piece 5 of H, at offset 148. */
	class_0 = (key->class_word[5][0] * data_0) ^ (key->class_word[5][1] * data_2) ^ (key->class_word[5][2] * data_1);
	class_1 = (key->class_word[5][0] * data_1) ^ (key->class_word[5][1] * data_0) ^ (key->class_word[5][2] * data_2);
	class_2 = (key->class_word[5][0] * data_2) ^ (key->class_word[5][1] * data_1) ^ (key->class_word[5][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_2 ^= part << 20;
	wide_3 ^= part >> 44;

	/* Data piece 2, the 42 bits from 86 up, and its three classes. */
	piece = high >> (2U * GCM_DATA_PIECE_BITS - GCM_WORD_BITS);
	data_0 = piece & GCM_RESIDUE_0;
	data_1 = piece & GCM_RESIDUE_1;
	data_2 = piece & GCM_RESIDUE_2;

	/* Data piece 2 times piece 0 of H, at offset 86. */
	class_0 = (key->class_word[0][0] * data_0) ^ (key->class_word[0][1] * data_2) ^ (key->class_word[0][2] * data_1);
	class_1 = (key->class_word[0][0] * data_1) ^ (key->class_word[0][1] * data_0) ^ (key->class_word[0][2] * data_2);
	class_2 = (key->class_word[0][0] * data_2) ^ (key->class_word[0][1] * data_1) ^ (key->class_word[0][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 22;
	wide_2 ^= part >> 42;

	/* Data piece 2 times piece 1 of H, at offset 107. */
	class_0 = (key->class_word[1][0] * data_0) ^ (key->class_word[1][1] * data_2) ^ (key->class_word[1][2] * data_1);
	class_1 = (key->class_word[1][0] * data_1) ^ (key->class_word[1][1] * data_0) ^ (key->class_word[1][2] * data_2);
	class_2 = (key->class_word[1][0] * data_2) ^ (key->class_word[1][1] * data_1) ^ (key->class_word[1][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_1 ^= part << 43;
	wide_2 ^= part >> 21;

	/* Data piece 2 times piece 2 of H, at offset 128. */
	class_0 = (key->class_word[2][0] * data_0) ^ (key->class_word[2][1] * data_2) ^ (key->class_word[2][2] * data_1);
	class_1 = (key->class_word[2][0] * data_1) ^ (key->class_word[2][1] * data_0) ^ (key->class_word[2][2] * data_2);
	class_2 = (key->class_word[2][0] * data_2) ^ (key->class_word[2][1] * data_1) ^ (key->class_word[2][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_2 ^= part;

	/* Data piece 2 times piece 3 of H, at offset 149. */
	class_0 = (key->class_word[3][0] * data_0) ^ (key->class_word[3][1] * data_2) ^ (key->class_word[3][2] * data_1);
	class_1 = (key->class_word[3][0] * data_1) ^ (key->class_word[3][1] * data_0) ^ (key->class_word[3][2] * data_2);
	class_2 = (key->class_word[3][0] * data_2) ^ (key->class_word[3][1] * data_1) ^ (key->class_word[3][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_2 ^= part << 21;
	wide_3 ^= part >> 43;

	/* Data piece 2 times piece 4 of H, at offset 170. */
	class_0 = (key->class_word[4][0] * data_0) ^ (key->class_word[4][1] * data_2) ^ (key->class_word[4][2] * data_1);
	class_1 = (key->class_word[4][0] * data_1) ^ (key->class_word[4][1] * data_0) ^ (key->class_word[4][2] * data_2);
	class_2 = (key->class_word[4][0] * data_2) ^ (key->class_word[4][1] * data_1) ^ (key->class_word[4][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_2 ^= part << 42;
	wide_3 ^= part >> 22;

	/* Data piece 2 times piece 5 of H, at offset 191. */
	class_0 = (key->class_word[5][0] * data_0) ^ (key->class_word[5][1] * data_2) ^ (key->class_word[5][2] * data_1);
	class_1 = (key->class_word[5][0] * data_1) ^ (key->class_word[5][1] * data_0) ^ (key->class_word[5][2] * data_2);
	class_2 = (key->class_word[5][0] * data_2) ^ (key->class_word[5][1] * data_1) ^ (key->class_word[5][2] * data_0);
	part = (class_0 & GCM_RESIDUE_0) | (class_1 & GCM_RESIDUE_1) | (class_2 & GCM_RESIDUE_2);
	wide_2 ^= part << 63;
	wide_3 ^= part >> 1;

	/* The terms of degree 128 up, moved to the top of two words (the lowest bit is zero). */
	above_0 = wide_0 << 1;
	above_1 = (wide_1 << 1) | (wide_0 >> 63);

	/* The terms below degree 128, which are bits 127 to 254 of the product. */
	below_0 = (wide_1 >> 63) | (wide_2 << 1);
	below_1 = (wide_2 >> 63) | (wide_3 << 1);

	/* The higher terms times 1 + u + u^2 + u^7. */
	folded_0 = above_0 ^ ((above_0 >> 1) | (above_1 << 63)) ^ ((above_0 >> 2) | (above_1 << 62)) ^ ((above_0 >> 7) | (above_1 << 57));
	folded_1 = above_1 ^ (above_1 >> 1) ^ (above_1 >> 2) ^ (above_1 >> 7);

	/* What fell off the low end is degree 128 up again, folded once more into the high word. */
	overflow = (above_0 << 63) ^ (above_0 << 62) ^ (above_0 << 57);
	overflow ^= (overflow >> 1) ^ (overflow >> 2) ^ (overflow >> 7);

	/* The product in the field. */
	product[0] = below_0 ^ folded_0;
	product[1] = below_1 ^ folded_1 ^ overflow;
}

#endif
