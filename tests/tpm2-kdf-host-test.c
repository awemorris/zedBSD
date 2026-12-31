/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libsecurity's two key derivations and its encryption
 * (userland/base/libsecurity/tpm2-session.c: tpm2_kdfa, tpm2_kdfe and
 * tpm2_cfb).
 *
 * The expected values come from outside the code under test:
 *
 *   - AES-256-CFB: NIST SP 800-38A, examples F.3.17 and F.3.18.
 *   - KDFa and KDFe: fixed values made with Python's hmac and hashlib from
 *     the formulas in tpm2.h.
 *   - the host's OpenSSL, as a second implementation over many sizes: its
 *     KBKDF (SP 800-108, counter mode) is KDFa, its SSKDF (the one-step
 *     derivation of SP 800-56C) is KDFe, and its AES-256-CFB.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

/* The most bytes a case derives or encrypts, and what surrounds them. */
#define TEST_MAX	160U

/* The byte the untouched memory holds. */
#define TEST_FILL	0xa5

/* How many checks failed; the test's exit status. */
static int test_failures;

static void test_check(int good, const char *what, size_t size);
static int test_openssl_kbkdf(const uint8_t *key, size_t key_size, const char *label, const uint8_t *context, size_t context_size, uint8_t *out, size_t out_size);
static int test_openssl_sskdf(const uint8_t *shared, const uint8_t *info, size_t info_size, uint8_t *out, size_t out_size);
static void test_openssl_cfb(int encrypt, const uint8_t *key, const uint8_t *iv, const uint8_t *in, size_t size, uint8_t *out);
static void test_fill_pattern(uint8_t *bytes, size_t size, unsigned int start);
static void test_kdfa_fixed(void);
static void test_kdfa_sizes(void);
static void test_kdfe(void);
static void test_cfb_nist(void);
static void test_cfb_sizes(void);

/* Runs every case. */
int
main(void)
{
	/* The derivations. */
	test_kdfa_fixed();
	test_kdfa_sizes();
	test_kdfe();

	/* The encryption. */
	test_cfb_nist();
	test_cfb_sizes();

	/* The result. */
	if (test_failures != 0) {
		printf("tpm2-kdf-host-test: %d failed\n", test_failures);
		return 1;
	}

	/* Succeeded: every case. */
	printf("tpm2-kdf-host-test: all passed\n");
	return 0;
}

/* Counts and names a failed check. */
static void
test_check(
	int good,
	const char *what,
	size_t size)
{
	/* A check that held says nothing. */
	if (good)
		return;

	/* The failure. */
	printf("FAIL: %s (size %zu)\n", what, size);
	test_failures++;
}

/* Derives by OpenSSL's counter mode KDF with HMAC-SHA-256. */
static int
test_openssl_kbkdf(
	const uint8_t *key,
	size_t key_size,
	const char *label,
	const uint8_t *context,
	size_t context_size,
	uint8_t *out,
	size_t out_size)
{
	OSSL_PARAM parameters[6];
	EVP_KDF_CTX *context_kdf;
	EVP_KDF *kdf;
	int good;

	/* The KDF's context. */
	kdf = EVP_KDF_fetch(NULL, "KBKDF", NULL);
	context_kdf = EVP_KDF_CTX_new(kdf);
	EVP_KDF_free(kdf);
	if (context_kdf == NULL)
		return 0;

	/* HMAC-SHA-256, the key, the label and the context. */
	parameters[0] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char *)"SHA256", 0U);
	parameters[1] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_MAC, (char *)"HMAC", 0U);
	parameters[2] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)key, key_size);
	parameters[3] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)label, strlen(label));
	parameters[4] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)context, context_size);
	parameters[5] = OSSL_PARAM_construct_end();
	good = EVP_KDF_derive(context_kdf, out, out_size, parameters);
	EVP_KDF_CTX_free(context_kdf);

	/* 1 when derived. */
	return good == 1;
}

/* Derives by OpenSSL's one-step KDF with SHA-256. */
static int
test_openssl_sskdf(
	const uint8_t *shared,
	const uint8_t *info,
	size_t info_size,
	uint8_t *out,
	size_t out_size)
{
	OSSL_PARAM parameters[4];
	EVP_KDF_CTX *context;
	EVP_KDF *kdf;
	int good;

	/* The KDF's context. */
	kdf = EVP_KDF_fetch(NULL, "SSKDF", NULL);
	context = EVP_KDF_CTX_new(kdf);
	EVP_KDF_free(kdf);
	if (context == NULL)
		return 0;

	/* SHA-256, the shared secret and the other information. */
	parameters[0] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char *)"SHA256", 0U);
	parameters[1] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)shared, 32U);
	parameters[2] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)info, info_size);
	parameters[3] = OSSL_PARAM_construct_end();
	good = EVP_KDF_derive(context, out, out_size, parameters);
	EVP_KDF_CTX_free(context);

	/* 1 when derived. */
	return good == 1;
}

/* Encrypts or decrypts by OpenSSL's AES-256-CFB with 128-bit feedback. */
static void
test_openssl_cfb(
	int encrypt,
	const uint8_t *key,
	const uint8_t *iv,
	const uint8_t *in,
	size_t size,
	uint8_t *out)
{
	EVP_CIPHER_CTX *context;
	int written;

	/* The whole message at once. */
	context = EVP_CIPHER_CTX_new();
	written = 0;
	EVP_CipherInit_ex(context, EVP_aes_256_cfb128(), NULL, key, iv, encrypt);
	EVP_CipherUpdate(context, out, &written, in, (int)size);
	EVP_CIPHER_CTX_free(context);
}

/* Fills bytes with a pattern that differs by its start. */
static void
test_fill_pattern(
	uint8_t *bytes,
	size_t size,
	unsigned int start)
{
	size_t index;

	/* Each byte its own value. */
	for (index = 0U; index < size; index++)
		bytes[index] = (uint8_t)(start + index);
}

/* The fixed values of KDFa: an output longer than a hash, and empty contexts. */
static void
test_kdfa_fixed(void)
{
	static const uint8_t two_blocks[48] = {
		0x4a, 0x45, 0xb4, 0x13, 0xd5, 0xf9, 0xbc, 0x23, 0xf5, 0xbf, 0x5d, 0xd8, 0x84, 0x52, 0xf3, 0x5b,
		0xaa, 0x35, 0xac, 0xcc, 0x5e, 0x6e, 0x19, 0x40, 0x8f, 0xed, 0xed, 0xcb, 0x73, 0x2c, 0xc3, 0x05,
		0xa1, 0x9b, 0x1b, 0xba, 0xb2, 0x80, 0x61, 0x49, 0xa5, 0xea, 0x5e, 0xa1, 0x9a, 0x1e, 0x0f, 0x2e
	};
	static const uint8_t no_context[32] = {
		0xb5, 0x5a, 0x59, 0xce, 0x55, 0xee, 0x2b, 0x5d, 0x81, 0x66, 0x75, 0x60, 0x35, 0x5f, 0xd8, 0xfb,
		0x3c, 0x98, 0x17, 0xa1, 0x73, 0xd3, 0xff, 0xaf, 0x7b, 0x6b, 0x50, 0x2c, 0x94, 0xc4, 0x24, 0x15
	};
	uint8_t key[32];
	uint8_t u[32];
	uint8_t v[32];
	uint8_t out[TEST_MAX];
	int error;

	/* The inputs the values were made from. */
	test_fill_pattern(key, sizeof(key), 0x00U);
	test_fill_pattern(u, sizeof(u), 0x40U);
	test_fill_pattern(v, sizeof(v), 0x80U);

	/* 48 bytes: the key and the initial vector of a parameter's encryption. */
	memset(out, TEST_FILL, sizeof(out));
	error = tpm2_kdfa(key, sizeof(key), "CFB", u, sizeof(u), v, sizeof(v), out, sizeof(two_blocks));
	test_check(error == 0, "kdfa 48 error", sizeof(two_blocks));
	test_check(memcmp(out, two_blocks, sizeof(two_blocks)) == 0, "kdfa 48 value", sizeof(two_blocks));
	test_check(out[sizeof(two_blocks)] == TEST_FILL, "kdfa 48 past the end", sizeof(two_blocks));

	/* Empty contexts, given as no memory at all. */
	memset(out, TEST_FILL, sizeof(out));
	error = tpm2_kdfa(key, sizeof(key), "ATH", NULL, 0U, NULL, 0U, out, sizeof(no_context));
	test_check(error == 0, "kdfa empty error", sizeof(no_context));
	test_check(memcmp(out, no_context, sizeof(no_context)) == 0, "kdfa empty value", sizeof(no_context));
}

/* KDFa over many output sizes and context sizes against OpenSSL's KBKDF. */
static void
test_kdfa_sizes(void)
{
	static const size_t out_sizes[] = { 1U, 15U, 16U, 31U, 32U, 33U, 48U, 64U, 65U, 100U };
	static const size_t context_sizes[][2] = { { 0U, 0U }, { 32U, 0U }, { 0U, 32U }, { 32U, 32U }, { 7U, 20U } };
	uint8_t key[64];
	uint8_t contexts[64];
	uint8_t out[TEST_MAX];
	uint8_t expected[TEST_MAX];
	size_t size_index;
	size_t context_index;
	size_t key_size;
	size_t out_size;
	size_t u_size;
	size_t v_size;
	int error;
	int good;

	/* The key, and the two contexts side by side as the formula has them. */
	test_fill_pattern(key, sizeof(key), 0x11U);
	test_fill_pattern(contexts, sizeof(contexts), 0x90U);

	/* Every output size with every pair of contexts, keys of one and two hashes. */
	for (size_index = 0U; size_index < sizeof(out_sizes) / sizeof(out_sizes[0]); size_index++) {
		for (context_index = 0U; context_index < sizeof(context_sizes) / sizeof(context_sizes[0]); context_index++) {
			out_size = out_sizes[size_index];
			u_size = context_sizes[context_index][0];
			v_size = context_sizes[context_index][1];
			key_size = 32U;
			if ((context_index & 1U) != 0U)
				key_size = 64U;

			good = test_openssl_kbkdf(key, key_size, "ATH", contexts, u_size + v_size, expected, out_size);
			test_check(good, "openssl kbkdf", out_size);

			memset(out, TEST_FILL, sizeof(out));
			error = tpm2_kdfa(key, key_size, "ATH", contexts, u_size, contexts + u_size, v_size, out, out_size);
			test_check(error == 0, "kdfa error", out_size);
			test_check(memcmp(out, expected, out_size) == 0, "kdfa value", out_size);
			test_check(out[out_size] == TEST_FILL, "kdfa past the end", out_size);
		}
	}

	/* Nothing asked for: nothing written. */
	memset(out, TEST_FILL, sizeof(out));
	error = tpm2_kdfa(key, 32U, "ATH", contexts, 32U, contexts, 32U, out, 0U);
	test_check(error == 0, "kdfa of nothing error", 0U);
	test_check(out[0] == TEST_FILL, "kdfa of nothing", 0U);

	/* A context no session has is refused, and nothing is written. */
	memset(out, TEST_FILL, sizeof(out));
	error = tpm2_kdfa(key, 32U, "ATH", contexts, 4096U, contexts, 32U, out, 32U);
	test_check(error == EINVAL, "kdfa long context", 4096U);
	test_check(out[0] == TEST_FILL, "kdfa long context output", 4096U);
}

/* KDFe: the fixed value, then OpenSSL's one-step KDF over two labels. */
static void
test_kdfe(void)
{
	static const uint8_t fixed[32] = {
		0x8f, 0xd4, 0xa6, 0xb2, 0x21, 0x28, 0xda, 0x55, 0xbc, 0xda, 0x0a, 0xb3, 0x60, 0xe3, 0x5d, 0xd7,
		0x24, 0xa2, 0x85, 0xe2, 0x15, 0x57, 0xf2, 0xfc, 0xd9, 0x2a, 0x62, 0xd4, 0x18, 0xc0, 0x21, 0x0c
	};
	static const char *const labels[] = { "SECRET", "A" };
	uint8_t shared[32];
	uint8_t u[32];
	uint8_t v[32];
	uint8_t info[128];
	uint8_t out[TEST_MAX];
	uint8_t expected[TEST_MAX];
	size_t label_index;
	size_t label_size;
	int error;
	int good;

	/* The inputs the value was made from. */
	test_fill_pattern(shared, sizeof(shared), 0x00U);
	test_fill_pattern(u, sizeof(u), 0x40U);
	test_fill_pattern(v, sizeof(v), 0x80U);

	/* The salt of a session. */
	memset(out, TEST_FILL, sizeof(out));
	error = tpm2_kdfe(shared, "SECRET", u, v, out);
	test_check(error == 0, "kdfe error", 32U);
	test_check(memcmp(out, fixed, sizeof(fixed)) == 0, "kdfe value", 32U);
	test_check(out[32] == TEST_FILL, "kdfe past the end", 32U);

	/* The label with its NUL, then the two parties. */
	for (label_index = 0U; label_index < sizeof(labels) / sizeof(labels[0]); label_index++) {
		label_size = strlen(labels[label_index]) + 1U;
		memcpy(info, labels[label_index], label_size);
		memcpy(info + label_size, u, sizeof(u));
		memcpy(info + label_size + sizeof(u), v, sizeof(v));
		good = test_openssl_sskdf(shared, info, label_size + sizeof(u) + sizeof(v), expected, 32U);
		test_check(good, "openssl sskdf", 32U);

		error = tpm2_kdfe(shared, labels[label_index], u, v, out);
		test_check(error == 0, "kdfe label error", label_size);
		test_check(memcmp(out, expected, 32U) == 0, "kdfe label value", label_size);
	}
}

/* NIST SP 800-38A, F.3.17 and F.3.18: CFB128-AES256, four blocks. */
static void
test_cfb_nist(void)
{
	static const uint8_t key[32] = {
		0x60, 0x3d, 0xeb, 0x10, 0x15, 0xca, 0x71, 0xbe, 0x2b, 0x73, 0xae, 0xf0, 0x85, 0x7d, 0x77, 0x81,
		0x1f, 0x35, 0x2c, 0x07, 0x3b, 0x61, 0x08, 0xd7, 0x2d, 0x98, 0x10, 0xa3, 0x09, 0x14, 0xdf, 0xf4
	};
	static const uint8_t iv[16] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
	};
	static const uint8_t plain[64] = {
		0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
		0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
		0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
		0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10
	};
	static const uint8_t cipher[64] = {
		0xdc, 0x7e, 0x84, 0xbf, 0xda, 0x79, 0x16, 0x4b, 0x7e, 0xcd, 0x84, 0x86, 0x98, 0x5d, 0x38, 0x60,
		0x39, 0xff, 0xed, 0x14, 0x3b, 0x28, 0xb1, 0xc8, 0x32, 0x11, 0x3c, 0x63, 0x31, 0xe5, 0x40, 0x7b,
		0xdf, 0x10, 0x13, 0x24, 0x15, 0xe5, 0x4b, 0x92, 0xa1, 0x3e, 0xd0, 0xa8, 0x26, 0x7a, 0xe2, 0xf9,
		0x75, 0xa3, 0x85, 0x74, 0x1a, 0xb9, 0xce, 0xf8, 0x20, 0x31, 0x62, 0x3d, 0x55, 0xb1, 0xe4, 0x71
	};
	uint8_t data[64];
	int error;

	/* F.3.17: encrypt. */
	memcpy(data, plain, sizeof(data));
	error = tpm2_cfb(1, key, iv, data, sizeof(data));
	test_check(error == 0, "cfb encrypt error", sizeof(data));
	test_check(memcmp(data, cipher, sizeof(data)) == 0, "cfb F.3.17", sizeof(data));

	/* F.3.18: decrypt. */
	error = tpm2_cfb(0, key, iv, data, sizeof(data));
	test_check(error == 0, "cfb decrypt error", sizeof(data));
	test_check(memcmp(data, plain, sizeof(data)) == 0, "cfb F.3.18", sizeof(data));
}

/* CFB over partial blocks: against OpenSSL, back again, in place, nothing past the end. */
static void
test_cfb_sizes(void)
{
	static const size_t sizes[] = { 0U, 1U, 15U, 16U, 17U, 31U, 32U, 33U, 63U, 64U, 100U };
	uint8_t key[32];
	uint8_t iv[16];
	uint8_t iv_before[16];
	uint8_t plain[TEST_MAX];
	uint8_t expected[TEST_MAX];
	uint8_t data[TEST_MAX];
	size_t index;
	size_t size;
	int error;

	/* The key, the initial vector and the message. */
	test_fill_pattern(key, sizeof(key), 0x21U);
	test_fill_pattern(iv, sizeof(iv), 0xc0U);
	test_fill_pattern(plain, sizeof(plain), 0x07U);
	memcpy(iv_before, iv, sizeof(iv));

	/* Every size. */
	for (index = 0U; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		size = sizes[index];
		test_openssl_cfb(1, key, iv, plain, size, expected);

		memset(data, TEST_FILL, sizeof(data));
		memcpy(data, plain, size);
		error = tpm2_cfb(1, key, iv, data, size);
		test_check(error == 0, "cfb size encrypt error", size);
		test_check(memcmp(data, expected, size) == 0, "cfb size encrypt value", size);
		test_check(data[size] == TEST_FILL, "cfb size past the end", size);

		error = tpm2_cfb(0, key, iv, data, size);
		test_check(error == 0, "cfb size decrypt error", size);
		test_check(memcmp(data, plain, size) == 0, "cfb size back again", size);
		test_check(data[size] == TEST_FILL, "cfb size past the end after", size);
	}

	/* The initial vector is the caller's and stays. */
	test_check(memcmp(iv, iv_before, sizeof(iv)) == 0, "cfb initial vector", sizeof(iv));

	/* No bytes, no memory. */
	error = tpm2_cfb(1, key, iv, NULL, 0U);
	test_check(error == 0, "cfb of nothing", 0U);
}
