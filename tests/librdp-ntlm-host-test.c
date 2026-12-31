/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for shared NTLMv2 primitives and CredSSP wire codecs:
 * RFC 1320 MD4, RFC 1321 MD5, RC4, MS-NLMP 4.2.4 NTLMv2 and GSS_WrapEx
 * vectors, SPNEGO wrapping, CredSSP v5/v6 binding hashes, TSRequest
 * encode/decode across all field combinations, TSCredentials roundtrips,
 * and rdp_credssp_pdu_len framing boundaries.
 */

#include "userland/desktop/librdp/rdp-internal.h"

#include "librdp-ntlm-fixed-data.h"

#include <crypto/crypto.h>
#include <crypto/evp.h>
#include <crypto/rand.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Captured server output and credentials for CredSSP server unit tests. */
struct srv_test_ctx {
	struct rdp_buf last_tx;
	uint8_t nt_hash[16];
	int auth_called;
	char dom[128];
	char usr[128];
	char pwd[128];
};

/* The account a lookup expects, with the shared server test state. */
struct dyn_lookup_ctx {
	struct srv_test_ctx base;
	char expected_user[128];
	char expected_domain[128];
	int check_domain;
};

/* Count of failed assertions recorded across all test groups. */
static unsigned failures;

/* Controlled RAND_bytes failure injection and freed-block secret scanner state. */
static int wrap_rand_fail;
static int wrap_free_watch;
static unsigned wrap_free_leaks;
static uint8_t watch_secrets[6][32];
static size_t watch_secret_lens[6];
static size_t watch_secret_count;

/*
 * Fixed values RAND_bytes hands out in turn, the draws counted so far, and the
 * draw that fails.  All are zero outside the fixed-byte tests.
 */
static const uint8_t *wrap_rand_bytes[2];
static int wrap_rand_calls;
static int wrap_rand_fail_at;

void __real_free(void *ptr);
void __wrap_free(void *ptr);
int __real_RAND_bytes(unsigned char *buf, int num);
int __wrap_RAND_bytes(unsigned char *buf, int num);

static void check_bytes(const char *label, const uint8_t *got, const uint8_t *want, size_t len);
static void check_cond(const char *label, int cond);
static int mem_contains(const uint8_t *hay, size_t hay_len, const uint8_t *needle, size_t needle_len);
static void watch_reset(void);
static void watch_add(const void *data, size_t len);
static const uint8_t *opaque_ptr(uint8_t *p);
static int scan_stack_for_secrets(void);
static int srv_capture_send(void *ctx, const struct rdp_buf *buf);
static int srv_test_lookup(void *ctx, const char *domain, const char *user, uint8_t out_hash[16]);
static void srv_test_auth(void *ctx, const char *domain, const char *user, const char *password);
static int all_zero(const void *buf, size_t len);
static void build_test_authenticate_ex(const uint8_t server_challenge[8], const char *password, const uint8_t exported_key[16], int key_exch, int bad_proof, int send_empty_sess, const uint8_t *neg_msg, size_t neg_len, const uint8_t *chal_msg, size_t chal_len, int with_mic, int corrupt_mic, struct rdp_buf *out);
static void build_test_authenticate(const uint8_t server_challenge[8], const char *password, const uint8_t exported_key[16], struct rdp_buf *out);
static void test_md4_rfc1320(void);
static void test_md5_rfc1321(void);
static void test_rc4_vector(void);
static void test_ms_nlmp_4_2_4(void);
static void test_spnego_and_binding(void);
static void test_ts_request_combinations(void);
static void test_ts_credentials_roundtrip(void);
static void test_pdu_len_boundaries(void);
static void test_stage4_pdu_max(void);
static void test_stage4_upper_utf16(void);
static void test_stage4_av_pairs(void);
static void test_stage4_server_nonce_and_wipe(void);
static void test_server_mic_and_key_exch(void);
static int dummy_srv_send(void *user, const uint8_t *data, size_t len);
static void test_server_wipe_and_rand_fail(void);
static void test_channel_binding(void);
static int dyn_test_lookup(void *ctx, const char *domain, const char *user, uint8_t out_hash[16]);
static void build_custom_challenge(uint32_t flags, const uint8_t srv_chal[8], const uint8_t *av_bytes, size_t av_len, struct rdp_buf *out);
static void test_nla_client_roundtrip(void);
static uint32_t fuzz_next(uint32_t *state);
static void test_nla_client_fuzz(void);
static int fixed_authenticate(const uint8_t *challenge_msg, size_t challenge_len, const char *password, const char *server_name, const uint8_t binding[16], struct rdp_buf *out, uint8_t key[16]);
static void test_fixed_authenticate(void);
static int is_fixed_message(const struct rdp_buf *out);
static void test_fixed_rand_failures(void);
static void test_fixed_certificates(void);

/*
 * Runs all NTLM and CredSSP wire unit tests.
 */
int
main(void)
{
	/* Exercises cryptographic primitives against published RFC vectors. */
	test_md4_rfc1320();
	test_md5_rfc1321();
	test_rc4_vector();

	/* Exercises NTLMv2 calculations and GSS_WrapEx sealing against MS-NLMP 4.2.4. */
	test_ms_nlmp_4_2_4();

	/* Exercises SPNEGO wrapping and CredSSP v5/v6 SHA-256 binding hashes. */
	test_spnego_and_binding();

	/* Exercises TSRequest, TSCredentials, and DER PDU length boundaries. */
	test_ts_request_combinations();
	test_ts_credentials_roundtrip();
	test_pdu_len_boundaries();

	/* Exercises PDU ceiling, Unicode uppercasing, AV pair bounds, and server CredSSP hardening. */
	test_stage4_pdu_max();
	test_stage4_upper_utf16();
	test_stage4_av_pairs();
	test_stage4_server_nonce_and_wipe();
	test_server_mic_and_key_exch();
	test_server_wipe_and_rand_fail();
	test_channel_binding();
	test_nla_client_roundtrip();
	test_nla_client_fuzz();

	/* Pins the client's NLA bytes against values computed apart from the library. */
	test_fixed_authenticate();
	test_fixed_rand_failures();
	test_fixed_certificates();

	/* Reports the failure count or success. */
	if (failures != 0U) {
		printf("librdp-ntlm: FAIL (%u)\n", failures);
		return 1;
	}

	/* Says that everything passed. */
	printf("librdp-ntlm-host-test: all tests passed\n");

	/* Succeeded: every vector and roundtrip matched. */
	return 0;
}

/* Compares two byte arrays and increments failures with a diagnostic on mismatch. */
static void
check_bytes(
	const char *label,
	const uint8_t *got,
	const uint8_t *want,
	size_t len)
{
	int diff;

	/* Reports a mismatch without printing any sensitive runtime credentials. */
	diff = memcmp(got, want, len);
	if (diff != 0) {
		fprintf(stderr, "librdp-ntlm: FAIL: %s (byte mismatch, len=%zu)\n", label, len);
		failures++;
	}
}

/* Logs the failing check name and increments the global counter. */
static void
check_cond(
	const char *label,
	int cond)
{
	/* Reports and counts a check that did not hold. */
	if (cond == 0) {
		fprintf(stderr, "librdp-ntlm: FAIL: %s\n", label);
		failures++;
	}
}

/* Returns 1 when needle appears anywhere inside hay. */
static int
mem_contains(
	const uint8_t *hay,
	size_t hay_len,
	const uint8_t *needle,
	size_t needle_len)
{
	size_t i;
	int diff;

	/* Rejects a needle that cannot fit. */
	if (needle_len == 0U || hay_len < needle_len)
		return 0;

	/* Looks for the needle at every position. */
	for (i = 0U; i <= hay_len - needle_len; i++) {
		/* Compares the window that starts here. */
		diff = memcmp(hay + i, needle, needle_len);
		if (diff == 0)
			return 1;
	}

	/* The needle is nowhere in the bytes. */
	return 0;
}

/* Clears the watched secret list for freed-block and stack scans. */
static void
watch_reset(void)
{
	wrap_free_watch = 0;
	wrap_free_leaks = 0U;
	watch_secret_count = 0U;
	OPENSSL_cleanse(watch_secrets, sizeof(watch_secrets));
	memset(watch_secret_lens, 0, sizeof(watch_secret_lens));
}

/* Registers a secret byte sequence to detect in freed heap blocks or stale stack. */
static void
watch_add(
	const void *data,
	size_t len)
{
	if (watch_secret_count >= 6U || len == 0U || len > sizeof(watch_secrets[0]))
		return;

	/* Keeps a copy of the secret. */
	memcpy(watch_secrets[watch_secret_count], data, len);
	watch_secret_lens[watch_secret_count] = len;
	watch_secret_count++;
}

/* Wraps free() to detect any registered secret left un-wiped in freed heap memory. */
void
__wrap_free(
	void *ptr)
{
	size_t usable;
	size_t i;
	int held;

	/* Searches the block for each watched secret while watching is on. */
	if (ptr != NULL && wrap_free_watch != 0) {
		usable = malloc_usable_size(ptr);
		for (i = 0U; i < watch_secret_count; i++) {
			/* Counts a secret still in the block. */
			held = mem_contains((const uint8_t *)ptr, usable,
					    watch_secrets[i], watch_secret_lens[i]);
			if (held != 0)
				wrap_free_leaks++;
		}
	}

	/* Frees the block. */
	__real_free(ptr);
}

/* Wraps RAND_bytes() so tests can fail a draw or hand out fixed values. */
int
__wrap_RAND_bytes(
	unsigned char *buf,
	int num)
{
	int draw;
	int drawn;

	/* Fails every draw while a test asks for it. */
	if (wrap_rand_fail != 0)
		return 0;

	/* Counts the draw and fails the one a test named. */
	wrap_rand_calls++;
	if (wrap_rand_calls == wrap_rand_fail_at)
		return 0;

	/* Hands out the fixed value of one of the first two draws when it is set. */
	draw = wrap_rand_calls - 1;
	if (draw < 2 && wrap_rand_bytes[draw] != NULL) {
		memcpy(buf, wrap_rand_bytes[draw], (size_t)num);
		return 1;
	}

	/* Draws from the real source. */
	drawn = __real_RAND_bytes(buf, num);
	return drawn;
}

/* Returns p unchanged; non-const parameter avoids uninitialized warnings on raw stack probes. */
static const uint8_t *
opaque_ptr(
	uint8_t *p)
{
	return p;
}

/* Inspects the caller's recently released stack area for unwiped secrets. */
static int
scan_stack_for_secrets(void)
{
	uint8_t probe[4096];
	const uint8_t *(*volatile get_ptr)(uint8_t *);
	const uint8_t *raw;
	size_t i;
	int found;
	int held;

	/* Reads the overlapping stack frame left by the immediately preceding call. */
	get_ptr = opaque_ptr;
	raw = get_ptr(probe);
	found = 0;
	for (i = 0U; i < watch_secret_count; i++) {
		/* Counts a secret still on the stack. */
		held = mem_contains(raw, sizeof(probe),
				    watch_secrets[i], watch_secret_lens[i]);
		if (held != 0)
			found++;
	}

	/* Reports how many secrets were found. */
	return found;
}

/* Verifies rdp_md4 against RFC 1320 test vectors. */
static void
test_md4_rfc1320(void)
{
	static const uint8_t exp_empty[16] = {
		0x31U, 0xD6U, 0xCFU, 0xE0U, 0xD1U, 0x6AU, 0xE9U, 0x31U,
		0xB7U, 0x3CU, 0x59U, 0xD7U, 0xE0U, 0xC0U, 0x89U, 0xC0U
	};
	static const uint8_t exp_a[16] = {
		0xBDU, 0xE5U, 0x2CU, 0xB3U, 0x1DU, 0xE3U, 0x3EU, 0x46U,
		0x24U, 0x5EU, 0x05U, 0xFBU, 0xDBU, 0xD6U, 0xFBU, 0x24U
	};
	static const uint8_t exp_abc[16] = {
		0xA4U, 0x48U, 0x01U, 0x7AU, 0xAFU, 0x21U, 0xD8U, 0x52U,
		0x5FU, 0xC1U, 0x0AU, 0xE8U, 0x7AU, 0xA6U, 0x72U, 0x9DU
	};
	static const uint8_t exp_msg[16] = {
		0xD9U, 0x13U, 0x0AU, 0x81U, 0x64U, 0x54U, 0x9FU, 0xE8U,
		0x18U, 0x87U, 0x48U, 0x06U, 0xE1U, 0xC7U, 0x01U, 0x4BU
	};
	uint8_t digest[16];

	/* Checks MD4(""), MD4("a"), MD4("abc"), and MD4("message digest"). */
	rdp_md4((const uint8_t *)"", 0U, digest);
	check_bytes("MD4 empty", digest, exp_empty, 16U);
	rdp_md4((const uint8_t *)"a", 1U, digest);
	check_bytes("MD4 a", digest, exp_a, 16U);
	rdp_md4((const uint8_t *)"abc", 3U, digest);
	check_bytes("MD4 abc", digest, exp_abc, 16U);
	rdp_md4((const uint8_t *)"message digest", 14U, digest);
	check_bytes("MD4 message digest", digest, exp_msg, 16U);
}

/* Verifies rdp_md5 against RFC 1321 test vectors, including multi-part input. */
static void
test_md5_rfc1321(void)
{
	static const uint8_t exp_empty[16] = {
		0xD4U, 0x1DU, 0x8CU, 0xD9U, 0x8FU, 0x00U, 0xB2U, 0x04U,
		0xE9U, 0x80U, 0x09U, 0x98U, 0xECU, 0xF8U, 0x42U, 0x7EU
	};
	static const uint8_t exp_a[16] = {
		0x0CU, 0xC1U, 0x75U, 0xB9U, 0xC0U, 0xF1U, 0xB6U, 0xA8U,
		0x31U, 0xC3U, 0x99U, 0xE2U, 0x69U, 0x77U, 0x26U, 0x61U
	};
	static const uint8_t exp_abc[16] = {
		0x90U, 0x01U, 0x50U, 0x98U, 0x3CU, 0xD2U, 0x4FU, 0xB0U,
		0xD6U, 0x96U, 0x3FU, 0x7DU, 0x28U, 0xE1U, 0x7FU, 0x72U
	};
	static const uint8_t exp_msg[16] = {
		0xF9U, 0x6BU, 0x69U, 0x7DU, 0x7CU, 0xB7U, 0x93U, 0x8DU,
		0x52U, 0x5AU, 0x2FU, 0x31U, 0xAAU, 0xF1U, 0x61U, 0xD0U
	};
	struct rdp_ntlm_part parts[3];
	uint8_t digest[16];

	/* Checks MD5(""), MD5("a"), MD5("abc"), and multi-part MD5("message digest"). */
	rdp_md5(NULL, 0U, digest);
	check_bytes("MD5 empty", digest, exp_empty, 16U);

	/* One part. */
	parts[0].data = (const uint8_t *)"a";
	parts[0].len = 1U;
	rdp_md5(parts, 1U, digest);
	check_bytes("MD5 a", digest, exp_a, 16U);

	/* The same text split into two parts. */
	parts[0].data = (const uint8_t *)"a";
	parts[0].len = 1U;
	parts[1].data = (const uint8_t *)"bc";
	parts[1].len = 2U;
	rdp_md5(parts, 2U, digest);
	check_bytes("MD5 abc split", digest, exp_abc, 16U);

	/* Three parts. */
	parts[0].data = (const uint8_t *)"message";
	parts[0].len = 7U;
	parts[1].data = (const uint8_t *)" ";
	parts[1].len = 1U;
	parts[2].data = (const uint8_t *)"digest";
	parts[2].len = 6U;
	rdp_md5(parts, 3U, digest);
	check_bytes("MD5 message digest 3-part", digest, exp_msg, 16U);
}

/* Verifies RC4 key scheduling and stream encryption/decryption against the standard vector. */
static void
test_rc4_vector(void)
{
	static const uint8_t key[3] = { 'K', 'e', 'y' };
	static const uint8_t plain[9] = { 'P', 'l', 'a', 'i', 'n', 't', 'e', 'x', 't' };
	static const uint8_t exp_ct[9] = {
		0xBBU, 0xF3U, 0x16U, 0xE8U, 0xD9U, 0x40U, 0xAFU, 0x0AU, 0xD3U
	};
	struct rdp_rc4 rc4;
	uint8_t out[9];
	uint8_t back[9];

	/* Encrypts "Plaintext" under "Key" and verifies the expected keystream output. */
	rdp_rc4_init(&rc4, key, sizeof(key));
	rdp_rc4_crypt(&rc4, plain, out, sizeof(plain));
	check_bytes("RC4 Key/Plaintext", out, exp_ct, sizeof(exp_ct));

	/* Decrypts back to "Plaintext" and wipes the state. */
	rdp_rc4_init(&rc4, key, sizeof(key));
	rdp_rc4_crypt(&rc4, out, back, sizeof(out));
	check_bytes("RC4 roundtrip", back, plain, sizeof(plain));
	rdp_rc4_wipe(&rc4);
}

/* Verifies NTLMv2 derivation, responses, keys, and GSS_WrapEx sealing against MS-NLMP 4.2.4. */
static void
test_ms_nlmp_4_2_4(void)
{
	static const uint8_t srv_chal[8] = {
		0x01U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU
	};
	static const uint8_t cli_chal[8] = {
		0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU
	};
	static const uint8_t rand_sess_key[16] = {
		0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U,
		0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U
	};
	/* temp from MS-NLMP 4.2.4.1.3 (time=0, client_challenge=0xaa*8, AV pairs Domain/Server/EOL, 4 zero bytes). */
	static const uint8_t temp[68] = {
		0x01U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x02U, 0x00U, 0x0CU, 0x00U,
		0x44U, 0x00U, 0x6FU, 0x00U, 0x6DU, 0x00U, 0x61U, 0x00U, 0x69U, 0x00U, 0x6EU, 0x00U,
		0x01U, 0x00U, 0x0CU, 0x00U,
		0x53U, 0x00U, 0x65U, 0x00U, 0x72U, 0x00U, 0x76U, 0x00U, 0x65U, 0x00U, 0x72U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t user_u16[8] = {
		'U', 0x00U, 's', 0x00U, 'e', 0x00U, 'r', 0x00U
	};
	static const uint8_t domain_u16[12] = {
		'D', 0x00U, 'o', 0x00U, 'm', 0x00U, 'a', 0x00U, 'i', 0x00U, 'n', 0x00U
	};
	static const uint8_t plain_u16[18] = {
		'P', 0x00U, 'l', 0x00U, 'a', 0x00U, 'i', 0x00U, 'n', 0x00U,
		't', 0x00U, 'e', 0x00U, 'x', 0x00U, 't', 0x00U
	};
	static const uint8_t exp_ntowf[16] = {
		0x0CU, 0x86U, 0x8AU, 0x40U, 0x3BU, 0xFDU, 0x7AU, 0x93U,
		0xA3U, 0x00U, 0x1EU, 0xF2U, 0x2EU, 0xF0U, 0x2EU, 0x3FU
	};
	static const uint8_t exp_ntproof[16] = {
		0x68U, 0xCDU, 0x0AU, 0xB8U, 0x51U, 0xE5U, 0x1CU, 0x96U,
		0xAAU, 0xBCU, 0x92U, 0x7BU, 0xEBU, 0xEFU, 0x6AU, 0x1CU
	};
	static const uint8_t exp_base_key[16] = {
		0x8DU, 0xE4U, 0x0CU, 0xCAU, 0xDBU, 0xC1U, 0x4AU, 0x82U,
		0xF1U, 0x5CU, 0xB0U, 0xADU, 0x0DU, 0xE9U, 0x5CU, 0xA3U
	};
	static const uint8_t exp_lmv2[16] = {
		0x86U, 0xC3U, 0x50U, 0x97U, 0xACU, 0x9CU, 0xECU, 0x10U,
		0x25U, 0x54U, 0x76U, 0x4AU, 0x57U, 0xCCU, 0xCCU, 0x19U
	};
	static const uint8_t exp_enc_sess[16] = {
		0xC5U, 0xDAU, 0xD2U, 0x54U, 0x4FU, 0xC9U, 0x79U, 0x90U,
		0x94U, 0xCEU, 0x1CU, 0xE9U, 0x0BU, 0xC9U, 0xD0U, 0x3EU
	};
	static const uint8_t exp_sign_key[16] = {
		0x47U, 0x88U, 0xDCU, 0x86U, 0x1BU, 0x47U, 0x82U, 0xF3U,
		0x5DU, 0x43U, 0xFDU, 0x98U, 0xFEU, 0x1AU, 0x2DU, 0x39U
	};
	static const uint8_t exp_seal_key[16] = {
		0x59U, 0xF6U, 0x00U, 0x97U, 0x3CU, 0xC4U, 0x96U, 0x0AU,
		0x25U, 0x48U, 0x0AU, 0x7CU, 0x19U, 0x6EU, 0x4CU, 0x58U
	};
	static const uint8_t exp_ct[18] = {
		0x54U, 0xE5U, 0x01U, 0x65U, 0xBFU, 0x19U, 0x36U, 0xDCU,
		0x99U, 0x60U, 0x20U, 0xC1U, 0x81U, 0x1BU, 0x0FU, 0x06U,
		0xFBU, 0x5FU
	};
	static const uint8_t exp_sig[16] = {
		0x01U, 0x00U, 0x00U, 0x00U, 0x7FU, 0xB3U, 0x8EU, 0xC5U,
		0xC5U, 0x5DU, 0x49U, 0x76U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t exp_s_sign_key[16] = {
		0xD0U, 0x4DU, 0x6FU, 0x10U, 0x74U, 0x10U, 0x41U, 0xD1U,
		0xD2U, 0x46U, 0xD6U, 0x41U, 0x88U, 0xD7U, 0xA8U, 0xADU
	};
	static const uint8_t exp_s_seal_key[16] = {
		0x93U, 0x55U, 0xF3U, 0xA9U, 0x57U, 0xC1U, 0x58U, 0x3DU,
		0x25U, 0xC4U, 0xC2U, 0xF1U, 0x1EU, 0x40U, 0x39U, 0x0EU
	};
	static const uint8_t exp_s_sealed[34] = {
		0x01U, 0x00U, 0x00U, 0x00U, 0xB2U, 0x98U, 0xB8U, 0x47U,
		0xCEU, 0x7CU, 0x58U, 0x07U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x16U, 0x08U, 0x71U, 0xB7U, 0x30U, 0xBAU, 0x74U, 0xE9U,
		0x46U, 0xC4U, 0x53U, 0xD7U, 0x46U, 0x5BU, 0x54U, 0x27U,
		0x8DU, 0xD0U
	};
	static const uint8_t bad_secbuf[8] = {
		0x10U, 0x00U, 0x10U, 0x00U, 0xFFU, 0xFFU, 0xFFU, 0xFFU
	};
	uint8_t nt_hash[16];
	uint8_t ntowf[16];
	uint8_t ntproof[16];
	uint8_t base_key[16];
	uint8_t lmv2[16];
	uint8_t enc_sess[16];
	uint8_t sign_key[16];
	uint8_t seal_key[16];
	struct rdp_ntlm_part parts[2];
	struct rdp_rc4 rc4;
	struct rdp_ntlm_seal tx;
	struct rdp_ntlm_seal rx;
	struct rdp_buf sealed;
	struct rdp_buf unsealed;
	const uint8_t *sec_ptr;
	size_t sec_len;
	int error;

	/* Computes NT hash and NTOWFv2. */
	rdp_ntlm_nt_hash("Password", nt_hash);
	rdp_ntlm_ntowf_v2(nt_hash, user_u16, sizeof(user_u16),
			  domain_u16, sizeof(domain_u16), ntowf);
	check_bytes("NLMP 4.2.4 NTOWFv2", ntowf, exp_ntowf, 16U);

	/* Computes NTProofStr = HMAC-MD5(NTOWFv2, ServerChallenge || temp). */
	parts[0].data = srv_chal;
	parts[0].len = sizeof(srv_chal);
	parts[1].data = temp;
	parts[1].len = sizeof(temp);
	rdp_hmac_md5(ntowf, sizeof(ntowf), parts, 2U, ntproof);
	check_bytes("NLMP 4.2.4 NTProofStr", ntproof, exp_ntproof, 16U);

	/* Computes SessionBaseKey = HMAC-MD5(NTOWFv2, NTProofStr). */
	parts[0].data = ntproof;
	parts[0].len = sizeof(ntproof);
	rdp_hmac_md5(ntowf, sizeof(ntowf), parts, 1U, base_key);
	check_bytes("NLMP 4.2.4 SessionBaseKey", base_key, exp_base_key, 16U);

	/* Computes LMv2[0..15] = HMAC-MD5(NTOWFv2, ServerChallenge || ClientChallenge). */
	parts[0].data = srv_chal;
	parts[0].len = sizeof(srv_chal);
	parts[1].data = cli_chal;
	parts[1].len = sizeof(cli_chal);
	rdp_hmac_md5(ntowf, sizeof(ntowf), parts, 2U, lmv2);
	check_bytes("NLMP 4.2.4 LMv2", lmv2, exp_lmv2, 16U);

	/* Computes EncryptedRandomSessionKey = RC4(SessionBaseKey, RandomSessionKey). */
	rdp_rc4_init(&rc4, base_key, sizeof(base_key));
	rdp_rc4_crypt(&rc4, rand_sess_key, enc_sess, sizeof(rand_sess_key));
	rdp_rc4_wipe(&rc4);
	check_bytes("NLMP 4.2.4 EncryptedRandomSessionKey", enc_sess, exp_enc_sess, 16U);

	/* Derives client-to-server signing and sealing keys from RandomSessionKey. */
	rdp_ntlm_derive_keys(rand_sess_key, RDP_NTLM_CLIENT_TO_SERVER, sign_key, seal_key);
	check_bytes("NLMP 4.2.4 client sign key", sign_key, exp_sign_key, 16U);
	check_bytes("NLMP 4.2.4 client seal key", seal_key, exp_seal_key, 16U);

	/* Seals UTF-16LE "Plaintext" and verifies both signature and ciphertext. */
	rdp_buf_init(&sealed);
	rdp_buf_init(&unsealed);
	rdp_ntlm_seal_init(&tx, rand_sess_key, RDP_NTLM_CLIENT_TO_SERVER);
	rdp_ntlm_seal_init(&rx, rand_sess_key, RDP_NTLM_CLIENT_TO_SERVER);
	error = rdp_ntlm_seal_message(&tx, plain_u16, sizeof(plain_u16), &sealed);
	check_cond("NLMP 4.2.4 seal ok", error == RDP_OK && sealed.len == 34U);
	if (error == RDP_OK && sealed.len == 34U) {
		check_bytes("NLMP 4.2.4 signature", sealed.data, exp_sig, 16U);
		check_bytes("NLMP 4.2.4 ciphertext", sealed.data + 16U, exp_ct, 18U);
	}

	/* Unseals the message on the receiving peer and confirms sequence advancement. */
	error = rdp_ntlm_unseal_message(&rx, sealed.data, sealed.len, &unsealed);
	check_cond("NLMP 4.2.4 unseal ok", error == RDP_OK && unsealed.len == sizeof(plain_u16));
	if (error == RDP_OK && unsealed.len == sizeof(plain_u16))
		check_bytes("NLMP 4.2.4 unsealed plaintext", unsealed.data, plain_u16, sizeof(plain_u16));

	/* Seals and unseals a second message at sequence number 1, then checks tamper detection. */
	error = rdp_ntlm_seal_message(&tx, (const uint8_t *)"second", 6U, &sealed);
	check_cond("NLMP seq 1 seal ok", error == RDP_OK && tx.seq == 2U);
	error = rdp_ntlm_unseal_message(&rx, sealed.data, sealed.len, &unsealed);
	check_cond("NLMP seq 1 unseal ok", error == RDP_OK && unsealed.len == 6U &&
		   memcmp(unsealed.data, "second", 6U) == 0);

	/* Corrupting a ciphertext byte must fail authentication. */
	error = rdp_ntlm_seal_message(&tx, (const uint8_t *)"third", 5U, &sealed);
	check_cond("NLMP seq 2 seal ok", error == RDP_OK);
	sealed.data[16] ^= 0x01U;
	error = rdp_ntlm_unseal_message(&rx, sealed.data, sealed.len, &unsealed);
	check_cond("NLMP tampered message rejected", error == RDP_ERR_AUTH);

	/* Derives server-to-client signing and sealing keys and checks sealed output at seq 0. */
	rdp_ntlm_derive_keys(rand_sess_key, RDP_NTLM_SERVER_TO_CLIENT, sign_key, seal_key);
	check_bytes("NLMP server sign key", sign_key, exp_s_sign_key, 16U);
	check_bytes("NLMP server seal key", seal_key, exp_s_seal_key, 16U);
	rdp_ntlm_seal_init(&tx, rand_sess_key, RDP_NTLM_SERVER_TO_CLIENT);
	rdp_ntlm_seal_init(&rx, rand_sess_key, RDP_NTLM_SERVER_TO_CLIENT);
	error = rdp_ntlm_seal_message(&tx, plain_u16, sizeof(plain_u16), &sealed);
	check_cond("NLMP server seal ok", error == RDP_OK && sealed.len == sizeof(exp_s_sealed));
	if (error == RDP_OK && sealed.len == sizeof(exp_s_sealed))
		check_bytes("NLMP server sealed seq 0", sealed.data, exp_s_sealed, sizeof(exp_s_sealed));

	/* Unseals it on the other side and compares the plaintext. */
	error = rdp_ntlm_unseal_message(&rx, sealed.data, sealed.len, &unsealed);
	check_cond("NLMP server unseal ok", error == RDP_OK && unsealed.len == sizeof(plain_u16));
	if (error == RDP_OK && unsealed.len == sizeof(plain_u16))
		check_bytes("NLMP server unsealed plaintext", unsealed.data, plain_u16, sizeof(plain_u16));

	/* Checks security buffer bounds and overflow guards. */
	error = rdp_ntlm_read_secbuf(bad_secbuf, sizeof(bad_secbuf), 0U, &sec_ptr, &sec_len);
	check_cond("secbuf offset overflow rejected", error == RDP_ERR_PROTO);
	error = rdp_ntlm_read_secbuf(bad_secbuf, sizeof(bad_secbuf), 4U, &sec_ptr, &sec_len);
	check_cond("secbuf short header rejected", error == RDP_ERR_PROTO);

	/* Cleans up temporary buffers and seal contexts. */
	rdp_ntlm_seal_wipe(&tx);
	rdp_ntlm_seal_wipe(&rx);
	rdp_buf_wipe(&sealed);
	rdp_buf_wipe(&unsealed);
}

/* Verifies SPNEGO wrapping/unwrapping and CredSSP binding hashes against EVP_sha256. */
static void
test_spnego_and_binding(void)
{
	static const uint8_t raw_ntlm[16] = {
		'N', 'T', 'L', 'M', 'S', 'S', 'P', 0x00U,
		0x02U, 0x00U, 0x00U, 0x00U, 0x11U, 0x22U, 0x33U, 0x44U
	};
	static const uint8_t nonce[32] = {
		0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U,
		0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU,
		0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U, 0x16U, 0x17U,
		0x18U, 0x19U, 0x1AU, 0x1BU, 0x1CU, 0x1DU, 0x1EU, 0x1FU
	};
	static const uint8_t pubkey[12] = {
		0x30U, 0x0AU, 0x02U, 0x03U, 0x01U, 0x00U, 0x01U,
		0x02U, 0x03U, 0xAAU, 0xBBU, 0xCCU
	};
	static const char cs_magic[] = "CredSSP Client-To-Server Binding Hash";
	static const char sc_magic[] = "CredSSP Server-To-Client Binding Hash";
	static const uint8_t fixed_cs_hash[32] = {
		0x53U, 0xD6U, 0xC9U, 0xD3U, 0xF4U, 0x67U, 0x01U, 0xC9U,
		0x7FU, 0xB7U, 0x50U, 0xEFU, 0x20U, 0x6DU, 0x50U, 0x30U,
		0x8BU, 0xB7U, 0x1BU, 0x41U, 0xF5U, 0xEAU, 0x56U, 0xE7U,
		0xB2U, 0x07U, 0x8EU, 0xDDU, 0xBBU, 0x75U, 0xEAU, 0x8BU
	};
	static const uint8_t fixed_sc_hash[32] = {
		0xB7U, 0xA6U, 0x3FU, 0x3AU, 0x98U, 0xE7U, 0xAAU, 0x37U,
		0x9EU, 0x05U, 0x16U, 0x15U, 0x96U, 0xD9U, 0x02U, 0x12U,
		0xBFU, 0xACU, 0x06U, 0xC1U, 0x1CU, 0x84U, 0x2EU, 0xC4U,
		0x7DU, 0x59U, 0x1AU, 0xBAU, 0x84U, 0x20U, 0xC9U, 0x60U
	};
	struct rdp_buf wrapped;
	const uint8_t *unwrapped;
	size_t unwrapped_len;
	uint8_t got[32];
	uint8_t expected[32];
	uint8_t concat[38 + 32 + 12];
	unsigned int dlen;
	const EVP_MD *md;
	int error;

	/* Checks raw NTLMSSP passthrough and SPNEGO challenge wrap/unwrap roundtrip. */
	rdp_buf_init(&wrapped);
	error = rdp_spnego_unwrap_ntlm(raw_ntlm, sizeof(raw_ntlm), &unwrapped, &unwrapped_len);
	check_cond("SPNEGO raw NTLM passthrough", error == RDP_OK && unwrapped_len == sizeof(raw_ntlm) &&
		   memcmp(unwrapped, raw_ntlm, sizeof(raw_ntlm)) == 0);
	error = rdp_spnego_wrap_challenge(&wrapped, raw_ntlm, sizeof(raw_ntlm));
	check_cond("SPNEGO wrap challenge", error == RDP_OK && wrapped.len > sizeof(raw_ntlm));
	error = rdp_spnego_unwrap_ntlm(wrapped.data, wrapped.len, &unwrapped, &unwrapped_len);
	check_cond("SPNEGO unwrap challenge", error == RDP_OK && unwrapped_len == sizeof(raw_ntlm) &&
		   memcmp(unwrapped, raw_ntlm, sizeof(raw_ntlm)) == 0);
	rdp_buf_free(&wrapped);

	/* Verifies client-to-server binding hash includes the NUL terminator of magic. */
	memcpy(concat, cs_magic, sizeof(cs_magic));
	memcpy(concat + sizeof(cs_magic), nonce, sizeof(nonce));
	memcpy(concat + sizeof(cs_magic) + sizeof(nonce), pubkey, sizeof(pubkey));
	dlen = 0U;
	md = EVP_sha256();
	check_cond("EVP_Digest cs", EVP_Digest(concat, sizeof(concat), expected, &dlen, md, NULL) == 1 && dlen == 32U);
	error = rdp_credssp_binding(0, nonce, pubkey, sizeof(pubkey), got);
	check_cond("rdp_credssp_binding cs ok", error == RDP_OK);
	check_bytes("rdp_credssp_binding cs hash", got, expected, 32U);
	check_bytes("rdp_credssp_binding cs fixed", got, fixed_cs_hash, 32U);

	/* Verifies server-to-client binding hash includes the NUL terminator of magic. */
	memcpy(concat, sc_magic, sizeof(sc_magic));
	dlen = 0U;
	check_cond("EVP_Digest sc", EVP_Digest(concat, sizeof(concat), expected, &dlen, md, NULL) == 1 && dlen == 32U);
	error = rdp_credssp_binding(1, nonce, pubkey, sizeof(pubkey), got);
	check_cond("rdp_credssp_binding sc ok", error == RDP_OK);
	check_bytes("rdp_credssp_binding sc hash", got, expected, 32U);
	check_bytes("rdp_credssp_binding sc fixed", got, fixed_sc_hash, 32U);
}

/* Verifies TSRequest encode/decode across every combination of optional fields. */
static void
test_ts_request_combinations(void)
{
	static const uint8_t nego[10] = { 'N', 'T', 'L', 'M', 'S', 'S', 'P', 0x00U, 0x01U, 0x00U };
	static const uint8_t auth[6] = { 0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U, 0xA6U };
	static const uint8_t pka[8] = { 0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x60U, 0x70U, 0x80U };
	static const uint8_t nonce[32] = {
		0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU,
		0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU, 0x5AU,
		0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U,
		0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U, 0xA5U
	};
	/* TSRequest with signed 4-byte errorCode 0xC000006D. */
	static const uint8_t signed_err_pdu[] = {
		0x30U, 0x0DU,
		0xA0U, 0x03U, 0x02U, 0x01U, 0x06U,
		0xA4U, 0x06U, 0x02U, 0x04U, 0xC0U, 0x00U, 0x00U, 0x6DU
	};
	/* TSRequest with truncated 31-byte clientNonce (must fail). */
	static const uint8_t bad_nonce_pdu[] = {
		0x30U, 0x09U,
		0xA0U, 0x03U, 0x02U, 0x01U, 0x06U,
		0xA5U, 0x02U, 0x04U, 0x00U
	};
	struct rdp_ts_request in;
	struct rdp_ts_request out;
	struct rdp_buf buf;
	unsigned mask;
	int error;

	/* Tests all 32 presence/absence combinations of the 5 optional TSRequest fields. */
	rdp_buf_init(&buf);
	for (mask = 0U; mask < 32U; mask++) {
		memset(&in, 0, sizeof(in));
		in.version = RDP_CREDSSP_VERSION;
		if ((mask & 1U) != 0U) {
			in.nego_token = nego;
			in.nego_token_len = sizeof(nego);
		}

		/* Adds the authInfo for bit 1. */
		if ((mask & 2U) != 0U) {
			in.auth_info = auth;
			in.auth_info_len = sizeof(auth);
		}

		/* Adds the pubKeyAuth for bit 2. */
		if ((mask & 4U) != 0U) {
			in.pub_key_auth = pka;
			in.pub_key_auth_len = sizeof(pka);
		}

		/* Adds the errorCode for bit 3. */
		if ((mask & 8U) != 0U) {
			in.error_code = 0xC000006DU;
			in.has_error_code = 1;
		}

		/* Adds the clientNonce for bit 4. */
		if ((mask & 16U) != 0U)
			in.client_nonce = nonce;

		/* Encodes and decodes the request. */
		rdp_buf_clear(&buf);
		error = rdp_ts_request_encode(&in, &buf);
		check_cond("TSRequest encode", error == RDP_OK);
		error = rdp_ts_request_decode(buf.data, buf.len, &out);
		check_cond("TSRequest decode", error == RDP_OK);
		check_cond("TSRequest version", out.version == RDP_CREDSSP_VERSION);

		/* The nego token comes back exactly when it was sent. */
		if ((mask & 1U) != 0U) {
			check_cond("TSRequest nego present", out.nego_token != NULL && out.nego_token_len == sizeof(nego) &&
				   memcmp(out.nego_token, nego, sizeof(nego)) == 0);
		} else {
			check_cond("TSRequest nego absent", out.nego_token == NULL && out.nego_token_len == 0U);
		}

		/* The same for authInfo. */
		if ((mask & 2U) != 0U) {
			check_cond("TSRequest authInfo present", out.auth_info != NULL && out.auth_info_len == sizeof(auth) &&
				   memcmp(out.auth_info, auth, sizeof(auth)) == 0);
		} else {
			check_cond("TSRequest authInfo absent", out.auth_info == NULL && out.auth_info_len == 0U);
		}

		/* The same for pubKeyAuth. */
		if ((mask & 4U) != 0U) {
			check_cond("TSRequest pubKeyAuth present", out.pub_key_auth != NULL && out.pub_key_auth_len == sizeof(pka) &&
				   memcmp(out.pub_key_auth, pka, sizeof(pka)) == 0);
		} else {
			check_cond("TSRequest pubKeyAuth absent", out.pub_key_auth == NULL && out.pub_key_auth_len == 0U);
		}

		/* The same for errorCode. */
		if ((mask & 8U) != 0U) {
			check_cond("TSRequest errorCode present", out.has_error_code == 1 && out.error_code == 0xC000006DU);
		} else {
			check_cond("TSRequest errorCode absent", out.has_error_code == 0 && out.error_code == 0U);
		}

		/* The same for clientNonce. */
		if ((mask & 16U) != 0U) {
			check_cond("TSRequest clientNonce present", out.client_nonce != NULL &&
				   memcmp(out.client_nonce, nonce, 32U) == 0);
		} else {
			check_cond("TSRequest clientNonce absent", out.client_nonce == NULL);
		}
	}

	/* Releases the buffer. */
	rdp_buf_free(&buf);

	/* Verifies signed 4-byte NTSTATUS errorCode decodes identically and short clientNonce fails. */
	error = rdp_ts_request_decode(signed_err_pdu, sizeof(signed_err_pdu), &out);
	check_cond("TSRequest signed errorCode", error == RDP_OK && out.has_error_code == 1 && out.error_code == 0xC000006DU);
	error = rdp_ts_request_decode(bad_nonce_pdu, sizeof(bad_nonce_pdu), &out);
	check_cond("TSRequest bad nonce length rejected", error == RDP_ERR_PROTO);
}

/* Verifies TSCredentials encode/decode with empty domain and Japanese/non-BMP password. */
static void
test_ts_credentials_roundtrip(void)
{
	/* Japanese text plus U+20BB7 (surrogate pair in UTF-16LE). */
	static const char jp_pass[] = "\xe3\x83\x91\xe3\x82\xb9\xe3\x83\xaf\xe3\x83\xbc\xe3\x83\x89\xf0\xa0\xae\xb7";
	static const char jp_user[] = "\xe5\xb1\xb1\xe7\x94\xb0";
	struct rdp_buf buf;
	char dom[128];
	char usr[128];
	char pwd[128];
	int error;

	/* Roundtrips empty domain with Japanese user and password. */
	rdp_buf_init(&buf);
	error = rdp_ts_credentials_encode("", jp_user, jp_pass, &buf);
	check_cond("TSCredentials encode empty domain + JP", error == RDP_OK);
	error = rdp_ts_credentials_decode(buf.data, buf.len, dom, sizeof(dom), usr, sizeof(usr), pwd, sizeof(pwd));
	check_cond("TSCredentials decode empty domain + JP", error == RDP_OK &&
		   strcmp(dom, "") == 0 && strcmp(usr, jp_user) == 0 && strcmp(pwd, jp_pass) == 0);

	/* Roundtrips explicit domain, ASCII user, and empty password. */
	rdp_buf_clear(&buf);
	error = rdp_ts_credentials_encode("CORP", "alice", "", &buf);
	check_cond("TSCredentials encode CORP/alice", error == RDP_OK);
	error = rdp_ts_credentials_decode(buf.data, buf.len, dom, sizeof(dom), usr, sizeof(usr), pwd, sizeof(pwd));
	check_cond("TSCredentials decode CORP/alice", error == RDP_OK &&
		   strcmp(dom, "CORP") == 0 && strcmp(usr, "alice") == 0 && strcmp(pwd, "") == 0);

	/* Rejects malformed UTF-8 in password. */
	rdp_buf_clear(&buf);
	error = rdp_ts_credentials_encode("", "alice", "bad\xff", &buf);
	check_cond("TSCredentials invalid UTF-8 rejected", error == RDP_ERR_INVAL);
	rdp_buf_wipe(&buf);
}

/* Verifies rdp_credssp_pdu_len across short, long, incomplete, and malformed DER lengths. */
static void
test_pdu_len_boundaries(void)
{
	static const uint8_t empty_seq[2] = { 0x30U, 0x00U };
	static const uint8_t bad_tag[2] = { 0x31U, 0x00U };
	static const uint8_t indef[2] = { 0x30U, 0x80U };
	static const uint8_t len4[6] = { 0x30U, 0x84U, 0x00U, 0x00U, 0x00U, 0x01U };
	uint8_t *big;
	size_t pdu_len;
	int rc;

	/* Checks empty, truncated, bad-tag, indefinite-length, and 4-byte length headers. */
	pdu_len = 0U;
	rc = rdp_credssp_pdu_len(empty_seq, 0U, &pdu_len);
	check_cond("pdu_len 0 bytes incomplete", rc == 0);
	rc = rdp_credssp_pdu_len(empty_seq, 1U, &pdu_len);
	check_cond("pdu_len 1 byte incomplete", rc == 0);
	rc = rdp_credssp_pdu_len(empty_seq, 2U, &pdu_len);
	check_cond("pdu_len empty SEQ complete", rc == 1 && pdu_len == 2U);
	rc = rdp_credssp_pdu_len(bad_tag, 2U, &pdu_len);
	check_cond("pdu_len non-SEQ rejected", rc < 0);
	rc = rdp_credssp_pdu_len(indef, 2U, &pdu_len);
	check_cond("pdu_len indefinite rejected", rc < 0);
	rc = rdp_credssp_pdu_len(len4, sizeof(len4), &pdu_len);
	check_cond("pdu_len 4-byte length rejected", rc < 0);

	/* Checks short-form (127), 1-byte long-form (128), and exact 64 KiB boundary. */
	big = (uint8_t *)calloc(1U, RDP_CREDSSP_PDU_MAX);
	check_cond("pdu_len alloc", big != NULL);
	if (big == NULL)
		return;

	/* A short-form length of 127. */
	big[0] = 0x30U;
	big[1] = 0x7FU;
	check_cond("pdu_len 127 short incomplete", rdp_credssp_pdu_len(big, 128U, &pdu_len) == 0);
	check_cond("pdu_len 127 short complete", rdp_credssp_pdu_len(big, 129U, &pdu_len) == 1 && pdu_len == 129U);

	/* A one-byte long-form length of 128. */
	big[0] = 0x30U;
	big[1] = 0x81U;
	big[2] = 0x80U;
	check_cond("pdu_len 1-byte long hdr incomplete", rdp_credssp_pdu_len(big, 2U, &pdu_len) == 0);
	check_cond("pdu_len 1-byte long body incomplete", rdp_credssp_pdu_len(big, 130U, &pdu_len) == 0);
	check_cond("pdu_len 1-byte long complete", rdp_credssp_pdu_len(big, 131U, &pdu_len) == 1 && pdu_len == 131U);

	/* A two-byte length at the 64 KiB ceiling. */
	big[0] = 0x30U;
	big[1] = 0x82U;
	big[2] = 0xFFU;
	big[3] = 0xFCU;
	check_cond("pdu_len 64KiB body incomplete", rdp_credssp_pdu_len(big, RDP_CREDSSP_PDU_MAX - 1U, &pdu_len) == 0);
	check_cond("pdu_len 64KiB exact complete",
		   rdp_credssp_pdu_len(big, RDP_CREDSSP_PDU_MAX, &pdu_len) == 1 && pdu_len == RDP_CREDSSP_PDU_MAX);
	free(big);
}

/* Verifies that rdp_credssp_pdu_len immediately rejects headers exceeding RDP_CREDSSP_PDU_MAX. */
static void
test_stage4_pdu_max(void)
{
	/* 4-byte header declaring 65533-byte body => 65537 bytes total (> 64 KiB). */
	static const uint8_t over_2b[4] = { 0x30U, 0x82U, 0xFFU, 0xFDU };
	/* 5-byte header declaring 65536-byte body => 65541 bytes total (> 64 KiB). */
	static const uint8_t over_3b[5] = { 0x30U, 0x83U, 0x01U, 0x00U, 0x00U };
	size_t pdu_len;
	int rc;

	/* Both oversized headers must fail with RDP_ERR_PROTO even before the body arrives. */
	pdu_len = 0U;
	rc = rdp_credssp_pdu_len(over_2b, sizeof(over_2b), &pdu_len);
	check_cond("pdu_len 65537 header rejected with RDP_ERR_PROTO", rc == RDP_ERR_PROTO);
	rc = rdp_credssp_pdu_len(over_3b, sizeof(over_3b), &pdu_len);
	check_cond("pdu_len 65541 header rejected with RDP_ERR_PROTO", rc == RDP_ERR_PROTO);
}

/* Verifies rdp_ntlm_upper_utf16 across ASCII, Latin, Greek, Cyrillic, and fullwidth tables. */
static void
test_stage4_upper_utf16(void)
{
	static const uint16_t pairs[][2] = {
		{ 0x0061U, 0x0041U },	/* a -> A */
		{ 0x007AU, 0x005AU },	/* z -> Z */
		{ 0x00E0U, 0x00C0U },	/* Latin-1 range start */
		{ 0x00F6U, 0x00D6U },	/* before division sign */
		{ 0x00F7U, 0x00F7U },	/* division sign unchanged */
		{ 0x00F8U, 0x00D8U },	/* after division sign */
		{ 0x00FEU, 0x00DEU },	/* Latin-1 range end */
		{ 0x00FFU, 0x0178U },	/* y-diaeresis -> Y-diaeresis */
		{ 0x0101U, 0x0100U },	/* Latin Extended-A odd start */
		{ 0x0102U, 0x0102U },	/* even in odd range unchanged */
		{ 0x0131U, 0x0131U },	/* dotless i unchanged */
		{ 0x0137U, 0x0136U },	/* odd range end */
		{ 0x013AU, 0x0139U },	/* even range start */
		{ 0x013BU, 0x013BU },	/* odd in even range unchanged */
		{ 0x0148U, 0x0147U },	/* even range end */
		{ 0x014BU, 0x014AU },	/* second odd range start */
		{ 0x0177U, 0x0176U },	/* second odd range end */
		{ 0x017AU, 0x0179U },	/* second even range start */
		{ 0x017EU, 0x017DU },	/* second even range end */
		{ 0x03B1U, 0x0391U },	/* Greek alpha -> Alpha */
		{ 0x03C2U, 0x03A3U },	/* Greek final sigma -> Sigma */
		{ 0x03C3U, 0x03A3U },	/* Greek sigma -> Sigma */
		{ 0x03C9U, 0x03A9U },	/* Greek omega -> Omega */
		{ 0x03ACU, 0x0386U },	/* Greek alpha with tonos -> Alpha with tonos */
		{ 0x03ADU, 0x0388U },	/* Greek epsilon with tonos -> Epsilon with tonos */
		{ 0x03AEU, 0x0389U },	/* Greek eta with tonos -> Eta with tonos */
		{ 0x03AFU, 0x038AU },	/* Greek iota with tonos -> Iota with tonos */
		{ 0x03CAU, 0x03AAU },	/* Greek iota with dialytika -> Iota with dialytika */
		{ 0x03CBU, 0x03ABU },	/* Greek upsilon with dialytika -> Upsilon with dialytika */
		{ 0x03CCU, 0x038CU },	/* Greek omicron with tonos -> Omicron with tonos */
		{ 0x03CDU, 0x038EU },	/* Greek upsilon with tonos -> Upsilon with tonos */
		{ 0x03CEU, 0x038FU },	/* Greek omega with tonos -> Omega with tonos */
		{ 0x0430U, 0x0410U },	/* Cyrillic a -> A */
		{ 0x044FU, 0x042FU },	/* Cyrillic ya -> Ya */
		{ 0x0450U, 0x0400U },	/* Cyrillic ie with grave -> IE */
		{ 0x045FU, 0x040FU },	/* Cyrillic dzhe -> DZHE */
		{ 0xFF41U, 0xFF21U },	/* Fullwidth a -> A */
		{ 0xFF5AU, 0xFF3AU },	/* Fullwidth z -> Z */
		{ 0x3042U, 0x3042U },	/* Hiragana unchanged */
		{ 0x00DFU, 0x00DFU }	/* sharp-s unchanged */
	};
	uint8_t buf[2];
	uint16_t got;
	size_t i;

	/* Checks every boundary and exclusion code point in rdp_ntlm_upper_utf16. */
	for (i = 0U; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
		buf[0] = (uint8_t)(pairs[i][0] & 0xFFU);
		buf[1] = (uint8_t)(pairs[i][0] >> 8);
		rdp_ntlm_upper_utf16(buf, sizeof(buf));
		got = (uint16_t)buf[0] | ((uint16_t)buf[1] << 8);
		check_cond("rdp_ntlm_upper_utf16 table entry", got == pairs[i][1]);
	}
}

/* Verifies AV_PAIR list validation bounds (64 pairs, 16 KiB, EOL, truncation). */
static void
test_stage4_av_pairs(void)
{
	struct rdp_buf av;
	size_t consumed;
	size_t i;
	int error;

	/* Accepts 64 empty pairs followed by MsvAvEOL. */
	rdp_buf_init(&av);
	for (i = 0U; i < RDP_NTLM_AV_MAX_COUNT; i++) {
		(void)rdp_buf_append_u16_le(&av, RDP_NTLM_AV_NB_COMPUTER);
		(void)rdp_buf_append_u16_le(&av, 0U);
	}

	/* Ends the list. */
	(void)rdp_buf_append_u16_le(&av, RDP_NTLM_AV_EOL);
	(void)rdp_buf_append_u16_le(&av, 0U);
	consumed = 0U;
	error = rdp_ntlm_validate_av_pairs(av.data, av.len, &consumed);
	check_cond("av_pairs 64 pairs accepted", error == RDP_OK && consumed == av.len);

	/* Rejects 65 pairs followed by MsvAvEOL. */
	rdp_buf_clear(&av);
	for (i = 0U; i < RDP_NTLM_AV_MAX_COUNT + 1U; i++) {
		(void)rdp_buf_append_u16_le(&av, RDP_NTLM_AV_NB_COMPUTER);
		(void)rdp_buf_append_u16_le(&av, 0U);
	}

	/* Ends the list. */
	(void)rdp_buf_append_u16_le(&av, RDP_NTLM_AV_EOL);
	(void)rdp_buf_append_u16_le(&av, 0U);
	error = rdp_ntlm_validate_av_pairs(av.data, av.len, &consumed);
	check_cond("av_pairs 65 pairs rejected", error == RDP_ERR_PROTO);

	/* Rejects missing MsvAvEOL and truncated value lengths. */
	rdp_buf_clear(&av);
	(void)rdp_buf_append_u16_le(&av, RDP_NTLM_AV_NB_COMPUTER);
	(void)rdp_buf_append_u16_le(&av, 2U);
	(void)rdp_buf_append_u16_le(&av, 0x0041U);
	error = rdp_ntlm_validate_av_pairs(av.data, av.len, &consumed);
	check_cond("av_pairs missing EOL rejected", error == RDP_ERR_PROTO);
	error = rdp_ntlm_validate_av_pairs(av.data, av.len - 1U, &consumed);
	check_cond("av_pairs truncated value rejected", error == RDP_ERR_PROTO);

	/* Rejects lists larger than 16 KiB. */
	rdp_buf_clear(&av);
	(void)rdp_buf_append_zeros(&av, RDP_NTLM_AV_MAX_BYTES + 1U);
	error = rdp_ntlm_validate_av_pairs(av.data, av.len, &consumed);
	check_cond("av_pairs > 16 KiB rejected", error == RDP_ERR_PROTO);
	rdp_buf_free(&av);
}

/* Captures one raw PDU sent by the CredSSP server. */
static int
srv_capture_send(
	void *ctx,
	const struct rdp_buf *buf)
{
	struct srv_test_ctx *t;
	int error;

	/* Replaces what was captured before with this PDU. */
	t = (struct srv_test_ctx *)ctx;
	rdp_buf_clear(&t->last_tx);
	error = rdp_buf_append(&t->last_tx, buf->data, buf->len);
	return error;
}

/* Supplies the test user's NT hash during server NTLM verification. */
static int
srv_test_lookup(
	void *ctx,
	const char *domain,
	const char *user,
	uint8_t out_hash[16])
{
	struct srv_test_ctx *t;
	int diff;

	/* Knows only the test account, in any domain. */
	UNUSED_PARAMETER(domain);
	t = (struct srv_test_ctx *)ctx;
	diff = strcmp(user, "tester");
	if (diff != 0)
		return -1;

	/* Answers with the account's hash. */
	memcpy(out_hash, t->nt_hash, 16U);
	return 0;
}

/* Records credentials delivered by the CredSSP server. */
static void
srv_test_auth(
	void *ctx,
	const char *domain,
	const char *user,
	const char *password)
{
	struct srv_test_ctx *t;

	/* Copies what the server delivered. */
	t = (struct srv_test_ctx *)ctx;
	t->auth_called = 1;
	snprintf(t->dom, sizeof(t->dom), "%s", domain);
	snprintf(t->usr, sizeof(t->usr), "%s", user);
	snprintf(t->pwd, sizeof(t->pwd), "%s", password);
}

/* Returns 1 when every byte in buf[0..len-1] is zero. */
static int
all_zero(
	const void *buf,
	size_t len)
{
	const uint8_t *p;
	size_t i;

	/* Looks at every byte. */
	p = (const uint8_t *)buf;
	for (i = 0U; i < len; i++) {
		if (p[i] != 0U)
			return 0;
	}

	/* Every byte is zero. */
	return 1;
}

/* Builds a configurable NTLMv2 AUTHENTICATE_MESSAGE answering server_challenge. */
static void
build_test_authenticate_ex(
	const uint8_t server_challenge[8],
	const char *password,
	const uint8_t exported_key[16],
	int key_exch,
	int bad_proof,
	int send_empty_sess,
	const uint8_t *neg_msg,
	size_t neg_len,
	const uint8_t *chal_msg,
	size_t chal_len,
	int with_mic,
	int corrupt_mic,
	struct rdp_buf *out)
{
	static const uint8_t domain_u16[8] = { 'T', 0U, 'E', 0U, 'S', 0U, 'T', 0U };
	static const uint8_t user_u16[12] = { 't', 0U, 'e', 0U, 's', 0U, 't', 0U, 'e', 0U, 'r', 0U };
	static const uint8_t zeros16[16] = { 0U };
	static const uint8_t ver[8] = { 10U, 0U, 0U, 0U, 0U, 0U, 0U, 15U };
	struct rdp_buf blob;
	uint8_t nt_hash[16];
	uint8_t ntowf[16];
	uint8_t proof[16];
	uint8_t base_key[16];
	uint8_t enc_sess[16];
	uint8_t mic[16];
	const uint8_t *mic_key;
	struct rdp_ntlm_part parts[5];
	struct rdp_rc4 rc4;
	uint32_t hdr_len;
	uint32_t off_dom;
	uint32_t off_usr;
	uint32_t off_nt;
	uint32_t off_sess;
	uint32_t flags;
	uint16_t sess_len;

	/* Builds the NTLMv2 client blob with optional MsvAvFlags (MIC present). */
	rdp_buf_init(&blob);
	(void)rdp_buf_append_u8(&blob, 0x01U);
	(void)rdp_buf_append_u8(&blob, 0x01U);
	(void)rdp_buf_append_zeros(&blob, 6U);
	(void)rdp_buf_append_zeros(&blob, 8U);
	(void)rdp_buf_append(&blob, "\x11\x22\x33\x44\x55\x66\x77\x88", 8U);
	(void)rdp_buf_append_zeros(&blob, 4U);
	(void)rdp_buf_append_u16_le(&blob, RDP_NTLM_AV_NB_COMPUTER);
	(void)rdp_buf_append_u16_le(&blob, 4U);
	(void)rdp_buf_append(&blob, "S\0V\0", 4U);
	if (with_mic != 0) {
		(void)rdp_buf_append_u16_le(&blob, RDP_NTLM_AV_FLAGS);
		(void)rdp_buf_append_u16_le(&blob, 4U);
		(void)rdp_buf_append_u32_le(&blob, 0x00000002U);
	}

	/* Ends the list and adds the trailing reserved bytes. */
	(void)rdp_buf_append_u16_le(&blob, RDP_NTLM_AV_EOL);
	(void)rdp_buf_append_u16_le(&blob, 0U);
	(void)rdp_buf_append_zeros(&blob, 4U);

	/* Computes NTOWFv2, NTProofStr, SessionBaseKey, and EncryptedRandomSessionKey. */
	rdp_ntlm_nt_hash(password, nt_hash);
	rdp_ntlm_ntowf_v2(nt_hash, user_u16, sizeof(user_u16),
			  domain_u16, sizeof(domain_u16), ntowf);
	parts[0].data = server_challenge;
	parts[0].len = 8U;
	parts[1].data = blob.data;
	parts[1].len = blob.len;
	rdp_hmac_md5(ntowf, 16U, parts, 2U, proof);
	if (bad_proof != 0)
		proof[0] ^= 0x01U;

	/* The session base key is the HMAC of the proof. */
	parts[0].data = proof;
	parts[0].len = 16U;
	rdp_hmac_md5(ntowf, 16U, parts, 1U, base_key);
	if (key_exch != 0 && send_empty_sess == 0) {
		rdp_rc4_init(&rc4, base_key, 16U);
		rdp_rc4_crypt(&rc4, exported_key, enc_sess, 16U);
		rdp_rc4_wipe(&rc4);
		sess_len = 16U;
		mic_key = exported_key;
	} else {
		memset(enc_sess, 0, sizeof(enc_sess));
		sess_len = 0U;
		mic_key = base_key;
	}

	/* Builds either a 64-byte or 88-byte AUTHENTICATE header plus payload fields. */
	hdr_len = with_mic != 0 ? 88U : 64U;
	off_dom = hdr_len;
	off_usr = off_dom + (uint32_t)sizeof(domain_u16);
	off_nt = off_usr + (uint32_t)sizeof(user_u16);
	off_sess = off_nt + 16U + (uint32_t)blob.len;
	flags = 0xA2088235U;
	if (key_exch != 0)
		flags |= RDP_NTLM_FLAG_KEY_EXCH;

	/* Writes the signature and the message type. */
	rdp_buf_clear(out);
	(void)rdp_buf_append(out, "NTLMSSP\0", 8U);
	(void)rdp_buf_append_u32_le(out, RDP_NTLM_MSG_AUTHENTICATE);
	/* LM response (empty). */
	(void)rdp_buf_append_u16_le(out, 0U);
	(void)rdp_buf_append_u16_le(out, 0U);
	(void)rdp_buf_append_u32_le(out, hdr_len);
	/* NT response (16-byte proof + blob). */
	(void)rdp_buf_append_u16_le(out, (uint16_t)(16U + blob.len));
	(void)rdp_buf_append_u16_le(out, (uint16_t)(16U + blob.len));
	(void)rdp_buf_append_u32_le(out, off_nt);
	/* Domain name. */
	(void)rdp_buf_append_u16_le(out, (uint16_t)sizeof(domain_u16));
	(void)rdp_buf_append_u16_le(out, (uint16_t)sizeof(domain_u16));
	(void)rdp_buf_append_u32_le(out, off_dom);
	/* User name. */
	(void)rdp_buf_append_u16_le(out, (uint16_t)sizeof(user_u16));
	(void)rdp_buf_append_u16_le(out, (uint16_t)sizeof(user_u16));
	(void)rdp_buf_append_u32_le(out, off_usr);
	/* Workstation (empty). */
	(void)rdp_buf_append_u16_le(out, 0U);
	(void)rdp_buf_append_u16_le(out, 0U);
	(void)rdp_buf_append_u32_le(out, hdr_len);
	/* EncryptedRandomSessionKey. */
	(void)rdp_buf_append_u16_le(out, sess_len);
	(void)rdp_buf_append_u16_le(out, sess_len);
	(void)rdp_buf_append_u32_le(out, off_sess);
	/* NegotiateFlags. */
	(void)rdp_buf_append_u32_le(out, flags);
	if (with_mic != 0) {
		/* Version (8 bytes) and placeholder MIC (16 zero bytes at offset 72). */
		(void)rdp_buf_append(out, ver, sizeof(ver));
		(void)rdp_buf_append(out, zeros16, sizeof(zeros16));
	}

	/* Payloads. */
	(void)rdp_buf_append(out, domain_u16, sizeof(domain_u16));
	(void)rdp_buf_append(out, user_u16, sizeof(user_u16));
	(void)rdp_buf_append(out, proof, 16U);
	(void)rdp_buf_append(out, blob.data, blob.len);
	if (sess_len > 0U)
		(void)rdp_buf_append(out, enc_sess, sess_len);

	/* Computes and stores the 16-byte MIC over NEGOTIATE || CHALLENGE || AUTHENTICATE. */
	if (with_mic != 0 && neg_msg != NULL && chal_msg != NULL) {
		parts[0].data = neg_msg;
		parts[0].len = neg_len;
		parts[1].data = chal_msg;
		parts[1].len = chal_len;
		parts[2].data = out->data;
		parts[2].len = out->len;
		rdp_hmac_md5(mic_key, 16U, parts, 3U, mic);
		if (corrupt_mic != 0)
			mic[15] ^= 0x01U;

		/* Places the MIC at its offset. */
		memcpy(out->data + 72U, mic, 16U);
	}

	/* Wipes the secrets. */
	OPENSSL_cleanse(nt_hash, sizeof(nt_hash));
	OPENSSL_cleanse(ntowf, sizeof(ntowf));
	OPENSSL_cleanse(proof, sizeof(proof));
	OPENSSL_cleanse(base_key, sizeof(base_key));
	OPENSSL_cleanse(enc_sess, sizeof(enc_sess));
	OPENSSL_cleanse(mic, sizeof(mic));
	rdp_buf_wipe(&blob);
}

/* Builds a minimal NTLMv2 AUTHENTICATE_MESSAGE answering server_challenge. */
static void
build_test_authenticate(
	const uint8_t server_challenge[8],
	const char *password,
	const uint8_t exported_key[16],
	struct rdp_buf *out)
{
	build_test_authenticate_ex(server_challenge, password, exported_key,
				   1, 0, 0, NULL, 0U, NULL, 0U, 0, 0, out);
}

/* Exercises CredSSP server v5+ clientNonce enforcement, error version preservation, and secret wiping. */
static void
test_stage4_server_nonce_and_wipe(void)
{
	static const uint8_t nego_msg[32] = {
		'N', 'T', 'L', 'M', 'S', 'S', 'P', 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U,
		0x35U, 0x82U, 0x08U, 0xE2U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t fake_pk[16] = {
		0x30U, 0x0EU, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x02U,
		0x04U, 0x06U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU
	};
	static const uint8_t exported_key[16] = {
		0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x26U, 0x27U, 0x28U,
		0x29U, 0x2AU, 0x2BU, 0x2CU, 0x2DU, 0x2EU, 0x2FU, 0x30U
	};
	static const uint8_t nonce[32] = {
		0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U, 0x16U, 0x17U,
		0x18U, 0x19U, 0x1AU, 0x1BU, 0x1CU, 0x1DU, 0x1EU, 0x1FU,
		0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x26U, 0x27U,
		0x28U, 0x29U, 0x2AU, 0x2BU, 0x2CU, 0x2DU, 0x2EU, 0x2FU
	};
	struct rdp_credssp cs;
	enum rdp_server_state st;
	struct srv_test_ctx ctx;
	struct rdp_ts_request req;
	struct rdp_ts_request rsp;
	struct rdp_ntlm_seal cli_tx;
	struct rdp_ntlm_seal cli_rx;
	struct rdp_buf pdu;
	struct rdp_buf auth_msg;
	struct rdp_buf pka_sealed;
	struct rdp_buf pka_plain;
	struct rdp_buf creds_der;
	struct rdp_buf auth_sealed;
	uint8_t binding[32];
	uint8_t exp_sc_binding[32];
	uint8_t exp_v4_pk[16];
	uint8_t srv_chal1[8];
	uint8_t srv_chal2[8];
	int error;

	/* Starts the buffers and the account. */
	rdp_buf_init(&ctx.last_tx);
	rdp_buf_init(&pdu);
	rdp_buf_init(&auth_msg);
	rdp_buf_init(&pka_sealed);
	rdp_buf_init(&pka_plain);
	rdp_buf_init(&creds_der);
	rdp_buf_init(&auth_sealed);
	rdp_ntlm_nt_hash("correct-pw", ctx.nt_hash);

	/* Case 1: v6 with no clientNonce in step 1 and valid clientNonce in step 3 succeeds and wipes secrets. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	ctx.auth_called = 0;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("case1 encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case1 v6 step1 without nonce accepted", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_AUTH);
	memcpy(srv_chal1, cs.server_challenge, 8U);

	/* Answers the challenge and binds to the public key. */
	build_test_authenticate(cs.server_challenge, "correct-pw", exported_key, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("case1 binding", rdp_credssp_binding(0, nonce, fake_pk, sizeof(fake_pk), binding) == RDP_OK);
	check_cond("case1 seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("case1 encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case1 v6 step3 with nonce accepted", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);

	/* Verifies the server's pubKeyAuth reply decrypts to the server-to-client binding hash. */
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("case1 server reply decoded", error == RDP_OK && rsp.version == 6U && rsp.pub_key_auth != NULL);
	rdp_ntlm_seal_init(&cli_rx, exported_key, RDP_NTLM_SERVER_TO_CLIENT);
	error = rdp_ntlm_unseal_message(&cli_rx, rsp.pub_key_auth, rsp.pub_key_auth_len, &pka_plain);
	check_cond("case1 server pubKeyAuth unsealed", error == RDP_OK && pka_plain.len == 32U);
	check_cond("case1 expected sc binding", rdp_credssp_binding(1, nonce, fake_pk, sizeof(fake_pk), exp_sc_binding) == RDP_OK);
	if (error == RDP_OK && pka_plain.len == 32U)
		check_bytes("case1 server pubKeyAuth binding", pka_plain.data, exp_sc_binding, 32U);

	/* Releases the receive state. */
	rdp_ntlm_seal_wipe(&cli_rx);

	/* Sends the credentials in a sealed authInfo. */
	rdp_buf_clear(&creds_der);
	check_cond("case1 encode creds", rdp_ts_credentials_encode("TEST", "tester", "correct-pw", &creds_der) == RDP_OK);
	check_cond("case1 seal creds", rdp_ntlm_seal_message(&cli_tx, creds_der.data, creds_der.len, &auth_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.auth_info = auth_sealed.data;
	req.auth_info_len = auth_sealed.len;
	rdp_buf_clear(&pdu);
	check_cond("case1 encode authInfo", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case1 v6 step4 accepted", error == RDP_OK && ctx.auth_called == 1 &&
		   strcmp(ctx.usr, "tester") == 0 && strcmp(ctx.pwd, "correct-pw") == 0);
	check_cond("case1 secrets wiped after auth",
		   all_zero(cs.server_challenge, sizeof(cs.server_challenge)) &&
		   all_zero(cs.client_nonce, sizeof(cs.client_nonce)) &&
		   all_zero(&cs.seal_rx, sizeof(cs.seal_rx)) &&
		   all_zero(&cs.seal_tx, sizeof(cs.seal_tx)) &&
		   cs.version == 6U);

	/* Case 2: v6 with NO clientNonce in step 1 or step 3 must be refused (no downgrade to v2-4). */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("case2 encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case2 step1 ok", error == RDP_OK);
	memcpy(srv_chal2, cs.server_challenge, 8U);
	check_cond("server challenges differ", memcmp(srv_chal1, srv_chal2, 8U) != 0);

	/* Answers without a nonce, sealing the raw public key. */
	build_test_authenticate(cs.server_challenge, "correct-pw", exported_key, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("case2 seal raw pk", rdp_ntlm_seal_message(&cli_tx, fake_pk, sizeof(fake_pk), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	rdp_buf_clear(&pdu);
	check_cond("case2 encode auth no nonce", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case2 v6 missing clientNonce at step3 rejected", error != RDP_OK);
	check_cond("case2 secrets wiped on missing-nonce failure",
		   all_zero(cs.server_challenge, sizeof(cs.server_challenge)) &&
		   all_zero(&cs.seal_rx, sizeof(cs.seal_rx)) &&
		   all_zero(&cs.seal_tx, sizeof(cs.seal_tx)));

	/* Case 3: v4 without clientNonce continues to work via legacy pubkey path. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 4U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("case3 encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case3 v4 step1 ok", error == RDP_OK);
	build_test_authenticate(cs.server_challenge, "correct-pw", exported_key, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("case3 seal raw pk", rdp_ntlm_seal_message(&cli_tx, fake_pk, sizeof(fake_pk), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 4U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	rdp_buf_clear(&pdu);
	check_cond("case3 encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case3 v4 legacy without nonce accepted", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);

	/* Verifies the v4 server pubKeyAuth reply decrypts to pubkey with first byte incremented by 1. */
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("case3 v4 server reply decoded", error == RDP_OK && rsp.version == 4U && rsp.pub_key_auth != NULL);
	rdp_ntlm_seal_init(&cli_rx, exported_key, RDP_NTLM_SERVER_TO_CLIENT);
	error = rdp_ntlm_unseal_message(&cli_rx, rsp.pub_key_auth, rsp.pub_key_auth_len, &pka_plain);
	memcpy(exp_v4_pk, fake_pk, sizeof(fake_pk));
	exp_v4_pk[0] = (uint8_t)(exp_v4_pk[0] + 1U);
	check_cond("case3 v4 server pubKeyAuth unsealed", error == RDP_OK && pka_plain.len == sizeof(exp_v4_pk));
	if (error == RDP_OK && pka_plain.len == sizeof(exp_v4_pk))
		check_bytes("case3 v4 server pubKeyAuth pk+1", pka_plain.data, exp_v4_pk, sizeof(exp_v4_pk));

	/* Releases the receive state and the server state. */
	rdp_ntlm_seal_wipe(&cli_rx);
	rdp_credssp_wipe(&cs);

	/* Case 4: early failure (bad pubKeyAuth and wrong password) wipes secrets but keeps version for errorCode. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("case4 encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case4 step1 ok", error == RDP_OK);
	build_test_authenticate(cs.server_challenge, "correct-pw", exported_key, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("case4 binding", rdp_credssp_binding(0, nonce, fake_pk, sizeof(fake_pk), binding) == RDP_OK);
	binding[0] ^= 0xFFU;
	check_cond("case4 seal bad pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("case4 encode bad pka", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case4 bad pka returns RDP_ERR_AUTH", error == RDP_ERR_AUTH);
	check_cond("case4 secrets wiped on bad pka early return",
		   all_zero(cs.server_challenge, sizeof(cs.server_challenge)) &&
		   all_zero(cs.client_nonce, sizeof(cs.client_nonce)) &&
		   all_zero(&cs.seal_rx, sizeof(cs.seal_rx)) &&
		   all_zero(&cs.seal_tx, sizeof(cs.seal_tx)));
	error = rdp_credssp_send_error(&cs, 0xC000006DU, srv_capture_send, &ctx);
	check_cond("case4 send error ok", error == RDP_OK);
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("case4 error reply keeps client version 6 and errorCode",
		   error == RDP_OK && rsp.version == 6U &&
		   rsp.has_error_code == 1 && rsp.error_code == 0xC000006DU);

	/* Case 5: wrong password early return wipes server_challenge/client_nonce and preserves version 6. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("case5 encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case5 step1 ok", error == RDP_OK);
	build_test_authenticate(cs.server_challenge, "wrong-pw", exported_key, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("case5 binding", rdp_credssp_binding(0, nonce, fake_pk, sizeof(fake_pk), binding) == RDP_OK);
	check_cond("case5 seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("case5 encode wrong pw", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case5 wrong pw returns RDP_ERR_AUTH", error == RDP_ERR_AUTH);
	check_cond("case5 secrets wiped on wrong pw early return",
		   all_zero(cs.server_challenge, sizeof(cs.server_challenge)) &&
		   all_zero(cs.client_nonce, sizeof(cs.client_nonce)));
	error = rdp_credssp_send_error(&cs, 0xC000006DU, srv_capture_send, &ctx);
	check_cond("case5 send error ok", error == RDP_OK);
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("case5 wrong pw reply has version 6 and errorCode",
		   error == RDP_OK && rsp.version == 6U &&
		   rsp.has_error_code == 1 && rsp.error_code == 0xC000006DU);

	/* Full wipe clears version and every remaining field. */
	rdp_credssp_wipe(&cs);
	check_cond("rdp_credssp_wipe clears entire struct", all_zero(&cs, sizeof(cs)));

	/* Case 6: malformed TSCredentials inside sealed authInfo fails and wipes all secrets. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("case6 encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case6 step1 ok", error == RDP_OK);
	build_test_authenticate(cs.server_challenge, "correct-pw", exported_key, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("case6 binding", rdp_credssp_binding(0, nonce, fake_pk, sizeof(fake_pk), binding) == RDP_OK);
	check_cond("case6 seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("case6 encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case6 step3 ok", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);
	check_cond("case6 seal bad creds",
		   rdp_ntlm_seal_message(&cli_tx, (const uint8_t *)"\x30\x02\x05\x00", 4U, &auth_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.auth_info = auth_sealed.data;
	req.auth_info_len = auth_sealed.len;
	rdp_buf_clear(&pdu);
	check_cond("case6 encode bad creds", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("case6 bad creds rejected", error == RDP_ERR_PROTO);
	check_cond("case6 secrets wiped on bad creds early return",
		   all_zero(cs.server_challenge, sizeof(cs.server_challenge)) &&
		   all_zero(cs.client_nonce, sizeof(cs.client_nonce)) &&
		   all_zero(&cs.seal_rx, sizeof(cs.seal_rx)) &&
		   all_zero(&cs.seal_tx, sizeof(cs.seal_tx)) &&
		   cs.version == 6U);

	/* Wipes the seal state and the buffers. */
	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_buf_wipe(&ctx.last_tx);
	rdp_buf_wipe(&pdu);
	rdp_buf_wipe(&auth_msg);
	rdp_buf_wipe(&pka_sealed);
	rdp_buf_wipe(&pka_plain);
	rdp_buf_wipe(&creds_der);
	rdp_buf_wipe(&auth_sealed);
}

/* Exercises server KEY_EXCH off/missing, NTProofStr rejection, and MIC verification. */
static void
test_server_mic_and_key_exch(void)
{
	static const uint8_t nego_kx[32] = {
		'N', 'T', 'L', 'M', 'S', 'S', 'P', 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U,
		0x35U, 0x82U, 0x08U, 0xE2U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t nego_nokx[32] = {
		'N', 'T', 'L', 'M', 'S', 'S', 'P', 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U,
		0x35U, 0x82U, 0x08U, 0xA2U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t fake_pk[16] = {
		0x30U, 0x0EU, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x02U,
		0x04U, 0x06U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU
	};
	static const uint8_t exported_key[16] = {
		0x41U, 0x42U, 0x43U, 0x44U, 0x45U, 0x46U, 0x47U, 0x48U,
		0x49U, 0x4AU, 0x4BU, 0x4CU, 0x4DU, 0x4EU, 0x4FU, 0x50U
	};
	static const uint8_t nonce[32] = {
		0x30U, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U, 0x36U, 0x37U,
		0x38U, 0x39U, 0x3AU, 0x3BU, 0x3CU, 0x3DU, 0x3EU, 0x3FU,
		0x40U, 0x41U, 0x42U, 0x43U, 0x44U, 0x45U, 0x46U, 0x47U,
		0x48U, 0x49U, 0x4AU, 0x4BU, 0x4CU, 0x4DU, 0x4EU, 0x4FU
	};
	static const uint8_t domain_u16[8] = { 'T', 0U, 'E', 0U, 'S', 0U, 'T', 0U };
	static const uint8_t user_u16[12] = { 't', 0U, 'e', 0U, 's', 0U, 't', 0U, 'e', 0U, 'r', 0U };
	struct rdp_credssp cs;
	enum rdp_server_state st;
	struct srv_test_ctx ctx;
	struct rdp_ts_request req;
	struct rdp_ts_request rsp;
	struct rdp_ntlm_seal cli_tx;
	struct rdp_ntlm_seal cli_rx;
	struct rdp_buf pdu;
	struct rdp_buf auth_msg;
	struct rdp_buf pka_sealed;
	struct rdp_buf pka_plain;
	struct rdp_buf creds_der;
	struct rdp_buf auth_sealed;
	struct rdp_buf chal_copy;
	const uint8_t *nt_resp;
	size_t nt_len;
	uint8_t ntowf[16];
	uint8_t base_key[16];
	uint8_t binding[32];
	uint8_t exp_sc[32];
	struct rdp_ntlm_part parts[1];
	int error;

	/* Starts the buffers and the account. */
	rdp_buf_init(&ctx.last_tx);
	rdp_buf_init(&pdu);
	rdp_buf_init(&auth_msg);
	rdp_buf_init(&pka_sealed);
	rdp_buf_init(&pka_plain);
	rdp_buf_init(&creds_der);
	rdp_buf_init(&auth_sealed);
	rdp_buf_init(&chal_copy);
	rdp_ntlm_nt_hash("correct-pw", ctx.nt_hash);

	/* 1. Client without KEY_EXCH completes handshake and verifies server pubKeyAuth with unencrypted checksum. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	ctx.auth_called = 0;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_nokx;
	req.nego_token_len = sizeof(nego_nokx);
	rdp_buf_clear(&pdu);
	check_cond("nokx encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("nokx step1 ok", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_AUTH);
	build_test_authenticate_ex(cs.server_challenge, "correct-pw", exported_key,
				   0, 0, 1, NULL, 0U, NULL, 0U, 0, 0, &auth_msg);
	/* Derives SessionBaseKey from the constructed AUTHENTICATE NTProofStr. */
	check_cond("nokx read nt_resp", rdp_ntlm_read_secbuf(auth_msg.data, auth_msg.len, 20U, &nt_resp, &nt_len) == RDP_OK && nt_len >= 16U);
	rdp_ntlm_ntowf_v2(ctx.nt_hash, user_u16, sizeof(user_u16), domain_u16, sizeof(domain_u16), ntowf);
	parts[0].data = nt_resp;
	parts[0].len = 16U;
	rdp_hmac_md5(ntowf, 16U, parts, 1U, base_key);
	rdp_ntlm_seal_init(&cli_tx, base_key, RDP_NTLM_CLIENT_TO_SERVER);
	rdp_ntlm_seal_init(&cli_rx, base_key, RDP_NTLM_SERVER_TO_CLIENT);
	cli_tx.key_exch = 0;
	cli_rx.key_exch = 0;
	check_cond("nokx binding cs", rdp_credssp_binding(0, nonce, fake_pk, sizeof(fake_pk), binding) == RDP_OK);
	check_cond("nokx seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("nokx encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("nokx step3 ok", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("nokx server reply decoded", error == RDP_OK && rsp.pub_key_auth != NULL);
	error = rdp_ntlm_unseal_message(&cli_rx, rsp.pub_key_auth, rsp.pub_key_auth_len, &pka_plain);
	check_cond("nokx server pubKeyAuth unsealed", error == RDP_OK && pka_plain.len == 32U);
	check_cond("nokx binding sc", rdp_credssp_binding(1, nonce, fake_pk, sizeof(fake_pk), exp_sc) == RDP_OK);
	if (error == RDP_OK && pka_plain.len == 32U)
		check_bytes("nokx server pubKeyAuth hash", pka_plain.data, exp_sc, 32U);

	/* Sends the credentials in a sealed authInfo. */
	rdp_buf_clear(&creds_der);
	check_cond("nokx encode creds", rdp_ts_credentials_encode("TEST", "tester", "correct-pw", &creds_der) == RDP_OK);
	check_cond("nokx seal creds", rdp_ntlm_seal_message(&cli_tx, creds_der.data, creds_der.len, &auth_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.auth_info = auth_sealed.data;
	req.auth_info_len = auth_sealed.len;
	rdp_buf_clear(&pdu);
	check_cond("nokx encode authInfo", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("nokx step4 ok", error == RDP_OK && ctx.auth_called == 1);
	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_ntlm_seal_wipe(&cli_rx);
	rdp_credssp_wipe(&cs);

	/* 2. Negotiated KEY_EXCH with empty EncryptedRandomSessionKey must be rejected with RDP_ERR_PROTO. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_kx;
	req.nego_token_len = sizeof(nego_kx);
	rdp_buf_clear(&pdu);
	check_cond("kx_missing encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("kx_missing step1 ok", error == RDP_OK);
	build_test_authenticate_ex(cs.server_challenge, "correct-pw", exported_key,
				   1, 0, 1, NULL, 0U, NULL, 0U, 0, 0, &auth_msg);
	check_cond("kx_missing read nt_resp", rdp_ntlm_read_secbuf(auth_msg.data, auth_msg.len, 20U, &nt_resp, &nt_len) == RDP_OK);
	parts[0].data = nt_resp;
	parts[0].len = 16U;
	rdp_hmac_md5(ntowf, 16U, parts, 1U, base_key);
	rdp_ntlm_seal_init(&cli_tx, base_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("kx_missing seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("kx_missing encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("kx_missing rejected with RDP_ERR_PROTO", error == RDP_ERR_PROTO);
	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_credssp_wipe(&cs);

	/* 3. Bad NTProofStr with consistent SessionBaseKey/pubKeyAuth must still fail RDP_ERR_AUTH. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_kx;
	req.nego_token_len = sizeof(nego_kx);
	rdp_buf_clear(&pdu);
	check_cond("badproof encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("badproof step1 ok", error == RDP_OK);
	build_test_authenticate_ex(cs.server_challenge, "correct-pw", exported_key,
				   1, 1, 0, NULL, 0U, NULL, 0U, 0, 0, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("badproof seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("badproof encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("badproof rejected with RDP_ERR_AUTH", error == RDP_ERR_AUTH);
	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_credssp_wipe(&cs);

	/* 4. Valid MIC (with MsvAvFlags 0x02) passes; 1-bit flipped MIC fails RDP_ERR_AUTH. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_kx;
	req.nego_token_len = sizeof(nego_kx);
	rdp_buf_clear(&pdu);
	check_cond("mic_ok encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("mic_ok step1 ok", error == RDP_OK);
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("mic_ok chal decoded", error == RDP_OK && rsp.nego_token != NULL);
	rdp_buf_clear(&chal_copy);
	check_cond("mic_ok copy chal", rdp_buf_append(&chal_copy, rsp.nego_token, rsp.nego_token_len) == RDP_OK);
	build_test_authenticate_ex(cs.server_challenge, "correct-pw", exported_key,
				   1, 0, 0, nego_kx, sizeof(nego_kx),
				   chal_copy.data, chal_copy.len, 1, 0, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("mic_ok seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("mic_ok encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("mic_ok valid MIC accepted", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);
	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_credssp_wipe(&cs);

	/* Corrupted MIC must fail with RDP_ERR_AUTH. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_kx;
	req.nego_token_len = sizeof(nego_kx);
	rdp_buf_clear(&pdu);
	check_cond("mic_bad encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("mic_bad step1 ok", error == RDP_OK);
	error = rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &rsp);
	check_cond("mic_bad chal decoded", error == RDP_OK && rsp.nego_token != NULL);
	rdp_buf_clear(&chal_copy);
	check_cond("mic_bad copy chal", rdp_buf_append(&chal_copy, rsp.nego_token, rsp.nego_token_len) == RDP_OK);
	build_test_authenticate_ex(cs.server_challenge, "correct-pw", exported_key,
				   1, 0, 0, nego_kx, sizeof(nego_kx),
				   chal_copy.data, chal_copy.len, 1, 1, &auth_msg);
	rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	check_cond("mic_bad seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = auth_msg.data;
	req.nego_token_len = auth_msg.len;
	req.pub_key_auth = pka_sealed.data;
	req.pub_key_auth_len = pka_sealed.len;
	req.client_nonce = nonce;
	rdp_buf_clear(&pdu);
	check_cond("mic_bad encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	check_cond("mic_bad flipped MIC rejected with RDP_ERR_AUTH", error == RDP_ERR_AUTH);
	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_credssp_wipe(&cs);

	/* Wipes the keys and releases the buffers. */
	OPENSSL_cleanse(ntowf, sizeof(ntowf));
	OPENSSL_cleanse(base_key, sizeof(base_key));
	rdp_buf_wipe(&ctx.last_tx);
	rdp_buf_wipe(&pdu);
	rdp_buf_wipe(&auth_msg);
	rdp_buf_wipe(&pka_sealed);
	rdp_buf_wipe(&pka_plain);
	rdp_buf_wipe(&creds_der);
	rdp_buf_wipe(&auth_sealed);
	rdp_buf_wipe(&chal_copy);
}

/* Dummy server send callback used while testing rdp_server_destroy wiping. */
static int
dummy_srv_send(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct srv_test_ctx *t;
	int error;

	/* Replaces what was captured before with this PDU. */
	t = (struct srv_test_ctx *)user;
	rdp_buf_clear(&t->last_tx);
	error = rdp_buf_append(&t->last_tx, data, len);
	if (error != RDP_OK)
		return -1;

	/* Succeeded: the PDU is captured. */
	return 0;
}

/* Exercises heap/stack secret wiping across 4 server paths and RAND_bytes failure injection. */
static void
test_server_wipe_and_rand_fail(void)
{
	static const uint8_t nego_msg[32] = {
		'N', 'T', 'L', 'M', 'S', 'S', 'P', 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U,
		0x35U, 0x82U, 0x08U, 0xE2U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t fake_pk[16] = {
		0x30U, 0x0EU, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x02U,
		0x04U, 0x06U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU
	};
	static const uint8_t exported_key[16] = {
		0x61U, 0x62U, 0x63U, 0x64U, 0x65U, 0x66U, 0x67U, 0x68U,
		0x69U, 0x6AU, 0x6BU, 0x6CU, 0x6DU, 0x6EU, 0x6FU, 0x70U
	};
	static const uint8_t nonce[32] = {
		0x71U, 0x72U, 0x73U, 0x74U, 0x75U, 0x76U, 0x77U, 0x78U,
		0x79U, 0x7AU, 0x7BU, 0x7CU, 0x7DU, 0x7EU, 0x7FU, 0x80U,
		0x81U, 0x82U, 0x83U, 0x84U, 0x85U, 0x86U, 0x87U, 0x88U,
		0x89U, 0x8AU, 0x8BU, 0x8CU, 0x8DU, 0x8EU, 0x8FU, 0x90U
	};
	static const uint8_t pw_u16[20] = {
		'c', 0U, 'o', 0U, 'r', 0U, 'r', 0U, 'e', 0U,
		'c', 0U, 't', 0U, '-', 0U, 'p', 0U, 'w', 0U
	};
	static const uint8_t domain_u16[8] = { 'T', 0U, 'E', 0U, 'S', 0U, 'T', 0U };
	static const uint8_t user_u16[12] = { 't', 0U, 'e', 0U, 's', 0U, 't', 0U, 'e', 0U, 'r', 0U };
	/* Minimal DER X.509 certificate carrying a valid SubjectPublicKeyInfo BIT STRING. */
	static const uint8_t mini_cert[] = {
		0x30U, 0x27U,
		0x30U, 0x25U,
		0x02U, 0x01U, 0x01U,
		0x30U, 0x00U,
		0x30U, 0x00U,
		0x30U, 0x00U,
		0x30U, 0x00U,
		0x30U, 0x18U,
		0x30U, 0x00U,
		0x03U, 0x14U, 0x00U,
		0x30U, 0x11U, 0x02U, 0x03U, 0x01U, 0x00U, 0x01U,
		0x02U, 0x0AU, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U, 0x99U, 0xAAU
	};
	int (*volatile stack_scan_fn)(void);
	struct rdp_credssp cs;
	enum rdp_server_state st;
	struct srv_test_ctx ctx;
	struct rdp_ts_request req;
	struct rdp_ntlm_seal cli_tx;
	struct rdp_buf pdu;
	struct rdp_buf auth_msg;
	struct rdp_buf pka_sealed;
	struct rdp_buf creds_der;
	struct rdp_buf auth_sealed;
	struct rdp_buf srv_tx;
	struct rdp_buf x224;
	uint8_t binding[32];
	uint8_t ntowf[16];
	uint8_t srv_sign_key[16];
	uint8_t srv_seal_key[16];
	struct rdp_callbacks scb;
	struct rdp_server_config scfg;
	struct rdp_server *srv;
	const uint8_t *pk_ptr;
	size_t pk_len;
	struct rdp_ts_request chal_rsp;
	int mode;
	int error;

	/* Starts the buffers, the account and the stack scanner. */
	stack_scan_fn = scan_stack_for_secrets;
	rdp_buf_init(&ctx.last_tx);
	rdp_buf_init(&pdu);
	rdp_buf_init(&auth_msg);
	rdp_buf_init(&pka_sealed);
	rdp_buf_init(&creds_der);
	rdp_buf_init(&auth_sealed);
	rdp_buf_init(&srv_tx);
	rdp_buf_init(&x224);
	rdp_ntlm_nt_hash("correct-pw", ctx.nt_hash);
	rdp_ntlm_ntowf_v2(ctx.nt_hash, user_u16, sizeof(user_u16), domain_u16, sizeof(domain_u16), ntowf);

	/* 1. RAND_bytes failure in step 1 must return RDP_ERR_IO and transmit nothing. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	rdp_buf_clear(&ctx.last_tx);
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.nego_token = nego_msg;
	req.nego_token_len = sizeof(nego_msg);
	rdp_buf_clear(&pdu);
	check_cond("randfail encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
	wrap_rand_fail = 1;
	error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
				       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
	wrap_rand_fail = 0;
	check_cond("randfail returns RDP_ERR_IO and sends nothing",
		   error == RDP_ERR_IO && ctx.last_tx.len == 0U);
	rdp_credssp_wipe(&cs);

	/* 2. Four server paths under --wrap=free and stack scan: ok, wrong pw, bad pka, bad creds. */
	for (mode = 0; mode < 4; mode++) {
		memset(&cs, 0, sizeof(cs));
		st = RDP_SRV_WAIT_CREDSSP_NEG;
		memset(&req, 0, sizeof(req));
		req.version = 6U;
		req.nego_token = nego_msg;
		req.nego_token_len = sizeof(nego_msg);
		rdp_buf_clear(&pdu);
		check_cond("wipe encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
		error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
					       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
		check_cond("wipe step1 ok", error == RDP_OK);

		/* Answers the challenge with the password this mode uses. */
		build_test_authenticate(cs.server_challenge,
					mode == 1 ? "wrong-pw" : "correct-pw",
					exported_key, &auth_msg);
		rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
		check_cond("wipe binding", rdp_credssp_binding(0, nonce, fake_pk, sizeof(fake_pk), binding) == RDP_OK);
		if (mode == 2)
			binding[0] ^= 0xFFU;

		/* Seals the binding and builds the AUTHENTICATE request. */
		check_cond("wipe seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
		memset(&req, 0, sizeof(req));
		req.version = 6U;
		req.nego_token = auth_msg.data;
		req.nego_token_len = auth_msg.len;
		req.pub_key_auth = pka_sealed.data;
		req.pub_key_auth_len = pka_sealed.len;
		req.client_nonce = nonce;
		rdp_buf_clear(&pdu);
		check_cond("wipe encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);

		/* Watches the secrets while the server handles the request. */
		watch_reset();
		watch_add(pw_u16, sizeof(pw_u16));
		watch_add(ctx.nt_hash, sizeof(ctx.nt_hash));
		watch_add(ntowf, sizeof(ntowf));
		watch_add(exported_key, sizeof(exported_key));
		wrap_free_watch = 1;
		error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
					       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
		wrap_free_watch = 0;
		check_cond("wipe step3 stack clean", stack_scan_fn() == 0);
		if (mode == 1 || mode == 2) {
			check_cond("wipe step3 failed as expected", error == RDP_ERR_AUTH);
		} else {
			check_cond("wipe step3 ok", error == RDP_OK);
			if (mode == 0) {
				rdp_buf_clear(&creds_der);
				check_cond("wipe encode creds", rdp_ts_credentials_encode("TEST", "tester", "correct-pw", &creds_der) == RDP_OK);
				check_cond("wipe seal creds", rdp_ntlm_seal_message(&cli_tx, creds_der.data, creds_der.len, &auth_sealed) == RDP_OK);
			} else {
				/* Malformed DER carrying the UTF-16 password bytes after an invalid tag. */
				rdp_buf_clear(&creds_der);
				(void)rdp_buf_append(&creds_der, "\x30\x16\x05\x00", 4U);
				(void)rdp_buf_append(&creds_der, pw_u16, sizeof(pw_u16));
				check_cond("wipe seal bad creds", rdp_ntlm_seal_message(&cli_tx, creds_der.data, creds_der.len, &auth_sealed) == RDP_OK);
			}

			/* Sends the sealed authInfo and watches again. */
			memset(&req, 0, sizeof(req));
			req.version = 6U;
			req.auth_info = auth_sealed.data;
			req.auth_info_len = auth_sealed.len;
			rdp_buf_clear(&pdu);
			check_cond("wipe encode authInfo", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
			wrap_free_watch = 1;
			error = rdp_credssp_handle_pdu(&cs, &st, pdu.data, pdu.len, fake_pk, sizeof(fake_pk),
						       srv_test_lookup, srv_test_auth, &ctx, srv_capture_send, &ctx);
			wrap_free_watch = 0;
			check_cond("wipe step4 result", mode == 0 ? error == RDP_OK : error == RDP_ERR_PROTO);
		}

		/* No freed block may still hold a watched secret. */
		check_cond("wipe freed heap clean across 4 paths", wrap_free_leaks == 0U);
		rdp_ntlm_seal_wipe(&cli_tx);
		rdp_credssp_wipe(&cs);
	}

	/* 3. rdp_server_destroy while CredSSP holds active session keys must wipe server->credssp before free. */
	memset(&scb, 0, sizeof(scb));
	scb.send_bytes = dummy_srv_send;
	scb.on_ntlm_lookup = srv_test_lookup;
	scb.on_auth_request = srv_test_auth;
	memset(&scfg, 0, sizeof(scfg));
	scfg.width = 640U;
	scfg.height = 480U;
	scfg.tls_cert_der = mini_cert;
	scfg.tls_cert_der_len = sizeof(mini_cert);
	srv = rdp_server_create(&scb, &ctx, &scfg);
	check_cond("srv_destroy create", srv != NULL);
	if (srv != NULL) {
		/* Takes the public key of the certificate and walks the server through CredSSP. */
		check_cond("srv_destroy extract pk", rdp_credssp_extract_pubkey(mini_cert, sizeof(mini_cert), &pk_ptr, &pk_len) == RDP_OK);
		rdp_buf_clear(&x224);
		check_cond("srv_destroy x224 cr", rdp_x224_encode_cr(&x224, RDP_NEG_PROTO_SSL | RDP_NEG_PROTO_HYBRID) == RDP_OK);
		check_cond("srv_destroy feed cr", rdp_server_feed(srv, x224.data, x224.len) == RDP_OK);
		check_cond("srv_destroy tls", rdp_server_tls_established(srv) == RDP_OK);
		memset(&req, 0, sizeof(req));
		req.version = 6U;
		req.nego_token = nego_msg;
		req.nego_token_len = sizeof(nego_msg);
		rdp_buf_clear(&pdu);
		check_cond("srv_destroy encode neg", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
		check_cond("srv_destroy feed neg", rdp_server_feed(srv, pdu.data, pdu.len) == RDP_OK);
		check_cond("srv_destroy decode chal", rdp_ts_request_decode(ctx.last_tx.data, ctx.last_tx.len, &chal_rsp) == RDP_OK &&
			   chal_rsp.nego_token != NULL && chal_rsp.nego_token_len >= 32U);
		if (chal_rsp.nego_token != NULL && chal_rsp.nego_token_len >= 32U) {
			build_test_authenticate(chal_rsp.nego_token + 24U, "correct-pw", exported_key, &auth_msg);
			rdp_ntlm_seal_init(&cli_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
			check_cond("srv_destroy binding", rdp_credssp_binding(0, nonce, pk_ptr, pk_len, binding) == RDP_OK);
			check_cond("srv_destroy seal pka", rdp_ntlm_seal_message(&cli_tx, binding, sizeof(binding), &pka_sealed) == RDP_OK);
			memset(&req, 0, sizeof(req));
			req.version = 6U;
			req.nego_token = auth_msg.data;
			req.nego_token_len = auth_msg.len;
			req.pub_key_auth = pka_sealed.data;
			req.pub_key_auth_len = pka_sealed.len;
			req.client_nonce = nonce;
			rdp_buf_clear(&pdu);
			check_cond("srv_destroy encode auth", rdp_ts_request_encode(&req, &pdu) == RDP_OK);
			check_cond("srv_destroy feed auth", rdp_server_feed(srv, pdu.data, pdu.len) == RDP_OK);

			/* Server now holds client_nonce and seal sign_key; destroy must wipe them before free(). */
			rdp_ntlm_derive_keys(exported_key, RDP_NTLM_CLIENT_TO_SERVER, srv_sign_key, srv_seal_key);
			watch_reset();
			watch_add(nonce, sizeof(nonce));
			watch_add(srv_sign_key, sizeof(srv_sign_key));
			wrap_free_watch = 1;
			rdp_server_destroy(srv);
			wrap_free_watch = 0;
			check_cond("srv_destroy wiped credssp secrets before free", wrap_free_leaks == 0U);
			rdp_ntlm_seal_wipe(&cli_tx);
			OPENSSL_cleanse(srv_sign_key, sizeof(srv_sign_key));
			OPENSSL_cleanse(srv_seal_key, sizeof(srv_seal_key));
		} else {
			rdp_server_destroy(srv);
		}
	}

	/* Wipes the keys and releases the buffers. */
	watch_reset();
	OPENSSL_cleanse(ntowf, sizeof(ntowf));
	rdp_buf_wipe(&ctx.last_tx);
	rdp_buf_wipe(&pdu);
	rdp_buf_wipe(&auth_msg);
	rdp_buf_wipe(&pka_sealed);
	rdp_buf_wipe(&creds_der);
	rdp_buf_wipe(&auth_sealed);
	rdp_buf_wipe(&srv_tx);
	rdp_buf_wipe(&x224);
}

/* Verifies RFC 5929 channel binding calculation across SHA-256, SHA-1->SHA-256, SHA-384, SHA-512, and unknown OIDs. */
static void
test_channel_binding(void)
{
	/* Minimal DER Certificates with different signatureAlgorithm OIDs. */
	static const uint8_t cert_rsa_sha256[24] = {
		0x30U, 0x16U, 0x30U, 0x03U, 0x02U, 0x01U, 0x01U,
		0x30U, 0x0BU, 0x06U, 0x09U, 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x0BU,
		0x03U, 0x02U, 0x00U, 0xAAU
	};
	static const uint8_t exp_rsa_sha256[16] = {
		0x30U, 0x4CU, 0x17U, 0xA3U, 0xD3U, 0x66U, 0xF2U, 0x0FU,
		0xD3U, 0x31U, 0x04U, 0xD4U, 0x1DU, 0xA7U, 0xC6U, 0x6FU
	};
	static const uint8_t cert_rsa_sha1[24] = {
		0x30U, 0x16U, 0x30U, 0x03U, 0x02U, 0x01U, 0x01U,
		0x30U, 0x0BU, 0x06U, 0x09U, 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x05U,
		0x03U, 0x02U, 0x00U, 0xAAU
	};
	static const uint8_t exp_rsa_sha1[16] = {
		0x2FU, 0x67U, 0x1EU, 0xCFU, 0x08U, 0xFAU, 0x11U, 0x32U,
		0x1EU, 0x7EU, 0x4FU, 0x96U, 0x22U, 0x50U, 0x0EU, 0xF6U
	};
	static const uint8_t cert_ecdsa_sha384[23] = {
		0x30U, 0x15U, 0x30U, 0x03U, 0x02U, 0x01U, 0x01U,
		0x30U, 0x0AU, 0x06U, 0x08U, 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x03U, 0x03U,
		0x03U, 0x02U, 0x00U, 0xAAU
	};
	static const uint8_t exp_ecdsa_sha384[16] = {
		0xB7U, 0x62U, 0x6BU, 0x92U, 0x74U, 0x92U, 0xC7U, 0x3DU,
		0x5FU, 0x30U, 0x2CU, 0x66U, 0x4DU, 0x2CU, 0x03U, 0xE6U
	};
	static const uint8_t cert_rsa_sha512[24] = {
		0x30U, 0x16U, 0x30U, 0x03U, 0x02U, 0x01U, 0x01U,
		0x30U, 0x0BU, 0x06U, 0x09U, 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x0DU,
		0x03U, 0x02U, 0x00U, 0xAAU
	};
	static const uint8_t exp_rsa_sha512[16] = {
		0x45U, 0x19U, 0xF6U, 0xC3U, 0x6DU, 0x6AU, 0xCEU, 0xBCU,
		0x9FU, 0x2DU, 0x64U, 0x7AU, 0x45U, 0xBBU, 0x16U, 0xB8U
	};
	/* RSA-PSS (1.2.840.113549.1.1.10) is unsupported and must return 0. */
	static const uint8_t cert_rsapss[24] = {
		0x30U, 0x16U, 0x30U, 0x03U, 0x02U, 0x01U, 0x01U,
		0x30U, 0x0BU, 0x06U, 0x09U, 0x2AU, 0x86U, 0x48U, 0x86U, 0xF7U, 0x0DU, 0x01U, 0x01U, 0x0AU,
		0x03U, 0x02U, 0x00U, 0xAAU
	};
	static const uint8_t zeros16[16] = { 0U };
	static const char prefix[] = "tls-server-end-point:";
	uint8_t got[16];
	uint8_t built[16];
	uint8_t digest[64];
	uint8_t len_le[4];
	unsigned int dlen;
	const EVP_MD *md;
	const EVP_MD *md_512;
	struct rdp_ntlm_part parts[4];
	int ok;

	/* Checks RSA-SHA256 against both an independent constant and component-built value. */
	ok = rdp_credssp_channel_binding(cert_rsa_sha256, sizeof(cert_rsa_sha256), got);
	check_cond("channel_binding rsa-sha256 ok", ok == 1);
	check_bytes("channel_binding rsa-sha256 value", got, exp_rsa_sha256, 16U);
	dlen = 0U;
	md = EVP_sha256();
	check_cond("channel_binding evp sha256",
		   EVP_Digest(cert_rsa_sha256, sizeof(cert_rsa_sha256), digest, &dlen, md, NULL) == 1 && dlen == 32U);
	len_le[0] = (uint8_t)(21U + 32U);
	len_le[1] = 0U;
	len_le[2] = 0U;
	len_le[3] = 0U;
	parts[0].data = zeros16;
	parts[0].len = 16U;
	parts[1].data = len_le;
	parts[1].len = 4U;
	parts[2].data = (const uint8_t *)prefix;
	parts[2].len = 21U;
	parts[3].data = digest;
	parts[3].len = 32U;
	rdp_md5(parts, 4U, built);
	check_bytes("channel_binding rsa-sha256 from parts", got, built, 16U);

	/* Checks SHA-1 signature hashes with SHA-256 per RFC 5929 section 4.1. */
	ok = rdp_credssp_channel_binding(cert_rsa_sha1, sizeof(cert_rsa_sha1), got);
	check_cond("channel_binding rsa-sha1 ok", ok == 1);
	check_bytes("channel_binding rsa-sha1 value", got, exp_rsa_sha1, 16U);

	/* Checks ECDSA-SHA384 against independent SHA-384 channel binding value. */
	ok = rdp_credssp_channel_binding(cert_ecdsa_sha384, sizeof(cert_ecdsa_sha384), got);
	check_cond("channel_binding ecdsa-sha384 ok", ok == 1);
	check_bytes("channel_binding ecdsa-sha384 value", got, exp_ecdsa_sha384, 16U);

	/* Checks RSA-SHA512 against both constant and component-built value. */
	ok = rdp_credssp_channel_binding(cert_rsa_sha512, sizeof(cert_rsa_sha512), got);
	check_cond("channel_binding rsa-sha512 ok", ok == 1);
	check_bytes("channel_binding rsa-sha512 value", got, exp_rsa_sha512, 16U);
	dlen = 0U;
	md_512 = EVP_sha512();
	check_cond("channel_binding evp sha512",
		   EVP_Digest(cert_rsa_sha512, sizeof(cert_rsa_sha512), digest, &dlen, md_512, NULL) == 1 && dlen == 64U);
	len_le[0] = (uint8_t)(21U + 64U);
	parts[3].len = 64U;
	rdp_md5(parts, 4U, built);
	check_bytes("channel_binding rsa-sha512 from parts", got, built, 16U);

	/* Checks unknown signature OID (RSA-PSS) and truncated DER return 0. */
	ok = rdp_credssp_channel_binding(cert_rsapss, sizeof(cert_rsapss), got);
	check_cond("channel_binding rsa-pss returns 0", ok == 0);
	ok = rdp_credssp_channel_binding(cert_rsa_sha256, sizeof(cert_rsa_sha256) - 1U, got);
	check_cond("channel_binding truncated cert returns 0", ok == 0);
	ok = rdp_credssp_channel_binding(NULL, 0U, got);
	check_cond("channel_binding NULL returns 0", ok == 0);
}

/* Answers the server with the hash of whatever account the test expects. */
static int
dyn_test_lookup(
	void *ctx,
	const char *domain,
	const char *user,
	uint8_t out_hash[16])
{
	struct dyn_lookup_ctx *d;
	int diff;

	/* Accepts only the expected user. */
	d = (struct dyn_lookup_ctx *)ctx;
	diff = strcmp(user, d->expected_user);
	if (diff != 0)
		return -1;

	/* The domain is compared only when the test asks for it. */
	if (d->check_domain != 0) {
		diff = strcmp(domain, d->expected_domain);
		if (diff != 0)
			return -1;
	}

	/* Answers with the account's hash. */
	memcpy(out_hash, d->base.nt_hash, 16U);
	return 0;
}

/* Helper building a custom CHALLENGE_MESSAGE with caller-supplied flags and raw AV_PAIR bytes. */
static void
build_custom_challenge(
	uint32_t flags,
	const uint8_t srv_chal[8],
	const uint8_t *av_bytes,
	size_t av_len,
	struct rdp_buf *out)
{
	static const uint8_t tname[12] = { 'Z', 0U, 'E', 0U, 'D', 0U, 'B', 0U, 'S', 0U, 'D', 0U };
	static const uint8_t ver[8] = { 10U, 0U, 0U, 0U, 0U, 0U, 0U, 15U };
	uint32_t tinfo_off;

	/* Writes the CHALLENGE with the target name and the AV pairs after the header. */
	tinfo_off = 56U + (uint32_t)sizeof(tname);
	rdp_buf_clear(out);
	(void)rdp_buf_append(out, "NTLMSSP\0", 8U);
	(void)rdp_buf_append_u32_le(out, RDP_NTLM_MSG_CHALLENGE);
	(void)rdp_buf_append_u16_le(out, (uint16_t)sizeof(tname));
	(void)rdp_buf_append_u16_le(out, (uint16_t)sizeof(tname));
	(void)rdp_buf_append_u32_le(out, 56U);
	(void)rdp_buf_append_u32_le(out, flags);
	(void)rdp_buf_append(out, srv_chal, 8U);
	(void)rdp_buf_append_zeros(out, 8U);
	(void)rdp_buf_append_u16_le(out, (uint16_t)av_len);
	(void)rdp_buf_append_u16_le(out, (uint16_t)av_len);
	(void)rdp_buf_append_u32_le(out, tinfo_off);
	(void)rdp_buf_append(out, ver, sizeof(ver));
	(void)rdp_buf_append(out, tname, sizeof(tname));
	(void)rdp_buf_append(out, av_bytes, av_len);
}

/* Exercises the CredSSP NLA client against the server across full flows, flags, AV pairs, versions, SPNEGO, NLMP 4.2.4.3, and wiping. */
static void
test_nla_client_roundtrip(void)
{
	static const uint8_t fake_pk[16] = {
		0x30U, 0x0EU, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x02U,
		0x04U, 0x06U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U
	};
	static const uint8_t test_cb[16] = {
		0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U, 0xA6U, 0xA7U, 0xA8U,
		0xB1U, 0xB2U, 0xB3U, 0xB4U, 0xB5U, 0xB6U, 0xB7U, 0xB8U
	};
	static const uint8_t srv_chal_fixed[8] = {
		0x01U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU
	};
	/* Exact CHALLENGE_MESSAGE from MS-NLMP section 4.2.4.3 (104 bytes, no MsvAvTimestamp). */
	static const uint8_t nlmp_4243_chal[104] = {
		0x4EU, 0x54U, 0x4CU, 0x4DU, 0x53U, 0x53U, 0x50U, 0x00U,
		0x02U, 0x00U, 0x00U, 0x00U, 0x0CU, 0x00U, 0x0CU, 0x00U,
		0x38U, 0x00U, 0x00U, 0x00U, 0x33U, 0x82U, 0x8AU, 0xE2U,
		0x01U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x24U, 0x00U, 0x24U, 0x00U, 0x44U, 0x00U, 0x00U, 0x00U,
		0x06U, 0x00U, 0x70U, 0x17U, 0x00U, 0x00U, 0x00U, 0x0FU,
		0x53U, 0x00U, 0x65U, 0x00U, 0x72U, 0x00U, 0x76U, 0x00U,
		0x65U, 0x00U, 0x72U, 0x00U, 0x02U, 0x00U, 0x0CU, 0x00U,
		0x44U, 0x00U, 0x6FU, 0x00U, 0x6DU, 0x00U, 0x61U, 0x00U,
		0x69U, 0x00U, 0x6EU, 0x00U, 0x01U, 0x00U, 0x0CU, 0x00U,
		0x53U, 0x00U, 0x65U, 0x00U, 0x72U, 0x00U, 0x76U, 0x00U,
		0x65U, 0x00U, 0x72U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint32_t req_flags[8] = {
		RDP_NTLM_FLAG_UNICODE,
		RDP_NTLM_FLAG_SIGN,
		RDP_NTLM_FLAG_SEAL,
		RDP_NTLM_FLAG_NTLM,
		RDP_NTLM_FLAG_EXT_SESSION_SEC,
		RDP_NTLM_FLAG_TARGET_INFO,
		RDP_NTLM_FLAG_128,
		RDP_NTLM_FLAG_KEY_EXCH
	};
	static const struct {
		const char *label;
		const char *in_dom;
		const char *in_usr;
		const char *exp_dom;
		const char *exp_usr;
		const char *pw;
		int use_cb;
	} user_cases[] = {
		{ "plain domain+user", "CORP", "alice", "CORP", "alice", "Secret-PW-1", 1 },
		{ "split backslash", "", "CORP\\bob", "CORP", "bob", "Secret-PW-2", 1 },
		{ "no split at-sign", "", "carol@corp.example", "", "carol@corp.example", "Secret-PW-3", 0 },
		{ "no split two backslashes", "", "A\\B\\C", "", "A\\B\\C", "Secret-PW-4", 1 },
		{ "unicode greek user", "", "\xce\xb3\xce\xb9\xcf\x8e\xcf\x81\xce\xb3\xce\xbf\xcf\x82", "",
		  "\xce\xb3\xce\xb9\xcf\x8e\xcf\x81\xce\xb3\xce\xbf\xcf\x82", "Secret-PW-5", 1 }
	};
	static const uint8_t extra_nego[4] = { 0xA1U, 0x02U, 0x05U, 0x00U };
	static const uint8_t u_u16[10] = { 'a', 0U, 'l', 0U, 'i', 0U, 'c', 0U, 'e', 0U };
	static const uint8_t d_u16[8] = { 'C', 0U, 'O', 0U, 'R', 0U, 'P', 0U };
	static const uint32_t err_codes[3] = { 0xC000006DU, 0xC0000071U, 0xC0000234U };
	int (*volatile stack_scan_fn)(void);
	struct rdp_nla_client *nla;
	struct rdp_credssp cs;
	enum rdp_server_state st;
	struct dyn_lookup_ctx dctx;
	struct rdp_buf cli_out;
	struct rdp_buf srv_pdu;
	struct rdp_buf chal_buf;
	struct rdp_buf spnego_buf;
	struct rdp_buf av_buf;
	struct rdp_ts_request ts;
	struct rdp_ts_request mod;
	enum rdp_nla_step step;
	struct rdp_failure fail;
	size_t i;
	uint8_t pw_u16[32];
	size_t pw_len;
	size_t k;
	uint32_t bad_flags;
	uint32_t bad_ver;
	const uint8_t *lm_ptr;
	const uint8_t *nt_ptr;
	size_t lm_len;
	size_t nt_len;
	size_t av_off;
	uint16_t aid;
	uint16_t alen;
	int saw_flags;
	int saw_cb;
	int saw_target;
	uint8_t wrong_hash[32];
	struct rdp_buf bad_sealed;
	struct rdp_ntlm_seal srv_tx_at0;
	const uint8_t *nt_resp;
	const uint8_t *sess_raw;
	size_t sess_len;
	uint8_t ntowf_k[16];
	uint8_t base_k[16];
	uint8_t exp_k[16];
	struct rdp_ntlm_part parts[1];
	struct rdp_rc4 rc4;
	int error;

	/* Starts the buffers and the stack scanner. */
	stack_scan_fn = scan_stack_for_secrets;
	rdp_buf_init(&cli_out);
	rdp_buf_init(&srv_pdu);
	rdp_buf_init(&chal_buf);
	rdp_buf_init(&spnego_buf);
	rdp_buf_init(&av_buf);
	rdp_buf_init(&dctx.base.last_tx);

	/* 1. Full in-memory client <-> server roundtrip across user splitting, Unicode, and channel binding. */
	for (i = 0U; i < sizeof(user_cases) / sizeof(user_cases[0]); i++) {
		/* Starts a server that expects this account. */
		memset(&cs, 0, sizeof(cs));
		st = RDP_SRV_WAIT_CREDSSP_NEG;
		dctx.base.auth_called = 0;
		dctx.check_domain = 1;
		snprintf(dctx.expected_domain, sizeof(dctx.expected_domain), "%s", user_cases[i].exp_dom);
		snprintf(dctx.expected_user, sizeof(dctx.expected_user), "%s", user_cases[i].exp_usr);
		rdp_ntlm_nt_hash(user_cases[i].pw, dctx.base.nt_hash);

		/* Builds the password as UTF-16LE. */
		pw_len = strlen(user_cases[i].pw);
		for (k = 0U; k < pw_len; k++) {
			pw_u16[k * 2U] = (uint8_t)user_cases[i].pw[k];
			pw_u16[k * 2U + 1U] = 0U;
		}

		/* Watches the password in both forms and the NT hash. */
		watch_reset();
		watch_add(user_cases[i].pw, pw_len);
		watch_add(pw_u16, pw_len * 2U);
		watch_add(dctx.base.nt_hash, 16U);

		/* The client sends NEGOTIATE. */
		wrap_free_watch = 1;
		nla = rdp_nla_client_new(user_cases[i].in_dom, user_cases[i].in_usr,
					 user_cases[i].pw, "desk.example",
					 fake_pk, sizeof(fake_pk),
					 user_cases[i].use_cb ? test_cb : NULL);
		check_cond(user_cases[i].label, nla != NULL);
		error = rdp_nla_client_start(nla, &cli_out);
		check_cond("nla_rt start ok", error == RDP_OK);
		wrap_free_watch = 0;

		/* The server answers with its CHALLENGE. */
		error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len,
					       fake_pk, sizeof(fake_pk),
					       dyn_test_lookup, srv_test_auth, &dctx,
					       srv_capture_send, &dctx.base);
		check_cond("nla_rt srv step1 ok", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_AUTH);

		/* The client answers with AUTHENTICATE and pubKeyAuth. */
		wrap_free_watch = 1;
		error = rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len,
					    &cli_out, &step, &fail);
		wrap_free_watch = 0;
		check_cond("nla_rt cli step2 ok", error == RDP_OK && step == RDP_NLA_SEND && fail.kind == RDP_FAIL_NONE);
		check_cond("nla_rt cli step2 stack clean", stack_scan_fn() == 0);

		/* Server verifies NTProofStr, MIC (because server sent Timestamp), and pubKeyAuth. */
		error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len,
					       fake_pk, sizeof(fake_pk),
					       dyn_test_lookup, srv_test_auth, &dctx,
					       srv_capture_send, &dctx.base);
		check_cond("nla_rt srv step2 (incl MIC) ok", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);

		/* Also injects an extra negoToken on step 2 for case 0 to confirm client ignores it. */
		if (i == 0U) {
			check_cond("nla_rt decode srv pka", rdp_ts_request_decode(dctx.base.last_tx.data, dctx.base.last_tx.len, &ts) == RDP_OK);
			mod = ts;
			mod.nego_token = extra_nego;
			mod.nego_token_len = sizeof(extra_nego);
			rdp_buf_clear(&srv_pdu);
			check_cond("nla_rt re-encode srv pka+nego", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
			wrap_free_watch = 1;
			error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
			wrap_free_watch = 0;
		} else {
			wrap_free_watch = 1;
			error = rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len,
						    &cli_out, &step, &fail);
			wrap_free_watch = 0;
		}

		/* The client accepts the server's key and sends the credentials. */
		check_cond("nla_rt cli step3 ok", error == RDP_OK && step == RDP_NLA_DONE && fail.kind == RDP_FAIL_NONE);

		/* The server takes the credentials. */
		error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len,
					       fake_pk, sizeof(fake_pk),
					       dyn_test_lookup, srv_test_auth, &dctx,
					       srv_capture_send, &dctx.base);
		check_cond("nla_rt srv step3 creds ok",
			   error == RDP_OK && dctx.base.auth_called == 1 &&
			   strcmp(dctx.base.dom, user_cases[i].exp_dom) == 0 &&
			   strcmp(dctx.base.usr, user_cases[i].exp_usr) == 0 &&
			   strcmp(dctx.base.pwd, user_cases[i].pw) == 0);

		/* Frees the client while watching for leaked secrets. */
		wrap_free_watch = 1;
		rdp_nla_client_free(nla);
		wrap_free_watch = 0;
		check_cond("nla_rt cli no leaked secrets", wrap_free_leaks == 0U);
		rdp_credssp_wipe(&cs);
	}

	/* Stops watching. */
	watch_reset();

	/* 2. Dropping each of the 8 required CHALLENGE flags one by one must fail with RDP_FAIL_PROTOCOL. */
	rdp_buf_clear(&av_buf);
	(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
	(void)rdp_buf_append_u16_le(&av_buf, 4U);
	(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
	(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
	(void)rdp_buf_append_u16_le(&av_buf, 4U);
	(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
	(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_EOL);
	(void)rdp_buf_append_u16_le(&av_buf, 0U);
	for (i = 0U; i < 8U; i++) {
		/* Offers every required flag but this one. */
		bad_flags = RDP_NTLM_REQUIRED_CHAL_FLAGS & (~req_flags[i]);
		nla = rdp_nla_client_new("CORP", "alice", "pw", "host", fake_pk, sizeof(fake_pk), NULL);
		check_cond("dropflag start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
		build_custom_challenge(bad_flags, srv_chal_fixed, av_buf.data, av_buf.len, &chal_buf);
		memset(&mod, 0, sizeof(mod));
		mod.version = 6U;
		mod.nego_token = chal_buf.data;
		mod.nego_token_len = chal_buf.len;
		rdp_buf_clear(&srv_pdu);
		check_cond("dropflag enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
		error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
		check_cond("dropflag rejected RDP_FAIL_PROTOCOL", error != RDP_OK && fail.kind == RDP_FAIL_PROTOCOL);
		rdp_nla_client_free(nla);
	}

	/* 3. Five+ malformed AV pair cases: no EOL, duplicate id, overrun, missing id 1/2, bad timestamp length. */
	for (i = 0U; i < 6U; i++) {
		rdp_buf_clear(&av_buf);
		if (i == 0U) {
			/* Missing MsvAvEOL. */
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
		} else if (i == 1U) {
			/* Duplicate AV id (two MsvAvNbComputerName). */
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_EOL);
			(void)rdp_buf_append_u16_le(&av_buf, 0U);
		} else if (i == 2U) {
			/* Value length overflows TargetInfo slice. */
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
			(void)rdp_buf_append_u16_le(&av_buf, 40U);
			(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
		} else if (i == 3U) {
			/* Missing MsvAvNbComputerName (1). */
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_EOL);
			(void)rdp_buf_append_u16_le(&av_buf, 0U);
		} else if (i == 4U) {
			/* Missing MsvAvNbDomainName (2). */
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_EOL);
			(void)rdp_buf_append_u16_le(&av_buf, 0U);
		} else {
			/* MsvAvTimestamp with length 4 instead of 8. */
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_TIMESTAMP);
			(void)rdp_buf_append_u16_le(&av_buf, 4U);
			(void)rdp_buf_append_zeros(&av_buf, 4U);
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_EOL);
			(void)rdp_buf_append_u16_le(&av_buf, 0U);
		}

		/* Feeds a client the CHALLENGE with these pairs. */
		nla = rdp_nla_client_new("CORP", "alice", "pw", "host", fake_pk, sizeof(fake_pk), NULL);
		check_cond("badav start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
		build_custom_challenge(RDP_NTLM_REQUIRED_CHAL_FLAGS, srv_chal_fixed, av_buf.data, av_buf.len, &chal_buf);
		memset(&mod, 0, sizeof(mod));
		mod.version = 6U;
		mod.nego_token = chal_buf.data;
		mod.nego_token_len = chal_buf.len;
		rdp_buf_clear(&srv_pdu);
		check_cond("badav enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
		error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
		check_cond("badav rejected RDP_FAIL_PROTOCOL", error != RDP_OK && fail.kind == RDP_FAIL_PROTOCOL);
		rdp_nla_client_free(nla);
	}

	/* 4. Timestamp present vs absent (LM shape, MIC zero vs nonzero, and stripping server AV 6/9/10). */
	for (i = 0U; i < 2U; i++) {
		/* Builds a TargetInfo carrying pairs the client must replace. */
		rdp_buf_clear(&av_buf);
		(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_DOMAIN);
		(void)rdp_buf_append_u16_le(&av_buf, 4U);
		(void)rdp_buf_append(&av_buf, "D\0M\0", 4U);
		(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_NB_COMPUTER);
		(void)rdp_buf_append_u16_le(&av_buf, 4U);
		(void)rdp_buf_append(&av_buf, "S\0V\0", 4U);
		/* Server bogus AV 6/9/10 must be stripped by client. */
		(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_FLAGS);
		(void)rdp_buf_append_u16_le(&av_buf, 4U);
		(void)rdp_buf_append_u32_le(&av_buf, 0x12345678U);
		(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_TARGET_NAME);
		(void)rdp_buf_append_u16_le(&av_buf, 4U);
		(void)rdp_buf_append(&av_buf, "X\0Y\0", 4U);
		(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_CHANNEL_BINDINGS);
		(void)rdp_buf_append_u16_le(&av_buf, 16U);
		(void)rdp_buf_append_zeros(&av_buf, 16U);
		if (i == 1U) {
			(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_TIMESTAMP);
			(void)rdp_buf_append_u16_le(&av_buf, 8U);
			(void)rdp_buf_append(&av_buf, "\x01\x02\x03\x04\x05\x06\x07\x08", 8U);
		}

		/* Ends the list. */
		(void)rdp_buf_append_u16_le(&av_buf, RDP_NTLM_AV_EOL);
		(void)rdp_buf_append_u16_le(&av_buf, 0U);

		/* Runs the client over this CHALLENGE. */
		nla = rdp_nla_client_new("CORP", "alice", "Password", "myhost", fake_pk, sizeof(fake_pk), test_cb);
		check_cond("ts_case start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
		build_custom_challenge(RDP_NTLM_REQUIRED_CHAL_FLAGS, srv_chal_fixed, av_buf.data, av_buf.len, &chal_buf);
		memset(&mod, 0, sizeof(mod));
		mod.version = 6U;
		mod.nego_token = chal_buf.data;
		mod.nego_token_len = chal_buf.len;
		rdp_buf_clear(&srv_pdu);
		check_cond("ts_case enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
		error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
		check_cond("ts_case feed ok", error == RDP_OK && step == RDP_NLA_SEND);
		check_cond("ts_case decode auth ts", rdp_ts_request_decode(cli_out.data, cli_out.len, &ts) == RDP_OK &&
			   ts.nego_token != NULL && ts.nego_token_len >= 88U);
		check_cond("ts_case read lm", rdp_ntlm_read_secbuf(ts.nego_token, ts.nego_token_len, 12U, &lm_ptr, &lm_len) == RDP_OK && lm_len == 24U);
		check_cond("ts_case read nt", rdp_ntlm_read_secbuf(ts.nego_token, ts.nego_token_len, 20U, &nt_ptr, &nt_len) == RDP_OK && nt_len >= 48U);
		if (i == 1U) {
			check_cond("ts present: LM is 24 zeros", all_zero(lm_ptr, 24U));
			check_cond("ts present: MIC is nonzero", !all_zero(ts.nego_token + 72U, 16U));
		} else {
			check_cond("ts absent: LM is nonzero LMv2", !all_zero(lm_ptr, 24U));
			check_cond("ts absent: MIC is 16 zeros", all_zero(ts.nego_token + 72U, 16U));
		}

		/* Checks AV pairs inside client NT blob: 6 present only when ts==1, 10 equals test_cb, 9 equals TERMSRV/myhost. */
		saw_flags = 0;
		saw_cb = 0;
		saw_target = 0;
		av_off = 44U;
		while (nt_len - av_off >= 4U) {
			/* Reads the pair's id and length. */
			aid = (uint16_t)nt_ptr[av_off] | ((uint16_t)nt_ptr[av_off + 1U] << 8);
			alen = (uint16_t)nt_ptr[av_off + 2U] | ((uint16_t)nt_ptr[av_off + 3U] << 8);
			av_off += 4U;
			if (aid == RDP_NTLM_AV_EOL)
				break;

			/* Counts the pairs under test. */
			if (aid == RDP_NTLM_AV_FLAGS) {
				saw_flags++;
				check_cond("ts_case av6 is 0x02", alen == 4U && nt_ptr[av_off] == 2U && nt_ptr[av_off + 1U] == 0U);
			} else if (aid == RDP_NTLM_AV_CHANNEL_BINDINGS) {
				saw_cb++;
				check_cond("ts_case av10 matches test_cb", alen == 16U && memcmp(nt_ptr + av_off, test_cb, 16U) == 0);
			} else if (aid == RDP_NTLM_AV_TARGET_NAME) {
				saw_target++;
				check_cond("ts_case av9 length TERMSRV/myhost", alen == 28U);
			}

			/* Steps to the next pair. */
			av_off += alen;
		}

		/* Each pair appears the expected number of times. */
		check_cond("ts_case av6 count", saw_flags == (i == 1U ? 1 : 0));
		check_cond("ts_case av10 count", saw_cb == 1);
		check_cond("ts_case av9 count", saw_target == 1);
		rdp_nla_client_free(nla);
	}

	/* 5. CredSSP server versions 2 and 4 must fail with RDP_FAIL_CREDSSP_VERSION. */
	for (i = 0U; i < 2U; i++) {
		/* Sends a CHALLENGE under one of the two old versions. */
		bad_ver = (i == 0U) ? 2U : 4U;
		nla = rdp_nla_client_new("CORP", "alice", "pw", "host", fake_pk, sizeof(fake_pk), NULL);
		check_cond("oldver start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
		memset(&mod, 0, sizeof(mod));
		mod.version = bad_ver;
		mod.nego_token = nlmp_4243_chal;
		mod.nego_token_len = sizeof(nlmp_4243_chal);
		rdp_buf_clear(&srv_pdu);
		check_cond("oldver enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
		error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
		check_cond("oldver rejected RDP_FAIL_CREDSSP_VERSION",
			   error == RDP_ERR_UNSUPPORTED && fail.kind == RDP_FAIL_CREDSSP_VERSION && fail.code == bad_ver);
		rdp_nla_client_free(nla);
	}

	/* 6. Server pubKeyAuth 1-bit ciphertext flip must fail with RDP_FAIL_SERVER_KEY and emit no authInfo. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	dctx.check_domain = 0;
	snprintf(dctx.expected_user, sizeof(dctx.expected_user), "alice");
	rdp_ntlm_nt_hash("Password", dctx.base.nt_hash);
	nla = rdp_nla_client_new("CORP", "alice", "Password", "host", fake_pk, sizeof(fake_pk), NULL);
	check_cond("pka_flip start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	check_cond("pka_flip srv1", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
							   dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	check_cond("pka_flip cli2", rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len, &cli_out, &step, &fail) == RDP_OK);
	check_cond("pka_flip srv2", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
							   dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	rdp_buf_clear(&srv_pdu);
	check_cond("pka_flip copy", rdp_buf_append(&srv_pdu, dctx.base.last_tx.data, dctx.base.last_tx.len) == RDP_OK);
	srv_pdu.data[srv_pdu.len - 1U] ^= 0x01U;
	error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
	check_cond("pka_flip ciphertext rejected RDP_FAIL_SERVER_KEY",
		   error == RDP_ERR_AUTH && fail.kind == RDP_FAIL_SERVER_KEY && cli_out.len == 0U);
	rdp_nla_client_free(nla);
	rdp_credssp_wipe(&cs);

	/* 6b. Exact 1-bit hash mismatch with VALID MAC (proves CRYPTO_memcmp check). */
	rdp_buf_init(&bad_sealed);
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	nla = rdp_nla_client_new("CORP", "alice", "Password", "host", fake_pk, sizeof(fake_pk), NULL);
	check_cond("pka_1bit start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	check_cond("pka_1bit srv1", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
							   dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	check_cond("pka_1bit cli2", rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len, &cli_out, &step, &fail) == RDP_OK);
	check_cond("pka_1bit dec cli2", rdp_ts_request_decode(cli_out.data, cli_out.len, &ts) == RDP_OK &&
		   ts.nego_token != NULL && ts.client_nonce != NULL);
	check_cond("pka_1bit read nt", rdp_ntlm_read_secbuf(ts.nego_token, ts.nego_token_len, 20U, &nt_resp, &nt_len) == RDP_OK && nt_len >= 16U);
	check_cond("pka_1bit read sess", rdp_ntlm_read_secbuf(ts.nego_token, ts.nego_token_len, 52U, &sess_raw, &sess_len) == RDP_OK && sess_len == 16U);
	rdp_ntlm_ntowf_v2(dctx.base.nt_hash, u_u16, sizeof(u_u16), d_u16, sizeof(d_u16), ntowf_k);
	parts[0].data = nt_resp;
	parts[0].len = 16U;
	rdp_hmac_md5(ntowf_k, 16U, parts, 1U, base_k);
	rdp_rc4_init(&rc4, base_k, 16U);
	rdp_rc4_crypt(&rc4, sess_raw, exp_k, 16U);
	rdp_rc4_wipe(&rc4);
	rdp_ntlm_seal_init(&srv_tx_at0, exp_k, RDP_NTLM_SERVER_TO_CLIENT);
	check_cond("pka_1bit binding", rdp_credssp_binding(1, ts.client_nonce, fake_pk, sizeof(fake_pk), wrong_hash) == RDP_OK);
	wrong_hash[31] ^= 0x01U;
	check_cond("pka_1bit seal", rdp_ntlm_seal_message(&srv_tx_at0, wrong_hash, sizeof(wrong_hash), &bad_sealed) == RDP_OK);
	memset(&mod, 0, sizeof(mod));
	mod.version = 6U;
	mod.pub_key_auth = bad_sealed.data;
	mod.pub_key_auth_len = bad_sealed.len;
	rdp_buf_clear(&srv_pdu);
	check_cond("pka_1bit enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
	error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
	check_cond("pka_1bit valid MAC wrong hash rejected RDP_FAIL_SERVER_KEY",
		   error == RDP_ERR_AUTH && fail.kind == RDP_FAIL_SERVER_KEY && cli_out.len == 0U);
	rdp_ntlm_seal_wipe(&srv_tx_at0);
	rdp_buf_wipe(&bad_sealed);
	OPENSSL_cleanse(ntowf_k, sizeof(ntowf_k));
	OPENSSL_cleanse(base_k, sizeof(base_k));
	OPENSSL_cleanse(exp_k, sizeof(exp_k));
	rdp_nla_client_free(nla);
	rdp_credssp_wipe(&cs);

	/* 7. Server errorCode at stage 1 (CHALLENGE), stage 2 (pubKeyAuth), and stage 3 (post-authInfo decode). */

	/* Stage 1 errorCode. */
	nla = rdp_nla_client_new("CORP", "alice", "Password", "host", fake_pk, sizeof(fake_pk), NULL);
	check_cond("err1 start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	memset(&mod, 0, sizeof(mod));
	mod.version = 6U;
	mod.error_code = err_codes[0];
	mod.has_error_code = 1;
	rdp_buf_clear(&srv_pdu);
	check_cond("err1 enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
	error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
	check_cond("err1 sign_in code", error == RDP_ERR_AUTH && fail.kind == RDP_FAIL_SIGN_IN && fail.code == err_codes[0]);
	rdp_nla_client_free(nla);

	/* Stage 2 errorCode (after CHALLENGE). */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	nla = rdp_nla_client_new("CORP", "alice", "Password", "host", fake_pk, sizeof(fake_pk), NULL);
	check_cond("err2 start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	check_cond("err2 srv1", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
						       dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	check_cond("err2 cli2", rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len, &cli_out, &step, &fail) == RDP_OK);
	memset(&mod, 0, sizeof(mod));
	mod.version = 6U;
	mod.error_code = err_codes[1];
	mod.has_error_code = 1;
	rdp_buf_clear(&srv_pdu);
	check_cond("err2 enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
	error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
	check_cond("err2 sign_in code", error == RDP_ERR_AUTH && fail.kind == RDP_FAIL_SIGN_IN && fail.code == err_codes[1]);
	rdp_nla_client_free(nla);
	rdp_credssp_wipe(&cs);

	/* Stage 3 (post-authInfo) errorCode TSRequest decodes cleanly. */
	memset(&mod, 0, sizeof(mod));
	mod.version = 6U;
	mod.error_code = err_codes[2];
	mod.has_error_code = 1;
	rdp_buf_clear(&srv_pdu);
	check_cond("err3 enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
	check_cond("err3 dec", rdp_ts_request_decode(srv_pdu.data, srv_pdu.len, &ts) == RDP_OK &&
		   ts.has_error_code == 1 && ts.error_code == err_codes[2]);

	/* 8. SPNEGO-wrapped CHALLENGE: client unwraps and computes MIC over raw CHALLENGE; server accepts. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	dctx.base.auth_called = 0;
	dctx.check_domain = 0;
	snprintf(dctx.expected_user, sizeof(dctx.expected_user), "alice");
	rdp_ntlm_nt_hash("Password", dctx.base.nt_hash);
	nla = rdp_nla_client_new("CORP", "alice", "Password", "host", fake_pk, sizeof(fake_pk), test_cb);
	check_cond("spnego_chal start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	check_cond("spnego_chal srv1", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
							      dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	check_cond("spnego_chal dec raw", rdp_ts_request_decode(dctx.base.last_tx.data, dctx.base.last_tx.len, &ts) == RDP_OK);
	rdp_buf_clear(&spnego_buf);
	check_cond("spnego_chal wrap", rdp_spnego_wrap_challenge(&spnego_buf, ts.nego_token, ts.nego_token_len) == RDP_OK);
	memset(&mod, 0, sizeof(mod));
	mod.version = 6U;
	mod.nego_token = spnego_buf.data;
	mod.nego_token_len = spnego_buf.len;
	rdp_buf_clear(&srv_pdu);
	check_cond("spnego_chal enc", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
	error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
	check_cond("spnego_chal cli2 ok", error == RDP_OK && step == RDP_NLA_SEND);
	error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
				       dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base);
	check_cond("spnego_chal srv2 (MIC over raw chal) ok", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);
	error = rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len, &cli_out, &step, &fail);
	check_cond("spnego_chal cli3 ok", error == RDP_OK && step == RDP_NLA_DONE);
	error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
				       dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base);
	check_cond("spnego_chal srv3 ok", error == RDP_OK && dctx.base.auth_called == 1);
	rdp_nla_client_free(nla);
	rdp_credssp_wipe(&cs);

	/* 9. MS-NLMP 4.2.4.3 exact CHALLENGE_MESSAGE (no Timestamp) produces AUTHENTICATE accepted by server. */
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_AUTH;
	cs.version = 6U;
	cs.ntlm_flags = 0xE28A8233U;
	memcpy(cs.server_challenge, srv_chal_fixed, 8U);
	dctx.base.auth_called = 0;
	dctx.check_domain = 1;
	snprintf(dctx.expected_domain, sizeof(dctx.expected_domain), "Domain");
	snprintf(dctx.expected_user, sizeof(dctx.expected_user), "User");
	rdp_ntlm_nt_hash("Password", dctx.base.nt_hash);
	nla = rdp_nla_client_new("Domain", "User", "Password", "Server", fake_pk, sizeof(fake_pk), NULL);
	check_cond("nlmp4243 start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	memset(&mod, 0, sizeof(mod));
	mod.version = 6U;
	mod.nego_token = nlmp_4243_chal;
	mod.nego_token_len = sizeof(nlmp_4243_chal);
	rdp_buf_clear(&srv_pdu);
	check_cond("nlmp4243 enc chal", rdp_ts_request_encode(&mod, &srv_pdu) == RDP_OK);
	error = rdp_nla_client_feed(nla, srv_pdu.data, srv_pdu.len, &cli_out, &step, &fail);
	check_cond("nlmp4243 cli2 ok", error == RDP_OK && step == RDP_NLA_SEND);
	check_cond("nlmp4243 dec auth", rdp_ts_request_decode(cli_out.data, cli_out.len, &ts) == RDP_OK &&
		   ts.nego_token != NULL && ts.nego_token_len >= 88U);
	check_cond("nlmp4243 MIC zero (no timestamp)", all_zero(ts.nego_token + 72U, 16U));
	error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
				       dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base);
	check_cond("nlmp4243 srv2 accepted", error == RDP_OK && st == RDP_SRV_WAIT_CREDSSP_CREDS);
	error = rdp_nla_client_feed(nla, dctx.base.last_tx.data, dctx.base.last_tx.len, &cli_out, &step, &fail);
	check_cond("nlmp4243 cli3 ok", error == RDP_OK && step == RDP_NLA_DONE);
	error = rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
				       dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base);
	check_cond("nlmp4243 srv3 creds ok", error == RDP_OK && dctx.base.auth_called == 1 &&
		   strcmp(dctx.base.usr, "User") == 0 && strcmp(dctx.base.pwd, "Password") == 0);
	rdp_nla_client_free(nla);
	rdp_credssp_wipe(&cs);

	/* Wipes the buffers. */
	rdp_buf_wipe(&cli_out);
	rdp_buf_wipe(&srv_pdu);
	rdp_buf_wipe(&chal_buf);
	rdp_buf_wipe(&spnego_buf);
	rdp_buf_wipe(&av_buf);
	rdp_buf_wipe(&dctx.base.last_tx);
}

/* Deterministic xorshift32 PRNG for fixed-seed CredSSP fuzzing. */
static uint32_t
fuzz_next(
	uint32_t *state)
{
	uint32_t x;

	/* One xorshift32 step. */
	x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

/* Mutates 1..4 bytes in the server's 3 CredSSP messages 20,000 times and verifies no crash or secret leak. */
static void
test_nla_client_fuzz(void)
{
	static const uint8_t fake_pk[16] = {
		0x30U, 0x0EU, 0x02U, 0x01U, 0x01U, 0x02U, 0x01U, 0x02U,
		0x04U, 0x06U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U
	};
	static const char fuzz_pw[] = "Fuzz-Secret-99";
	static const uint8_t fuzz_pw_u16[28] = {
		'F', 0U, 'u', 0U, 'z', 0U, 'z', 0U, '-', 0U, 'S', 0U, 'e', 0U,
		'c', 0U, 'r', 0U, 'e', 0U, 't', 0U, '-', 0U, '9', 0U, '9', 0U
	};
	struct rdp_credssp cs;
	enum rdp_server_state st;
	struct dyn_lookup_ctx dctx;
	struct rdp_nla_client *nla;
	struct rdp_buf cli_out;
	struct rdp_buf msg_chal;
	struct rdp_buf msg_pka;
	struct rdp_buf msg_err;
	struct rdp_buf mut;
	struct rdp_ts_request req;
	enum rdp_nla_step step;
	struct rdp_failure fail;
	uint32_t rng;
	unsigned iter;
	unsigned which;
	unsigned flips;
	unsigned f;
	size_t pos;
	size_t pw_len;
	int error;

	/* Captures one valid server CHALLENGE, one valid server pubKeyAuth, and one errorCode TSRequest. */
	rdp_buf_init(&cli_out);
	rdp_buf_init(&msg_chal);
	rdp_buf_init(&msg_pka);
	rdp_buf_init(&msg_err);
	rdp_buf_init(&mut);
	rdp_buf_init(&dctx.base.last_tx);
	memset(&cs, 0, sizeof(cs));
	st = RDP_SRV_WAIT_CREDSSP_NEG;
	dctx.check_domain = 0;
	snprintf(dctx.expected_user, sizeof(dctx.expected_user), "alice");
	rdp_ntlm_nt_hash(fuzz_pw, dctx.base.nt_hash);

	/* Runs the two handshake steps and saves the server's two replies. */
	nla = rdp_nla_client_new("CORP", "alice", fuzz_pw, "host", fake_pk, sizeof(fake_pk), NULL);
	check_cond("fuzz init start", rdp_nla_client_start(nla, &cli_out) == RDP_OK);
	check_cond("fuzz init srv1", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
							    dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	check_cond("fuzz save chal", rdp_buf_append(&msg_chal, dctx.base.last_tx.data, dctx.base.last_tx.len) == RDP_OK);
	check_cond("fuzz init cli2", rdp_nla_client_feed(nla, msg_chal.data, msg_chal.len, &cli_out, &step, &fail) == RDP_OK);
	check_cond("fuzz init srv2", rdp_credssp_handle_pdu(&cs, &st, cli_out.data, cli_out.len, fake_pk, sizeof(fake_pk),
							    dyn_test_lookup, srv_test_auth, &dctx, srv_capture_send, &dctx.base) == RDP_OK);
	check_cond("fuzz save pka", rdp_buf_append(&msg_pka, dctx.base.last_tx.data, dctx.base.last_tx.len) == RDP_OK);
	rdp_nla_client_free(nla);
	rdp_credssp_wipe(&cs);

	/* Builds a TSRequest that carries an errorCode. */
	memset(&req, 0, sizeof(req));
	req.version = 6U;
	req.error_code = 0xC000006DU;
	req.has_error_code = 1;
	check_cond("fuzz save err", rdp_ts_request_encode(&req, &msg_err) == RDP_OK);

	/* Watches freed blocks across all 20,000 mutated feeds for any unwiped secret. */
	watch_reset();
	pw_len = strlen(fuzz_pw);
	watch_add(fuzz_pw, pw_len);
	watch_add(fuzz_pw_u16, sizeof(fuzz_pw_u16));
	watch_add(dctx.base.nt_hash, 16U);

	/* Feeds a fresh client one mutated message per iteration. */
	rng = 0x5A17C3D1U;
	wrap_free_watch = 1;
	for (iter = 0U; iter < 20000U; iter++) {
		which = iter % 3U;
		rdp_buf_clear(&mut);
		if (which == 0U)
			(void)rdp_buf_append(&mut, msg_chal.data, msg_chal.len);
		else if (which == 1U)
			(void)rdp_buf_append(&mut, msg_pka.data, msg_pka.len);
		else
			(void)rdp_buf_append(&mut, msg_err.data, msg_err.len);

		/* Flips a few bytes of the message. */
		flips = 1U + (fuzz_next(&rng) % 4U);
		for (f = 0U; f < flips; f++) {
			pos = (size_t)(fuzz_next(&rng) % (uint32_t)mut.len);
			mut.data[pos] ^= (uint8_t)(1U + (fuzz_next(&rng) % 255U));
		}

		/* Feeds the mutated message at the stage that expects it. */
		nla = rdp_nla_client_new("CORP", "alice", fuzz_pw, "host", fake_pk, sizeof(fake_pk), NULL);
		if (nla != NULL) {
			/* Only a started client is fed. */
			error = rdp_nla_client_start(nla, &cli_out);
			if (error == RDP_OK) {
				if (which == 1U) {
					/* Advance cleanly to WAIT_PUBKEY before feeding mutated pubKeyAuth. */
					error = rdp_nla_client_feed(nla, msg_chal.data, msg_chal.len,
								    &cli_out, &step, &fail);
					if (error == RDP_OK) {
						(void)rdp_nla_client_feed(nla, mut.data, mut.len,
									  &cli_out, &step, &fail);
					}
				} else {
					(void)rdp_nla_client_feed(nla, mut.data, mut.len,
								  &cli_out, &step, &fail);
				}
			}

			/* Releases the client. */
			rdp_nla_client_free(nla);
		}
	}

	/* No freed block held a secret. */
	wrap_free_watch = 0;
	check_cond("fuzz 20000 iterations zero leaked secrets", wrap_free_leaks == 0U);
	watch_reset();

	/* Releases the buffers. */
	rdp_buf_wipe(&cli_out);
	rdp_buf_wipe(&msg_chal);
	rdp_buf_wipe(&msg_pka);
	rdp_buf_wipe(&msg_err);
	rdp_buf_wipe(&mut);
	rdp_buf_wipe(&dctx.base.last_tx);
}

/* Encodes one AUTHENTICATE of the fixed account with the fixed random values. */
static int
fixed_authenticate(
	const uint8_t *challenge_msg,
	size_t challenge_len,
	const char *password,
	const char *server_name,
	const uint8_t binding[16],
	struct rdp_buf *out,
	uint8_t key[16])
{
	struct rdp_ntlm_challenge chal;
	int error;

	/* Reads the fixed CHALLENGE the server sent. */
	error = rdp_ntlm_decode_challenge(challenge_msg, challenge_len, &chal);
	if (error != RDP_OK)
		return error;

	/* Encodes with the client challenge and then the session key fixed. */
	wrap_rand_bytes[0] = nla_fixed_client_challenge;
	wrap_rand_bytes[1] = nla_fixed_exported_key;
	wrap_rand_calls = 0;
	error = rdp_ntlm_encode_authenticate(&chal, NLA_FIXED_DOMAIN, NLA_FIXED_USER, password, server_name,
					     binding, nla_fixed_negotiate, sizeof(nla_fixed_negotiate),
					     challenge_msg, challenge_len, out, key);

	/* Gives the later tests the real random source back. */
	wrap_rand_bytes[0] = NULL;
	wrap_rand_bytes[1] = NULL;
	wrap_rand_calls = 0;

	/* Reports what the encoder said. */
	return error;
}

/* Compares AUTHENTICATE messages of the fixed account with bytes computed apart (MS-NLMP 3.3.2). */
static void
test_fixed_authenticate(void)
{
	struct rdp_buf out;
	uint8_t other_binding[16];
	uint8_t key[16];
	uint32_t lm_offset;
	uint16_t lm_len;
	int inside;
	int same;
	int error;

	/* Starts with an empty message and a zero key. */
	rdp_buf_init(&out);
	memset(key, 0, sizeof(key));

	/* A CHALLENGE with a Timestamp gives the whole fixed message and the fixed key. */
	error = fixed_authenticate(nla_fixed_challenge_time, sizeof(nla_fixed_challenge_time),
				   NLA_FIXED_PASSWORD, NLA_FIXED_SERVER, nla_fixed_binding, &out, key);
	check_cond("fixed authenticate encodes", error == RDP_OK);
	check_cond("fixed authenticate length", out.len == sizeof(nla_fixed_authenticate_time));
	if (out.len == sizeof(nla_fixed_authenticate_time)) {
		check_bytes("fixed authenticate message", out.data, nla_fixed_authenticate_time,
			    sizeof(nla_fixed_authenticate_time));
	}

	/* The exported key is the one the fixed random value gave. */
	check_bytes("fixed authenticate exported key", key, nla_fixed_exported_key, sizeof(key));

	/* Another server name changes those bytes. */
	error = fixed_authenticate(nla_fixed_challenge_time, sizeof(nla_fixed_challenge_time),
				   NLA_FIXED_PASSWORD, "PC-8.example", nla_fixed_binding, &out, key);
	check_cond("fixed authenticate with another server encodes", error == RDP_OK);
	same = is_fixed_message(&out);
	check_cond("fixed authenticate with another server differs", same == 0);

	/* Another channel binding changes those bytes. */
	memcpy(other_binding, nla_fixed_binding, sizeof(other_binding));
	other_binding[15] ^= 0x01U;
	error = fixed_authenticate(nla_fixed_challenge_time, sizeof(nla_fixed_challenge_time),
				   NLA_FIXED_PASSWORD, NLA_FIXED_SERVER, other_binding, &out, key);
	check_cond("fixed authenticate with another binding encodes", error == RDP_OK);
	same = is_fixed_message(&out);
	check_cond("fixed authenticate with another binding differs", same == 0);

	/* Another password changes those bytes. */
	error = fixed_authenticate(nla_fixed_challenge_time, sizeof(nla_fixed_challenge_time),
				   "another password", NLA_FIXED_SERVER, nla_fixed_binding, &out, key);
	check_cond("fixed authenticate with another password encodes", error == RDP_OK);
	same = is_fixed_message(&out);
	check_cond("fixed authenticate with another password differs", same == 0);

	/* Without a Timestamp only the LM response is compared, as the message carries the clock. */
	error = fixed_authenticate(nla_fixed_challenge_no_time, sizeof(nla_fixed_challenge_no_time),
				   NLA_FIXED_PASSWORD, NLA_FIXED_SERVER, nla_fixed_binding, &out, key);
	check_cond("fixed lm encodes", error == RDP_OK);

	/* Reads the LmChallengeResponseFields at offset 12 of the header. */
	lm_len = 0U;
	lm_offset = 0U;
	if (out.len >= 20U) {
		lm_len = (uint16_t)(out.data[12] | (out.data[13] << 8));
		lm_offset = (uint32_t)out.data[16] | ((uint32_t)out.data[17] << 8) |
			    ((uint32_t)out.data[18] << 16) | ((uint32_t)out.data[19] << 24);
	}

	/* The response the header names is 24 bytes and lies inside the message. */
	inside = 0;
	if (lm_len == sizeof(nla_fixed_lm_no_time) && out.len >= sizeof(nla_fixed_lm_no_time)) {
		if (lm_offset <= out.len - sizeof(nla_fixed_lm_no_time))
			inside = 1;
	}

	/* The response must lie inside the message and match. */
	check_cond("fixed lm response present", inside == 1);
	if (inside == 1) {
		check_bytes("fixed lm response", out.data + lm_offset, nla_fixed_lm_no_time,
			    sizeof(nla_fixed_lm_no_time));
	}

	/* Releases the message. */
	rdp_buf_free(&out);
}

/* Returns 1 when the message is the whole fixed AUTHENTICATE. */
static int
is_fixed_message(
	const struct rdp_buf *out)
{
	int diff;

	/* A message of another length is another message. */
	if (out->len != sizeof(nla_fixed_authenticate_time))
		return 0;

	/* Compares every byte. */
	diff = memcmp(out->data, nla_fixed_authenticate_time, sizeof(nla_fixed_authenticate_time));
	if (diff != 0)
		return 0;

	/* Succeeded: the message is the fixed one. */
	return 1;
}

/* A failed draw of either random value gives an error, an empty buffer and no key. */
static void
test_fixed_rand_failures(void)
{
	static const uint8_t zero_key[16];
	struct rdp_buf out;
	char label[64];
	uint8_t key[16];
	int draw;
	int error;

	/* Starts with an empty buffer. */
	rdp_buf_init(&out);

	/* Fails the client challenge first and then the session key. */
	for (draw = 1; draw <= 2; draw++) {
		/* Starts from a zero key and a buffer that still holds old bytes. */
		memset(key, 0, sizeof(key));
		rdp_buf_clear(&out);
		error = rdp_buf_append(&out, "stale", 5U);
		check_cond("fixed rand failure buffer ready", error == RDP_OK);

		/* Encodes with the named draw failing. */
		wrap_rand_fail_at = draw;
		error = fixed_authenticate(nla_fixed_challenge_time, sizeof(nla_fixed_challenge_time),
					   NLA_FIXED_PASSWORD, NLA_FIXED_SERVER, nla_fixed_binding, &out, key);
		wrap_rand_fail_at = 0;

		/* The caller is told, gets no bytes and no key. */
		snprintf(label, sizeof(label), "fixed rand failure of draw %d is an error", draw);
		check_cond(label, error != RDP_OK);
		snprintf(label, sizeof(label), "fixed rand failure of draw %d leaves no bytes", draw);
		check_cond(label, out.len == 0U);
		snprintf(label, sizeof(label), "fixed rand failure of draw %d leaves no key", draw);
		check_bytes(label, key, zero_key, sizeof(key));
	}

	/* Releases the buffer. */
	rdp_buf_free(&out);
}

/* Channel bindings of certificates around the padding edge of SHA-384 (RFC 5929 4.1, FIPS 180-4). */
static void
test_fixed_certificates(void)
{
	const struct nla_fixed_certificate *certificate;
	char label[64];
	uint8_t binding[16];
	size_t i;
	int ok;

	/* Checks each fixed certificate against its binding computed apart. */
	for (i = 0U; i < sizeof(nla_fixed_certificates) / sizeof(nla_fixed_certificates[0]); i++) {
		certificate = &nla_fixed_certificates[i];
		memset(binding, 0, sizeof(binding));
		ok = rdp_credssp_channel_binding(certificate->der, certificate->len, binding);
		snprintf(label, sizeof(label), "fixed channel binding of a %zu byte certificate", certificate->len);
		check_cond(label, ok == 1);
		check_bytes(label, binding, certificate->binding, sizeof(binding));
	}
}
