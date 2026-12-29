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

#include <crypto/evp.h>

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

/* Count of failed assertions recorded across all test groups. */
static unsigned failures;

static void check_bytes(const char *label, const uint8_t *got, const uint8_t *want, size_t len);
static void check_cond(const char *label, int cond);
static int srv_capture_send(void *ctx, const struct rdp_buf *buf);
static int srv_test_lookup(void *ctx, const char *domain, const char *user, uint8_t out_hash[16]);
static void srv_test_auth(void *ctx, const char *domain, const char *user, const char *password);
static int all_zero(const void *buf, size_t len);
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

	/* Reports the failure count or success. */
	if (failures != 0U) {
		printf("librdp-ntlm: FAIL (%u)\n", failures);
		return 1;
	}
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

/* Records a failure when cond is zero. */
static void
check_cond(
	const char *label,
	int cond)
{
	/* Logs the failing check name and increments the global counter. */
	if (cond == 0) {
		fprintf(stderr, "librdp-ntlm: FAIL: %s\n", label);
		failures++;
	}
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

	parts[0].data = (const uint8_t *)"a";
	parts[0].len = 1U;
	rdp_md5(parts, 1U, digest);
	check_bytes("MD5 a", digest, exp_a, 16U);

	parts[0].data = (const uint8_t *)"a";
	parts[0].len = 1U;
	parts[1].data = (const uint8_t *)"bc";
	parts[1].len = 2U;
	rdp_md5(parts, 2U, digest);
	check_bytes("MD5 abc split", digest, exp_abc, 16U);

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
	struct rdp_buf wrapped;
	const uint8_t *unwrapped;
	size_t unwrapped_len;
	uint8_t got[32];
	uint8_t expected[32];
	uint8_t concat[38 + 32 + 12];
	unsigned int dlen;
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
	check_cond("EVP_Digest cs", EVP_Digest(concat, sizeof(concat), expected, &dlen, EVP_sha256(), NULL) == 1 && dlen == 32U);
	error = rdp_credssp_binding(0, nonce, pubkey, sizeof(pubkey), got);
	check_cond("rdp_credssp_binding cs ok", error == RDP_OK);
	check_bytes("rdp_credssp_binding cs hash", got, expected, 32U);

	/* Verifies server-to-client binding hash includes the NUL terminator of magic. */
	memcpy(concat, sc_magic, sizeof(sc_magic));
	dlen = 0U;
	check_cond("EVP_Digest sc", EVP_Digest(concat, sizeof(concat), expected, &dlen, EVP_sha256(), NULL) == 1 && dlen == 32U);
	error = rdp_credssp_binding(1, nonce, pubkey, sizeof(pubkey), got);
	check_cond("rdp_credssp_binding sc ok", error == RDP_OK);
	check_bytes("rdp_credssp_binding sc hash", got, expected, 32U);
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
		if ((mask & 2U) != 0U) {
			in.auth_info = auth;
			in.auth_info_len = sizeof(auth);
		}
		if ((mask & 4U) != 0U) {
			in.pub_key_auth = pka;
			in.pub_key_auth_len = sizeof(pka);
		}
		if ((mask & 8U) != 0U) {
			in.error_code = 0xC000006DU;
			in.has_error_code = 1;
		}
		if ((mask & 16U) != 0U)
			in.client_nonce = nonce;

		rdp_buf_clear(&buf);
		error = rdp_ts_request_encode(&in, &buf);
		check_cond("TSRequest encode", error == RDP_OK);
		error = rdp_ts_request_decode(buf.data, buf.len, &out);
		check_cond("TSRequest decode", error == RDP_OK);
		check_cond("TSRequest version", out.version == RDP_CREDSSP_VERSION);

		if ((mask & 1U) != 0U) {
			check_cond("TSRequest nego present", out.nego_token != NULL && out.nego_token_len == sizeof(nego) &&
				   memcmp(out.nego_token, nego, sizeof(nego)) == 0);
		} else {
			check_cond("TSRequest nego absent", out.nego_token == NULL && out.nego_token_len == 0U);
		}
		if ((mask & 2U) != 0U) {
			check_cond("TSRequest authInfo present", out.auth_info != NULL && out.auth_info_len == sizeof(auth) &&
				   memcmp(out.auth_info, auth, sizeof(auth)) == 0);
		} else {
			check_cond("TSRequest authInfo absent", out.auth_info == NULL && out.auth_info_len == 0U);
		}
		if ((mask & 4U) != 0U) {
			check_cond("TSRequest pubKeyAuth present", out.pub_key_auth != NULL && out.pub_key_auth_len == sizeof(pka) &&
				   memcmp(out.pub_key_auth, pka, sizeof(pka)) == 0);
		} else {
			check_cond("TSRequest pubKeyAuth absent", out.pub_key_auth == NULL && out.pub_key_auth_len == 0U);
		}
		if ((mask & 8U) != 0U) {
			check_cond("TSRequest errorCode present", out.has_error_code == 1 && out.error_code == 0xC000006DU);
		} else {
			check_cond("TSRequest errorCode absent", out.has_error_code == 0 && out.error_code == 0U);
		}
		if ((mask & 16U) != 0U) {
			check_cond("TSRequest clientNonce present", out.client_nonce != NULL &&
				   memcmp(out.client_nonce, nonce, 32U) == 0);
		} else {
			check_cond("TSRequest clientNonce absent", out.client_nonce == NULL);
		}
	}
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
	big[0] = 0x30U;
	big[1] = 0x7FU;
	check_cond("pdu_len 127 short incomplete", rdp_credssp_pdu_len(big, 128U, &pdu_len) == 0);
	check_cond("pdu_len 127 short complete", rdp_credssp_pdu_len(big, 129U, &pdu_len) == 1 && pdu_len == 129U);

	big[0] = 0x30U;
	big[1] = 0x81U;
	big[2] = 0x80U;
	check_cond("pdu_len 1-byte long hdr incomplete", rdp_credssp_pdu_len(big, 2U, &pdu_len) == 0);
	check_cond("pdu_len 1-byte long body incomplete", rdp_credssp_pdu_len(big, 130U, &pdu_len) == 0);
	check_cond("pdu_len 1-byte long complete", rdp_credssp_pdu_len(big, 131U, &pdu_len) == 1 && pdu_len == 131U);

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
		{ 0x03C2U, 0x03C2U },	/* Greek final sigma unchanged */
		{ 0x03C3U, 0x03A3U },	/* Greek sigma -> Sigma */
		{ 0x03C9U, 0x03A9U },	/* Greek omega -> Omega */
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

	UNUSED_PARAMETER(domain);
	t = (struct srv_test_ctx *)ctx;
	if (strcmp(user, "tester") != 0)
		return -1;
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

	p = (const uint8_t *)buf;
	for (i = 0U; i < len; i++) {
		if (p[i] != 0U)
			return 0;
	}
	return 1;
}

/* Builds a minimal NTLMv2 AUTHENTICATE_MESSAGE answering server_challenge. */
static void
build_test_authenticate(
	const uint8_t server_challenge[8],
	const char *password,
	const uint8_t exported_key[16],
	struct rdp_buf *out)
{
	static const uint8_t domain_u16[8] = { 'T', 0U, 'E', 0U, 'S', 0U, 'T', 0U };
	static const uint8_t user_u16[12] = { 't', 0U, 'e', 0U, 's', 0U, 't', 0U, 'e', 0U, 'r', 0U };
	static const uint8_t blob[48] = {
		0x01U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x04U, 0x00U, 'S', 0U, 'V', 0U,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U
	};
	uint8_t nt_hash[16];
	uint8_t ntowf[16];
	uint8_t proof[16];
	uint8_t base_key[16];
	uint8_t enc_sess[16];
	struct rdp_ntlm_part parts[2];
	struct rdp_rc4 rc4;
	uint32_t off_dom;
	uint32_t off_usr;
	uint32_t off_nt;
	uint32_t off_sess;

	/* Computes NTOWFv2, NTProofStr, SessionBaseKey, and EncryptedRandomSessionKey. */
	rdp_ntlm_nt_hash(password, nt_hash);
	rdp_ntlm_ntowf_v2(nt_hash, user_u16, sizeof(user_u16),
			  domain_u16, sizeof(domain_u16), ntowf);
	parts[0].data = server_challenge;
	parts[0].len = 8U;
	parts[1].data = blob;
	parts[1].len = sizeof(blob);
	rdp_hmac_md5(ntowf, 16U, parts, 2U, proof);
	parts[0].data = proof;
	parts[0].len = 16U;
	rdp_hmac_md5(ntowf, 16U, parts, 1U, base_key);
	rdp_rc4_init(&rc4, base_key, 16U);
	rdp_rc4_crypt(&rc4, exported_key, enc_sess, 16U);
	rdp_rc4_wipe(&rc4);

	/* Builds the 64-byte AUTHENTICATE header plus domain, user, NT response, and session key. */
	off_dom = 64U;
	off_usr = off_dom + (uint32_t)sizeof(domain_u16);
	off_nt = off_usr + (uint32_t)sizeof(user_u16);
	off_sess = off_nt + 16U + (uint32_t)sizeof(blob);
	rdp_buf_clear(out);
	(void)rdp_buf_append(out, "NTLMSSP\0", 8U);
	(void)rdp_buf_append_u32_le(out, RDP_NTLM_MSG_AUTHENTICATE);
	/* LM response (empty). */
	(void)rdp_buf_append_u16_le(out, 0U);
	(void)rdp_buf_append_u16_le(out, 0U);
	(void)rdp_buf_append_u32_le(out, 64U);
	/* NT response (16-byte proof + 48-byte blob). */
	(void)rdp_buf_append_u16_le(out, (uint16_t)(16U + sizeof(blob)));
	(void)rdp_buf_append_u16_le(out, (uint16_t)(16U + sizeof(blob)));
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
	(void)rdp_buf_append_u32_le(out, 64U);
	/* EncryptedRandomSessionKey. */
	(void)rdp_buf_append_u16_le(out, 16U);
	(void)rdp_buf_append_u16_le(out, 16U);
	(void)rdp_buf_append_u32_le(out, off_sess);
	/* NegotiateFlags. */
	(void)rdp_buf_append_u32_le(out, 0xE2088235U);
	/* Payloads. */
	(void)rdp_buf_append(out, domain_u16, sizeof(domain_u16));
	(void)rdp_buf_append(out, user_u16, sizeof(user_u16));
	(void)rdp_buf_append(out, proof, 16U);
	(void)rdp_buf_append(out, blob, sizeof(blob));
	(void)rdp_buf_append(out, enc_sess, 16U);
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
	struct rdp_buf pdu;
	struct rdp_buf auth_msg;
	struct rdp_buf pka_sealed;
	struct rdp_buf creds_der;
	struct rdp_buf auth_sealed;
	uint8_t binding[32];
	uint8_t srv_chal1[8];
	uint8_t srv_chal2[8];
	int error;

	rdp_buf_init(&ctx.last_tx);
	rdp_buf_init(&pdu);
	rdp_buf_init(&auth_msg);
	rdp_buf_init(&pka_sealed);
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

	rdp_ntlm_seal_wipe(&cli_tx);
	rdp_buf_wipe(&ctx.last_tx);
	rdp_buf_wipe(&pdu);
	rdp_buf_wipe(&auth_msg);
	rdp_buf_wipe(&pka_sealed);
	rdp_buf_wipe(&creds_der);
	rdp_buf_wipe(&auth_sealed);
}
