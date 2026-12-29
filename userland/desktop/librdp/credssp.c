/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CredSSP (MS-CSSP) + NTLMv2 server state machine for librdp.
 */

#include "rdp-internal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

static uint32_t load32_le(const uint8_t *p);
static void random_bytes(uint8_t *out, size_t len);
static int ntlm_build_challenge(struct rdp_credssp *cs, uint32_t cli_flags, struct rdp_buf *out_ntlm);
static int ntlm_verify_authenticate(struct rdp_credssp *cs, const uint8_t *msg, size_t len, int (*lookup_cb)(void *, const char *, const char *, uint8_t[16]), void *cb_user);

/*
 * Processes one incoming CredSSP TSRequest PDU on the server.
 */
int
rdp_credssp_handle_pdu(
	struct rdp_credssp *cs,
	enum rdp_server_state *state,
	const uint8_t *pdu,
	size_t pdu_len,
	const uint8_t *pubkey,
	size_t pubkey_len,
	int (*lookup_cb)(void *, const char *, const char *, uint8_t[16]),
	void (*auth_cb)(void *, const char *, const char *, const char *),
	void *app_user,
	int (*send_raw_cb)(void *, const struct rdp_buf *),
	void *send_ctx)
{
	struct rdp_ts_request ts;
	struct rdp_ts_request reply;
	const uint8_t *ntlm;
	size_t ntlm_len;
	struct rdp_buf chal;
	struct rdp_buf spnego;
	struct rdp_buf out;
	struct rdp_buf plain;
	struct rdp_buf sealed;
	uint32_t cli_flags;
	uint32_t msg_type;
	uint8_t exp_hash[32];
	uint8_t rsp_hash[32];
	const uint8_t *exp_ptr;
	size_t exp_len;
	uint8_t *pk_copy;
	size_t i;
	uint8_t diff;
	char dom[128];
	char usr[128];
	char pwd[256];
	int error;

	/* Decodes the incoming TSRequest envelope. */
	error = rdp_ts_request_decode(pdu, pdu_len, &ts);
	if (error != RDP_OK)
		return error;

	/* Captures the negotiated protocol version and any 32-byte clientNonce. */
	if (ts.version > 0U && cs->version == 0U)
		cs->version = ts.version;
	if (ts.client_nonce != NULL) {
		memcpy(cs->client_nonce, ts.client_nonce, 32U);
		cs->has_client_nonce = 1;
	}

	/* Stage 1: receives NTLM NEGOTIATE and sends NTLM CHALLENGE. */
	if (*state == RDP_SRV_WAIT_CREDSSP_NEG) {
		if (ts.nego_token == NULL)
			return RDP_ERR_PROTO;
		cs->use_spnego = 1;
		if (ts.nego_token_len >= 8U &&
		    memcmp(ts.nego_token, "NTLMSSP\0", 8U) == 0)
			cs->use_spnego = 0;
		error = rdp_spnego_unwrap_ntlm(ts.nego_token, ts.nego_token_len,
					       &ntlm, &ntlm_len);
		if (error != RDP_OK || ntlm_len < 16U ||
		    memcmp(ntlm, "NTLMSSP\0", 8U) != 0)
			return RDP_ERR_PROTO;
		msg_type = load32_le(ntlm + 8U);
		if (msg_type != RDP_NTLM_MSG_NEGOTIATE)
			return RDP_ERR_PROTO;
		cli_flags = load32_le(ntlm + 12U);

		/* Builds the CHALLENGE message, wraps it if SPNEGO was used, and sends TSRequest. */
		rdp_buf_init(&chal);
		rdp_buf_init(&spnego);
		rdp_buf_init(&out);
		error = ntlm_build_challenge(cs, cli_flags, &chal);
		if (error == RDP_OK) {
			if (cs->use_spnego != 0) {
				error = rdp_spnego_wrap_challenge(&spnego,
								  chal.data,
								  chal.len);
			} else {
				error = rdp_buf_append(&spnego, chal.data, chal.len);
			}
		}
		if (error == RDP_OK) {
			memset(&reply, 0, sizeof(reply));
			reply.version = 2U;
			if (cs->version >= 2U)
				reply.version = cs->version;
			reply.nego_token = spnego.data;
			reply.nego_token_len = spnego.len;
			error = rdp_ts_request_encode(&reply, &out);
		}
		if (error == RDP_OK) {
			*state = RDP_SRV_WAIT_CREDSSP_AUTH;
			error = send_raw_cb(send_ctx, &out);
		}
		rdp_buf_free(&chal);
		rdp_buf_free(&spnego);
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: NTLM CHALLENGE transmitted. */
		return RDP_OK;
	}

	/* Stage 2: verifies NTLM AUTHENTICATE and client pubKeyAuth, then replies with server pubKeyAuth. */
	if (*state == RDP_SRV_WAIT_CREDSSP_AUTH) {
		if (ts.nego_token == NULL || ts.pub_key_auth == NULL ||
		    pubkey == NULL || pubkey_len == 0U)
			return RDP_ERR_PROTO;
		error = rdp_spnego_unwrap_ntlm(ts.nego_token, ts.nego_token_len,
					       &ntlm, &ntlm_len);
		if (error != RDP_OK)
			return error;
		error = ntlm_verify_authenticate(cs, ntlm, ntlm_len,
						 lookup_cb, app_user);
		if (error != RDP_OK)
			return error;

		/* Decrypts and verifies the client's pubKeyAuth binding payload. */
		rdp_buf_init(&plain);
		if (cs->keys_ready == 0) {
			rdp_buf_free(&plain);
			return RDP_ERR_PROTO;
		}
		error = rdp_ntlm_unseal_message(&cs->seal_rx, ts.pub_key_auth,
						ts.pub_key_auth_len, &plain);
		if (error != RDP_OK) {
			rdp_buf_free(&plain);
			return error;
		}
		if (cs->version >= 5U && cs->has_client_nonce != 0) {
			error = rdp_credssp_binding(0, cs->client_nonce,
						    pubkey, pubkey_len,
						    exp_hash);
			if (error != RDP_OK) {
				rdp_buf_free(&plain);
				return error;
			}
			exp_ptr = exp_hash;
			exp_len = sizeof(exp_hash);
		} else {
			exp_ptr = pubkey;
			exp_len = pubkey_len;
		}
		if (plain.len != exp_len) {
			rdp_buf_free(&plain);
			return RDP_ERR_AUTH;
		}
		diff = 0U;
		for (i = 0U; i < exp_len; i++)
			diff |= (uint8_t)(plain.data[i] ^ exp_ptr[i]);
		rdp_buf_free(&plain);
		if (diff != 0U)
			return RDP_ERR_AUTH;

		/* Seals the server's pubKeyAuth response and sends it to the client. */
		rdp_buf_init(&sealed);
		rdp_buf_init(&out);
		if (cs->version >= 5U && cs->has_client_nonce != 0) {
			error = rdp_credssp_binding(1, cs->client_nonce,
						    pubkey, pubkey_len,
						    rsp_hash);
			if (error == RDP_OK) {
				error = rdp_ntlm_seal_message(&cs->seal_tx,
							      rsp_hash,
							      sizeof(rsp_hash),
							      &sealed);
			}
		} else {
			pk_copy = (uint8_t *)malloc(pubkey_len);
			if (pk_copy == NULL) {
				error = RDP_ERR_NOMEM;
			} else {
				memcpy(pk_copy, pubkey, pubkey_len);
				pk_copy[0] = (uint8_t)(pk_copy[0] + 1U);
				error = rdp_ntlm_seal_message(&cs->seal_tx,
							      pk_copy,
							      pubkey_len,
							      &sealed);
				free(pk_copy);
			}
		}
		if (error == RDP_OK) {
			memset(&reply, 0, sizeof(reply));
			reply.version = cs->version;
			reply.pub_key_auth = sealed.data;
			reply.pub_key_auth_len = sealed.len;
			error = rdp_ts_request_encode(&reply, &out);
		}
		if (error == RDP_OK) {
			*state = RDP_SRV_WAIT_CREDSSP_CREDS;
			error = send_raw_cb(send_ctx, &out);
		}
		rdp_buf_free(&sealed);
		rdp_buf_free(&out);
		if (error != RDP_OK)
			return error;

		/* Succeeded: server pubKeyAuth transmitted. */
		return RDP_OK;
	}

	/* Stage 3: decrypts authInfo TSCredentials and hands them to the auth callback. */
	if (*state == RDP_SRV_WAIT_CREDSSP_CREDS) {
		if (ts.auth_info == NULL || cs->keys_ready == 0)
			return RDP_ERR_PROTO;
		rdp_buf_init(&plain);
		error = rdp_ntlm_unseal_message(&cs->seal_rx, ts.auth_info,
						ts.auth_info_len, &plain);
		if (error != RDP_OK) {
			rdp_buf_free(&plain);
			return error;
		}
		error = rdp_ts_credentials_decode(plain.data, plain.len,
						  dom, sizeof(dom),
						  usr, sizeof(usr),
						  pwd, sizeof(pwd));
		rdp_buf_free(&plain);
		if (error != RDP_OK)
			return error;
		*state = RDP_SRV_WAIT_CREDSSP_DECISION;
		if (auth_cb != NULL) {
			auth_cb(app_user, dom, usr, pwd);
		} else {
			*state = RDP_SRV_WAIT_MCS_CONNECT_INIT;
		}
		memset(pwd, 0, sizeof(pwd));

		/* Succeeded: delegated credentials delivered to application. */
		return RDP_OK;
	}

	/* Unexpected state for a CredSSP PDU. */
	return RDP_ERR_PROTO;
}

/*
 * Sends a CredSSP TSRequest errorCode PDU reporting an NTSTATUS failure.
 */
int
rdp_credssp_send_error(
	struct rdp_credssp *cs,
	uint32_t ntstatus,
	int (*send_raw_cb)(void *, const struct rdp_buf *),
	void *cb_user)
{
	struct rdp_ts_request reply;
	struct rdp_buf out;
	int error;

	/* Encodes the error TSRequest using the negotiated version (at least 2). */
	rdp_buf_init(&out);
	memset(&reply, 0, sizeof(reply));
	reply.version = 2U;
	if (cs->version >= 2U)
		reply.version = cs->version;
	reply.error_code = ntstatus;
	reply.has_error_code = 1;
	error = rdp_ts_request_encode(&reply, &out);
	if (error == RDP_OK)
		error = send_raw_cb(cb_user, &out);
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: CredSSP errorCode PDU sent. */
	return RDP_OK;
}

/* Loads a 32-bit little-endian integer from p. */
static uint32_t
load32_le(
	const uint8_t *p)
{
	/* Reconstructs the word in little-endian order. */
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

/* Fills out with random bytes (replaced by RAND_bytes in the hardening pass). */
static void
random_bytes(
	uint8_t *out,
	size_t len)
{
#if !defined(_WIN32)
	int fd;
	size_t off;
	ssize_t got;
#endif
	size_t i;
	uint32_t v;

#if !defined(_WIN32)
	/* Reads from /dev/urandom when available. */
	fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) {
		off = 0U;
		while (off < len) {
			got = read(fd, out + off, len - off);
			if (got <= 0)
				break;
			off += (size_t)got;
		}
		close(fd);
		if (off == len)
			return;
	}
#endif

	/* Falls back to a time-seeded LCG when the OS source is unavailable. */
	v = (uint32_t)time(NULL) ^ 0xA55AA55AU;
	for (i = 0U; i < len; i++) {
		v = v * 1664525U + 1013904223U;
		out[i] = (uint8_t)(v >> 24);
	}
}

/* Builds an NTLMv2 CHALLENGE_MESSAGE into out_ntlm and stores server_challenge. */
static int
ntlm_build_challenge(
	struct rdp_credssp *cs,
	uint32_t cli_flags,
	struct rdp_buf *out_ntlm)
{
	struct rdp_buf tname;
	struct rdp_buf tinfo;
	uint32_t flags;
	uint32_t tname_off;
	uint32_t tinfo_off;
	uint64_t win_time;
	int error;

	/* Generates the 8-byte server challenge and selects negotiated flags. */
	rdp_buf_init(&tname);
	rdp_buf_init(&tinfo);
	random_bytes(cs->server_challenge, 8U);
	flags = RDP_NTLM_FLAG_UNICODE | RDP_NTLM_FLAG_REQUEST_TARGET |
		RDP_NTLM_FLAG_NTLM | RDP_NTLM_FLAG_EXT_SESSION_SEC |
		RDP_NTLM_FLAG_ALWAYS_SIGN | RDP_NTLM_FLAG_SEAL |
		RDP_NTLM_FLAG_SIGN | RDP_NTLM_FLAG_128 |
		RDP_NTLM_FLAG_TARGET_TYPE_SRV | RDP_NTLM_FLAG_TARGET_INFO |
		RDP_NTLM_FLAG_VERSION;
	if ((cli_flags & RDP_NTLM_FLAG_KEY_EXCH) != 0U)
		flags |= RDP_NTLM_FLAG_KEY_EXCH;
	if ((cli_flags & RDP_NTLM_FLAG_56) != 0U)
		flags |= RDP_NTLM_FLAG_56;
	cs->ntlm_flags = flags;

	/* Encodes the UTF-16LE TargetName "ZEDBSD". */
	error = rdp_utf8_to_utf16le(&tname, "ZEDBSD");
	if (error != RDP_OK)
		goto fail;

	/* Builds TargetInfo AV_PAIRs: domain, computer, DNS computer, timestamp, EOL. */
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_NB_DOMAIN);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(&tinfo, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append(&tinfo, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_NB_COMPUTER);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(&tinfo, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append(&tinfo, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_DNS_COMPUTER);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(&tinfo, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append(&tinfo, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	win_time = ((uint64_t)time(NULL) + 11644473600ULL) * 10000000ULL;
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_TIMESTAMP);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(&tinfo, 8U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u32_le(&tinfo, (uint32_t)(win_time & 0xFFFFFFFFULL));
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u32_le(&tinfo, (uint32_t)(win_time >> 32));
	if (error != RDP_OK)
		goto fail;

	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_EOL);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(&tinfo, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Assembles the 56-byte CHALLENGE_MESSAGE header followed by TargetName and TargetInfo. */
	tname_off = 56U;
	tinfo_off = 56U + (uint32_t)tname.len;
	error = rdp_buf_append(out_ntlm, "NTLMSSP\0", 8U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u32_le(out_ntlm, RDP_NTLM_MSG_CHALLENGE);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u32_le(out_ntlm, tname_off);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u32_le(out_ntlm, flags);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append(out_ntlm, cs->server_challenge, 8U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_zeros(out_ntlm, 8U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tinfo.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tinfo.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u32_le(out_ntlm, tinfo_off);
	if (error != RDP_OK)
		goto fail;

	/* Appends the 8-byte Version field (Windows 10.0 build 19041, NTLMSSP rev 15). */
	error = rdp_buf_append_u8(out_ntlm, 10U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u16_le(out_ntlm, 19041U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append_u8(out_ntlm, 15U);
	if (error != RDP_OK)
		goto fail;

	/* Appends TargetName and TargetInfo payloads. */
	error = rdp_buf_append(out_ntlm, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;
	error = rdp_buf_append(out_ntlm, tinfo.data, tinfo.len);
	if (error != RDP_OK)
		goto fail;
	rdp_buf_free(&tname);
	rdp_buf_free(&tinfo);

	/* Succeeded: NTLM CHALLENGE_MESSAGE written to out_ntlm. */
	return RDP_OK;

fail:
	rdp_buf_free(&tname);
	rdp_buf_free(&tinfo);
	return error;
}

/* Verifies an NTLMv2 AUTHENTICATE_MESSAGE and initializes the server's seal contexts. */
static int
ntlm_verify_authenticate(
	struct rdp_credssp *cs,
	const uint8_t *msg,
	size_t len,
	int (*lookup_cb)(void *, const char *, const char *, uint8_t[16]),
	void *cb_user)
{
	const uint8_t *nt_resp;
	const uint8_t *dom_raw;
	const uint8_t *usr_raw;
	const uint8_t *sess_raw;
	size_t nt_len;
	size_t dom_len;
	size_t usr_len;
	size_t sess_len;
	char dom[128];
	char usr[128];
	uint8_t nt_hash[16];
	uint8_t resp_key_nt[16];
	uint8_t expected_proof[16];
	uint8_t base_key[16];
	uint8_t exported_key[16];
	struct rdp_ntlm_part parts[2];
	struct rdp_rc4 rc4;
	size_t i;
	uint32_t msg_type;
	uint8_t diff;
	int key_exch;
	int lookup_rc;
	int error;

	/* Checks the NTLMSSP signature, minimum header size, and AUTHENTICATE type. */
	if (len < 64U || memcmp(msg, "NTLMSSP\0", 8U) != 0)
		return RDP_ERR_PROTO;
	msg_type = load32_le(msg + 8U);
	if (msg_type != RDP_NTLM_MSG_AUTHENTICATE)
		return RDP_ERR_PROTO;

	/* Extracts the NTLMv2 response, domain, user, and encrypted session key buffers. */
	error = rdp_ntlm_read_secbuf(msg, len, 20U, &nt_resp, &nt_len);
	if (error != RDP_OK || nt_len < 24U)
		return RDP_ERR_PROTO;
	error = rdp_ntlm_read_secbuf(msg, len, 28U, &dom_raw, &dom_len);
	if (error != RDP_OK)
		return error;
	error = rdp_ntlm_read_secbuf(msg, len, 36U, &usr_raw, &usr_len);
	if (error != RDP_OK)
		return error;
	error = rdp_ntlm_read_secbuf(msg, len, 52U, &sess_raw, &sess_len);
	if (error != RDP_OK)
		return error;

	/* Decodes domain and user names and looks up the account's NT hash. */
	error = rdp_utf16le_to_utf8(dom_raw, dom_len, dom, sizeof(dom));
	if (error != RDP_OK)
		return error;
	error = rdp_utf16le_to_utf8(usr_raw, usr_len, usr, sizeof(usr));
	if (error != RDP_OK)
		return error;
	if (lookup_cb == NULL)
		return RDP_ERR_AUTH;
	lookup_rc = lookup_cb(cb_user, dom, usr, nt_hash);
	if (lookup_rc != 0)
		return RDP_ERR_AUTH;

	/* Computes ResponseKeyNT = NTOWFv2(nt_hash, user, domain). */
	rdp_ntlm_ntowf_v2(nt_hash, usr_raw, usr_len, dom_raw, dom_len, resp_key_nt);

	/* Verifies NTProofStr = HMAC-MD5(ResponseKeyNT, ServerChallenge || client_blob). */
	parts[0].data = cs->server_challenge;
	parts[0].len = sizeof(cs->server_challenge);
	parts[1].data = nt_resp + 16U;
	parts[1].len = nt_len - 16U;
	rdp_hmac_md5(resp_key_nt, sizeof(resp_key_nt), parts, 2U, expected_proof);
	diff = 0U;
	for (i = 0U; i < 16U; i++)
		diff |= (uint8_t)(expected_proof[i] ^ nt_resp[i]);
	if (diff != 0U)
		return RDP_ERR_AUTH;

	/* Derives SessionBaseKey = HMAC-MD5(ResponseKeyNT, NTProofStr) and decrypts ExportedSessionKey. */
	parts[0].data = nt_resp;
	parts[0].len = 16U;
	rdp_hmac_md5(resp_key_nt, sizeof(resp_key_nt), parts, 1U, base_key);
	key_exch = 0;
	if ((cs->ntlm_flags & RDP_NTLM_FLAG_KEY_EXCH) != 0U)
		key_exch = 1;
	if (key_exch != 0 && sess_len == 16U) {
		rdp_rc4_init(&rc4, base_key, sizeof(base_key));
		rdp_rc4_crypt(&rc4, sess_raw, exported_key, sizeof(exported_key));
		rdp_rc4_wipe(&rc4);
	} else {
		memcpy(exported_key, base_key, sizeof(exported_key));
	}

	/* Initializes both NTLM2 session sealing directions from exported_key. */
	rdp_ntlm_seal_init(&cs->seal_rx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	rdp_ntlm_seal_init(&cs->seal_tx, exported_key, RDP_NTLM_SERVER_TO_CLIENT);
	cs->seal_rx.key_exch = key_exch;
	cs->seal_tx.key_exch = key_exch;
	cs->keys_ready = 1;

	/* Succeeded: NTLM authentication verified and session keys ready. */
	return RDP_OK;
}
