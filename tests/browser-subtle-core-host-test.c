/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the cryptography SubtleCrypto uses (bind/subtle-core.c) against the published answers: SHA-2
 * (FIPS 180-4 examples), HMAC (RFC 4231 case 2), HKDF (RFC 5869 case 1), PBKDF2 (RFC 7914 section 11), AES-GCM (the
 * GCM specification's test case 4), AES-CTR (NIST SP 800-38A F.5.1), P-256 ECDH (RFC 5903 section 8.1) and base64url
 * (RFC 4648 section 10); then the refusals (an out-of-range key, a forged tag, a counter that would wrap).
 *
 *   browser-subtle-core-host-test
 *
 * Run from the repository's root by tests/browser-subtle-core-host-test.sh, which links it with the engine's objects.
 * Prints one line per failure and a summary; the last line is PASS or FAIL.
 */

#include "bind/subtle-core.h"

#include "userland/base/libcrypto/cryc-aes.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;
static unsigned failures;

/* Counts a check, and reports it when it failed. */
static void
test_check(
	int ok,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* Reads hexadecimal text into bytes; returns how many. */
static size_t
test_hex(
	const char *text,
	uint8_t *out)
{
	size_t count;
	unsigned value;
	unsigned high;

	count = 0;
	high = 1U;
	value = 0;
	for (; *text != '\0'; text++) {
		unsigned digit;

		if (*text >= '0' && *text <= '9')
			digit = (unsigned)(*text - '0');
		else if (*text >= 'a' && *text <= 'f')
			digit = (unsigned)(*text - 'a' + 10);
		else if (*text >= 'A' && *text <= 'F')
			digit = (unsigned)(*text - 'A' + 10);
		else
			continue;
		if (high) {
			value = digit << 4;
			high = 0;
		} else {
			out[count++] = (uint8_t)(value | digit);
			high = 1U;
		}
	}
	return count;
}

/* Checks that bytes equal what hexadecimal text says. */
static void
test_same(
	const uint8_t *bytes,
	size_t size,
	const char *hex,
	const char *what)
{
	uint8_t expected[256];
	size_t count;

	count = test_hex(hex, expected);
	test_check(count == size && memcmp(bytes, expected, size) == 0, what);
}

/* The hashes and HMAC, HKDF and PBKDF2. */
static void
test_hashes(void)
{
	uint8_t out[SUBTLE_DIGEST_MAX];
	uint8_t okm[42];
	uint8_t ikm[22];
	uint8_t salt[13];
	uint8_t info[10];
	uint8_t derived[64];
	size_t size;
	size_t index;

	/* FIPS 180-4's examples for "abc". */
	test_check(subtle_core_digest(SUBTLE_HASH_SHA256, (const uint8_t *)"abc", 3, out, &size) == 0 && size == 32U, "sha256 returns");
	test_same(out, size, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
	test_check(subtle_core_digest(SUBTLE_HASH_SHA384, (const uint8_t *)"abc", 3, out, &size) == 0 && size == 48U, "sha384 returns");
	test_same(out, size, "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7", "sha384 abc");
	test_check(subtle_core_digest(SUBTLE_HASH_SHA512, (const uint8_t *)"abc", 3, out, &size) == 0 && size == 64U, "sha512 returns");
	test_same(out, size, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", "sha512 abc");
	test_check(subtle_core_digest(SUBTLE_HASH_SHA1, (const uint8_t *)"abc", 3, out, &size) == 0 && size == 20U, "sha1 returns");
	test_same(out, size, "a9993e364706816aba3e25717850c26c9cd0d89d", "sha1 abc");
	test_check(subtle_core_hmac(SUBTLE_HASH_SHA1, (const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, out, &size) == 0 && size == 20U,
	    "hmac sha1 returns");
	test_same(out, size, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79", "hmac sha1 case 2");
	test_check(subtle_core_digest(0, (const uint8_t *)"abc", 3, out, &size) == ENOTSUP, "no hash is not supported");
	test_check(subtle_core_digest(SUBTLE_HASH_SHA256, NULL, 0, out, &size) == 0, "sha256 of nothing");
	test_same(out, size, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 empty");

	/* RFC 4231 test case 2. */
	test_check(subtle_core_hmac(SUBTLE_HASH_SHA256, (const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, out, &size) == 0,
	    "hmac sha256 returns");
	test_same(out, size, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", "hmac sha256 case 2");
	test_check(subtle_core_hmac(SUBTLE_HASH_SHA384, (const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, out, &size) == 0,
	    "hmac sha384 returns");
	test_same(out, size, "af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e8e2240ca5e69e2c78b3239ecfab21649", "hmac sha384 case 2");
	test_check(subtle_core_hmac(SUBTLE_HASH_SHA512, (const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, out, &size) == 0,
	    "hmac sha512 returns");
	test_same(out, size, "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737", "hmac sha512 case 2");

	/* RFC 5869 test case 1. */
	memset(ikm, 0x0b, sizeof(ikm));
	for (index = 0; index < sizeof(salt); index++)
		salt[index] = (uint8_t)index;
	for (index = 0; index < sizeof(info); index++)
		info[index] = (uint8_t)(0xf0U + index);
	test_check(subtle_core_hkdf(SUBTLE_HASH_SHA256, ikm, sizeof(ikm), salt, sizeof(salt), info, sizeof(info), okm, sizeof(okm)) == 0, "hkdf returns");
	test_same(okm, sizeof(okm), "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865", "hkdf case 1");
	test_check(subtle_core_hkdf(SUBTLE_HASH_SHA256, ikm, sizeof(ikm), salt, sizeof(salt), info, sizeof(info), derived, 255U * 32U + 1U) == EINVAL,
	    "hkdf output too long");

	/* RFC 7914 section 11's PBKDF2-HMAC-SHA-256 vectors. */
	test_check(subtle_core_pbkdf2(SUBTLE_HASH_SHA256, (const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 1, derived, 64, NULL, NULL) == 0, "pbkdf2 returns");
	test_same(derived, 64, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783",
	    "pbkdf2 passwd salt 1");
	test_check(subtle_core_pbkdf2(SUBTLE_HASH_SHA256, (const uint8_t *)"Password", 8, (const uint8_t *)"NaCl", 4, 80000, derived, 64, NULL, NULL) == 0, "pbkdf2 80000 returns");
	test_same(derived, 64, "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56a1d425a1225833549adb841b51c9b3176a272bdebba1d078478f62b397f33c8d",
	    "pbkdf2 Password NaCl 80000");
	test_check(subtle_core_pbkdf2(SUBTLE_HASH_SHA256, (const uint8_t *)"p", 1, (const uint8_t *)"s", 1, 0, derived, 32, NULL, NULL) == EINVAL, "pbkdf2 zero iterations");
	test_check(subtle_core_pbkdf2(SUBTLE_HASH_SHA256, (const uint8_t *)"p", 1, (const uint8_t *)"s", 1, 2, derived, 33, NULL, NULL) == 0, "pbkdf2 a length that is not a block");
	test_check(subtle_core_pbkdf2(SUBTLE_HASH_SHA256, (const uint8_t *)"p", 1, (const uint8_t *)"s", 1, 2, derived, 0, NULL, NULL) == 0, "pbkdf2 of no bytes");
	test_check(subtle_core_hkdf(SUBTLE_HASH_SHA256, ikm, sizeof(ikm), salt, sizeof(salt), info, sizeof(info), derived, 0) == 0, "hkdf of no bytes");
}

/* P-256: RFC 5903 section 8.1. */
static void
test_ec(void)
{
	uint8_t i_key[32];
	uint8_t r_key[32];
	uint8_t i_pub[65];
	uint8_t r_pub[65];
	uint8_t pub[65];
	uint8_t d[32];
	uint8_t shared[32];
	uint8_t bad[65];

	test_hex("C88F01F510D9AC3F70A292DAA2316DE544E9AAB8AFE84049C62A9C57862D1433", i_key);
	test_hex("C6EF9C5D78AE012A011164ACB397CE2088685D8F06BF9BE0B283AB46476BEE53", r_key);
	i_pub[0] = 4;
	test_hex("DAD0B65394221CF9B051E1FECA5787D098DFE637FC90B9EF945D0C37725811805271A0461CDB8252D61F1C456FA3E59AB1F45B33ACCF5F58389E0577B8990BB3", i_pub + 1);
	r_pub[0] = 4;
	test_hex("D12DFB5289C8D4F81208B70270398C342296970A0BCCB74C736FC7554494BF6356FBF3CA366CC23E8157854C13C58D6AAC23F046ADA30F8353E74F33039872AB", r_pub + 1);

	/* The public points of the two private keys. */
	test_check(subtle_core_ec_public(i_key, pub) == 0 && memcmp(pub, i_pub, 65) == 0, "ec public of i");
	test_check(subtle_core_ec_public(r_key, pub) == 0 && memcmp(pub, r_pub, 65) == 0, "ec public of r");

	/* Each side's shared secret is the one of the RFC. */
	memset(shared, 0, sizeof(shared));
	test_check(subtle_core_ecdh(i_key, r_pub, 65, shared) == 0, "ecdh i returns");
	test_same(shared, 32, "D6840F6B42F6EDAFD13116E0E12565202FEF8E9ECE7DCE03812464D04B9442DE", "ecdh i with r");
	memset(shared, 0, sizeof(shared));
	test_check(subtle_core_ecdh(r_key, i_pub, 65, shared) == 0, "ecdh r returns");
	test_same(shared, 32, "D6840F6B42F6EDAFD13116E0E12565202FEF8E9ECE7DCE03812464D04B9442DE", "ecdh r with i");

	/* The refusals: a point off the curve, a short point, and a private key of 0 or of the order. */
	test_check(subtle_core_ec_check(i_pub, 65) == 0, "ec check of a point");
	memcpy(bad, i_pub, 65);
	bad[64] ^= 1U;
	test_check(subtle_core_ec_check(bad, 65) != 0, "ec check of a point off the curve");
	test_check(subtle_core_ec_check(i_pub, 64) != 0, "ec check of a short point");
	test_check(subtle_core_ecdh(i_key, bad, 65, shared) != 0, "ecdh with a point off the curve");
	memset(d, 0, sizeof(d));
	test_check(subtle_core_ec_public(d, pub) == EINVAL, "ec public of 0");
	test_hex("FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551", d);
	test_check(subtle_core_ec_public(d, pub) == EINVAL, "ec public of n");
	d[31] = 0x50;
	test_check(subtle_core_ec_public(d, pub) == 0, "ec public of n - 1");

	/* A made pair is consistent: its public point is its private key's, and two pairs agree. */
	test_check(subtle_core_ec_generate(i_key, i_pub) == 0, "ec generate returns");
	test_check(subtle_core_ec_public(i_key, pub) == 0 && memcmp(pub, i_pub, 65) == 0, "a generated pair is a pair");
	test_check(subtle_core_ec_generate(r_key, r_pub) == 0, "ec generate again returns");
	test_check(memcmp(i_key, r_key, 32) != 0, "two generated keys differ");
	test_check(subtle_core_ecdh(i_key, r_pub, 65, shared) == 0, "ecdh of generated i returns");
	test_check(subtle_core_ecdh(r_key, i_pub, 65, d) == 0 && memcmp(shared, d, 32) == 0, "generated pairs agree");
}

/* AES-GCM: the GCM specification's test case 4, then a shorter tag and forged messages. */
static void
test_gcm(void)
{
	static const char key_hex[] = "feffe9928665731c6d6a8f9467308308";
	static const char iv_hex[] = "cafebabefacedbaddecaf888";
	static const char plain_hex[] = "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39";
	static const char aad_hex[] = "feedfacedeadbeeffeedfacedeadbeefabaddad2";
	static const char cipher_hex[] = "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091";
	static const char tag_hex[] = "5bc94fbc3221a5db94fae95ae7121a47";
	uint8_t key[16];
	uint8_t iv[12];
	uint8_t plain[60];
	uint8_t aad[20];
	uint8_t sealed[60 + 16];
	uint8_t opened[60];
	uint8_t whole[60 + 16];
	size_t tag_size;

	test_check(test_hex(key_hex, key) == 16U && test_hex(iv_hex, iv) == 12U && test_hex(plain_hex, plain) == 60U && test_hex(aad_hex, aad) == 20U,
	    "gcm vector read");
	test_check(subtle_core_gcm_seal(key, 16, iv, 12, aad, 20, plain, 60, 16, sealed) == 0, "gcm seal returns");
	test_same(sealed, 60, cipher_hex, "gcm case 4 ciphertext");
	test_same(sealed + 60, 16, tag_hex, "gcm case 4 tag");
	memset(opened, 0, sizeof(opened));
	test_check(subtle_core_gcm_open(key, 16, iv, 12, aad, 20, sealed, 76, 16, opened) == 0, "gcm open returns");
	test_check(memcmp(opened, plain, 60) == 0, "gcm open gives the plaintext");

	/* A forged ciphertext or tag is refused, with nothing of the plaintext left. */
	memcpy(whole, sealed, sizeof(sealed));
	whole[3] ^= 1U;
	memset(opened, 0xaa, sizeof(opened));
	test_check(subtle_core_gcm_open(key, 16, iv, 12, aad, 20, whole, 76, 16, opened) == EBADMSG, "gcm forged ciphertext");
	test_check(opened[0] == 0 && opened[59] == 0, "gcm forged ciphertext leaves nothing");
	memcpy(whole, sealed, sizeof(sealed));
	whole[75] ^= 0x80U;
	test_check(subtle_core_gcm_open(key, 16, iv, 12, aad, 20, whole, 76, 16, opened) == EBADMSG, "gcm forged tag");
	test_check(subtle_core_gcm_open(key, 16, iv, 12, aad, 19, sealed, 76, 16, opened) == EBADMSG, "gcm other additional data");

	/* The shorter tags are the first bytes of the whole one, and a forged one is refused. */
	for (tag_size = 4U; tag_size <= 16U; tag_size++) {
		if (tag_size == 5U || tag_size == 6U || tag_size == 7U || tag_size == 9U || tag_size == 10U || tag_size == 11U) {
			test_check(subtle_core_gcm_seal(key, 16, iv, 12, aad, 20, plain, 60, tag_size, whole) == EINVAL, "gcm tag size refused");
			continue;
		}
		test_check(subtle_core_gcm_seal(key, 16, iv, 12, aad, 20, plain, 60, tag_size, whole) == 0, "gcm short seal returns");
		test_check(memcmp(whole, sealed, 60 + tag_size) == 0, "gcm short tag is a prefix");
		memset(opened, 0, sizeof(opened));
		test_check(subtle_core_gcm_open(key, 16, iv, 12, aad, 20, whole, 60 + tag_size, tag_size, opened) == 0 && memcmp(opened, plain, 60) == 0,
		    "gcm short open");
		whole[60 + tag_size - 1U] ^= 1U;
		memset(opened, 0xaa, sizeof(opened));
		test_check(subtle_core_gcm_open(key, 16, iv, 12, aad, 20, whole, 60 + tag_size, tag_size, opened) == EBADMSG && opened[0] == 0,
		    "gcm short forged tag");
	}

	/* An empty message, and an input shorter than its tag. */
	test_check(subtle_core_gcm_seal(key, 16, iv, 12, NULL, 0, NULL, 0, 16, whole) == 0, "gcm seal of nothing");
	test_check(subtle_core_gcm_open(key, 16, iv, 12, NULL, 0, whole, 16, 16, opened) == 0, "gcm open of nothing");
	test_check(subtle_core_gcm_open(key, 16, iv, 12, NULL, 0, whole, 15, 16, opened) == EINVAL, "gcm open shorter than its tag");
	test_check(subtle_core_gcm_seal(key, 15, iv, 12, NULL, 0, NULL, 0, 16, whole) == EINVAL, "gcm key of 15 bytes");
}

/* AES-CTR: NIST SP 800-38A F.5.1, then the counter's width. */
static void
test_ctr(void)
{
	static const char *const plain_hex = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";
	static const char *const cipher_hex = "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee";
	uint8_t key[16];
	uint8_t counter[16];
	uint8_t plain[64];
	uint8_t out[64];
	uint8_t block[16];
	uint8_t expected[16];
	struct cryc_aes aes;
	size_t index;

	test_hex("2b7e151628aed2a6abf7158809cf4f3c", key);
	test_hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", counter);
	test_check(test_hex(plain_hex, plain) == 64U, "ctr vector read");
	test_check(subtle_core_aes_ctr(key, 16, counter, 128, plain, 64, out) == 0, "ctr returns");
	test_same(out, 64, cipher_hex, "ctr F.5.1");

	/* Decryption is the same; a length that is not a block works in place. */
	test_check(subtle_core_aes_ctr(key, 16, counter, 128, out, 64, out) == 0 && memcmp(out, plain, 64) == 0, "ctr decrypts in place");
	test_check(subtle_core_aes_ctr(key, 16, counter, 128, plain, 37, out) == 0, "ctr of 37 bytes");
	test_same(out, 37, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edb", "ctr partial block");

	/* With an 8-bit counter the last byte wraps and the carry stops: the second block is for ...fdfe00. */
	test_check(subtle_core_aes_ctr(key, 16, counter, 8, plain, 32, out) == 0, "ctr 8 bits returns");
	test_same(out, 16, "874d6191b620e3261bef6864990db6ce", "ctr 8 bits first block");
	test_hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfe00", block);
	test_check(cryc_aes_init(&aes, key, 16) == 0, "aes for the check");
	cryc_aes_encrypt_blocks(&aes, block, expected, 1U);
	for (index = 0; index < 16U; index++)
		expected[index] = (uint8_t)(expected[index] ^ plain[16U + index]);
	test_check(memcmp(out + 16, expected, 16) == 0, "ctr 8 bits second block");

	/* The widths: a counter of 3 bits has 8 blocks before it repeats (EINVAL for a ninth), 0 and 129 are no width. */
	{
		uint8_t big[16U * 9U];

		memset(big, 0, sizeof(big));
		test_check(subtle_core_aes_ctr(key, 16, counter, 3, big, 16U * 8U, big) == 0, "ctr 3 bits, 8 blocks");
		test_check(subtle_core_aes_ctr(key, 16, counter, 3, big, 16U * 9U, big) == EINVAL, "ctr 3 bits, 9 blocks");
	}
	test_check(subtle_core_aes_ctr(key, 16, counter, 0, plain, 16, out) == EINVAL, "ctr 0 bits");
	test_check(subtle_core_aes_ctr(key, 16, counter, 129, plain, 16, out) == EINVAL, "ctr 129 bits");
	test_check(subtle_core_aes_ctr(key, 15, counter, 128, plain, 16, out) == EINVAL, "ctr key of 15 bytes");
}

/* base64url (RFC 4648 section 10's vectors, in the URL alphabet, without padding). */
static void
test_base64url(void)
{
	static const struct {
		const char *plain;
		const char *text;
	} vectors[] = {
		{ "", "" }, { "f", "Zg" }, { "fo", "Zm8" }, { "foo", "Zm9v" }, { "foob", "Zm9vYg" }, { "fooba", "Zm9vYmE" }, { "foobar", "Zm9vYmFy" }
	};
	static const char *const padded[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
	char text[32];
	uint8_t bytes[32];
	size_t size;
	size_t index;

	for (index = 0; index < sizeof(vectors) / sizeof(vectors[0]); index++) {
		size = strlen(vectors[index].plain);
		test_check(subtle_core_base64url_length(size) == strlen(vectors[index].text), "base64url length");
		memset(text, 0, sizeof(text));
		subtle_core_base64url_encode((const uint8_t *)vectors[index].plain, size, text);
		test_check(strcmp(text, vectors[index].text) == 0, "base64url encode");
		test_check(subtle_core_base64url_decode(vectors[index].text, strlen(vectors[index].text), bytes, &size) == 0 &&
		    size == strlen(vectors[index].plain) && memcmp(bytes, vectors[index].plain, size) == 0, "base64url decode");
		if (strchr(padded[index], '=') != NULL)
			test_check(subtle_core_base64url_decode(padded[index], strlen(padded[index]), bytes, &size) == EINVAL, "base64url padding is refused");
	}

	/* The URL alphabet: 0xfb 0xff is "-_8" where base64 has "+/8"; and what is no text. */
	memset(text, 0, sizeof(text));
	bytes[0] = 0xfbU;
	bytes[1] = 0xffU;
	subtle_core_base64url_encode(bytes, 2, text);
	test_check(strcmp(text, "-_8") == 0, "base64url alphabet");
	test_check(subtle_core_base64url_decode("-_8", 3, bytes, &size) == 0 && size == 2U && bytes[0] == 0xfbU && bytes[1] == 0xffU, "base64url alphabet decode");
	test_check(subtle_core_base64url_decode("+/8", 3, bytes, &size) == EINVAL, "base64 alphabet is refused");
	test_check(subtle_core_base64url_decode("Z", 1, bytes, &size) == EINVAL, "base64url of 1 character");
	test_check(subtle_core_base64url_decode("Zm 9", 4, bytes, &size) == EINVAL, "base64url with a space");
	test_check(subtle_core_equal((const uint8_t *)"abc", (const uint8_t *)"abc", 3) == 1 && subtle_core_equal((const uint8_t *)"abc", (const uint8_t *)"abd", 3) == 0,
	    "equal");
}

int
main(void)
{
	test_hashes();
	test_ec();
	test_gcm();
	test_ctr();
	test_base64url();
	printf("%u checks, %u failures\n", checks, failures);
	printf(failures == 0 ? "PASS\n" : "FAIL\n");
	return failures == 0 ? 0 : 1;
}
