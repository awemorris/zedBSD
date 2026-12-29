/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for the pure cloud synchronization building blocks:
 * QuickXorHash, filename rules, unit range sets, and serialized table records.
 */

#include "userland/desktop/cloudsync/hash.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/ranges.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * Minimal standalone SHA-256 state used by tests to verify content identity
 * independently of QuickXorHash.
 */
struct test_sha256 {
	uint32_t state[8];
	uint64_t bit_len;
	uint8_t block[64];
	size_t used;
};

/*
 * Table entry for verifying filename refusal and suggestion rules.
 */
struct name_rule_case {
	const char *label;
	unsigned rules;
	const char *input;
	const char *expect_refused;
	const char *expect_suggest;
};

/*
 * Table entry for verifying shown, numbered, link, and beside name helpers.
 */
struct name_format_case {
	const char *label;
	int mode;
	const char *name;
	const char *id_or_what;
	unsigned digits_or_folder;
	const char *expect;
};

/*
 * Table entry for verifying malformed serialized metadata rejections.
 */
struct bad_item_case {
	const char *label;
	int kind;
	const char *json;
};

/*
 * Total failed assertions across all test sections.
 */
static int test_failures;

static void fail_msg(const char *section, const char *detail);
static uint64_t rng_next(uint64_t *state);
static int is_valid_utf8_str(const char *text);
static void sha256_init(struct test_sha256 *ctx);
static void sha256_transform(struct test_sha256 *ctx, const uint8_t block[64]);
static void sha256_update(struct test_sha256 *ctx, const void *bytes, size_t len);
static void sha256_final_hex(struct test_sha256 *ctx, char hex[65]);
static void sha256_bytes_hex(const void *bytes, size_t len, char hex[65]);
static void slow_literal_quickxor(const uint8_t *bytes, size_t len, char out[29]);
static void test_hash_vectors(uint64_t *rng);
static void test_hash_twins(void);
static void test_hash_throughput(void);
static void test_names_table(void);
static void test_names_random(uint64_t *rng);
static void test_ranges_model(uint64_t *rng);
static void test_ranges_overflow_and_invalid(void);
static void test_item_roundtrips(void);
static void test_item_broken_and_truncated(void);

/*
 * Runs all cloud-parts tests and prints the final PASS/FAIL line.
 */
int
main(
	int argc,
	char **argv)
{
	uint64_t seed;
	uint64_t rng;

	/* Uses an explicit seed argument when provided for reproducible runs. */
	seed = 0x5eed1470c10adULL;
	if (argc >= 2 && argv[1] != NULL && argv[1][0] != '\0')
		seed = (uint64_t)strtoull(argv[1], NULL, 0);
	if (seed == 0ULL)
		seed = 1ULL;
	rng = seed;
	printf("cloud-parts: seed=0x%llx\n", (unsigned long long)seed);

	/* Executes all four component test suites. */
	test_failures = 0;
	test_hash_vectors(&rng);
	test_hash_twins();
	test_hash_throughput();
	test_names_table();
	test_names_random(&rng);
	test_ranges_model(&rng);
	test_ranges_overflow_and_invalid();
	test_item_roundtrips();
	test_item_broken_and_truncated();

	/* Reports aggregate result in the host-test convention. */
	if (test_failures != 0) {
		printf("cloud-parts: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: all pure cloud building block checks passed. */
	printf("cloud-parts: PASS\n");
	return 0;
}

/* Records one test failure with section and message. */
static void
fail_msg(
	const char *section,
	const char *detail)
{
	printf("FAIL [%s]: %s\n", section, detail);
	test_failures++;
}

/* Generates a 64-bit xorshift* pseudo-random number. */
static uint64_t
rng_next(
	uint64_t *state)
{
	uint64_t x;

	x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;
	return x * 2685821657736338717ULL;
}

/* Validates that text is well-formed UTF-8 without overlongs or surrogates. */
static int
is_valid_utf8_str(
	const char *text)
{
	const unsigned char *p;
	unsigned char c0;
	unsigned char c1;
	unsigned char c2;
	unsigned char c3;

	if (text == NULL)
		return 0;
	p = (const unsigned char *)text;
	while (*p != 0U) {
		c0 = p[0];
		if (c0 < 0x80U) {
			p++;
			continue;
		}
		if (c0 >= 0xc2U && c0 <= 0xdfU) {
			c1 = p[1];
			if ((c1 & 0xc0U) != 0x80U)
				return 0;
			p += 2;
			continue;
		}
		if (c0 >= 0xe0U && c0 <= 0xefU) {
			c1 = p[1];
			if ((c1 & 0xc0U) != 0x80U)
				return 0;
			if (c0 == 0xe0U && c1 < 0xa0U)
				return 0;
			if (c0 == 0xedU && c1 > 0x9fU)
				return 0;
			c2 = p[2];
			if ((c2 & 0xc0U) != 0x80U)
				return 0;
			p += 3;
			continue;
		}
		if (c0 >= 0xf0U && c0 <= 0xf4U) {
			c1 = p[1];
			if ((c1 & 0xc0U) != 0x80U)
				return 0;
			if (c0 == 0xf0U && c1 < 0x90U)
				return 0;
			if (c0 == 0xf4U && c1 > 0x8fU)
				return 0;
			c2 = p[2];
			if ((c2 & 0xc0U) != 0x80U)
				return 0;
			c3 = p[3];
			if ((c3 & 0xc0U) != 0x80U)
				return 0;
			p += 4;
			continue;
		}
		return 0;
	}
	return 1;
}

/* Initializes SHA-256 context with FIPS 180-4 IV constants. */
static void
sha256_init(
	struct test_sha256 *ctx)
{
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	ctx->bit_len = 0ULL;
	ctx->used = 0U;
}

/* Processes one 64-byte SHA-256 compression block. */
static void
sha256_transform(
	struct test_sha256 *ctx,
	const uint8_t block[64])
{
	static const uint32_t k[64] = {
		0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
		0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
		0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
		0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
		0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
		0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
		0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
		0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
		0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
		0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
		0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
		0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
		0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
		0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
		0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
		0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
	};
	uint32_t w[64];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;
	uint32_t s0;
	uint32_t s1;
	uint32_t ch;
	uint32_t maj;
	uint32_t t1;
	uint32_t t2;
	unsigned i;

	for (i = 0U; i < 16U; i++) {
		w[i] = ((uint32_t)block[i * 4U] << 24U) |
		       ((uint32_t)block[i * 4U + 1U] << 16U) |
		       ((uint32_t)block[i * 4U + 2U] << 8U) |
		       (uint32_t)block[i * 4U + 3U];
	}
	for (i = 16U; i < 64U; i++) {
		s0 = ((w[i - 15U] >> 7U) | (w[i - 15U] << 25U)) ^
		     ((w[i - 15U] >> 18U) | (w[i - 15U] << 14U)) ^
		     (w[i - 15U] >> 3U);
		s1 = ((w[i - 2U] >> 17U) | (w[i - 2U] << 15U)) ^
		     ((w[i - 2U] >> 19U) | (w[i - 2U] << 13U)) ^
		     (w[i - 2U] >> 10U);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];

	for (i = 0U; i < 64U; i++) {
		s1 = ((e >> 6U) | (e << 26U)) ^ ((e >> 11U) | (e << 21U)) ^ ((e >> 25U) | (e << 7U));
		ch = (e & f) ^ ((~e) & g);
		t1 = h + s1 + ch + k[i] + w[i];
		s0 = ((a >> 2U) | (a << 30U)) ^ ((a >> 13U) | (a << 19U)) ^ ((a >> 22U) | (a << 10U));
		maj = (a & b) ^ (a & c) ^ (b & c);
		t2 = s0 + maj;
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

/* Feeds bytes into the test SHA-256 context. */
static void
sha256_update(
	struct test_sha256 *ctx,
	const void *bytes,
	size_t len)
{
	const uint8_t *p;
	size_t i;

	p = (const uint8_t *)bytes;
	for (i = 0U; i < len; i++) {
		ctx->block[ctx->used++] = p[i];
		ctx->bit_len += 8ULL;
		if (ctx->used == 64U) {
			sha256_transform(ctx, ctx->block);
			ctx->used = 0U;
		}
	}
}

/* Finalizes SHA-256 and writes 64 lowercase hex characters. */
static void
sha256_final_hex(
	struct test_sha256 *ctx,
	char hex[65])
{
	static const char digits[] = "0123456789abcdef";
	uint64_t bits;
	size_t i;

	bits = ctx->bit_len;
	ctx->block[ctx->used++] = 0x80U;
	if (ctx->used > 56U) {
		while (ctx->used < 64U)
			ctx->block[ctx->used++] = 0U;
		sha256_transform(ctx, ctx->block);
		ctx->used = 0U;
	}
	while (ctx->used < 56U)
		ctx->block[ctx->used++] = 0U;
	for (i = 0U; i < 8U; i++)
		ctx->block[56U + i] = (uint8_t)((bits >> ((7U - i) * 8U)) & 0xffU);
	sha256_transform(ctx, ctx->block);

	for (i = 0U; i < 8U; i++) {
		hex[i * 8U + 0U] = digits[(ctx->state[i] >> 28U) & 0x0fU];
		hex[i * 8U + 1U] = digits[(ctx->state[i] >> 24U) & 0x0fU];
		hex[i * 8U + 2U] = digits[(ctx->state[i] >> 20U) & 0x0fU];
		hex[i * 8U + 3U] = digits[(ctx->state[i] >> 16U) & 0x0fU];
		hex[i * 8U + 4U] = digits[(ctx->state[i] >> 12U) & 0x0fU];
		hex[i * 8U + 5U] = digits[(ctx->state[i] >> 8U) & 0x0fU];
		hex[i * 8U + 6U] = digits[(ctx->state[i] >> 4U) & 0x0fU];
		hex[i * 8U + 7U] = digits[ctx->state[i] & 0x0fU];
	}
	hex[64] = '\0';
}

/* Computes SHA-256 hex digest of a single memory buffer. */
static void
sha256_bytes_hex(
	const void *bytes,
	size_t len,
	char hex[65])
{
	struct test_sha256 ctx;

	sha256_init(&ctx);
	sha256_update(&ctx, bytes, len);
	sha256_final_hex(&ctx, hex);
}

/* Slow, literal QuickXorHash reference written directly from the bit-ring definition. */
static void
slow_literal_quickxor(
	const uint8_t *bytes,
	size_t len,
	char out[29])
{
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	uint8_t ring[20];
	size_t i;
	size_t bit_index;
	unsigned shift;
	unsigned bit;
	unsigned grp;

	memset(ring, 0, sizeof(ring));
	for (i = 0U; i < len; i++) {
		shift = (unsigned)((i * 11U) % 160U);
		for (bit = 0U; bit < 8U; bit++) {
			if (((bytes[i] >> bit) & 1U) != 0U) {
				bit_index = (shift + bit) % 160U;
				ring[bit_index / 8U] ^= (uint8_t)(1U << (bit_index % 8U));
			}
		}
	}
	for (i = 0U; i < 8U; i++)
		ring[12U + i] ^= (uint8_t)(((uint64_t)len >> (i * 8U)) & 0xffU);

	for (i = 0U; i < 6U; i++) {
		grp = ((unsigned)ring[i * 3U] << 16U) |
		      ((unsigned)ring[i * 3U + 1U] << 8U) |
		      (unsigned)ring[i * 3U + 2U];
		out[i * 4U + 0U] = b64[(grp >> 18U) & 0x3fU];
		out[i * 4U + 1U] = b64[(grp >> 12U) & 0x3fU];
		out[i * 4U + 2U] = b64[(grp >> 6U) & 0x3fU];
		out[i * 4U + 3U] = b64[grp & 0x3fU];
	}
	grp = ((unsigned)ring[18] << 8U) | (unsigned)ring[19];
	out[24] = b64[(grp >> 10U) & 0x3fU];
	out[25] = b64[(grp >> 4U) & 0x3fU];
	out[26] = b64[(grp << 2U) & 0x3fU];
	out[27] = '=';
	out[28] = '\0';
}

/* Verifies known QuickXorHash vectors, chunk-splitting invariance, and slow reference equivalence. */
static void
test_hash_vectors(
	uint64_t *rng)
{
	struct cl_quickxor qx;
	char qx_out[29];
	char ref_out[29];
	char sha_out[65];
	uint8_t zero_one[1];
	uint8_t seq256[256];
	uint8_t ones161[161];
	uint8_t *big;
	uint8_t buf[701];
	size_t i;
	size_t pos;
	size_t step;
	int iter;
	uint8_t *split_buf;
	size_t split_len;

	/* Checks the empty, single-byte, ASCII, 256-byte, and 160/161-byte vectors. */
	zero_one[0] = 0U;
	for (i = 0U; i < 256U; i++)
		seq256[i] = (uint8_t)i;
	memset(ones161, 1, sizeof(ones161));

	cl_quickxor_begin(&qx);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex("", 0U, sha_out);
	if (strcmp(qx_out, "AAAAAAAAAAAAAAAAAAAAAAAAAAA=") != 0 ||
	    strcmp(sha_out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") != 0)
		fail_msg("hash", "empty vector mismatch");

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, zero_one, 1U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex(zero_one, 1U, sha_out);
	if (strcmp(qx_out, "AAAAAAAAAAAAAAAAAQAAAAAAAAA=") != 0 ||
	    strcmp(sha_out, "6e340b9cffb37a989ca544e6bb780a2c78901d3fb33738768511a30617afa01d") != 0)
		fail_msg("hash", "one zero byte vector mismatch");

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, "a", 1U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex("a", 1U, sha_out);
	if (strcmp(qx_out, "YQAAAAAAAAAAAAAAAQAAAAAAAAA=") != 0 ||
	    strcmp(sha_out, "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb") != 0)
		fail_msg("hash", "\"a\" vector mismatch");

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, "Hello, World!", 13U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex("Hello, World!", 13U, sha_out);
	if (strcmp(qx_out, "SCgDG9jwBhaA4ApvnQMbyBACAAA=") != 0 ||
	    strcmp(sha_out, "dffd6021bb2bd5b0af676290809ec3a53191dd81c7f70a4b28688a362182986f") != 0)
		fail_msg("hash", "Hello World vector mismatch");

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, seq256, 256U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex(seq256, 256U, sha_out);
	if (strcmp(qx_out, "QkGEfSisZcA7k+FCh71r2dbCayY=") != 0 ||
	    strcmp(sha_out, "40aff2e9d2d8922e47afd4648e6967497158785fbd1da870e7110266bf944880") != 0)
		fail_msg("hash", "bytes 0..255 vector mismatch");

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, ones161, 160U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex(ones161, 160U, sha_out);
	if (strcmp(qx_out, "////////////////X/////////8=") != 0 ||
	    strcmp(sha_out, "e1dbadd789b6721b7b73ce1429d0733f0909163d7aaf56e898919c0cf563fa52") != 0)
		fail_msg("hash", "160 x 0x01 vector mismatch");

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, ones161, 161U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex(ones161, 161U, sha_out);
	if (strcmp(qx_out, "/v//////////////Xv////////8=") != 0 ||
	    strcmp(sha_out, "9c6b45e205361e87e516ed272f11bebcdaafc2ed0474088a5d76eafdb609c773") != 0)
		fail_msg("hash", "161 x 0x01 vector mismatch");

	/* Checks the 65536-byte and 1000003-byte formula vectors. */
	big = malloc(1000003U);
	if (big == NULL) {
		fail_msg("hash", "malloc failed for 1000003 bytes");
		return;
	}
	for (i = 0U; i < 65536U; i++)
		big[i] = (uint8_t)((i * 7U + 3U) & 0xffU);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, big, 65536U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex(big, 65536U, sha_out);
	if (strcmp(qx_out, "XhQes7LH2XNgLdVXMMezlbw5oAI=") != 0 ||
	    strcmp(sha_out, "510b126e1d4ced49107fe4ab03ee54cb1c8e4caf6064e1dd29c48d4a3e74c38b") != 0)
		fail_msg("hash", "65536 vector mismatch");

	for (i = 0U; i < 1000003U; i++)
		big[i] = (uint8_t)((((uint64_t)i * (uint64_t)i + (uint64_t)i) >> 3U) & 0xffU);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, big, 1000003U);
	cl_quickxor_end(&qx, qx_out);
	sha256_bytes_hex(big, 1000003U, sha_out);
	if (strcmp(qx_out, "JktqieCYf/oTqVZcXpdNkCr56aM=") != 0 ||
	    strcmp(sha_out, "4c72a513b62bfeba49e9c5fb5ee98150084a713ec7782a37a00245df07dae349") != 0)
		fail_msg("hash", "1000003 vector mismatch");
	free(big);

	/* Verifies incremental split invariance over 1,000 random partitions. */
	split_len = 2048U;
	split_buf = malloc(split_len);
	if (split_buf == NULL) {
		fail_msg("hash", "malloc failed for split buffer");
		return;
	}
	for (i = 0U; i < split_len; i++)
		split_buf[i] = (uint8_t)(rng_next(rng) & 0xffU);
	slow_literal_quickxor(split_buf, split_len, ref_out);
	for (iter = 0; iter < 1000; iter++) {
		cl_quickxor_begin(&qx);
		pos = 0U;
		while (pos < split_len) {
			step = (size_t)(rng_next(rng) % 400U);
			if (pos + step > split_len)
				step = split_len - pos;
			cl_quickxor_add(&qx, split_buf + pos, step);
			pos += step;
		}
		cl_quickxor_end(&qx, qx_out);
		if (strcmp(qx_out, ref_out) != 0) {
			fail_msg("hash", "random chunk split changed digest");
			break;
		}
	}
	free(split_buf);

	/* Compares against the literal implementation for all lengths 0..700. */
	for (i = 0U; i <= 700U; i++) {
		if (i > 0U)
			buf[i - 1U] = (uint8_t)(rng_next(rng) & 0xffU);
		cl_quickxor_begin(&qx);
		cl_quickxor_add(&qx, buf, i);
		cl_quickxor_end(&qx, qx_out);
		slow_literal_quickxor(buf, i, ref_out);
		if (strcmp(qx_out, ref_out) != 0) {
			fail_msg("hash", "length 0..700 mismatch vs literal reference");
			break;
		}
	}

	/* Compares 200 random buffers of varied lengths up to 700 bytes. */
	for (iter = 0; iter < 200; iter++) {
		step = (size_t)(rng_next(rng) % 701U);
		for (i = 0U; i < step; i++)
			buf[i] = (uint8_t)(rng_next(rng) & 0xffU);
		cl_quickxor_begin(&qx);
		cl_quickxor_add(&qx, buf, step);
		cl_quickxor_end(&qx, qx_out);
		slow_literal_quickxor(buf, step, ref_out);
		if (strcmp(qx_out, ref_out) != 0) {
			fail_msg("hash", "random 200 buffer mismatch vs literal reference");
			break;
		}
	}
}

/* Verifies the three same-QuickXorHash different-SHA-256 twin pairs. */
static void
test_hash_twins(void)
{
	struct cl_quickxor qx;
	char qx_a[29];
	char qx_b[29];
	char sha_a[65];
	char sha_b[65];
	uint8_t *buf_a;
	uint8_t *buf_b;
	char label[32];
	char line[96];
	size_t i;

	/* Twin 1: 100 fixed 32-byte table rows with flags flipped 5 rows apart. */
	buf_a = malloc(3200U);
	buf_b = malloc(3200U);
	if (buf_a == NULL || buf_b == NULL) {
		free(buf_a);
		free(buf_b);
		fail_msg("hash", "malloc failed for twin 1");
		return;
	}
	for (i = 0U; i < 100U; i++) {
		snprintf(label, sizeof(label), "n%zu", i);
		snprintf(line, sizeof(line), "%05zu item-%-18s 0\n", i, label);
		memcpy(buf_a + i * 32U, line, 32U);
	}
	memcpy(buf_b, buf_a, 3200U);
	buf_b[10U * 32U + 30U] = '1';
	buf_b[15U * 32U + 30U] = '1';
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, buf_a, 3200U);
	cl_quickxor_end(&qx, qx_a);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, buf_b, 3200U);
	cl_quickxor_end(&qx, qx_b);
	sha256_bytes_hex(buf_a, 3200U, sha_a);
	sha256_bytes_hex(buf_b, 3200U, sha_b);
	if (strcmp(qx_a, "cIADAFCAAgCwgAUAUIwGAFCAAgA=") != 0 ||
	    strcmp(qx_a, qx_b) != 0 ||
	    strcmp(sha_a, "0fc6e5beb4b5d7dd1eacf71818354038e089ab8df10d2443cb8160adaa87c984") != 0 ||
	    strcmp(sha_b, "f1410a435fd514ce615cee87d20e65a4ae510fb3ad34890d93b9fe29361eb076") != 0 ||
	    strcmp(sha_a, sha_b) == 0)
		fail_msg("same_mark_other_bytes", "table twin pair mismatch");
	free(buf_a);
	free(buf_b);

	/* Twin 2: 50 fixed 80-byte lines with lines 7 and 9 swapped. */
	buf_a = malloc(4000U);
	buf_b = malloc(4000U);
	if (buf_a == NULL || buf_b == NULL) {
		free(buf_a);
		free(buf_b);
		fail_msg("hash", "malloc failed for twin 2");
		return;
	}
	for (i = 0U; i < 50U; i++) {
		snprintf(label, sizeof(label), "line %zu of the text, %zu", i, i * i);
		snprintf(line, sizeof(line), "%-79s\n", label);
		memcpy(buf_a + i * 80U, line, 80U);
	}
	memcpy(buf_b, buf_a, 4000U);
	memcpy(buf_b + 7U * 80U, buf_a + 9U * 80U, 80U);
	memcpy(buf_b + 9U * 80U, buf_a + 7U * 80U, 80U);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, buf_a, 4000U);
	cl_quickxor_end(&qx, qx_a);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, buf_b, 4000U);
	cl_quickxor_end(&qx, qx_b);
	sha256_bytes_hex(buf_a, 4000U, sha_a);
	sha256_bytes_hex(buf_b, 4000U, sha_b);
	if (strcmp(qx_a, "G9klXWJsr/W+Rgc5hFNibC+VPkQ=") != 0 ||
	    strcmp(qx_a, qx_b) != 0 ||
	    strcmp(sha_a, "3d9adeac11fc781688581f332eec051a438d97739af122e5ff3d1e6f1f3c1334") != 0 ||
	    strcmp(sha_b, "84e66585d040b43e093a2882c2e2dc940e8f4cc71d4652bbb3f62915457a18d8") != 0 ||
	    strcmp(sha_a, sha_b) == 0)
		fail_msg("same_mark_other_bytes", "text twin pair mismatch");
	free(buf_a);
	free(buf_b);

	/* Twin 3: 1 MiB zero image vs identical 4 KiB written at 65536 and 86016. */
	buf_a = calloc(1048576U, 1U);
	buf_b = calloc(1048576U, 1U);
	if (buf_a == NULL || buf_b == NULL) {
		free(buf_a);
		free(buf_b);
		fail_msg("hash", "calloc failed for twin 3");
		return;
	}
	for (i = 0U; i < 4096U; i++) {
		buf_b[65536U + i] = (uint8_t)((i * 7U + 3U) & 0xffU);
		buf_b[86016U + i] = (uint8_t)((i * 7U + 3U) & 0xffU);
	}
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, buf_a, 1048576U);
	cl_quickxor_end(&qx, qx_a);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, buf_b, 1048576U);
	cl_quickxor_end(&qx, qx_b);
	sha256_bytes_hex(buf_a, 1048576U, sha_a);
	sha256_bytes_hex(buf_b, 1048576U, sha_b);
	if (strcmp(qx_a, "AAAAAAAAAAAAAAAAAAAQAAAAAAA=") != 0 ||
	    strcmp(qx_a, qx_b) != 0 ||
	    strcmp(sha_a, "30e14955ebf1352266dc2ff8067e68104607e750abb9d3b36582b8af909fcb58") != 0 ||
	    strcmp(sha_b, "eb5889affafff0883bcab2bf2978a86845c1afb15524c67dcf36fb5395cf65a5") != 0 ||
	    strcmp(sha_a, sha_b) == 0)
		fail_msg("same_mark_other_bytes", "image twin pair mismatch");
	free(buf_a);
	free(buf_b);
}

/* Prints informational QuickXorHash throughput without gating pass/fail. */
static void
test_hash_throughput(void)
{
	struct cl_quickxor qx;
	char out[29];
	uint8_t *buf;
	size_t len;
	struct timespec t0;
	struct timespec t1;
	double elapsed;
	double gbps;
	int round;

	len = 8U * 1024U * 1024U;
	buf = malloc(len);
	if (buf == NULL)
		return;
	memset(buf, 0x5a, len);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	cl_quickxor_begin(&qx);
	for (round = 0; round < 32; round++)
		cl_quickxor_add(&qx, buf, len);
	cl_quickxor_end(&qx, out);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	elapsed = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
	gbps = 0.0;
	if (elapsed > 0.0)
		gbps = ((double)len * 32.0) / (elapsed * 1e9);
	printf("cloud-parts: quickxor throughput %.2f GB/s (info, %s)\n", gbps, out);
	free(buf);
}

/* Tests >= 80 table cases covering rules, boundaries, extensions, and UTF-8. */
static void
test_names_table(void)
{
	static char name_255_ascii[256];
	static char name_256_ascii[257];
	static char name_85_ja[256];
	static char name_86_ja[259];
	static char name_255_ext[256];
	static char name_256_ext[257];
	static char name_long_ext[32];
	static char name_260_long_ext[261];
	struct name_rule_case rule_cases[64];
	struct name_format_case fmt_cases[40];
	char out[256];
	char mark[17];
	const char *res;
	size_t i;
	size_t rule_count;
	size_t fmt_count;
	char expect_shown_256[256];
	char expect_shown_ja86[256];

	/* Builds exact boundary test strings programmatically. */
	memset(name_255_ascii, 'a', 255U);
	name_255_ascii[255] = '\0';
	memset(name_256_ascii, 'a', 256U);
	name_256_ascii[256] = '\0';
	for (i = 0U; i < 85U; i++) {
		name_85_ja[i * 3U + 0U] = (char)0xe3U;
		name_85_ja[i * 3U + 1U] = (char)0x81U;
		name_85_ja[i * 3U + 2U] = (char)0x82U;
	}
	name_85_ja[255] = '\0';
	memcpy(name_86_ja, name_85_ja, 255U);
	name_86_ja[255] = (char)0xe3U;
	name_86_ja[256] = (char)0x81U;
	name_86_ja[257] = (char)0x82U;
	name_86_ja[258] = '\0';
	memset(name_255_ext, 'b', 251U);
	memcpy(name_255_ext + 251U, ".pdf", 5U);
	memset(name_256_ext, 'b', 252U);
	memcpy(name_256_ext + 252U, ".pdf", 5U);
	snprintf(name_long_ext, sizeof(name_long_ext), "doc.1234567890123456");
	memset(name_260_long_ext, 'c', 243U);
	memcpy(name_260_long_ext + 243U, ".1234567890123456", 18U);

	/* Populates 48 rule and suggestion cases (ANY and ONEDRIVE). */
	rule_count = 0U;
	rule_cases[rule_count++] = (struct name_rule_case){"any_ok", CL_NAMES_ANY, "report.pdf", NULL, "report.pdf"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_space", CL_NAMES_ANY, " a ", NULL, " a "};
	rule_cases[rule_count++] = (struct name_rule_case){"any_colon", CL_NAMES_ANY, "a:b*c?", NULL, "a:b*c?"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_con", CL_NAMES_ANY, "CON", NULL, "CON"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_empty", CL_NAMES_ANY, "", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_dot", CL_NAMES_ANY, ".", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_dotdot", CL_NAMES_ANY, "..", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_slash", CL_NAMES_ANY, "a/b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"any_255", CL_NAMES_ANY, name_255_ascii, NULL, name_255_ascii};
	rule_cases[rule_count++] = (struct name_rule_case){"any_256", CL_NAMES_ANY, name_256_ascii, "name", name_255_ascii};
	rule_cases[rule_count++] = (struct name_rule_case){"any_ja85", CL_NAMES_ANY, name_85_ja, NULL, name_85_ja};
	rule_cases[rule_count++] = (struct name_rule_case){"any_ja86", CL_NAMES_ANY, name_86_ja, "name", name_85_ja};
	rule_cases[rule_count++] = (struct name_rule_case){"od_ok", CL_NAMES_ONEDRIVE, "My Report (1).pdf", NULL, "My Report (1).pdf"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_bashrc", CL_NAMES_ONEDRIVE, ".bashrc", NULL, ".bashrc"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_empty", CL_NAMES_ONEDRIVE, "", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_dot", CL_NAMES_ONEDRIVE, ".", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_dotdot", CL_NAMES_ONEDRIVE, "..", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_slash", CL_NAMES_ONEDRIVE, "a/b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_bslash", CL_NAMES_ONEDRIVE, "a\\b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_quote", CL_NAMES_ONEDRIVE, "a\"b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_star", CL_NAMES_ONEDRIVE, "a*b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_colon", CL_NAMES_ONEDRIVE, "a:b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_lt", CL_NAMES_ONEDRIVE, "a<b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_gt", CL_NAMES_ONEDRIVE, "a>b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_qmark", CL_NAMES_ONEDRIVE, "a?b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_pipe", CL_NAMES_ONEDRIVE, "a|b", "name", "a_b"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_lead_sp", CL_NAMES_ONEDRIVE, " foo", "name", "foo"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_trail_sp", CL_NAMES_ONEDRIVE, "foo ", "name", "foo"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_only_sp", CL_NAMES_ONEDRIVE, "   ", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_con", CL_NAMES_ONEDRIVE, "CON", "name", "_CON"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_con_low", CL_NAMES_ONEDRIVE, "con", "name", "_con"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_prn_ext", CL_NAMES_ONEDRIVE, "Prn.txt", "name", "_Prn.txt"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_aux", CL_NAMES_ONEDRIVE, "aux.tar.gz", "name", "_aux.tar.gz"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_nul", CL_NAMES_ONEDRIVE, "NUL", "name", "_NUL"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_com0", CL_NAMES_ONEDRIVE, "com0", "name", "_com0"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_com1_txt", CL_NAMES_ONEDRIVE, "COM1.txt", "name", "_COM1.txt"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_com9", CL_NAMES_ONEDRIVE, "COM9.doc", "name", "_COM9.doc"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_com10_ok", CL_NAMES_ONEDRIVE, "COM10.txt", NULL, "COM10.txt"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_lpt0", CL_NAMES_ONEDRIVE, "lpt0", "name", "_lpt0"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_lpt9", CL_NAMES_ONEDRIVE, "LPT9.log", "name", "_LPT9.log"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_vti", CL_NAMES_ONEDRIVE, "abc_VTI_xyz", "name", "abc_VTI-xyz"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_tilde_dollar", CL_NAMES_ONEDRIVE, "~$temp.docx", "name", "_~$temp.docx"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_lock", CL_NAMES_ONEDRIVE, ".LOCK", "name", "_.LOCK"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_desktop_ini", CL_NAMES_ONEDRIVE, "Desktop.INI", "name", "_Desktop.INI"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_con_sp", CL_NAMES_ONEDRIVE, " CON ", "name", "_CON"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_dot_sp", CL_NAMES_ONEDRIVE, " . ", "name", "_"};
	rule_cases[rule_count++] = (struct name_rule_case){"od_255_ext", CL_NAMES_ONEDRIVE, name_255_ext, NULL, name_255_ext};
	rule_cases[rule_count++] = (struct name_rule_case){"od_256_ext", CL_NAMES_ONEDRIVE, name_256_ext, "name", name_255_ext};
	rule_cases[rule_count++] = (struct name_rule_case){"od_ja85", CL_NAMES_ONEDRIVE, name_85_ja, NULL, name_85_ja};

	for (i = 0U; i < rule_count; i++) {
		res = cl_name_refused(rule_cases[i].rules, rule_cases[i].input);
		if (rule_cases[i].expect_refused == NULL) {
			if (res != NULL)
				fail_msg("names", rule_cases[i].label);
		} else if (res == NULL || strcmp(res, rule_cases[i].expect_refused) != 0) {
			fail_msg("names", rule_cases[i].label);
		}
		cl_name_suggest(rule_cases[i].rules, rule_cases[i].input, out);
		if (strcmp(out, rule_cases[i].expect_suggest) != 0 ||
		    cl_name_refused(rule_cases[i].rules, out) != NULL ||
		    is_valid_utf8_str(out) == 0 ||
		    strlen(out) > 255U)
			fail_msg("names_suggest", rule_cases[i].label);
	}

	/* Prepares expected values for overlong shown tests using cl_id_mark. */
	cl_id_mark("id-256", mark);
	memset(expect_shown_256, 'b', 240U);
	snprintf(expect_shown_256 + 240U, 16U, " (%.8s).pdf", mark);
	cl_id_mark("id-ja86", mark);
	memcpy(expect_shown_ja86, name_85_ja, 243U);
	snprintf(expect_shown_ja86 + 243U, 13U, " (%.8s)", mark);

	/* Populates 35+ formatting cases for shown, numbered, link, and beside. */
	fmt_count = 0U;
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_plain", 0, "notes.txt", "id1", 0U, "notes.txt"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_empty", 0, "", "id1", 0U, "_"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_dot", 0, ".", "id1", 0U, "_"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_dotdot", 0, "..", "id1", 0U, "_"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_slash", 0, "a/b", "id1", 0U, "a_b"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_ctrl", 0, "a\x01\x1f\x7f" "b", "id1", 0U, "a___b"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_bad_utf8", 0, "hi\xff\x80\xed\xa0\x80!", "id1", 0U, "hi_____!"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_trunc_utf8", 0, "a\xe3\x81", "id1", 0U, "a__"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_255", 0, name_255_ascii, "id1", 0U, name_255_ascii};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_ja85", 0, name_85_ja, "id1", 0U, name_85_ja};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_256_ext", 0, name_256_ext, "id-256", 0U, expect_shown_256};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_ja86", 0, name_86_ja, "id-ja86", 0U, expect_shown_ja86};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_bashrc", 0, ".bashrc", "id1", 0U, ".bashrc"};
	fmt_cases[fmt_count++] = (struct name_format_case){"shown_noext", 0, "README", "id1", 0U, "README"};

	cl_id_mark("item-1", mark);
	fmt_cases[fmt_count++] = (struct name_format_case){"num_ext", 1, "map.pdf", "item-1", 4U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"num_noext", 1, "Makefile", "item-1", 4U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"num_bashrc", 1, ".bashrc", "item-1", 4U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"num_long_ext", 1, name_long_ext, "item-1", 4U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"num_255", 1, name_255_ext, "item-1", 8U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"num_ja85", 1, name_85_ja, "item-1", 4U, NULL};

	fmt_cases[fmt_count++] = (struct name_format_case){"link_short", 2, "Doc", NULL, 0U, "Doc.url"};
	fmt_cases[fmt_count++] = (struct name_format_case){"link_ext", 2, "Doc.gdoc", NULL, 0U, "Doc.gdoc.url"};
	fmt_cases[fmt_count++] = (struct name_format_case){"link_ja85", 2, name_85_ja, NULL, 0U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"link_255", 2, name_255_ascii, NULL, 0U, NULL};

	fmt_cases[fmt_count++] = (struct name_format_case){"beside_file", 3, "notes.txt", "copy", 0U, "notes (copy).txt"};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_folder", 3, "proj.v1", "copy", 1U, "proj.v1 (copy)"};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_bashrc", 3, ".bashrc", "restored", 0U, ".bashrc (restored)"};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_long_ext", 3, name_long_ext, "old", 0U, "doc.1234567890123456 (old)"};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_260_long_ext", 3, name_260_long_ext, "old", 0U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_ja85", 3, name_85_ja, "conflict", 0U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_huge_what", 3, "a.txt", name_255_ascii, 0U, NULL};
	fmt_cases[fmt_count++] = (struct name_format_case){"beside_bad_utf8", 3, "f\xf4\x90\x80\x80.txt", "w\xff", 0U, "f____ (w_).txt"};

	for (i = 0U; i < fmt_count; i++) {
		if (fmt_cases[i].mode == 0)
			cl_name_shown(fmt_cases[i].name, fmt_cases[i].id_or_what, out);
		else if (fmt_cases[i].mode == 1)
			cl_name_numbered(fmt_cases[i].name, fmt_cases[i].id_or_what, fmt_cases[i].digits_or_folder, out);
		else if (fmt_cases[i].mode == 2)
			cl_name_link(fmt_cases[i].name, out);
		else
			cl_name_beside(fmt_cases[i].name, (int)fmt_cases[i].digits_or_folder, fmt_cases[i].id_or_what, out);

		if (is_valid_utf8_str(out) == 0 || strlen(out) > 255U || out[0] == '\0' || strchr(out, '/') != NULL)
			fail_msg("names_fmt", fmt_cases[i].label);
		if (fmt_cases[i].expect != NULL && strcmp(out, fmt_cases[i].expect) != 0)
			fail_msg("names_fmt_expect", fmt_cases[i].label);
	}

	/* Verifies ASCII-only case folding and FNV-1a id marks. */
	if (cl_name_same_folded("AbC.txt", "abc.TXT") != 1 ||
	    cl_name_same_folded("a", "b") != 0 ||
	    cl_name_same_folded("\xc3\x89", "\xc3\xa9") != 0 ||
	    cl_name_same_folded(NULL, "a") != 0)
		fail_msg("names", "same_folded mismatch");

	cl_id_mark("alpha", mark);
	if (strlen(mark) != 16U)
		fail_msg("names", "id_mark length mismatch");
}

/* Exercises 10,000 random byte strings across all naming functions. */
static void
test_names_random(
	uint64_t *rng)
{
	char raw[320];
	char id[32];
	char out[256];
	unsigned rules;
	int iter;
	size_t len;
	size_t j;

	for (iter = 0; iter < 10000; iter++) {
		len = (size_t)(rng_next(rng) % 310U);
		for (j = 0U; j < len; j++) {
			raw[j] = (char)(1U + (rng_next(rng) % 255U));
		}
		raw[len] = '\0';
		snprintf(id, sizeof(id), "id-%d", iter);
		rules = (iter & 1) ? CL_NAMES_ONEDRIVE : CL_NAMES_ANY;

		cl_name_suggest(rules, raw, out);
		if (cl_name_refused(rules, out) != NULL || is_valid_utf8_str(out) == 0 || strlen(out) > 255U) {
			fail_msg("names_random", "suggest output invalid");
			break;
		}
		if (cl_name_refused(rules, raw) != NULL && strcmp(out, raw) == 0) {
			fail_msg("names_random", "suggest returned refused input unchanged");
			break;
		}

		cl_name_shown(raw, id, out);
		if (is_valid_utf8_str(out) == 0 || strlen(out) > 255U || out[0] == '\0' || strchr(out, '/') != NULL) {
			fail_msg("names_random", "shown output invalid");
			break;
		}

		cl_name_numbered(raw, id, 4U, out);
		if (is_valid_utf8_str(out) == 0 || strlen(out) > 255U || out[0] == '\0' || strchr(out, '/') != NULL) {
			fail_msg("names_random", "numbered output invalid");
			break;
		}

		cl_name_link(raw, out);
		if (is_valid_utf8_str(out) == 0 || strlen(out) > 255U || out[0] == '\0' || strchr(out, '/') != NULL) {
			fail_msg("names_random", "link output invalid");
			break;
		}

		cl_name_beside(raw, iter & 1, "copy", out);
		if (is_valid_utf8_str(out) == 0 || strlen(out) > 255U || out[0] == '\0' || strchr(out, '/') != NULL) {
			fail_msg("names_random", "beside output invalid");
			break;
		}
	}
}

/* Compares cl_ranges against a flat bit/byte array model over 20,000 random steps. */
static void
test_ranges_model(
	uint64_t *rng)
{
	enum { MODEL_UNITS = 600U };
	uint8_t model[MODEL_UNITS];
	struct cl_ranges ranges;
	struct cl_ranges loaded;
	struct mj_value *json;
	struct mj_value *parsed_json;
	char *text;
	size_t text_len;
	uint64_t first;
	uint64_t last;
	uint64_t from;
	uint64_t m_first;
	uint64_t m_last;
	uint64_t total_model;
	uint64_t u;
	uint32_t i;
	int step;
	int error;
	int m_err;

	memset(model, 0, sizeof(model));
	memset(&ranges, 0, sizeof(ranges));
	memset(&loaded, 0, sizeof(loaded));

	for (step = 0; step < 20000; step++) {
		if ((step % 5000) == 4999) {
			memset(model, 0, sizeof(model));
			cl_ranges_clear(&ranges);
		}
		first = rng_next(rng) % (MODEL_UNITS + 5U);
		last = first + (rng_next(rng) % 25U);
		if (last > MODEL_UNITS)
			last = MODEL_UNITS;
		if (first > MODEL_UNITS)
			first = MODEL_UNITS;

		error = cl_ranges_add(&ranges, first, last);
		if (error != 0) {
			fail_msg("ranges", "cl_ranges_add failed");
			break;
		}
		for (i = (uint32_t)first; i < (uint32_t)last; i++)
			model[i] = 1U;

		/* Verifies sorted, disjoint, non-touching invariant and total unit count. */
		total_model = 0ULL;
		for (i = 0U; i < MODEL_UNITS; i++)
			total_model += model[i];
		if (cl_ranges_units(&ranges) != total_model) {
			fail_msg("ranges", "unit count mismatch vs model");
			break;
		}
		for (i = 0U; i < ranges.count; i++) {
			if (ranges.list[i].first >= ranges.list[i].last) {
				fail_msg("ranges", "inverted interval");
				break;
			}
			if (i + 1U < ranges.count && ranges.list[i].last >= ranges.list[i + 1U].first) {
				fail_msg("ranges", "overlapping or touching intervals");
				break;
			}
		}

		/* Verifies cl_ranges_missing matches the first gap in model. */
		from = rng_next(rng) % (MODEL_UNITS + 3U);
		error = cl_ranges_missing(&ranges, from, MODEL_UNITS, &first, &last);
		m_err = ENOENT;
		m_first = 0ULL;
		m_last = 0ULL;
		for (i = (uint32_t)from; i < MODEL_UNITS; i++) {
			if (model[i] == 0U) {
				m_first = i;
				while (i < MODEL_UNITS && model[i] == 0U)
					i++;
				m_last = i;
				m_err = 0;
				break;
			}
		}
		if (error != m_err || (error == 0 && (first != m_first || last != m_last))) {
			fail_msg("ranges", "cl_ranges_missing mismatch vs model");
			break;
		}

		/* Periodically tests store -> JSON text -> parse -> read subset property. */
		if ((step % 250) == 0) {
			json = NULL;
			text = NULL;
			parsed_json = NULL;
			error = cl_ranges_store(&ranges, &json);
			if (error == 0)
				error = ol_json_write(json, &text, &text_len);
			if (error == 0)
				error = ol_json_parse(text, text_len, &parsed_json);
			if (error == 0)
				error = cl_ranges_read(parsed_json, MODEL_UNITS, &loaded);
			mj_free(json);
			mj_free(parsed_json);
			free(text);
			if (error != 0) {
				fail_msg("ranges", "store/read round-trip failed");
				break;
			}
			if (loaded.whole != 0U) {
				fail_msg("ranges", "whole became 1 without verification");
				break;
			}
			for (i = 0U; i < loaded.count; i++) {
				for (u = loaded.list[i].first; u < loaded.list[i].last; u++) {
					if (model[u] == 0U) {
						fail_msg("ranges", "read invented missing unit");
						break;
					}
				}
			}
			cl_ranges_clear(&loaded);
		}
	}

	cl_ranges_clear(&ranges);
	cl_ranges_clear(&loaded);
}

/* Tests >256 overflow capping and invalid JSON rejections for cl_ranges. */
static void
test_ranges_overflow_and_invalid(void)
{
	struct cl_ranges r;
	struct cl_ranges out_r;
	struct mj_value *json;
	struct mj_value *parsed;
	uint64_t start;
	uint64_t len;
	uint32_t i;
	int error;
	static const char *const bad_inputs[] = {
		"123",
		"\"hello\"",
		"true",
		"[1]",
		"[[5, 5]]",
		"[[6, 5]]",
		"[[0, 101]]",
		"[[10, 20], [5, 8]]",
		"[[10, 20], [15, 25]]",
		"[[-1, 5]]",
		"[[1.5, 5]]",
		"[[0, \"5\"]]"
	};

	/* Adds 300 disjoint intervals of varying lengths and checks 256 longest kept. */
	memset(&r, 0, sizeof(r));
	memset(&out_r, 0, sizeof(out_r));
	for (i = 0U; i < 300U; i++) {
		start = (uint64_t)i * 100ULL;
		len = (i < 44U) ? 1ULL : (2ULL + (i % 10U));
		error = cl_ranges_add(&r, start, start + len);
		if (error != 0)
			fail_msg("ranges", "overflow setup add failed");
	}
	json = NULL;
	error = cl_ranges_store(&r, &json);
	if (error != 0) {
		fail_msg("ranges", "overflow store failed");
	} else {
		error = cl_ranges_read(json, 30000ULL, &out_r);
		if (error != 0 || out_r.count != 256U)
			fail_msg("ranges", "overflow kept count != 256");
		for (i = 0U; i < out_r.count; i++) {
			if ((out_r.list[i].last - out_r.list[i].first) < 2ULL) {
				fail_msg("ranges", "overflow kept short range or merged gaps");
				break;
			}
		}
		mj_free(json);
	}
	cl_ranges_clear(&r);
	cl_ranges_clear(&out_r);

	/* Verifies whole=1 serializes as null and reads back with all units present. */
	memset(&r, 0, sizeof(r));
	r.whole = 1U;
	json = NULL;
	if (cl_ranges_store(&r, &json) != 0 || json == NULL || json->type != MJ_LITERAL ||
	    cl_ranges_read(json, 17ULL, &out_r) != 0 || out_r.whole != 1U || cl_ranges_units(&out_r) != 17ULL)
		fail_msg("ranges", "whole=1 store/read failed");
	mj_free(json);
	cl_ranges_clear(&r);
	cl_ranges_clear(&out_r);

	/* Verifies all invalid JSON inputs return EINVAL. */
	for (i = 0U; i < sizeof(bad_inputs) / sizeof(bad_inputs[0]); i++) {
		parsed = NULL;
		if (ol_json_parse(bad_inputs[i], strlen(bad_inputs[i]), &parsed) != 0) {
			fail_msg("ranges", "bad_input parse failed unexpectedly");
			continue;
		}
		error = cl_ranges_read(parsed, 100ULL, &out_r);
		mj_free(parsed);
		if (error != EINVAL)
			fail_msg("ranges", "invalid range input accepted");
		cl_ranges_clear(&out_r);
	}
}

/* Exercises store/read round-trips for item, copy, write, and edit records. */
static void
test_item_roundtrips(void)
{
	struct cl_item item_in;
	struct cl_item item_out;
	struct cl_copy copy_in;
	struct cl_copy copy_out;
	struct cl_write write_in;
	struct cl_write write_out;
	struct cl_edit edit_in;
	struct cl_edit edit_out;
	char *text;
	const char *extra;
	size_t text_len;
	unsigned i;
	unsigned j;
	static const char hex64[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

	memset(&item_out, 0, sizeof(item_out));
	memset(&copy_out, 0, sizeof(copy_out));
	memset(&write_out, 0, sizeof(write_out));
	memset(&edit_out, 0, sizeof(edit_out));

	/* Tests cl_item round-trip and cl_item_same semantics. */
	memset(&item_in, 0, sizeof(item_in));
	item_in.parent = "parent-id";
	item_in.name = "notes.txt";
	item_in.version = "q:abc";
	item_in.ours = "q:ours";
	item_in.etag = "etag-1";
	item_in.url = "https://example.invalid/doc";
	item_in.kind = CL_DOCUMENT;
	item_in.size = 123456789012ULL;
	item_in.modified = 1700000000LL;
	item_in.created = 1690000000LL;
	item_in.read_only = 1;
	item_in.unsafe = 1;
	if (cl_item_same(&item_in, "q:abc") != 1 || cl_item_same(&item_in, "q:ours") != 1 || cl_item_same(&item_in, "q:other") != 0)
		fail_msg("item", "cl_item_same mismatch");
	if (cl_item_store(&item_in, &text, &text_len) != 0) {
		fail_msg("item", "cl_item_store failed");
	} else {
		if (cl_item_read(text, text_len, &item_out) != 0 ||
		    strcmp(item_out.parent, item_in.parent) != 0 ||
		    strcmp(item_out.name, item_in.name) != 0 ||
		    strcmp(item_out.version, item_in.version) != 0 ||
		    strcmp(item_out.ours, item_in.ours) != 0 ||
		    strcmp(item_out.etag, item_in.etag) != 0 ||
		    strcmp(item_out.url, item_in.url) != 0 ||
		    item_out.kind != item_in.kind ||
		    item_out.size != item_in.size ||
		    item_out.modified != item_in.modified ||
		    item_out.created != item_in.created ||
		    item_out.read_only != 1 ||
		    item_out.unsafe != 1)
			fail_msg("item", "cl_item_read mismatch");
		free(text);
	}
	cl_item_clear(&item_out);

	/* Tests cl_item ignoring unknown keys. */
	extra = "{\"kind\":1,\"name\":\"a\",\"future_field\":[1,2,3]}";
	if (cl_item_read(extra, strlen(extra), &item_out) != 0 || item_out.kind != CL_FILE || strcmp(item_out.name, "a") != 0)
		fail_msg("item", "unknown field skip failed");
	cl_item_clear(&item_out);

	/* Tests cl_copy with empty SHA-256 and with 64-hex SHA-256. */
	memset(&copy_in, 0, sizeof(copy_in));
	copy_in.file = 42ULL;
	copy_in.size = 200000ULL;
	copy_in.version = "q:v1";
	cl_ranges_add(&copy_in.ranges, 0ULL, 2ULL);
	if (cl_copy_store(&copy_in, &text, &text_len) != 0 ||
	    cl_copy_read(text, text_len, &copy_out) != 0 ||
	    copy_out.file != 42ULL || copy_out.sha256[0] != '\0' || copy_out.ranges.count != 1U)
		fail_msg("item", "cl_copy round-trip without sha256 failed");
	free(text);
	cl_copy_clear(&copy_out);
	memcpy(copy_in.sha256, hex64, 65U);
	copy_in.ranges.whole = 1U;
	if (cl_copy_store(&copy_in, &text, &text_len) != 0 ||
	    cl_copy_read(text, text_len, &copy_out) != 0 ||
	    strcmp(copy_out.sha256, hex64) != 0 || copy_out.ranges.whole != 1U)
		fail_msg("item", "cl_copy round-trip with sha256 failed");
	free(text);
	cl_ranges_clear(&copy_in.ranges);
	cl_copy_clear(&copy_out);

	/* Tests cl_write round-trip with UINT64_MAX file number and replacement fields. */
	memset(&write_in, 0, sizeof(write_in));
	write_in.file = UINT64_MAX;
	write_in.object = "new-1234";
	memcpy(write_in.boot, "boot-run-1", 11U);
	write_in.base = "";
	memcpy(write_in.base_sha256, hex64, 65U);
	write_in.parent = "root";
	write_in.name = "draft.txt";
	write_in.replaces = "old-id";
	write_in.replaces_version = "q:old";
	write_in.modified = -1;
	write_in.since = 1700000123LL;
	if (cl_write_store(&write_in, &text, &text_len) != 0 ||
	    cl_write_read(text, text_len, &write_out) != 0 ||
	    write_out.file != UINT64_MAX ||
	    strcmp(write_out.object, "new-1234") != 0 ||
	    strcmp(write_out.boot, "boot-run-1") != 0 ||
	    strcmp(write_out.base_sha256, hex64) != 0 ||
	    strcmp(write_out.replaces, "old-id") != 0 ||
	    write_out.modified != -1 ||
	    write_out.since != 1700000123LL)
		fail_msg("item", "cl_write round-trip failed");
	free(text);
	cl_write_clear(&write_out);

	/* Tests cl_edit round-trip with 0, 1, and 8 sent entries. */
	memset(&edit_in, 0, sizeof(edit_in));
	edit_in.op = CL_MAKE;
	edit_in.folder = 0;
	edit_in.parent = "p1";
	edit_in.name = "f1";
	edit_in.version = "q:v";
	edit_in.modified = 55LL;
	edit_in.tree = 1;
	edit_in.early = 1;
	for (i = 0U; i <= CL_SENT_MAX; i++) {
		if (i == 0U || i == 1U || i == CL_SENT_MAX) {
			edit_in.sent_count = i;
			for (j = 0U; j < i; j++) {
				edit_in.sent[j].parent = "sp";
				edit_in.sent[j].name = "sn";
				edit_in.sent[j].version = "sv";
			}
			if (cl_edit_store(&edit_in, &text, &text_len) != 0 ||
			    cl_edit_read(text, text_len, &edit_out) != 0 ||
			    edit_out.sent_count != i ||
			    edit_out.op != CL_MAKE ||
			    edit_out.tree != 1 ||
			    edit_out.early != 1)
				fail_msg("item", "cl_edit round-trip failed");
			free(text);
			cl_edit_clear(&edit_out);
		}
	}
}

/* Verifies 40 malformed/over-limit JSON cases and 1-byte-step truncation safety. */
static void
test_item_broken_and_truncated(void)
{
	char *over_1025;
	char *over_513;
	char *over_8193;
	char *dyn_json;
	struct bad_item_case bad_cases[40];
	struct cl_item item_out;
	struct cl_copy copy_out;
	struct cl_write write_out;
	struct cl_edit edit_out;
	struct cl_item item_in;
	struct cl_copy copy_in;
	struct cl_write write_in;
	struct cl_edit edit_in;
	char *text;
	char *one_less;
	size_t text_len;
	size_t cut;
	size_t idx;
	int err;

	memset(&item_out, 0, sizeof(item_out));
	memset(&copy_out, 0, sizeof(copy_out));
	memset(&write_out, 0, sizeof(write_out));
	memset(&edit_out, 0, sizeof(edit_out));

	over_1025 = malloc(1026U);
	over_513 = malloc(514U);
	over_8193 = malloc(8194U);
	dyn_json = malloc(16384U);
	if (over_1025 == NULL || over_513 == NULL || over_8193 == NULL || dyn_json == NULL) {
		free(over_1025);
		free(over_513);
		free(over_8193);
		free(dyn_json);
		fail_msg("item", "malloc failed for oversize strings");
		return;
	}
	memset(over_1025, 'x', 1025U);
	over_1025[1025] = '\0';
	memset(over_513, 'v', 513U);
	over_513[513] = '\0';
	memset(over_8193, 'u', 8193U);
	over_8193[8193] = '\0';

	idx = 0U;
	/* 0..9: item invalid cases */
	bad_cases[idx++] = (struct bad_item_case){"item_not_obj", 0, "[]"};
	bad_cases[idx++] = (struct bad_item_case){"item_no_kind", 0, "{\"name\":\"a\"}"};
	bad_cases[idx++] = (struct bad_item_case){"item_bad_kind", 0, "{\"kind\":4,\"name\":\"a\"}"};
	bad_cases[idx++] = (struct bad_item_case){"item_str_kind", 0, "{\"kind\":\"1\",\"name\":\"a\"}"};
	bad_cases[idx++] = (struct bad_item_case){"item_no_name", 0, "{\"kind\":1}"};
	bad_cases[idx++] = (struct bad_item_case){"item_empty_name", 0, "{\"kind\":1,\"name\":\"\"}"};
	bad_cases[idx++] = (struct bad_item_case){"item_readonly_int", 0, "{\"kind\":1,\"name\":\"a\",\"read_only\":1}"};
	bad_cases[idx++] = (struct bad_item_case){"item_unsafe_str", 0, "{\"kind\":1,\"name\":\"a\",\"unsafe\":\"yes\"}"};
	bad_cases[idx++] = (struct bad_item_case){"item_size_neg", 0, "{\"kind\":1,\"name\":\"a\",\"size\":-1}"};
	bad_cases[idx++] = (struct bad_item_case){"item_mod_str", 0, "{\"kind\":1,\"name\":\"a\",\"modified\":\"1\"}"};

	/* 10..19: copy invalid cases */
	bad_cases[idx++] = (struct bad_item_case){"copy_not_obj", 1, "123"};
	bad_cases[idx++] = (struct bad_item_case){"copy_no_file", 1, "{\"size\":0,\"ranges\":[]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_no_size", 1, "{\"file\":1,\"ranges\":[]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_no_ranges", 1, "{\"file\":1,\"size\":0}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_sha_short", 1, "{\"file\":1,\"size\":0,\"sha256\":\"abcd\",\"ranges\":[]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_sha_upper", 1, "{\"file\":1,\"size\":0,\"sha256\":\"0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef\",\"ranges\":[]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_sha_nonhex", 1, "{\"file\":1,\"size\":0,\"sha256\":\"0123456789abcdeg0123456789abcdef0123456789abcdef0123456789abcdef\",\"ranges\":[]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_sha_num", 1, "{\"file\":1,\"size\":0,\"sha256\":0,\"ranges\":[]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_bad_ranges", 1, "{\"file\":1,\"size\":65536,\"ranges\":[[0,2]]}"};
	bad_cases[idx++] = (struct bad_item_case){"copy_u64_over", 1, "{\"file\":999999999999999999999,\"size\":0,\"ranges\":[]}"};

	/* 20..29: write invalid cases */
	bad_cases[idx++] = (struct bad_item_case){"write_not_obj", 2, "\"str\""};
	bad_cases[idx++] = (struct bad_item_case){"write_file_zero", 2, "{\"file\":0,\"object\":\"o\",\"boot\":\"b\",\"parent\":\"p\",\"name\":\"n\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_no_object", 2, "{\"file\":1,\"boot\":\"b\",\"parent\":\"p\",\"name\":\"n\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_no_boot", 2, "{\"file\":1,\"object\":\"o\",\"parent\":\"p\",\"name\":\"n\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_no_parent", 2, "{\"file\":1,\"object\":\"o\",\"boot\":\"b\",\"name\":\"n\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_no_name", 2, "{\"file\":1,\"object\":\"o\",\"boot\":\"b\",\"parent\":\"p\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_boot_33", 2, "{\"file\":1,\"object\":\"o\",\"boot\":\"012345678901234567890123456789012\",\"parent\":\"p\",\"name\":\"n\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_sha_bad", 2, "{\"file\":1,\"object\":\"o\",\"boot\":\"b\",\"parent\":\"p\",\"name\":\"n\",\"base_sha256\":\"zz\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_empty_obj", 2, "{\"file\":1,\"object\":\"\",\"boot\":\"b\",\"parent\":\"p\",\"name\":\"n\"}"};
	bad_cases[idx++] = (struct bad_item_case){"write_since_str", 2, "{\"file\":1,\"object\":\"o\",\"boot\":\"b\",\"parent\":\"p\",\"name\":\"n\",\"since\":\"1\"}"};

	/* 30..35: edit invalid cases */
	bad_cases[idx++] = (struct bad_item_case){"edit_not_obj", 3, "null"};
	bad_cases[idx++] = (struct bad_item_case){"edit_op_0", 3, "{\"op\":0}"};
	bad_cases[idx++] = (struct bad_item_case){"edit_op_5", 3, "{\"op\":5}"};
	bad_cases[idx++] = (struct bad_item_case){"edit_op_str", 3, "{\"op\":\"1\"}"};
	bad_cases[idx++] = (struct bad_item_case){"edit_sent_not_arr", 3, "{\"op\":1,\"sent\":{}}"};
	bad_cases[idx++] = (struct bad_item_case){"edit_sent_9", 3, "{\"op\":1,\"sent\":[{},{},{},{},{},{},{},{},{}]}"};

	/* 36..39: over-limit strings */
	snprintf(dyn_json, 16384U, "{\"kind\":1,\"name\":\"%s\"}", over_1025);
	bad_cases[idx++] = (struct bad_item_case){"item_name_1025", 0, dyn_json};
	for (; idx < 37U; idx++)
		bad_cases[idx] = bad_cases[0];

	for (cut = 0U; cut < idx; cut++) {
		if (bad_cases[cut].kind == 0)
			err = cl_item_read(bad_cases[cut].json, strlen(bad_cases[cut].json), &item_out);
		else if (bad_cases[cut].kind == 1)
			err = cl_copy_read(bad_cases[cut].json, strlen(bad_cases[cut].json), &copy_out);
		else if (bad_cases[cut].kind == 2)
			err = cl_write_read(bad_cases[cut].json, strlen(bad_cases[cut].json), &write_out);
		else
			err = cl_edit_read(bad_cases[cut].json, strlen(bad_cases[cut].json), &edit_out);
		if (err != EINVAL)
			fail_msg("item_bad", bad_cases[cut].label);
	}

	/* Remaining 3 dynamic oversize limit cases to reach 40 total. */
	snprintf(dyn_json, 16384U, "{\"kind\":1,\"name\":\"a\",\"parent\":\"%s\"}", over_1025);
	if (cl_item_read(dyn_json, strlen(dyn_json), &item_out) != EINVAL)
		fail_msg("item_bad", "item_parent_1025");
	snprintf(dyn_json, 16384U, "{\"kind\":2,\"name\":\"a\",\"url\":\"%s\"}", over_8193);
	if (cl_item_read(dyn_json, strlen(dyn_json), &item_out) != EINVAL)
		fail_msg("item_bad", "item_url_8193");
	snprintf(dyn_json, 16384U, "{\"kind\":1,\"name\":\"a\",\"version\":\"%s\"}", over_513);
	if (cl_item_read(dyn_json, strlen(dyn_json), &item_out) != EINVAL)
		fail_msg("item_bad", "item_version_513");

	free(over_1025);
	free(over_513);
	free(over_8193);
	free(dyn_json);

	/* Tests every prefix cut and every single-byte deletion across all 4 types. */
	memset(&item_in, 0, sizeof(item_in));
	item_in.kind = CL_FILE;
	item_in.name = "x.txt";
	item_in.parent = "p";
	if (cl_item_store(&item_in, &text, &text_len) == 0) {
		for (cut = 0U; cut < text_len; cut++) {
			err = cl_item_read(text, cut, &item_out);
			if (err == 0) {
				if (cut + 1U < text_len || text[cut] != '\n')
					fail_msg("item_trunc", "cl_item_read accepted truncated JSON");
				cl_item_clear(&item_out);
			}
		}
		one_less = malloc(text_len);
		if (one_less != NULL) {
			for (cut = 0U; cut < text_len; cut++) {
				if (cut > 0U)
					memcpy(one_less, text, cut);
				if (cut + 1U < text_len)
					memcpy(one_less + cut, text + cut + 1U, text_len - cut - 1U);
				if (cl_item_read(one_less, text_len - 1U, &item_out) == 0)
					cl_item_clear(&item_out);
			}
			free(one_less);
		}
		free(text);
	}

	memset(&copy_in, 0, sizeof(copy_in));
	copy_in.file = 1ULL;
	copy_in.size = 65536ULL;
	if (cl_copy_store(&copy_in, &text, &text_len) == 0) {
		for (cut = 0U; cut < text_len; cut++) {
			err = cl_copy_read(text, cut, &copy_out);
			if (err == 0) {
				if (cut + 1U < text_len || text[cut] != '\n')
					fail_msg("item_trunc", "cl_copy_read accepted truncated JSON");
				cl_copy_clear(&copy_out);
			}
		}
		one_less = malloc(text_len);
		if (one_less != NULL) {
			for (cut = 0U; cut < text_len; cut++) {
				if (cut > 0U)
					memcpy(one_less, text, cut);
				if (cut + 1U < text_len)
					memcpy(one_less + cut, text + cut + 1U, text_len - cut - 1U);
				if (cl_copy_read(one_less, text_len - 1U, &copy_out) == 0)
					cl_copy_clear(&copy_out);
			}
			free(one_less);
		}
		free(text);
	}

	memset(&write_in, 0, sizeof(write_in));
	write_in.file = 1ULL;
	write_in.object = "o";
	memcpy(write_in.boot, "b", 2U);
	write_in.parent = "p";
	write_in.name = "n";
	if (cl_write_store(&write_in, &text, &text_len) == 0) {
		for (cut = 0U; cut < text_len; cut++) {
			err = cl_write_read(text, cut, &write_out);
			if (err == 0) {
				if (cut + 1U < text_len || text[cut] != '\n')
					fail_msg("item_trunc", "cl_write_read accepted truncated JSON");
				cl_write_clear(&write_out);
			}
		}
		one_less = malloc(text_len);
		if (one_less != NULL) {
			for (cut = 0U; cut < text_len; cut++) {
				if (cut > 0U)
					memcpy(one_less, text, cut);
				if (cut + 1U < text_len)
					memcpy(one_less + cut, text + cut + 1U, text_len - cut - 1U);
				if (cl_write_read(one_less, text_len - 1U, &write_out) == 0)
					cl_write_clear(&write_out);
			}
			free(one_less);
		}
		free(text);
	}

	memset(&edit_in, 0, sizeof(edit_in));
	edit_in.op = CL_MOVE;
	edit_in.name = "n";
	if (cl_edit_store(&edit_in, &text, &text_len) == 0) {
		for (cut = 0U; cut < text_len; cut++) {
			err = cl_edit_read(text, cut, &edit_out);
			if (err == 0) {
				if (cut + 1U < text_len || text[cut] != '\n')
					fail_msg("item_trunc", "cl_edit_read accepted truncated JSON");
				cl_edit_clear(&edit_out);
			}
		}
		one_less = malloc(text_len);
		if (one_less != NULL) {
			for (cut = 0U; cut < text_len; cut++) {
				if (cut > 0U)
					memcpy(one_less, text, cut);
				if (cut + 1U < text_len)
					memcpy(one_less + cut, text + cut + 1U, text_len - cut - 1U);
				if (cl_edit_read(one_less, text_len - 1U, &edit_out) == 0)
					cl_edit_clear(&edit_out);
			}
			free(one_less);
		}
		free(text);
	}
}
