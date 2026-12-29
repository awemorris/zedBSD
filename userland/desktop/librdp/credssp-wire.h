/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CredSSP (MS-CSSP) ASN.1 DER framing, TSRequest and TSCredentials codecs,
 * SPNEGO NTLM wrapping, X.509 public key extraction, and binding hash.
 */

#ifndef LIBRDP_CREDSSP_WIRE_H
#define LIBRDP_CREDSSP_WIRE_H

#include <stddef.h>
#include <stdint.h>

struct rdp_buf;

/* CredSSP protocol version and PDU/token size limits. */
#define RDP_CREDSSP_VERSION		6U
#define RDP_CREDSSP_PDU_MAX		(64U * 1024U)
#define RDP_CREDSSP_TOKEN_MAX		(32U * 1024U)

/*
 * A decoded CredSSP TSRequest PDU (MS-CSSP 2.2.1).
 *
 * Non-NULL slice pointers reference bytes inside the caller's input buffer.
 * client_nonce always points to exactly 32 bytes when non-NULL.
 */
struct rdp_ts_request {
	uint32_t version;
	const uint8_t *nego_token;
	size_t nego_token_len;
	const uint8_t *auth_info;
	size_t auth_info_len;
	const uint8_t *pub_key_auth;
	size_t pub_key_auth_len;
	const uint8_t *client_nonce;
	uint32_t error_code;
	int has_error_code;
};

int rdp_credssp_pdu_len(const uint8_t *data, size_t len, size_t *out_pdu_len);
int rdp_credssp_extract_pubkey(const uint8_t *cert_der, size_t cert_len,
			       const uint8_t **out_pk, size_t *out_pk_len);
int rdp_spnego_unwrap_ntlm(const uint8_t *spnego, size_t len,
			   const uint8_t **out_ntlm, size_t *out_len);
int rdp_spnego_wrap_challenge(struct rdp_buf *out, const uint8_t *ntlm,
			      size_t ntlm_len);
int rdp_ts_request_decode(const uint8_t *data, size_t len,
			  struct rdp_ts_request *request);
int rdp_ts_request_encode(const struct rdp_ts_request *request,
			  struct rdp_buf *out);
int rdp_ts_credentials_decode(const uint8_t *data, size_t len,
			      char *domain, size_t domain_cap,
			      char *user, size_t user_cap,
			      char *password, size_t pass_cap);
int rdp_ts_credentials_encode(const char *domain, const char *user,
			      const char *password, struct rdp_buf *out);
int rdp_credssp_binding(int from_server, const uint8_t nonce[32],
			const uint8_t *key, size_t key_len, uint8_t out[32]);
int rdp_credssp_channel_binding(const uint8_t *certificate, size_t len,
				uint8_t out[16]);

#endif
