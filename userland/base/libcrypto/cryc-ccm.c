/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-CCM (NIST SP 800-38C, May 2004; RFC 3610).
 *
 * The section numbers in the comments of this file are those of RFC 3610.
 * The tag is the CBC-MAC of a first block that holds the nonce and the length
 * of the message, the additional data and the plaintext (2.2), encrypted with
 * the first block of the key stream; the message is encrypted with the key
 * stream that follows (2.3).  The counter of the key stream takes the L bytes
 * after the nonce, and the size limits keep it from reaching into the nonce.
 */

#include <string.h>

#include "cryc-ccm.h"

/* The bytes of a block. */
#define CCM_BLOCK		16U

/* The bytes of a block after the flags, which the nonce and the length field of L bytes share (2.2). */
#define CCM_FIELD_BYTES		15U

/* The flag of B_0 that says additional data follows (2.2). */
#define CCM_FLAG_AAD		64U

/* The bytes of the length of the additional data at the start of its first block (2.2). */
#define CCM_AAD_LENGTH		2U

/* The most blocks one call encrypts: the counter of the key stream has 32 bits and its first value is for the tag. */
#define CCM_TEXT_MAX_BLOCKS	0xfffffffeU

/* Checks the sizes of one call; returns 0 or EINVAL. */
static int ccm_check_sizes(size_t nonce_size, size_t aad_size, size_t size, size_t tag_size);

/* Makes the CBC-MAC of the first block and the additional data. */
static void ccm_start(const struct cryc_ccm *ccm, const uint8_t *nonce, size_t nonce_size, const uint8_t *aad, size_t aad_size, size_t size, size_t tag_size, uint8_t *mac);

/* Adds data to the CBC-MAC, padding its last block with zeros. */
static void ccm_chain(const struct cryc_ccm *ccm, uint8_t *mac, const uint8_t *data, size_t size);

/* Makes the counter block A_0 of the key stream. */
static void ccm_counter(const uint8_t *nonce, size_t nonce_size, uint8_t *counter);

/* Makes the tag from the CBC-MAC and the first block of the key stream. */
static void ccm_tag(const struct cryc_ccm *ccm, const uint8_t *counter, const uint8_t *mac, uint8_t *tag, size_t tag_size);

/*
 * Expands key, in the best form.
 */
int
cryc_ccm_init(
	struct cryc_ccm *ccm,
	const uint8_t *key,
	size_t key_size)
{
	int error;

	/* Takes the best form this CPU has. */
	error = cryc_ccm_init_impl(ccm, key, key_size, CRYC_AES_IMPL_AUTO);
	if (error != 0)
		return error;

	/* Succeeded: the key is ready. */
	return 0;
}

/*
 * Expands key, in the form impl.
 */
int
cryc_ccm_init_impl(
	struct cryc_ccm *ccm,
	const uint8_t *key,
	size_t key_size,
	unsigned impl)
{
	int error;

	/* Starts from an all-zero structure, which is also what every failure leaves. */
	cryc_wipe(ccm, sizeof(*ccm));

	/* Expands the key; a wrong size or a form that is not there leaves the structure wiped. */
	error = cryc_aes_init_impl(&ccm->aes, key, key_size, impl);
	if (error != 0) {
		cryc_wipe(ccm, sizeof(*ccm));
		return error;
	}

	/* Succeeded: the key is ready. */
	return 0;
}

/*
 * Encrypts and authenticates a message.
 */
int
cryc_ccm_seal(
	const struct cryc_ccm *ccm,
	const uint8_t *nonce,
	size_t nonce_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	uint8_t *tag,
	size_t tag_size)
{
	uint8_t mac[CCM_BLOCK];
	uint8_t counter[CCM_BLOCK];
	int error;

	/* Refuses sizes out of the limits before anything is written. */
	error = ccm_check_sizes(nonce_size, aad_size, size, tag_size);
	if (error != 0)
		return error;

	/* The CBC-MAC is taken over the plaintext before out, which may be in, is written. */
	ccm_start(ccm, nonce, nonce_size, aad, aad_size, size, tag_size, mac);
	ccm_chain(ccm, mac, in, size);

	/* The tag is the CBC-MAC encrypted with the key stream block A_0. */
	ccm_counter(nonce, nonce_size, counter);
	ccm_tag(ccm, counter, mac, tag, tag_size);

	/* The message takes the key stream from A_1. */
	counter[CCM_BLOCK - 1U] = 1U;
	cryc_aes_ctr32_xor(&ccm->aes, counter, in, out, size);

	/* Clears the CBC-MAC and the counter block from the stack. */
	cryc_wipe(mac, sizeof(mac));
	cryc_wipe(counter, sizeof(counter));

	/* Succeeded: out and tag are written. */
	return 0;
}

/*
 * Decrypts a message and checks its tag.
 */
int
cryc_ccm_open(
	const struct cryc_ccm *ccm,
	const uint8_t *nonce,
	size_t nonce_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	const uint8_t *tag,
	size_t tag_size)
{
	uint8_t mac[CCM_BLOCK];
	uint8_t counter[CCM_BLOCK];
	uint8_t expected[CCM_BLOCK];
	int equal;
	int error;

	/* Refuses sizes out of the limits before anything is written. */
	error = ccm_check_sizes(nonce_size, aad_size, size, tag_size);
	if (error != 0)
		return error;

	/* Decrypts first, as CCM authenticates the plaintext and out may be in. */
	ccm_counter(nonce, nonce_size, counter);
	counter[CCM_BLOCK - 1U] = 1U;
	cryc_aes_ctr32_xor(&ccm->aes, counter, in, out, size);

	/* The CBC-MAC the plaintext should carry. */
	ccm_start(ccm, nonce, nonce_size, aad, aad_size, size, tag_size, mac);
	ccm_chain(ccm, mac, out, size);

	/* The tag that goes with that CBC-MAC. */
	ccm_counter(nonce, nonce_size, counter);
	ccm_tag(ccm, counter, mac, expected, tag_size);

	/* A forged message leaves only zeros in out. */
	equal = cryc_ct_equal(expected, tag, tag_size);
	error = 0;
	if (!equal) {
		cryc_wipe(out, size);
		error = EBADMSG;
	}

	/* Clears the CBC-MAC, the expected tag and the counter block from the stack. */
	cryc_wipe(mac, sizeof(mac));
	cryc_wipe(expected, sizeof(expected));
	cryc_wipe(counter, sizeof(counter));

	/* Reports 0 for a good tag and EBADMSG for a bad one. */
	return error;
}

/*
 * Wipes the key.
 */
void
cryc_ccm_clear(
	struct cryc_ccm *ccm)
{
	/* The expanded key. */
	cryc_wipe(ccm, sizeof(*ccm));
}

/*
 * Checks the sizes of one call.
 *
 * The nonce has 7 to 13 bytes, the tag an even number from 4 to 16, the
 * additional data fits the two byte length, and the message fits both the
 * length field (L bytes) and the 32-bit counter of the key stream.
 */
static int
ccm_check_sizes(
	size_t nonce_size,
	size_t aad_size,
	size_t size,
	size_t tag_size)
{
	uint64_t text_bytes;
	uint64_t over;
	size_t length_bytes;

	/* The nonce and the tag. */
	if (nonce_size < CRYC_CCM_NONCE_MIN || nonce_size > CRYC_CCM_NONCE_MAX)
		return EINVAL;
	if (tag_size < CRYC_CCM_TAG_MIN || tag_size > CRYC_CCM_TAG_MAX)
		return EINVAL;
	if (tag_size % 2U != 0U)
		return EINVAL;

	/* The additional data whose length takes two bytes. */
	if (aad_size > CRYC_CCM_AAD_MAX)
		return EINVAL;

	/* A message whose length does not fit the L bytes of the length field. */
	text_bytes = (uint64_t)size;
	length_bytes = CCM_FIELD_BYTES - nonce_size;
	over = 0U;
	if (length_bytes < sizeof(text_bytes))
		over = text_bytes >> (8U * length_bytes);
	if (over != 0U)
		return EINVAL;

	/* A message that would wrap the counter of the key stream. */
	if (text_bytes > (uint64_t)CCM_TEXT_MAX_BLOCKS * (uint64_t)CCM_BLOCK)
		return EINVAL;

	/* Succeeded: the sizes are in the limits. */
	return 0;
}

/* Makes the CBC-MAC of B_0 and, when there is any, of the length and the additional data (2.2). */
static void
ccm_start(
	const struct cryc_ccm *ccm,
	const uint8_t *nonce,
	size_t nonce_size,
	const uint8_t *aad,
	size_t aad_size,
	size_t size,
	size_t tag_size,
	uint8_t *mac)
{
	uint8_t block[CCM_BLOCK];
	uint64_t text_bytes;
	size_t length_bytes;
	size_t index;
	size_t take;
	unsigned flags;

	/* The flags of B_0: whether additional data follows, the tag size and the size of the length field. */
	length_bytes = CCM_FIELD_BYTES - nonce_size;
	flags = 8U * (unsigned)((tag_size - 2U) / 2U) + (unsigned)(length_bytes - 1U);
	if (aad_size != 0U)
		flags |= CCM_FLAG_AAD;

	/* B_0 is the flags, the nonce and the length of the message in big-endian order. */
	memset(block, 0, sizeof(block));
	block[0] = (uint8_t)flags;
	memcpy(block + 1, nonce, nonce_size);
	text_bytes = (uint64_t)size;
	for (index = 0U; index < length_bytes; index++)
		block[CCM_BLOCK - 1U - index] = (uint8_t)(text_bytes >> (8U * index));

	/* X_1 is the encryption of B_0. */
	cryc_aes_encrypt_blocks(&ccm->aes, block, mac, 1);

	/* The additional data starts with its length, in the first of its blocks. */
	if (aad_size != 0U) {
		memset(block, 0, sizeof(block));
		cryc_store_be16(block, (uint32_t)aad_size);
		take = CCM_BLOCK - CCM_AAD_LENGTH;
		if (take > aad_size)
			take = aad_size;
		memcpy(block + CCM_AAD_LENGTH, aad, take);
		ccm_chain(ccm, mac, block, sizeof(block));
		ccm_chain(ccm, mac, aad + take, aad_size - take);
	}

	/* Clears the block from the stack. */
	cryc_wipe(block, sizeof(block));
}

/* Adds data to the CBC-MAC a block at a time; a short last block is padded with zeros, which leave the MAC bytes unchanged. */
static void
ccm_chain(
	const struct cryc_ccm *ccm,
	uint8_t *mac,
	const uint8_t *data,
	size_t size)
{
	size_t offset;
	size_t take;
	size_t index;

	/* Each block of the data, the last one maybe partial. */
	for (offset = 0U; offset < size; offset += take) {
		take = size - offset;
		if (take > CCM_BLOCK)
			take = CCM_BLOCK;

		/* Adds the block and encrypts the MAC, the chaining value of the next block. */
		for (index = 0U; index < take; index++)
			mac[index] = (uint8_t)(mac[index] ^ data[offset + index]);
		cryc_aes_encrypt_blocks(&ccm->aes, mac, mac, 1);
	}
}

/* Makes A_0: the flags of the counter blocks, the nonce and a counter of zero (2.3). */
static void
ccm_counter(
	const uint8_t *nonce,
	size_t nonce_size,
	uint8_t *counter)
{
	/* The flags hold only the size of the counter. */
	memset(counter, 0, CCM_BLOCK);
	counter[0] = (uint8_t)(CCM_FIELD_BYTES - nonce_size - 1U);
	memcpy(counter + 1, nonce, nonce_size);
}

/* Writes the tag: the CBC-MAC added to the key stream block of counter. */
static void
ccm_tag(
	const struct cryc_ccm *ccm,
	const uint8_t *counter,
	const uint8_t *mac,
	uint8_t *tag,
	size_t tag_size)
{
	uint8_t stream[CCM_BLOCK];
	size_t index;

	/* S_0 is the encryption of the counter block. */
	cryc_aes_encrypt_blocks(&ccm->aes, counter, stream, 1);

	/* The tag takes the first bytes. */
	for (index = 0U; index < tag_size; index++)
		tag[index] = (uint8_t)(mac[index] ^ stream[index]);

	/* Clears the key stream from the stack. */
	cryc_wipe(stream, sizeof(stream));
}
