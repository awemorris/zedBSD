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

#include <crypto/crypto.h>
#include <crypto/rand.h>

#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t load32_le(const uint8_t *p);
static void credssp_wipe_secrets(struct rdp_credssp *cs);
static int ntlm_av_has_mic(const uint8_t *av, size_t av_len);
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
	int diff;
	int differs;
	char dom[128];
	char usr[128];
	char pwd[256];
	int error;

	/* Decodes the incoming TSRequest envelope. */
	error = rdp_ts_request_decode(pdu, pdu_len, &ts);
	if (error != RDP_OK) {
		credssp_wipe_secrets(cs);
		return error;
	}

	/* Captures the negotiated protocol version and any 32-byte clientNonce. */
	if (ts.version > 0U && cs->version == 0U)
		cs->version = ts.version;

	/* Keeps the client's nonce. */
	if (ts.client_nonce != NULL) {
		memcpy(cs->client_nonce, ts.client_nonce, 32U);
		cs->has_client_nonce = 1;
	}

	/* Stage 1: receives NTLM NEGOTIATE and sends NTLM CHALLENGE (clientNonce is optional here). */
	if (*state == RDP_SRV_WAIT_CREDSSP_NEG) {
		if (ts.nego_token == NULL) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* A token that starts as an NTLM message is raw; the answer is sent the same way. */
		differs = 1;
		if (ts.nego_token_len >= 8U)
			differs = memcmp(ts.nego_token, "NTLMSSP\0", 8U);

		/* Notes whether the answer goes in SPNEGO. */
		cs->use_spnego = 1;
		if (differs == 0)
			cs->use_spnego = 0;

		/* Takes the NTLM message out of the token. */
		error = rdp_spnego_unwrap_ntlm(ts.nego_token, ts.nego_token_len,
					       &ntlm, &ntlm_len);
		if (error != RDP_OK || ntlm_len < 16U) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* Refuses a message without the NTLMSSP signature. */
		differs = memcmp(ntlm, "NTLMSSP\0", 8U);
		if (differs != 0) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* Refuses anything but a NEGOTIATE message. */
		msg_type = load32_le(ntlm + 8U);
		if (msg_type != RDP_NTLM_MSG_NEGOTIATE) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* Takes the client's flags. */
		cli_flags = load32_le(ntlm + 12U);

		/* Retains raw NEGOTIATE and CHALLENGE bytes for NTLM MIC verification. */
		rdp_buf_wipe(&cs->neg_msg);
		rdp_buf_wipe(&cs->chal_msg);
		error = rdp_buf_append(&cs->neg_msg, ntlm, ntlm_len);
		if (error != RDP_OK) {
			credssp_wipe_secrets(cs);
			return error;
		}

		/* Builds the CHALLENGE message, wraps it if SPNEGO was used, and sends TSRequest. */
		rdp_buf_init(&chal);
		rdp_buf_init(&spnego);
		rdp_buf_init(&out);
		error = ntlm_build_challenge(cs, cli_flags, &chal);
		if (error == RDP_OK)
			error = rdp_buf_append(&cs->chal_msg, chal.data, chal.len);

		/* Keeps the CHALLENGE as it was sent. */
		if (error == RDP_OK) {
			if (cs->use_spnego != 0) {
				error = rdp_spnego_wrap_challenge(&spnego,
								  chal.data,
								  chal.len);
			} else {
				error = rdp_buf_append(&spnego, chal.data, chal.len);
			}
		}

		/* Puts it in SPNEGO when the client did. */
		if (error == RDP_OK) {
			memset(&reply, 0, sizeof(reply));
			reply.version = 2U;
			if (cs->version >= 2U)
				reply.version = cs->version;

			/* Carries the CHALLENGE in the answer. */
			reply.nego_token = spnego.data;
			reply.nego_token_len = spnego.len;
			error = rdp_ts_request_encode(&reply, &out);
		}

		/* Sends the answer and waits for AUTHENTICATE. */
		if (error == RDP_OK) {
			*state = RDP_SRV_WAIT_CREDSSP_AUTH;
			error = send_raw_cb(send_ctx, &out);
		}

		/* Releases the answer's buffers. */
		rdp_buf_free(&chal);
		rdp_buf_free(&spnego);
		rdp_buf_free(&out);
		if (error != RDP_OK) {
			credssp_wipe_secrets(cs);
			return error;
		}

		/* Succeeded: NTLM CHALLENGE transmitted. */
		return RDP_OK;
	}

	/* Stage 2: verifies NTLM AUTHENTICATE and client pubKeyAuth, then replies with server pubKeyAuth. */
	if (*state == RDP_SRV_WAIT_CREDSSP_AUTH) {
		if (ts.nego_token == NULL || ts.pub_key_auth == NULL ||
		    pubkey == NULL || pubkey_len == 0U) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* CredSSP v5 and newer require clientNonce by the pubKeyAuth message (no v2-4 downgrade). */
		if (cs->version >= 5U && cs->has_client_nonce == 0) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* Unwraps and verifies the NTLM AUTHENTICATE message. */
		error = rdp_spnego_unwrap_ntlm(ts.nego_token, ts.nego_token_len,
					       &ntlm, &ntlm_len);
		if (error != RDP_OK) {
			credssp_wipe_secrets(cs);
			return error;
		}

		/* Checks the message against the account. */
		error = ntlm_verify_authenticate(cs, ntlm, ntlm_len,
						 lookup_cb, app_user);
		if (error != RDP_OK) {
			credssp_wipe_secrets(cs);
			return error;
		}

		/* Decrypts and verifies the client's pubKeyAuth binding payload in constant time. */
		rdp_buf_init(&plain);
		if (cs->keys_ready == 0) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_PROTO;
		}

		/* Unseals the client's hash. */
		error = rdp_ntlm_unseal_message(&cs->seal_rx, ts.pub_key_auth,
						ts.pub_key_auth_len, &plain);
		if (error != RDP_OK) {
			rdp_buf_wipe(&plain);
			credssp_wipe_secrets(cs);
			return error;
		}

		/* Forms what the client must have sent: a hash from version 5, the key itself before. */
		memset(exp_hash, 0, sizeof(exp_hash));
		memset(rsp_hash, 0, sizeof(rsp_hash));
		if (cs->version >= 5U) {
			error = rdp_credssp_binding(0, cs->client_nonce,
						    pubkey, pubkey_len,
						    exp_hash);
			if (error != RDP_OK) {
				rdp_buf_wipe(&plain);
				OPENSSL_cleanse(exp_hash, sizeof(exp_hash));
				credssp_wipe_secrets(cs);
				return error;
			}

			/* The hash is what is expected. */
			exp_ptr = exp_hash;
			exp_len = sizeof(exp_hash);
		} else {
			exp_ptr = pubkey;
			exp_len = pubkey_len;
		}

		/* Refuses another length. */
		if (plain.len != exp_len) {
			rdp_buf_wipe(&plain);
			OPENSSL_cleanse(exp_hash, sizeof(exp_hash));
			credssp_wipe_secrets(cs);
			return RDP_ERR_AUTH;
		}

		/* Compares in constant time and erases both. */
		diff = CRYPTO_memcmp(plain.data, exp_ptr, exp_len);
		rdp_buf_wipe(&plain);
		OPENSSL_cleanse(exp_hash, sizeof(exp_hash));
		if (diff != 0) {
			credssp_wipe_secrets(cs);
			return RDP_ERR_AUTH;
		}

		/* Seals the server's pubKeyAuth response and sends it to the client. */
		rdp_buf_init(&sealed);
		rdp_buf_init(&out);
		if (cs->version >= 5U) {
			error = rdp_credssp_binding(1, cs->client_nonce,
						    pubkey, pubkey_len,
						    rsp_hash);
			if (error == RDP_OK) {
				error = rdp_ntlm_seal_message(&cs->seal_tx,
							      rsp_hash,
							      sizeof(rsp_hash),
							      &sealed);
			}

			/* Erases the hash. */
			OPENSSL_cleanse(rsp_hash, sizeof(rsp_hash));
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
				OPENSSL_cleanse(pk_copy, pubkey_len);
				free(pk_copy);
			}
		}

		/* Carries the sealed answer. */
		if (error == RDP_OK) {
			memset(&reply, 0, sizeof(reply));
			reply.version = cs->version;
			reply.pub_key_auth = sealed.data;
			reply.pub_key_auth_len = sealed.len;
			error = rdp_ts_request_encode(&reply, &out);
		}

		/* Sends it and waits for the credentials. */
		if (error == RDP_OK) {
			*state = RDP_SRV_WAIT_CREDSSP_CREDS;
			error = send_raw_cb(send_ctx, &out);
		}

		/* Erases the answer's buffers. */
		rdp_buf_wipe(&sealed);
		rdp_buf_wipe(&out);
		if (error != RDP_OK) {
			credssp_wipe_secrets(cs);
			return error;
		}

		/* Succeeded: server pubKeyAuth transmitted. */
		return RDP_OK;
	}

	/* Refuses a CredSSP PDU in any other state. */
	if (*state != RDP_SRV_WAIT_CREDSSP_CREDS) {
		credssp_wipe_secrets(cs);
		return RDP_ERR_PROTO;
	}

	/* Stage 3: decrypts authInfo TSCredentials, wipes session secrets, and notifies caller. */
	if (ts.auth_info == NULL || cs->keys_ready == 0) {
		credssp_wipe_secrets(cs);
		return RDP_ERR_PROTO;
	}

	/* Unseals the credentials; no secret of the session is needed after that. */
	rdp_buf_init(&plain);
	error = rdp_ntlm_unseal_message(&cs->seal_rx, ts.auth_info,
					ts.auth_info_len, &plain);
	credssp_wipe_secrets(cs);
	if (error != RDP_OK) {
		rdp_buf_wipe(&plain);
		return error;
	}

	/* Takes the domain, the user name and the password out. */
	error = rdp_ts_credentials_decode(plain.data, plain.len,
					  dom, sizeof(dom),
					  usr, sizeof(usr),
					  pwd, sizeof(pwd));
	rdp_buf_wipe(&plain);
	if (error != RDP_OK) {
		OPENSSL_cleanse(dom, sizeof(dom));
		OPENSSL_cleanse(usr, sizeof(usr));
		OPENSSL_cleanse(pwd, sizeof(pwd));
		return error;
	}

	/* Hands the credentials to the caller, or goes on without one. */
	*state = RDP_SRV_WAIT_CREDSSP_DECISION;
	if (auth_cb != NULL) {
		auth_cb(app_user, dom, usr, pwd);
	} else {
		*state = RDP_SRV_WAIT_MCS_CONNECT_INIT;
	}

	/* Erases the credentials. */
	OPENSSL_cleanse(dom, sizeof(dom));
	OPENSSL_cleanse(usr, sizeof(usr));
	OPENSSL_cleanse(pwd, sizeof(pwd));

	/* Succeeded: delegated credentials delivered and secrets erased. */
	return RDP_OK;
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

	/* Names the failure. */
	reply.error_code = ntstatus;
	reply.has_error_code = 1;
	error = rdp_ts_request_encode(&reply, &out);
	if (error == RDP_OK)
		error = send_raw_cb(cb_user, &out);

	/* Releases the answer. */
	rdp_buf_free(&out);
	if (error != RDP_OK)
		return error;

	/* Succeeded: CredSSP errorCode PDU sent. */
	return RDP_OK;
}

/*
 * Erases the entire CredSSP state structure when the server connection ends.
 */
void
rdp_credssp_wipe(
	struct rdp_credssp *cs)
{
	/* Clears all secrets and protocol state. */
	if (cs == NULL)
		return;

	/* Erases the parts that need it, then the whole state. */
	credssp_wipe_secrets(cs);
	OPENSSL_cleanse(cs, sizeof(*cs));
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

/* Erases secret material in cs while preserving negotiated version and flags for error replies. */
static void
credssp_wipe_secrets(
	struct rdp_credssp *cs)
{
	/* Wipes challenges, nonces, saved NTLM messages, and seal contexts; keeps version intact. */
	if (cs == NULL)
		return;

	/* Erases the challenge and the nonce, then the messages and the seals. */
	OPENSSL_cleanse(cs->server_challenge, sizeof(cs->server_challenge));
	OPENSSL_cleanse(cs->client_nonce, sizeof(cs->client_nonce));
	cs->has_client_nonce = 0;
	rdp_buf_wipe(&cs->neg_msg);
	rdp_buf_wipe(&cs->chal_msg);
	rdp_ntlm_seal_wipe(&cs->seal_rx);
	rdp_ntlm_seal_wipe(&cs->seal_tx);
	cs->keys_ready = 0;
}

/* Reports whether a validated AV_PAIR list carries MsvAvFlags with the MIC bit (0x2) set. */
static int
ntlm_av_has_mic(
	const uint8_t *av,
	size_t av_len)
{
	size_t off;
	uint16_t av_id;
	uint16_t pair_len;
	uint32_t av_flags;

	/* Scans validated AV_PAIR entries until MsvAvEOL. */
	off = 0U;
	while (av_len - off >= 4U) {
		av_id = (uint16_t)av[off] | ((uint16_t)av[off + 1U] << 8);
		pair_len = (uint16_t)av[off + 2U] | ((uint16_t)av[off + 3U] << 8);
		off += 4U;
		if (av_len - off < (size_t)pair_len)
			return 0;

		/* The list ends here without the flag. */
		if (av_id == RDP_NTLM_AV_EOL)
			return 0;

		/* Looks at the flags for the MIC bit. */
		if (av_id == RDP_NTLM_AV_FLAGS && pair_len == 4U) {
			av_flags = load32_le(av + off);
			if ((av_flags & 0x00000002U) != 0U)
				return 1;
		}

		/* Moves to the next pair. */
		off += (size_t)pair_len;
	}

	/* Succeeded: no pair says there is a MIC. */
	return 0;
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
	int rand_ok;
	int error;

	/* Generates the 8-byte server challenge from the OS CSPRNG without fallback. */
	rdp_buf_init(&tname);
	rdp_buf_init(&tinfo);
	rand_ok = RAND_bytes(cs->server_challenge, 8);
	if (rand_ok != 1)
		return RDP_ERR_IO;

	/* Selects negotiated flags for the NTLMv2 challenge. */
	flags = RDP_NTLM_FLAG_UNICODE | RDP_NTLM_FLAG_REQUEST_TARGET |
		RDP_NTLM_FLAG_NTLM | RDP_NTLM_FLAG_EXT_SESSION_SEC |
		RDP_NTLM_FLAG_ALWAYS_SIGN | RDP_NTLM_FLAG_SEAL |
		RDP_NTLM_FLAG_SIGN | RDP_NTLM_FLAG_128 |
		RDP_NTLM_FLAG_TARGET_TYPE_SRV | RDP_NTLM_FLAG_TARGET_INFO |
		RDP_NTLM_FLAG_VERSION;
	if ((cli_flags & RDP_NTLM_FLAG_KEY_EXCH) != 0U)
		flags |= RDP_NTLM_FLAG_KEY_EXCH;

	/* Takes the 56-bit keys when the client offers them. */
	if ((cli_flags & RDP_NTLM_FLAG_56) != 0U)
		flags |= RDP_NTLM_FLAG_56;

	/* Keeps the flags for the AUTHENTICATE check. */
	cs->ntlm_flags = flags;

	/* Encodes the UTF-16LE TargetName "ZEDBSD". */
	error = rdp_utf8_to_utf16le(&tname, "ZEDBSD");
	if (error != RDP_OK)
		goto fail;

	/* Builds TargetInfo AV_PAIRs: domain, computer, DNS computer, timestamp, EOL. */
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_NB_DOMAIN);
	if (error != RDP_OK)
		goto fail;

	/* Writes the pair's length. */
	error = rdp_buf_append_u16_le(&tinfo, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes the domain name. */
	error = rdp_buf_append(&tinfo, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	/* The computer name pair. */
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_NB_COMPUTER);
	if (error != RDP_OK)
		goto fail;

	/* Writes the pair's length. */
	error = rdp_buf_append_u16_le(&tinfo, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes the computer name. */
	error = rdp_buf_append(&tinfo, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	/* The DNS computer name pair. */
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_DNS_COMPUTER);
	if (error != RDP_OK)
		goto fail;

	/* Writes the pair's length. */
	error = rdp_buf_append_u16_le(&tinfo, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes the DNS computer name. */
	error = rdp_buf_append(&tinfo, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	/* The timestamp pair, in 100 ns units since 1601. */
	win_time = ((uint64_t)time(NULL) + 11644473600ULL) * 10000000ULL;
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_TIMESTAMP);
	if (error != RDP_OK)
		goto fail;

	/* Writes the pair's length. */
	error = rdp_buf_append_u16_le(&tinfo, 8U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the low half of the time. */
	error = rdp_buf_append_u32_le(&tinfo, (uint32_t)(win_time & 0xFFFFFFFFULL));
	if (error != RDP_OK)
		goto fail;

	/* Writes the high half of the time. */
	error = rdp_buf_append_u32_le(&tinfo, (uint32_t)(win_time >> 32));
	if (error != RDP_OK)
		goto fail;

	/* The end of the list. */
	error = rdp_buf_append_u16_le(&tinfo, RDP_NTLM_AV_EOL);
	if (error != RDP_OK)
		goto fail;

	/* The last pair has no value. */
	error = rdp_buf_append_u16_le(&tinfo, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Assembles the 56-byte CHALLENGE_MESSAGE header followed by TargetName and TargetInfo. */
	tname_off = 56U;
	tinfo_off = 56U + (uint32_t)tname.len;
	error = rdp_buf_append(out_ntlm, "NTLMSSP\0", 8U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the message type. */
	error = rdp_buf_append_u32_le(out_ntlm, RDP_NTLM_MSG_CHALLENGE);
	if (error != RDP_OK)
		goto fail;

	/* Writes TargetName's length. */
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes TargetName's room. */
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tname.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes TargetName's offset. */
	error = rdp_buf_append_u32_le(out_ntlm, tname_off);
	if (error != RDP_OK)
		goto fail;

	/* Writes the flags. */
	error = rdp_buf_append_u32_le(out_ntlm, flags);
	if (error != RDP_OK)
		goto fail;

	/* Writes the server challenge. */
	error = rdp_buf_append(out_ntlm, cs->server_challenge, 8U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the reserved field. */
	error = rdp_buf_append_zeros(out_ntlm, 8U);
	if (error != RDP_OK)
		goto fail;

	/* Writes TargetInfo's length. */
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tinfo.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes TargetInfo's room. */
	error = rdp_buf_append_u16_le(out_ntlm, (uint16_t)tinfo.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes TargetInfo's offset. */
	error = rdp_buf_append_u32_le(out_ntlm, tinfo_off);
	if (error != RDP_OK)
		goto fail;

	/* Appends the 8-byte Version field (Windows 10.0 build 19041, NTLMSSP rev 15). */
	error = rdp_buf_append_u8(out_ntlm, 10U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the minor version. */
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the build number. */
	error = rdp_buf_append_u16_le(out_ntlm, 19041U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the first reserved byte. */
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the second reserved byte. */
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the third reserved byte. */
	error = rdp_buf_append_u8(out_ntlm, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the NTLM revision. */
	error = rdp_buf_append_u8(out_ntlm, 15U);
	if (error != RDP_OK)
		goto fail;

	/* Appends TargetName and TargetInfo payloads. */
	error = rdp_buf_append(out_ntlm, tname.data, tname.len);
	if (error != RDP_OK)
		goto fail;

	/* Appends TargetInfo. */
	error = rdp_buf_append(out_ntlm, tinfo.data, tinfo.len);
	if (error != RDP_OK)
		goto fail;

	/* Releases the two buffers. */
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
	size_t av_consumed;
	char dom[128];
	char usr[128];
	uint8_t nt_hash[16];
	uint8_t resp_key_nt[16];
	uint8_t expected_proof[16];
	uint8_t base_key[16];
	uint8_t exported_key[16];
	uint8_t expected_mic[16];
	static const uint8_t mic_zeros[16] = { 0U };
	struct rdp_ntlm_part parts[5];
	struct rdp_rc4 rc4;
	uint32_t msg_type;
	int has_mic;
	int diff;
	int key_exch;
	int lookup_rc;
	int differs;
	int error;

	/* Initializes secret stack buffers so cleanup can always wipe them safely. */
	memset(dom, 0, sizeof(dom));
	memset(usr, 0, sizeof(usr));
	memset(nt_hash, 0, sizeof(nt_hash));
	memset(resp_key_nt, 0, sizeof(resp_key_nt));
	memset(expected_proof, 0, sizeof(expected_proof));
	memset(base_key, 0, sizeof(base_key));
	memset(exported_key, 0, sizeof(exported_key));
	memset(expected_mic, 0, sizeof(expected_mic));
	memset(&rc4, 0, sizeof(rc4));
	has_mic = 0;
	av_consumed = 0U;

	/* Checks the NTLMSSP signature, minimum header size, and AUTHENTICATE type. */
	if (len < 64U)
		return RDP_ERR_PROTO;

	/* Refuses a message without the NTLMSSP signature. */
	differs = memcmp(msg, "NTLMSSP\0", 8U);
	if (differs != 0)
		return RDP_ERR_PROTO;

	/* Refuses anything but an AUTHENTICATE message. */
	msg_type = load32_le(msg + 8U);
	if (msg_type != RDP_NTLM_MSG_AUTHENTICATE)
		return RDP_ERR_PROTO;

	/* Extracts the NTLMv2 response, domain, user, and encrypted session key buffers. */
	error = rdp_ntlm_read_secbuf(msg, len, 20U, &nt_resp, &nt_len);
	if (error != RDP_OK || nt_len < 24U ||
	    nt_len > 16U + 28U + RDP_NTLM_AV_MAX_BYTES + 4U)
		return RDP_ERR_PROTO;
	if (nt_len >= 48U && nt_resp[16] == 0x01U && nt_resp[17] == 0x01U) {
		error = rdp_ntlm_validate_av_pairs(nt_resp + 44U, nt_len - 44U, &av_consumed);
		if (error != RDP_OK)
			return error;

		/* Notes whether a MIC is there. */
		has_mic = ntlm_av_has_mic(nt_resp + 44U, av_consumed);
	}

	/* Reads the domain name's buffer. */
	error = rdp_ntlm_read_secbuf(msg, len, 28U, &dom_raw, &dom_len);
	if (error != RDP_OK)
		return error;

	/* Reads the user name's buffer. */
	error = rdp_ntlm_read_secbuf(msg, len, 36U, &usr_raw, &usr_len);
	if (error != RDP_OK)
		return error;

	/* Reads the session key's buffer. */
	error = rdp_ntlm_read_secbuf(msg, len, 52U, &sess_raw, &sess_len);
	if (error != RDP_OK)
		return error;

	/* Decodes domain and user names and looks up the account's NT hash. */
	error = rdp_utf16le_to_utf8(dom_raw, dom_len, dom, sizeof(dom));
	if (error != RDP_OK)
		goto cleanup;

	/* Decodes the user name. */
	error = rdp_utf16le_to_utf8(usr_raw, usr_len, usr, sizeof(usr));
	if (error != RDP_OK)
		goto cleanup;

	/* Without a lookup no user is known. */
	if (lookup_cb == NULL) {
		error = RDP_ERR_AUTH;
		goto cleanup;
	}

	/* Asks for the user's NT hash. */
	lookup_rc = lookup_cb(cb_user, dom, usr, nt_hash);
	if (lookup_rc != 0) {
		error = RDP_ERR_AUTH;
		goto cleanup;
	}

	/* Computes ResponseKeyNT = NTOWFv2(nt_hash, user, domain). */
	rdp_ntlm_ntowf_v2(nt_hash, usr_raw, usr_len, dom_raw, dom_len, resp_key_nt);

	/* Verifies NTProofStr = HMAC-MD5(ResponseKeyNT, ServerChallenge || client_blob) in constant time. */
	parts[0].data = cs->server_challenge;
	parts[0].len = sizeof(cs->server_challenge);
	parts[1].data = nt_resp + 16U;
	parts[1].len = nt_len - 16U;
	rdp_hmac_md5(resp_key_nt, sizeof(resp_key_nt), parts, 2U, expected_proof);
	diff = CRYPTO_memcmp(expected_proof, nt_resp, 16U);
	if (diff != 0) {
		error = RDP_ERR_AUTH;
		goto cleanup;
	}

	/* Derives SessionBaseKey = HMAC-MD5(ResponseKeyNT, NTProofStr) and decrypts ExportedSessionKey. */
	parts[0].data = nt_resp;
	parts[0].len = 16U;
	rdp_hmac_md5(resp_key_nt, sizeof(resp_key_nt), parts, 1U, base_key);
	key_exch = 0;
	if ((cs->ntlm_flags & RDP_NTLM_FLAG_KEY_EXCH) != 0U)
		key_exch = 1;

	/* Decrypts the key the client chose, or takes the base key. */
	if (key_exch != 0) {
		/* MS-NLMP 3.2.5.1.2 requires a 16-byte EncryptedRandomSessionKey when KEY_EXCH is negotiated. */
		if (sess_len != 16U) {
			error = RDP_ERR_PROTO;
			goto cleanup;
		}

		/* Decrypts it with RC4. */
		rdp_rc4_init(&rc4, base_key, sizeof(base_key));
		rdp_rc4_crypt(&rc4, sess_raw, exported_key, sizeof(exported_key));
		rdp_rc4_wipe(&rc4);
	} else {
		memcpy(exported_key, base_key, sizeof(exported_key));
	}

	/* Verifies the 16-byte NTLM MIC at offset 72 whenever MsvAvFlags bit 0x2 is set (MS-NLMP 3.2.5.1.2). */
	if (has_mic != 0) {
		if (len < 88U || cs->neg_msg.len == 0U || cs->chal_msg.len == 0U) {
			error = RDP_ERR_PROTO;
			goto cleanup;
		}

		/* The MIC covers the three messages, with its own field as zeros. */
		parts[0].data = cs->neg_msg.data;
		parts[0].len = cs->neg_msg.len;
		parts[1].data = cs->chal_msg.data;
		parts[1].len = cs->chal_msg.len;
		parts[2].data = msg;
		parts[2].len = 72U;
		parts[3].data = mic_zeros;
		parts[3].len = sizeof(mic_zeros);
		parts[4].data = msg + 88U;
		parts[4].len = len - 88U;
		rdp_hmac_md5(exported_key, sizeof(exported_key), parts, 5U, expected_mic);
		diff = CRYPTO_memcmp(expected_mic, msg + 72U, sizeof(expected_mic));
		if (diff != 0) {
			error = RDP_ERR_AUTH;
			goto cleanup;
		}
	}

	/* Initializes both NTLM2 session sealing directions from exported_key. */
	rdp_ntlm_seal_init(&cs->seal_rx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
	rdp_ntlm_seal_init(&cs->seal_tx, exported_key, RDP_NTLM_SERVER_TO_CLIENT);
	cs->seal_rx.key_exch = key_exch;
	cs->seal_tx.key_exch = key_exch;
	cs->keys_ready = 1;
	error = RDP_OK;

cleanup:
	OPENSSL_cleanse(dom, sizeof(dom));
	OPENSSL_cleanse(usr, sizeof(usr));
	OPENSSL_cleanse(nt_hash, sizeof(nt_hash));
	OPENSSL_cleanse(resp_key_nt, sizeof(resp_key_nt));
	OPENSSL_cleanse(expected_proof, sizeof(expected_proof));
	OPENSSL_cleanse(base_key, sizeof(base_key));
	OPENSSL_cleanse(exported_key, sizeof(exported_key));
	OPENSSL_cleanse(expected_mic, sizeof(expected_mic));
	rdp_rc4_wipe(&rc4);
	if (error != RDP_OK)
		return error;

	/* Succeeded: NTLM authentication verified and session keys ready. */
	return RDP_OK;
}
