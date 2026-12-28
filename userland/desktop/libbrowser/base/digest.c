/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Message digests (SHA-256, SHA-384 and SHA-512) and base64, for the checks of Subresource Integrity and of the Content-Security-Policy hashes. */

#include "base/base.h"

#include <stdint.h>
#include <string.h>

/* SHA-256's round constants and initial state. */
static const uint32_t digest_k256[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static const uint32_t digest_h256[8] = {
	0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU, 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
};

/* SHA-512's round constants, and the initial states of SHA-512 and SHA-384. */
static const uint64_t digest_k512[80] = {
	0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
	0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
	0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
	0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
	0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
	0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
	0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
	0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
	0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
	0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
	0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
	0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
	0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
	0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
	0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
	0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
	0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
	0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
	0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
	0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

static const uint64_t digest_h512[8] = {
	0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
	0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};

static const uint64_t digest_h384[8] = {
	0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL, 0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
	0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL, 0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL,
};

/*
 * The algorithms integrity metadata may name, weakest first, with and without a dash after "sha", each with the dash
 * that ends it, and the length of their digests in bytes.
 */
static const char *const digest_integrity_names[3][2] = { { "sha256-", "sha-256-" }, { "sha384-", "sha-384-" }, { "sha512-", "sha-512-" } };
static const size_t digest_integrity_sizes[3] = { 32, 48, 64 };

static int integrity_token(const char **cursor, int *algorithm, const char **value, size_t *value_length);
static int integrity_value_byte(char byte);
static int integrity_strongest(const char *metadata);

/* Rotates right. */
static uint32_t
digest_rotr32(
	uint32_t value,
	unsigned count)
{
	return (value >> count) | (value << (32U - count));
}

static uint64_t
digest_rotr64(
	uint64_t value,
	unsigned count)
{
	return (value >> count) | (value << (64U - count));
}

/*
 * Hashes bytes with SHA-256.
 *
 * The digest is 32 bytes.
 */
void
wb_sha256(
	const unsigned char *data,
	size_t length,
	unsigned char *digest)
{
	uint32_t state[8];
	uint32_t w[64];
	uint32_t a[8];
	unsigned char block[128];
	uint32_t s0;
	uint32_t s1;
	uint32_t t1;
	uint32_t t2;
	size_t offset;
	size_t rest;
	size_t blocks;
	size_t index;
	unsigned round;
	uint64_t bits;

	memcpy(state, digest_h256, sizeof(state));
	bits = (uint64_t)length * 8U;
	blocks = (length + 9U + 63U) / 64U;
	for (index = 0; index < blocks; index++) {
		/* The block: message bytes, the 1 bit, zeros, and the bit length at the end. */
		memset(block, 0, 64);
		offset = index * 64U;
		if (offset < length) {
			rest = length - offset;
			if (rest > 64U)
				rest = 64U;
			memcpy(block, data + offset, rest);
		} else {
			rest = 0;
		}
		if (offset <= length && length - offset < 64U)
			block[length - offset] = 0x80U;
		if (index == blocks - 1U) {
			for (round = 0; round < 8U; round++)
				block[63U - round] = (unsigned char)(bits >> (8U * round));
		}
		for (round = 0; round < 16U; round++)
			w[round] = ((uint32_t)block[round * 4U] << 24) | ((uint32_t)block[round * 4U + 1U] << 16) |
			    ((uint32_t)block[round * 4U + 2U] << 8) | (uint32_t)block[round * 4U + 3U];
		for (round = 16U; round < 64U; round++) {
			s0 = digest_rotr32(w[round - 15U], 7) ^ digest_rotr32(w[round - 15U], 18) ^ (w[round - 15U] >> 3);
			s1 = digest_rotr32(w[round - 2U], 17) ^ digest_rotr32(w[round - 2U], 19) ^ (w[round - 2U] >> 10);
			w[round] = w[round - 16U] + s0 + w[round - 7U] + s1;
		}
		memcpy(a, state, sizeof(a));
		for (round = 0; round < 64U; round++) {
			s1 = digest_rotr32(a[4], 6) ^ digest_rotr32(a[4], 11) ^ digest_rotr32(a[4], 25);
			t1 = a[7] + s1 + ((a[4] & a[5]) ^ (~a[4] & a[6])) + digest_k256[round] + w[round];
			s0 = digest_rotr32(a[0], 2) ^ digest_rotr32(a[0], 13) ^ digest_rotr32(a[0], 22);
			t2 = s0 + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
			a[7] = a[6];
			a[6] = a[5];
			a[5] = a[4];
			a[4] = a[3] + t1;
			a[3] = a[2];
			a[2] = a[1];
			a[1] = a[0];
			a[0] = t1 + t2;
		}
		for (round = 0; round < 8U; round++)
			state[round] += a[round];
	}
	for (index = 0; index < 8U; index++) {
		digest[index * 4U] = (unsigned char)(state[index] >> 24);
		digest[index * 4U + 1U] = (unsigned char)(state[index] >> 16);
		digest[index * 4U + 2U] = (unsigned char)(state[index] >> 8);
		digest[index * 4U + 3U] = (unsigned char)state[index];
	}
}

/*
 * Hashes bytes with SHA-512, or with SHA-384 when is384 is set.
 *
 * SHA-384 starts from another state and keeps the first 48 bytes; the buffer
 * must have room for 64 either way.
 */
void
wb_sha512(
	const unsigned char *data,
	size_t length,
	int is384,
	unsigned char *digest)
{
	uint64_t state[8];
	uint64_t w[80];
	uint64_t a[8];
	unsigned char block[128];
	uint64_t s0;
	uint64_t s1;
	uint64_t t1;
	uint64_t t2;
	uint64_t bits;
	size_t offset;
	size_t rest;
	size_t blocks;
	size_t index;
	unsigned round;

	memcpy(state, is384 ? digest_h384 : digest_h512, sizeof(state));
	bits = (uint64_t)length * 8U;
	blocks = (length + 17U + 127U) / 128U;
	for (index = 0; index < blocks; index++) {
		memset(block, 0, 128);
		offset = index * 128U;
		if (offset < length) {
			rest = length - offset;
			if (rest > 128U)
				rest = 128U;
			memcpy(block, data + offset, rest);
		}
		if (offset <= length && length - offset < 128U)
			block[length - offset] = 0x80U;
		if (index == blocks - 1U) {
			for (round = 0; round < 8U; round++)
				block[127U - round] = (unsigned char)(bits >> (8U * round));
		}
		for (round = 0; round < 16U; round++) {
			w[round] = 0;
			for (rest = 0; rest < 8U; rest++)
				w[round] = (w[round] << 8) | block[round * 8U + rest];
		}
		for (round = 16U; round < 80U; round++) {
			s0 = digest_rotr64(w[round - 15U], 1) ^ digest_rotr64(w[round - 15U], 8) ^ (w[round - 15U] >> 7);
			s1 = digest_rotr64(w[round - 2U], 19) ^ digest_rotr64(w[round - 2U], 61) ^ (w[round - 2U] >> 6);
			w[round] = w[round - 16U] + s0 + w[round - 7U] + s1;
		}
		memcpy(a, state, sizeof(a));
		for (round = 0; round < 80U; round++) {
			s1 = digest_rotr64(a[4], 14) ^ digest_rotr64(a[4], 18) ^ digest_rotr64(a[4], 41);
			t1 = a[7] + s1 + ((a[4] & a[5]) ^ (~a[4] & a[6])) + digest_k512[round] + w[round];
			s0 = digest_rotr64(a[0], 28) ^ digest_rotr64(a[0], 34) ^ digest_rotr64(a[0], 39);
			t2 = s0 + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
			a[7] = a[6];
			a[6] = a[5];
			a[5] = a[4];
			a[4] = a[3] + t1;
			a[3] = a[2];
			a[2] = a[1];
			a[1] = a[0];
			a[0] = t1 + t2;
		}
		for (round = 0; round < 8U; round++)
			state[round] += a[round];
	}
	for (index = 0; index < 8U; index++) {
		for (round = 0; round < 8U; round++)
			digest[index * 8U + round] = (unsigned char)(state[index] >> (56U - 8U * round));
	}
}

/*
 * Writes bytes in the standard base64 alphabet with padding.
 *
 * The output is not terminated; the length written is reported.
 */
size_t
wb_base64(
	const unsigned char *bytes,
	size_t length,
	char *out)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t index;
	size_t made;
	uint32_t group;

	made = 0;
	for (index = 0; index < length; index += 3U) {
		group = (uint32_t)bytes[index] << 16;
		if (index + 1U < length)
			group |= (uint32_t)bytes[index + 1U] << 8;
		if (index + 2U < length)
			group |= bytes[index + 2U];
		out[made++] = alphabet[(group >> 18) & 63U];
		out[made++] = alphabet[(group >> 12) & 63U];
		out[made++] = index + 1U < length ? alphabet[(group >> 6) & 63U] : '=';
		out[made++] = index + 2U < length ? alphabet[group & 63U] : '=';
	}
	return made;
}

/* Tells whether integrity metadata names a supported algorithm in a well formed token, so that bytes have to match it. */
int
wb_integrity_named(
	const char *metadata)
{
	int strongest;

	/* A token of any of the algorithms counts. */
	strongest = integrity_strongest(metadata);
	return strongest >= 0;
}

/*
 * Tells whether bytes match integrity metadata (tokens "algorithm-digest" separated by white space, an option after
 * '?' ignored): only the strongest of the supported algorithms named counts, and any of its digests matching is enough;
 * metadata with no supported, well formed token matches anything.
 */
int
wb_integrity_matches(
	const char *metadata,
	const unsigned char *data,
	size_t length)
{
	unsigned char digest[64];
	char encoded[100];
	const char *cursor;
	const char *value;
	size_t value_length;
	size_t digits;
	size_t made;
	size_t at;
	int strongest;
	int algorithm;
	char byte;
	int more;

	/* Metadata that names no algorithm asks nothing of the bytes. */
	strongest = integrity_strongest(metadata);
	if (strongest < 0)
		return 1;

	/* The digest of the bytes by the strongest algorithm named. */
	if (strongest == 0)
		wb_sha256(data, length, digest);
	else
		wb_sha512(data, length, strongest == 1, digest);
	made = wb_base64(digest, digest_integrity_sizes[strongest], encoded);

	/* Its digits, without the padding. */
	digits = 0;
	while (digits < made && encoded[digits] != '=')
		digits++;

	/* Any token of that algorithm with the same digits matches. */
	cursor = metadata;
	for (;;) {
		more = integrity_token(&cursor, &algorithm, &value, &value_length);
		if (!more)
			break;
		if (algorithm != strongest)
			continue;

		/* The padding of the token is optional. */
		while (value_length > 0 && value[value_length - 1U] == '=')
			value_length--;
		if (value_length != digits)
			continue;

		/* Either base64 alphabet may be written. */
		for (at = 0; at < digits; at++) {
			byte = value[at];
			if (byte == '-')
				byte = '+';
			else if (byte == '_')
				byte = '/';
			if (byte != encoded[at])
				break;
		}
		if (at == digits)
			return 1;
	}

	/* No digest of the strongest algorithm is that of the bytes. */
	return 0;
}

/*
 * Reads the next token of integrity metadata at *cursor, and moves the cursor past it; returns 0 when none is left.
 * A token is usable when it begins with a supported algorithm's name in lower case and '-', followed by at least one
 * byte of either base64 alphabet or '=', up to its end or a '?'.  algorithm receives its index (-1 for a token that
 * is not usable), value and value_length the digest of a usable one.
 */
static int
integrity_token(
	const char **cursor,
	int *algorithm,
	const char **value,
	size_t *value_length)
{
	const char *start;
	const char *end;
	const char *at;
	const char *digest;
	const char *name;
	size_t name_length;
	int index;
	int spelling;
	int matched;
	int usable;
	int differs;

	/* The white space before the token. */
	start = *cursor;
	while (*start == ' ' || *start == '\t' || *start == '\n' || *start == '\v' || *start == '\r' || *start == '\f')
		start++;

	/* The token runs to the next white space. */
	end = start;
	while (*end != '\0' && *end != ' ' && *end != '\t' && *end != '\n' && *end != '\v' && *end != '\r' && *end != '\f')
		end++;
	*cursor = end;
	if (end == start)
		return 0;

	/* It begins with its algorithm's name. */
	*algorithm = -1;
	matched = -1;
	digest = NULL;
	for (index = 0; index < 3 && matched < 0; index++) {
		for (spelling = 0; spelling < 2; spelling++) {
			name = digest_integrity_names[index][spelling];
			name_length = strlen(name);
			if ((size_t)(end - start) < name_length)
				continue;
			differs = strncmp(start, name, name_length);
			if (differs == 0) {
				digest = start + name_length;
				matched = index;
				break;
			}
		}
	}
	if (matched < 0)
		return 1;

	/* The digest runs to the end or to an option. */
	for (at = digest; at < end && *at != '?'; at++) {
		usable = integrity_value_byte(*at);
		if (!usable)
			return 1;
	}
	if (at == digest)
		return 1;

	/* A usable token. */
	*algorithm = matched;
	*value = digest;
	*value_length = (size_t)(at - digest);
	return 1;
}

/* Tells whether a byte may be of a digest written in either base64 alphabet, with its padding. */
static int
integrity_value_byte(
	char byte)
{
	if (byte >= 'A' && byte <= 'Z')
		return 1;
	if (byte >= 'a' && byte <= 'z')
		return 1;
	if (byte >= '0' && byte <= '9')
		return 1;
	return byte == '+' || byte == '/' || byte == '-' || byte == '_' || byte == '=';
}

/* Tells the index of the strongest algorithm integrity metadata names in a usable token, or -1 when it names none. */
static int
integrity_strongest(
	const char *metadata)
{
	const char *cursor;
	const char *value;
	size_t value_length;
	int algorithm;
	int strongest;
	int more;

	strongest = -1;
	cursor = metadata;
	for (;;) {
		more = integrity_token(&cursor, &algorithm, &value, &value_length);
		if (!more)
			break;
		if (algorithm > strongest)
			strongest = algorithm;
	}
	return strongest;
}
