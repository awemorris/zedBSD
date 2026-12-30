/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-CMAC (NIST SP 800-38B, May 2005; RFC 4493).
 *
 * The section numbers in the comments of this file are those of
 * SP 800-38B.  The message is chained a block at a time as CBC-MAC does
 * (6.2), and the last block is masked with the first subkey when it is a full
 * block and with the second when it is padded, so that the two cases cannot
 * give one MAC.
 */

#include <string.h>

#include "cryc-cmac.h"

/* The bytes of a block. */
#define CMAC_BLOCK		16U

/* The constant R_128 the doubling adds when a bit falls off the top (5.3). */
#define CMAC_R128		0x87U

/* The first byte of the padding of a short last block (6.2 step 4). */
#define CMAC_PAD		0x80U

/* Doubles a block in GF(2^128). */
static void cmac_double(const uint8_t *in, uint8_t *out);

/* Chains one block of the message. */
static void cmac_chain(struct cryc_cmac *cmac, const uint8_t *block);

/*
 * Expands key and starts a message, in the best form.
 */
int
cryc_cmac_init(
	struct cryc_cmac *cmac,
	const uint8_t *key,
	size_t key_size)
{
	int error;

	/* Takes the best form this CPU has. */
	error = cryc_cmac_init_impl(cmac, key, key_size, CRYC_AES_IMPL_AUTO);
	if (error != 0)
		return error;

	/* Succeeded: the key is ready and the message is empty. */
	return 0;
}

/*
 * Expands key and makes the two subkeys, in the form impl.
 */
int
cryc_cmac_init_impl(
	struct cryc_cmac *cmac,
	const uint8_t *key,
	size_t key_size,
	unsigned impl)
{
	uint8_t zero[CMAC_BLOCK];
	uint8_t l[CMAC_BLOCK];
	int error;

	/* Starts from an all-zero structure, which is also what every failure leaves. */
	cryc_wipe(cmac, sizeof(*cmac));

	/* Expands the key; a wrong size or a form that is not there leaves the structure wiped. */
	error = cryc_aes_init_impl(&cmac->aes, key, key_size, impl);
	if (error != 0) {
		cryc_wipe(cmac, sizeof(*cmac));
		return error;
	}

	/* The subkeys K1 and K2 come from the encryption of the zero block (6.1). */
	memset(zero, 0, sizeof(zero));
	cryc_aes_encrypt_blocks(&cmac->aes, zero, l, 1);
	cmac_double(l, cmac->k1);
	cmac_double(cmac->k1, cmac->k2);
	cryc_wipe(l, sizeof(l));

	/* Succeeded: the key and the subkeys are ready. */
	return 0;
}

/*
 * Adds bytes to the message.
 */
void
cryc_cmac_update(
	struct cryc_cmac *cmac,
	const uint8_t *data,
	size_t size)
{
	size_t take;

	/* Takes the bytes into the block held back, chaining it only when more bytes follow. */
	while (size != 0U) {
		/* A full block with more to come is not the last one. */
		if (cmac->used == CMAC_BLOCK) {
			cmac_chain(cmac, cmac->block);
			cmac->used = 0U;
		}

		/* Whole blocks that cannot be the last one are chained straight from the input. */
		while (cmac->used == 0U && size > CMAC_BLOCK) {
			cmac_chain(cmac, data);
			data += CMAC_BLOCK;
			size -= CMAC_BLOCK;
		}

		/* The rest fills the block held back. */
		take = CMAC_BLOCK - cmac->used;
		if (take > size)
			take = size;
		memcpy(cmac->block + cmac->used, data, take);
		cmac->used += take;
		data += take;
		size -= take;
	}
}

/*
 * Writes the MAC and starts a new message.
 */
void
cryc_cmac_final(
	struct cryc_cmac *cmac,
	uint8_t *mac)
{
	uint8_t last[CMAC_BLOCK];
	const uint8_t *subkey;
	size_t index;

	/* A full last block takes K1; a short one, or none at all, is padded and takes K2 (6.2 step 4). */
	memset(last, 0, sizeof(last));
	memcpy(last, cmac->block, cmac->used);
	subkey = cmac->k1;
	if (cmac->used != CMAC_BLOCK) {
		last[cmac->used] = CMAC_PAD;
		subkey = cmac->k2;
	}

	/* Adds the subkey to the last block. */
	for (index = 0U; index < CMAC_BLOCK; index++)
		last[index] = (uint8_t)(last[index] ^ subkey[index]);

	/* The last block is chained like the others, and the chain is the MAC (6.2 step 6). */
	cmac_chain(cmac, last);
	memcpy(mac, cmac->chain, CMAC_BLOCK);

	/* Starts the next message with the same key. */
	cryc_wipe(cmac->chain, sizeof(cmac->chain));
	cryc_wipe(cmac->block, sizeof(cmac->block));
	cryc_wipe(last, sizeof(last));
	cmac->used = 0U;
}

/*
 * Wipes the key, the subkeys and the state.
 */
void
cryc_cmac_clear(
	struct cryc_cmac *cmac)
{
	/* Everything in the structure is secret. */
	cryc_wipe(cmac, sizeof(*cmac));
}

/* Doubles a block in GF(2^128): a shift left by one bit, and R_128 added when the top bit was set, by a mask. */
static void
cmac_double(
	const uint8_t *in,
	uint8_t *out)
{
	unsigned carry;
	unsigned next;
	unsigned mask;
	size_t index;

	/* All ones when the top bit is set. */
	mask = 0U - (unsigned)(in[0] >> 7);

	/* Shifts from the last byte, the bit that leaves a byte entering the one before. */
	carry = 0U;
	for (index = CMAC_BLOCK; index != 0U; index--) {
		next = (unsigned)(in[index - 1U] >> 7);
		out[index - 1U] = (uint8_t)(((unsigned)in[index - 1U] << 1) | carry);
		carry = next;
	}

	/* Reduces. */
	out[CMAC_BLOCK - 1U] = (uint8_t)(out[CMAC_BLOCK - 1U] ^ (CMAC_R128 & mask));
}

/* Chains one block: the chain becomes the encryption of the chain added to the block. */
static void
cmac_chain(
	struct cryc_cmac *cmac,
	const uint8_t *block)
{
	size_t index;

	/* Adds the block to the chain. */
	for (index = 0U; index < CMAC_BLOCK; index++)
		cmac->chain[index] = (uint8_t)(cmac->chain[index] ^ block[index]);

	/* Encrypts the chain, which is the chaining value of the next block. */
	cryc_aes_encrypt_blocks(&cmac->aes, cmac->chain, cmac->chain, 1);
}
