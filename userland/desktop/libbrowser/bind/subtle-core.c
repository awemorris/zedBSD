/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cryptography of SubtleCrypto (bind/subtle-core.h), over libcrypto's inner calls: the hashes and HMAC and HKDF
 * of cryc-hash.h, the curve P-256 of cryc-ecp.h and cryc-ecc.h, AES and AES-GCM of cryc-aes.h and cryc-gcm.h.  A
 * curve is made for each call (it is 4 KiB: the heap's, not the stack's), so that the functions keep no state and
 * run on any thread.
 */

#include "bind/subtle-core.h"

#include "userland/base/libcrypto/cryc-aes.h"
#include "userland/base/libcrypto/cryc-bn.h"
#include "userland/base/libcrypto/cryc-ecc.h"
#include "userland/base/libcrypto/cryc-ecp.h"
#include "userland/base/libcrypto/cryc-gcm.h"
#include "userland/base/libcrypto/cryc-hash.h"
#include "userland/base/libcrypto/cryc-os.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The limbs of a P-256 scalar. */
#define SUBTLE_EC_LIMBS 8U

static enum cryc_hash_id subtle_hash_id(int hash);
static struct cryc_ecp *subtle_curve_open(void);
static void subtle_curve_close(struct cryc_ecp *curve);
static int subtle_tag_valid(size_t tag_size);
static void subtle_ctr_increment(uint8_t counter[SUBTLE_BLOCK], unsigned length_bits);
static int subtle_base64url_value(char character);

/* The base64url alphabet. */
static const char subtle_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/* Gives libcrypto's hash number of one of this file's, CRYC_HASH_NONE for any other. */
static enum cryc_hash_id
subtle_hash_id(
	int hash)
{
	/* The four the interface has. */
	if (hash == SUBTLE_HASH_SHA1)
		return CRYC_HASH_SHA1;
	if (hash == SUBTLE_HASH_SHA256)
		return CRYC_HASH_SHA256;
	if (hash == SUBTLE_HASH_SHA384)
		return CRYC_HASH_SHA384;
	if (hash == SUBTLE_HASH_SHA512)
		return CRYC_HASH_SHA512;
	return CRYC_HASH_NONE;
}

/* Makes the curve P-256 ready for a call; NULL when memory is short. */
static struct cryc_ecp *
subtle_curve_open(void)
{
	struct cryc_ecp *curve;

	curve = malloc(sizeof(*curve));
	if (curve == NULL)
		return NULL;
	if (cryc_ecp_init(curve, CRYC_CURVE_P256) != 0) {
		free(curve);
		return NULL;
	}
	return curve;
}

/* Lets a curve go. */
static void
subtle_curve_close(
	struct cryc_ecp *curve)
{
	free(curve);
}

/* Hashes in to out. */
int
subtle_core_digest(
	int hash,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	size_t *out_size)
{
	enum cryc_hash_id id;
	int error;

	/* The hash. */
	id = subtle_hash_id(hash);
	if (id == CRYC_HASH_NONE)
		return ENOTSUP;
	error = cryc_hash_digest(id, in, size, out);
	if (error != 0)
		return error;
	*out_size = cryc_hash_size(id);

	/* Succeeded: the digest is written. */
	return 0;
}

/* HMAC of data under key. */
int
subtle_core_hmac(
	int hash,
	const uint8_t *key,
	size_t key_size,
	const uint8_t *data,
	size_t size,
	uint8_t *out,
	size_t *out_size)
{
	enum cryc_hash_id id;
	int error;

	/* The hash. */
	id = subtle_hash_id(hash);
	if (id == CRYC_HASH_NONE)
		return ENOTSUP;
	error = cryc_hmac(id, key, key_size, data, size, out);
	if (error != 0)
		return error;
	*out_size = cryc_hash_size(id);

	/* Succeeded: the MAC is written. */
	return 0;
}

/* HKDF: extract, then expand. */
int
subtle_core_hkdf(
	int hash,
	const uint8_t *ikm,
	size_t ikm_size,
	const uint8_t *salt,
	size_t salt_size,
	const uint8_t *info,
	size_t info_size,
	uint8_t *out,
	size_t out_size)
{
	uint8_t prk[SUBTLE_DIGEST_MAX];
	enum cryc_hash_id id;
	size_t length;
	int error;

	/* The hash, and the longest output (255 blocks of it). */
	id = subtle_hash_id(hash);
	if (id == CRYC_HASH_NONE)
		return ENOTSUP;
	length = cryc_hash_size(id);
	if (out_size > 255U * length)
		return EINVAL;

	/* The pseudorandom key, then the output keying material. */
	error = cryc_hkdf_extract(id, salt, salt_size, ikm, ikm_size, prk);
	if (error != 0)
		return error;
	error = cryc_hkdf_expand(id, prk, length, info, info_size, out, out_size);
	cryc_wipe(prk, sizeof(prk));
	return error;
}

/* PBKDF2: each block of the output is the xor of the chain of the HMACs of the one before. */
int
subtle_core_pbkdf2(
	int hash,
	const uint8_t *password,
	size_t password_size,
	const uint8_t *salt,
	size_t salt_size,
	uint32_t iterations,
	uint8_t *out,
	size_t out_size,
	int (*stopped)(void *context),
	void *context)
{
	struct cryc_hmac base;
	struct cryc_hmac work;
	uint8_t block[SUBTLE_DIGEST_MAX];
	uint8_t chain[SUBTLE_DIGEST_MAX];
	uint8_t counter[4];
	enum cryc_hash_id id;
	size_t length;
	size_t done;
	size_t take;
	size_t index;
	uint32_t number;
	uint32_t round;
	uint32_t steps;
	int asked;
	int ended;
	int error;

	/* The hash, and the arguments RFC 8018 5.2 refuses. */
	id = subtle_hash_id(hash);
	if (id == CRYC_HASH_NONE)
		return ENOTSUP;
	if (iterations == 0U)
		return EINVAL;
	if (out_size == 0U)
		return 0;
	length = cryc_hash_size(id);
	if (out_size / length >= 0xffffffffU)
		return EINVAL;

	/* The password's key is prepared once, and each use is a copy of it (a structure of values). */
	error = cryc_hmac_init(&base, id, password, password_size);
	if (error != 0)
		return error;

	/* Each block T_i = U_1 xor ... xor U_c, U_1 = HMAC(password, salt || INT(i)), U_j = HMAC(password, U_(j-1)). */
	done = 0;
	steps = 0;
	ended = 0;
	for (number = 1U; done < out_size; number++) {
		counter[0] = (uint8_t)(number >> 24);
		counter[1] = (uint8_t)(number >> 16);
		counter[2] = (uint8_t)(number >> 8);
		counter[3] = (uint8_t)number;
		work = base;
		cryc_hmac_update(&work, salt, salt_size);
		cryc_hmac_update(&work, counter, sizeof(counter));
		cryc_hmac_final(&work, chain);
		memcpy(block, chain, length);
		for (round = 1U; round < iterations; round++) {
			work = base;
			cryc_hmac_update(&work, chain, length);
			cryc_hmac_final(&work, chain);
			for (index = 0; index < length; index++)
				block[index] = (uint8_t)(block[index] ^ chain[index]);

			/* A long derivation is left when the caller says so, asked every 1024 rounds. */
			steps++;
			if (steps >= 1024U && stopped != NULL) {
				steps = 0;
				asked = stopped(context);
				if (asked != 0) {
					ended = 1;
					break;
				}
			}
		}
		if (ended)
			break;

		/* The block's bytes the output has room for. */
		take = out_size - done;
		if (take > length)
			take = length;
		memcpy(out + done, block, take);
		done += take;
	}

	/* The password's key and the chain are secret. */
	cryc_hmac_clear(&base);
	cryc_wipe(&work, sizeof(work));
	cryc_wipe(block, sizeof(block));
	cryc_wipe(chain, sizeof(chain));

	/* A derivation that was left keeps none of its output. */
	if (ended) {
		cryc_wipe(out, done);
		return ECANCELED;
	}

	/* Succeeded: the output is made. */
	return 0;
}

/* Makes a P-256 key pair. */
int
subtle_core_ec_generate(
	uint8_t d[SUBTLE_EC_PRIVATE],
	uint8_t pub[SUBTLE_EC_PUBLIC])
{
	struct cryc_ecp *curve;
	int error;

	curve = subtle_curve_open();
	if (curve == NULL)
		return ENOMEM;
	error = cryc_ecc_keygen(curve, d, pub, cryc_os_random, NULL);
	subtle_curve_close(curve);
	return error;
}

/* Computes the public point of a private key. */
int
subtle_core_ec_public(
	const uint8_t d[SUBTLE_EC_PRIVATE],
	uint8_t pub[SUBTLE_EC_PUBLIC])
{
	struct cryc_ecp_point point;
	struct cryc_ecp *curve;
	uint32_t scalar[SUBTLE_EC_LIMBS];
	int error;

	/* The curve, and the scalar, which is in [1, n - 1]. */
	curve = subtle_curve_open();
	if (curve == NULL)
		return ENOMEM;
	error = cryc_bn_decode(scalar, SUBTLE_EC_LIMBS, d, SUBTLE_EC_PRIVATE);
	if (error != 0 || cryc_bn_is_zero(scalar, SUBTLE_EC_LIMBS) != 0U || cryc_bn_lt(scalar, curve->order.modulus, SUBTLE_EC_LIMBS) == 0U) {
		cryc_wipe(scalar, sizeof(scalar));
		subtle_curve_close(curve);
		return EINVAL;
	}

	/* Q = d * G. */
	cryc_ecp_mul_base(curve, &point, scalar);
	error = cryc_ecp_encode(curve, &point, pub, SUBTLE_EC_PUBLIC);
	cryc_wipe(scalar, sizeof(scalar));
	cryc_wipe(&point, sizeof(point));
	subtle_curve_close(curve);
	return error == 0 ? 0 : EINVAL;
}

/* Checks a point's encoding and that it is on the curve. */
int
subtle_core_ec_check(
	const uint8_t *pub,
	size_t size)
{
	struct cryc_ecp_point point;
	struct cryc_ecp *curve;
	int error;

	curve = subtle_curve_open();
	if (curve == NULL)
		return ENOMEM;
	error = cryc_ecp_decode(curve, &point, pub, size);
	subtle_curve_close(curve);
	return error;
}

/* The ECDH shared secret. */
int
subtle_core_ecdh(
	const uint8_t d[SUBTLE_EC_PRIVATE],
	const uint8_t *peer,
	size_t peer_size,
	uint8_t shared[32])
{
	struct cryc_ecp *curve;
	int error;

	curve = subtle_curve_open();
	if (curve == NULL)
		return ENOMEM;
	error = cryc_ecc_ecdh(curve, d, peer, peer_size, shared);
	subtle_curve_close(curve);
	return error == 0 ? 0 : EINVAL;
}

/* Tells whether a tag size is one WebCrypto allows (4, 8, 12, 13, 14, 15 or 16 bytes). */
static int
subtle_tag_valid(
	size_t tag_size)
{
	return tag_size == 4U || tag_size == 8U || (tag_size >= 12U && tag_size <= 16U);
}

/* Encrypts and authenticates; the tag is made whole and cut to its size. */
int
subtle_core_gcm_seal(
	const uint8_t *key,
	size_t key_size,
	const uint8_t *iv,
	size_t iv_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	size_t tag_size,
	uint8_t *out)
{
	struct cryc_gcm gcm;
	uint8_t tag[CRYC_GCM_TAG];
	int error;

	/* The arguments. */
	if (!subtle_tag_valid(tag_size) || iv_size == 0U)
		return EINVAL;
	error = cryc_gcm_init(&gcm, key, key_size);
	if (error != 0)
		return error;

	/* The ciphertext, then the first tag_size bytes of the tag. */
	error = cryc_gcm_seal(&gcm, iv, iv_size, aad, aad_size, in, size, out, tag);
	if (error == 0)
		memcpy(out + size, tag, tag_size);
	cryc_gcm_clear(&gcm);
	cryc_wipe(tag, sizeof(tag));
	return error;
}

/* Checks and decrypts. */
int
subtle_core_gcm_open(
	const uint8_t *key,
	size_t key_size,
	const uint8_t *iv,
	size_t iv_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	size_t tag_size,
	uint8_t *out)
{
	struct cryc_gcm gcm;
	uint8_t tag[CRYC_GCM_TAG];
	uint8_t *scratch;
	size_t length;
	int error;

	/* The arguments: the input holds the tag at its end. */
	if (!subtle_tag_valid(tag_size) || iv_size == 0U || size < tag_size)
		return EINVAL;
	length = size - tag_size;
	error = cryc_gcm_init(&gcm, key, key_size);
	if (error != 0)
		return error;

	/* A whole tag is what the library checks. */
	if (tag_size == CRYC_GCM_TAG) {
		error = cryc_gcm_open(&gcm, iv, iv_size, aad, aad_size, in, length, out, in + length);
		cryc_gcm_clear(&gcm);
		return error;
	}

	/*
	 * A shorter tag: the keystream's xor is its own inverse, so sealing the ciphertext gives the plaintext; sealing
	 * the plaintext gives the ciphertext again with the whole tag, whose first bytes are compared with the received.
	 */
	scratch = malloc(length + 1U);
	if (scratch == NULL) {
		cryc_gcm_clear(&gcm);
		return ENOMEM;
	}
	memcpy(scratch, in, length);
	error = cryc_gcm_seal(&gcm, iv, iv_size, aad, aad_size, scratch, length, out, tag);
	if (error == 0)
		error = cryc_gcm_seal(&gcm, iv, iv_size, aad, aad_size, out, length, scratch, tag);
	if (error == 0 && cryc_ct_equal(tag, in + length, tag_size) == 0) {
		cryc_wipe(out, length);
		error = EBADMSG;
	}
	cryc_wipe(scratch, length);
	free(scratch);
	cryc_gcm_clear(&gcm);
	cryc_wipe(tag, sizeof(tag));
	return error;
}

/* Adds one to the rightmost length_bits bits of a counter block, as a big-endian number that wraps. */
static void
subtle_ctr_increment(
	uint8_t counter[SUBTLE_BLOCK],
	unsigned length_bits)
{
	unsigned position;
	unsigned take;
	unsigned bits;
	uint8_t mask;
	uint8_t low;

	/* From the last byte: the bits of the counter that the byte holds, and a carry into the next when they wrap. */
	position = SUBTLE_BLOCK;
	bits = length_bits;
	while (bits > 0U && position > 0U) {
		position--;
		take = bits >= 8U ? 8U : bits;
		mask = take == 8U ? 0xffU : (uint8_t)((1U << take) - 1U);
		low = (uint8_t)((counter[position] + 1U) & mask);
		counter[position] = (uint8_t)((counter[position] & (uint8_t)~mask) | low);
		if (low != 0U)
			return;
		bits -= take;
	}
}

/* Encrypts or decrypts with AES in counter mode. */
int
subtle_core_aes_ctr(
	const uint8_t *key,
	size_t key_size,
	const uint8_t counter[SUBTLE_BLOCK],
	unsigned length_bits,
	const uint8_t *in,
	size_t size,
	uint8_t *out)
{
	struct cryc_aes aes;
	uint8_t block[SUBTLE_BLOCK];
	uint8_t stream[SUBTLE_BLOCK];
	size_t blocks;
	size_t done;
	size_t take;
	size_t index;
	int error;

	/* The counter's width, and that fewer than 64 bits do not wrap within the message. */
	if (length_bits < 1U || length_bits > 128U)
		return EINVAL;
	blocks = size / SUBTLE_BLOCK + (size % SUBTLE_BLOCK != 0U ? 1U : 0U);
	if (length_bits < 64U && (uint64_t)blocks > ((uint64_t)1U << length_bits))
		return EINVAL;
	error = cryc_aes_init(&aes, key, key_size);
	if (error != 0)
		return error;

	/* Each block: the encrypted counter xor the data. */
	memcpy(block, counter, SUBTLE_BLOCK);
	for (done = 0; done < size; done += SUBTLE_BLOCK) {
		cryc_aes_encrypt_blocks(&aes, block, stream, 1U);
		take = size - done;
		if (take > SUBTLE_BLOCK)
			take = SUBTLE_BLOCK;
		for (index = 0; index < take; index++)
			out[done + index] = (uint8_t)(in[done + index] ^ stream[index]);
		subtle_ctr_increment(block, length_bits);
	}

	/* The key and the keystream are secret. */
	cryc_aes_clear(&aes);
	cryc_wipe(block, sizeof(block));
	cryc_wipe(stream, sizeof(stream));
	return 0;
}

/* Compares two byte strings in constant time. */
int
subtle_core_equal(
	const uint8_t *a,
	const uint8_t *b,
	size_t size)
{
	return cryc_ct_equal(a, b, size);
}

/* The length of base64url text without padding. */
size_t
subtle_core_base64url_length(
	size_t size)
{
	return (size / 3U) * 4U + (size % 3U == 0U ? 0U : size % 3U + 1U);
}

/* Writes base64url text without padding. */
void
subtle_core_base64url_encode(
	const uint8_t *in,
	size_t size,
	char *out)
{
	uint32_t group;
	size_t index;
	size_t at;

	/* Three bytes make four characters. */
	at = 0;
	for (index = 0; index + 3U <= size; index += 3U) {
		group = ((uint32_t)in[index] << 16) | ((uint32_t)in[index + 1U] << 8) | in[index + 2U];
		out[at++] = subtle_alphabet[(group >> 18) & 63U];
		out[at++] = subtle_alphabet[(group >> 12) & 63U];
		out[at++] = subtle_alphabet[(group >> 6) & 63U];
		out[at++] = subtle_alphabet[group & 63U];
	}

	/* The last one or two bytes make two or three. */
	if (size - index == 1U) {
		group = (uint32_t)in[index] << 16;
		out[at++] = subtle_alphabet[(group >> 18) & 63U];
		out[at++] = subtle_alphabet[(group >> 12) & 63U];
	} else if (size - index == 2U) {
		group = ((uint32_t)in[index] << 16) | ((uint32_t)in[index + 1U] << 8);
		out[at++] = subtle_alphabet[(group >> 18) & 63U];
		out[at++] = subtle_alphabet[(group >> 12) & 63U];
		out[at++] = subtle_alphabet[(group >> 6) & 63U];
	}
}

/* Gives the value of a base64url character, or -1 for another. */
static int
subtle_base64url_value(
	char character)
{
	if (character >= 'A' && character <= 'Z')
		return character - 'A';
	if (character >= 'a' && character <= 'z')
		return character - 'a' + 26;
	if (character >= '0' && character <= '9')
		return character - '0' + 52;
	if (character == '-')
		return 62;
	if (character == '_')
		return 63;
	return -1;
}

/* Decodes base64url text without padding (a '=' is a character outside the alphabet). */
int
subtle_core_base64url_decode(
	const char *text,
	size_t length,
	uint8_t *out,
	size_t *size)
{
	uint32_t group;
	size_t index;
	size_t at;
	unsigned count;
	int value;

	/* A group of one character is no whole byte. */
	if (length % 4U == 1U)
		return EINVAL;

	/* Each group of four characters is three bytes. */
	at = 0;
	group = 0;
	count = 0;
	for (index = 0; index < length; index++) {
		value = subtle_base64url_value(text[index]);
		if (value < 0)
			return EINVAL;
		group = (group << 6) | (uint32_t)value;
		count++;
		if (count == 4U) {
			out[at++] = (uint8_t)(group >> 16);
			out[at++] = (uint8_t)(group >> 8);
			out[at++] = (uint8_t)group;
			group = 0;
			count = 0;
		}
	}

	/* Two or three characters left make one or two bytes. */
	if (count == 2U) {
		out[at++] = (uint8_t)(group >> 4);
	} else if (count == 3U) {
		out[at++] = (uint8_t)(group >> 10);
		out[at++] = (uint8_t)(group >> 2);
	}
	*size = at;

	/* Succeeded: the bytes are decoded. */
	return 0;
}
