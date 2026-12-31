/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CredSSP (MS-CSSP) + NTLMv2 client state machine (credssp-client.h).
 *
 * Drives the three-step CredSSP v6 NTLMv2 exchange:
 *   1. start(): sends TSRequest{v6, raw NTLM NEGOTIATE}.
 *   2. feed(CHALLENGE): verifies flags and AV pairs, sends TSRequest{v6,
 *      AUTHENTICATE, sealed pubKeyAuth, 32-byte clientNonce}.
 *   3. feed(server pubKeyAuth): unseals and constant-time compares the
 *      server-to-client binding hash, then sends TSRequest{v6, sealed
 *      TSCredentials} and reports RDP_NLA_DONE.
 */

#include "rdp-internal.h"

#include <crypto/crypto.h>
#include <crypto/rand.h>

#include <stdlib.h>
#include <string.h>

/* Maximum copied credential or server name length accepted by the NLA client. */
#define NLA_STR_MAX		1024U

/* Internal progression of a CredSSP client exchange. */
enum nla_client_state {
	NLA_CLI_INIT = 0,
	NLA_CLI_WAIT_CHALLENGE,
	NLA_CLI_WAIT_PUBKEY,
	NLA_CLI_DONE,
	NLA_CLI_FAILED
};

/*
 * Per-connection CredSSP/NTLMv2 client context.
 *
 * Allocated by rdp_nla_client_new(); all secret fields are erased as soon as
 * they are consumed, on every failure path, and in rdp_nla_client_free().
 */
struct rdp_nla_client {
	enum nla_client_state state;
	char *domain;
	size_t domain_cap;
	char *user;
	size_t user_cap;
	char *password;
	size_t password_cap;
	char *server_name;
	size_t server_name_cap;
	uint8_t *public_key;
	size_t public_key_len;
	uint8_t channel_binding[16];
	int has_channel_binding;
	struct rdp_buf neg_msg;
	uint8_t client_nonce[32];
	struct rdp_ntlm_seal seal_tx;
	struct rdp_ntlm_seal seal_rx;
	uint32_t server_version;	/* Of the server's last TSRequest. */
};

static char *dup_bounded(const char *src, size_t *out_cap);
static void nla_set_failure(struct rdp_failure *failure, enum rdp_failure_kind kind, uint32_t code);
static void nla_wipe_secrets(struct rdp_nla_client *nla);

/*
 * Allocates and initializes a new CredSSP NTLMv2 client context.
 */
struct rdp_nla_client *
rdp_nla_client_new(
	const char *domain,
	const char *user,
	const char *password,
	const char *server_name,
	const uint8_t *public_key,
	size_t public_key_len,
	const uint8_t channel_binding[16])
{
	struct rdp_nla_client *nla;
	char split_dom[NLA_STR_MAX + 1U];
	char split_usr[NLA_STR_MAX + 1U];
	size_t name_len;

	/* Requires a non-empty server public key within the CredSSP size ceiling. */
	if (public_key == NULL || public_key_len == 0U ||
	    public_key_len > RDP_CREDSSP_PDU_MAX)
		return NULL;
	/* Refuses a domain longer than the copy allows. */
	if (domain != NULL) {
		name_len = strlen(domain);
		if (name_len > NLA_STR_MAX)
			return NULL;
	}

	/* Refuses a user name longer than the copy allows. */
	if (user != NULL) {
		name_len = strlen(user);
		if (name_len > NLA_STR_MAX)
			return NULL;
	}

	/* Refuses a password longer than the copy allows. */
	if (password != NULL) {
		name_len = strlen(password);
		if (name_len > NLA_STR_MAX)
			return NULL;
	}

	/* Refuses a server name longer than the copy allows. */
	if (server_name != NULL) {
		name_len = strlen(server_name);
		if (name_len > NLA_STR_MAX)
			return NULL;
	}

	/* Allocates and zeroes the client state context. */
	nla = (struct rdp_nla_client *)calloc(1U, sizeof(*nla));
	if (nla == NULL)
		return NULL;

	/* A new context has sent nothing. */
	nla->state = NLA_CLI_INIT;
	rdp_buf_init(&nla->neg_msg);

	/* Splits DOMAIN\user once so AUTHENTICATE and TSCredentials use identical values. */
	rdp_ntlm_split_user(domain, user, split_dom, sizeof(split_dom),
			    split_usr, sizeof(split_usr));
	nla->domain = dup_bounded(split_dom, &nla->domain_cap);
	nla->user = dup_bounded(split_usr, &nla->user_cap);
	nla->password = dup_bounded(password != NULL ? password : "", &nla->password_cap);
	nla->server_name = dup_bounded(server_name != NULL ? server_name : "", &nla->server_name_cap);
	OPENSSL_cleanse(split_dom, sizeof(split_dom));
	OPENSSL_cleanse(split_usr, sizeof(split_usr));
	if (nla->domain == NULL || nla->user == NULL ||
	    nla->password == NULL || nla->server_name == NULL) {
		rdp_nla_client_free(nla);
		return NULL;
	}

	/* Copies the server public key and optional 16-byte channel binding hash. */
	nla->public_key = (uint8_t *)malloc(public_key_len);
	if (nla->public_key == NULL) {
		rdp_nla_client_free(nla);
		return NULL;
	}

	/* Copies the key. */
	memcpy(nla->public_key, public_key, public_key_len);
	nla->public_key_len = public_key_len;
	if (channel_binding != NULL) {
		memcpy(nla->channel_binding, channel_binding, sizeof(nla->channel_binding));
		nla->has_channel_binding = 1;
	}

	/* Succeeded: NLA client ready for rdp_nla_client_start(). */
	return nla;
}

/*
 * Encodes the initial CredSSP v6 TSRequest carrying a raw NTLM NEGOTIATE message.
 */
int
rdp_nla_client_start(
	struct rdp_nla_client *nla,
	struct rdp_buf *out)
{
	struct rdp_ts_request req;
	int error;

	/* Validates arguments and state. */
	if (nla == NULL || out == NULL)
		return RDP_ERR_INVAL;

	/* A second start is refused. */
	if (nla->state != NLA_CLI_INIT)
		return RDP_ERR_STATE;

	/* Builds the raw 40-byte NTLM NEGOTIATE message and retains it for MIC calculation. */
	error = rdp_ntlm_encode_negotiate(&nla->neg_msg);
	if (error != RDP_OK) {
		nla_wipe_secrets(nla);
		nla->state = NLA_CLI_FAILED;
		return error;
	}

	/* Wraps NEGOTIATE directly inside TSRequest version 6. */
	rdp_buf_clear(out);
	memset(&req, 0, sizeof(req));
	req.version = RDP_CREDSSP_VERSION;
	req.nego_token = nla->neg_msg.data;
	req.nego_token_len = nla->neg_msg.len;
	error = rdp_ts_request_encode(&req, out);
	if (error != RDP_OK) {
		nla_wipe_secrets(nla);
		nla->state = NLA_CLI_FAILED;
		return error;
	}

	/* Waits for the server's CHALLENGE. */
	nla->state = NLA_CLI_WAIT_CHALLENGE;

	/* Succeeded: initial TSRequest written to out. */
	return RDP_OK;
}

/*
 * Feeds exactly one incoming CredSSP TSRequest PDU from the server and produces the next PDU.
 */
int
rdp_nla_client_feed(
	struct rdp_nla_client *nla,
	const uint8_t *data,
	size_t len,
	struct rdp_buf *out,
	enum rdp_nla_step *step,
	struct rdp_failure *failure)
{
	struct rdp_ts_request ts;
	struct rdp_ts_request reply;
	struct rdp_ntlm_challenge chal;
	struct rdp_buf auth_msg;
	struct rdp_buf pka_sealed;
	struct rdp_buf plain;
	struct rdp_buf creds_der;
	struct rdp_buf auth_sealed;
	const uint8_t *ntlm;
	const uint8_t *cb_ptr;
	size_t ntlm_len;
	uint8_t exported_key[16];
	uint8_t binding[32];
	int rand_ok;
	int diff;
	int differs;
	int error;

	/* Validates required pointers and clears any caller failure record. */
	if (failure != NULL) {
		failure->kind = RDP_FAIL_NONE;
		failure->code = 0U;
	}

	/* Refuses a missing pointer. */
	if (nla == NULL || data == NULL || out == NULL || step == NULL)
		return RDP_ERR_INVAL;

	/* Refuses a PDU after the exchange has ended. */
	if (nla->state != NLA_CLI_WAIT_CHALLENGE && nla->state != NLA_CLI_WAIT_PUBKEY) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		return RDP_ERR_STATE;
	}

	/* Initializes working buffers and stack secrets so cleanup can always wipe them. */
	rdp_buf_init(&auth_msg);
	rdp_buf_init(&pka_sealed);
	rdp_buf_init(&plain);
	rdp_buf_init(&creds_der);
	rdp_buf_init(&auth_sealed);
	memset(exported_key, 0, sizeof(exported_key));
	memset(binding, 0, sizeof(binding));
	rdp_buf_clear(out);

	/* Decodes the incoming TSRequest envelope. */
	error = rdp_ts_request_decode(data, len, &ts);
	if (error != RDP_OK) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		goto fail;
	}

	/* Keeps the version the server speaks for the statistics. */
	nla->server_version = ts.version;

	/* Reports any server errorCode immediately regardless of CredSSP stage. */
	if (ts.has_error_code != 0) {
		nla_set_failure(failure, RDP_FAIL_SIGN_IN, ts.error_code);
		error = RDP_ERR_AUTH;
		goto fail;
	}

	/* Refuses CredSSP peers older than version 5 (CVE-2018-0886 binding protection). */
	if (ts.version < 5U) {
		nla_set_failure(failure, RDP_FAIL_CREDSSP_VERSION, ts.version);
		error = RDP_ERR_UNSUPPORTED;
		goto fail;
	}

	/* Stage 1: consumes CHALLENGE and responds with AUTHENTICATE, pubKeyAuth, and clientNonce. */
	if (nla->state == NLA_CLI_WAIT_CHALLENGE) {
		if (ts.nego_token == NULL || ts.nego_token_len == 0U) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			error = RDP_ERR_PROTO;
			goto fail;
		}

		/* Looks for a raw NTLM message; anything else is taken as SPNEGO. */
		differs = 1;
		if (ts.nego_token_len >= 8U)
			differs = memcmp(ts.nego_token, "NTLMSSP\0", 8U);

		/* Takes the NTLM message out of the token. */
		if (differs == 0) {
			ntlm = ts.nego_token;
			ntlm_len = ts.nego_token_len;
		} else {
			error = rdp_spnego_unwrap_ntlm(ts.nego_token, ts.nego_token_len,
						       &ntlm, &ntlm_len);
			if (error != RDP_OK) {
				nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
				goto fail;
			}
		}

		/* Validates CHALLENGE flags and AV pairs. */
		error = rdp_ntlm_decode_challenge(ntlm, ntlm_len, &chal);
		if (error != RDP_OK) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			goto fail;
		}

		/* Builds AUTHENTICATE (including MIC over raw NEGOTIATE/CHALLENGE/AUTHENTICATE). */
		cb_ptr = NULL;
		if (nla->has_channel_binding != 0)
			cb_ptr = nla->channel_binding;

		/* Encodes the AUTHENTICATE message. */
		error = rdp_ntlm_encode_authenticate(&chal, nla->domain, nla->user,
						     nla->password, nla->server_name,
						     cb_ptr, nla->neg_msg.data,
						     nla->neg_msg.len, ntlm, ntlm_len,
						     &auth_msg, exported_key);
		rdp_buf_wipe(&nla->neg_msg);
		if (error != RDP_OK) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			goto fail;
		}

		/* Initializes both NTLM2 session sealing directions and erases exported_key. */
		rdp_ntlm_seal_init(&nla->seal_tx, exported_key, RDP_NTLM_CLIENT_TO_SERVER);
		rdp_ntlm_seal_init(&nla->seal_rx, exported_key, RDP_NTLM_SERVER_TO_CLIENT);
		OPENSSL_cleanse(exported_key, sizeof(exported_key));

		/* Draws the 32-byte clientNonce and seals the client-to-server pubKeyAuth hash (seq 0). */
		rand_ok = RAND_bytes(nla->client_nonce, (int)sizeof(nla->client_nonce));
		if (rand_ok != 1) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			error = RDP_ERR_IO;
			goto fail;
		}

		/* Forms the client's hash over the server's key. */
		error = rdp_credssp_binding(0, nla->client_nonce, nla->public_key,
					    nla->public_key_len, binding);
		if (error != RDP_OK) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			goto fail;
		}

		/* Seals the hash and erases it. */
		error = rdp_ntlm_seal_message(&nla->seal_tx, binding, sizeof(binding), &pka_sealed);
		OPENSSL_cleanse(binding, sizeof(binding));
		if (error != RDP_OK) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			goto fail;
		}

		/* Encodes TSRequest{v6, negoToken=AUTHENTICATE, pubKeyAuth, clientNonce}. */
		memset(&reply, 0, sizeof(reply));
		reply.version = RDP_CREDSSP_VERSION;
		reply.nego_token = auth_msg.data;
		reply.nego_token_len = auth_msg.len;
		reply.pub_key_auth = pka_sealed.data;
		reply.pub_key_auth_len = pka_sealed.len;
		reply.client_nonce = nla->client_nonce;
		error = rdp_ts_request_encode(&reply, out);
		rdp_buf_wipe(&auth_msg);
		rdp_buf_wipe(&pka_sealed);
		if (error != RDP_OK) {
			nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
			goto fail;
		}

		/* Waits for the server's pubKeyAuth. */
		nla->state = NLA_CLI_WAIT_PUBKEY;
		*step = RDP_NLA_SEND;

		/* Succeeded: AUTHENTICATE and pubKeyAuth TSRequest ready to send. */
		return RDP_OK;
	}

	/* Stage 2: verifies server pubKeyAuth (ignoring any negoToken) and seals TSCredentials. */
	if (ts.pub_key_auth == NULL || ts.pub_key_auth_len == 0U) {
		nla_set_failure(failure, RDP_FAIL_SERVER_KEY, 0U);
		error = RDP_ERR_AUTH;
		goto fail;
	}

	/* Unseals the server's hash. */
	error = rdp_ntlm_unseal_message(&nla->seal_rx, ts.pub_key_auth,
					ts.pub_key_auth_len, &plain);
	if (error == RDP_ERR_NOMEM) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		goto fail;
	}

	/* Any other failure means the server's key does not match. */
	if (error != RDP_OK) {
		nla_set_failure(failure, RDP_FAIL_SERVER_KEY, 0U);
		error = RDP_ERR_AUTH;
		goto fail;
	}

	/* Forms the hash the server must have sent. */
	error = rdp_credssp_binding(1, nla->client_nonce, nla->public_key,
				    nla->public_key_len, binding);
	if (error != RDP_OK) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		goto fail;
	}

	/* Refuses a hash of another length. */
	if (plain.len != sizeof(binding)) {
		nla_set_failure(failure, RDP_FAIL_SERVER_KEY, 0U);
		error = RDP_ERR_AUTH;
		goto fail;
	}

	/* Compares the two hashes in constant time and erases them. */
	diff = CRYPTO_memcmp(plain.data, binding, sizeof(binding));
	rdp_buf_wipe(&plain);
	OPENSSL_cleanse(binding, sizeof(binding));
	if (diff != 0) {
		nla_set_failure(failure, RDP_FAIL_SERVER_KEY, 0U);
		error = RDP_ERR_AUTH;
		goto fail;
	}

	/* Encodes and seals TSCredentials at sequence 1, wiping plaintext immediately after. */
	error = rdp_ts_credentials_encode(nla->domain, nla->user, nla->password, &creds_der);
	if (nla->password != NULL)
		OPENSSL_cleanse(nla->password, nla->password_cap);

	/* Gives up when the credentials could not be encoded. */
	if (error != RDP_OK) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		goto fail;
	}

	/* Seals the credentials and erases the plaintext and the secrets. */
	error = rdp_ntlm_seal_message(&nla->seal_tx, creds_der.data, creds_der.len, &auth_sealed);
	rdp_buf_wipe(&creds_der);
	nla_wipe_secrets(nla);
	if (error != RDP_OK) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		goto fail;
	}

	/* Encodes the final TSRequest{v6, authInfo} and completes the CredSSP exchange. */
	memset(&reply, 0, sizeof(reply));
	reply.version = RDP_CREDSSP_VERSION;
	reply.auth_info = auth_sealed.data;
	reply.auth_info_len = auth_sealed.len;
	error = rdp_ts_request_encode(&reply, out);
	rdp_buf_wipe(&auth_sealed);
	if (error != RDP_OK) {
		nla_set_failure(failure, RDP_FAIL_PROTOCOL, 0U);
		goto fail;
	}

	/* The exchange is over. */
	nla->state = NLA_CLI_DONE;
	*step = RDP_NLA_DONE;

	/* Succeeded: authInfo TSRequest ready to send and NLA handshake complete. */
	return RDP_OK;

fail:
	rdp_buf_wipe(&auth_msg);
	rdp_buf_wipe(&pka_sealed);
	rdp_buf_wipe(&plain);
	rdp_buf_wipe(&creds_der);
	rdp_buf_wipe(&auth_sealed);
	OPENSSL_cleanse(exported_key, sizeof(exported_key));
	OPENSSL_cleanse(binding, sizeof(binding));
	nla_wipe_secrets(nla);
	nla->state = NLA_CLI_FAILED;
	return error;
}

/*
 * Returns the CredSSP version of the server's last answer, or 0 before any
 * (NULL allowed).  It is a number of the protocol, not a secret.
 */
uint32_t
rdp_nla_client_server_version(
	const struct rdp_nla_client *nla)
{
	/* A missing context has no answer. */
	if (nla == NULL)
		return 0U;

	/* Succeeded: the version. */
	return nla->server_version;
}

/*
 * Wipes all secret state and frees a CredSSP client context (NULL allowed).
 */
void
rdp_nla_client_free(
	struct rdp_nla_client *nla)
{
	/* Allows NULL pointers safely. */
	if (nla == NULL)
		return;

	/* Wipes session keys, nonces, credentials, and buffers before freeing storage. */
	nla_wipe_secrets(nla);
	if (nla->domain != NULL) {
		OPENSSL_cleanse(nla->domain, nla->domain_cap);
		free(nla->domain);
	}

	/* Erases and frees the user name. */
	if (nla->user != NULL) {
		OPENSSL_cleanse(nla->user, nla->user_cap);
		free(nla->user);
	}

	/* Erases and frees the password. */
	if (nla->password != NULL) {
		OPENSSL_cleanse(nla->password, nla->password_cap);
		free(nla->password);
	}

	/* Erases and frees the server's name. */
	if (nla->server_name != NULL) {
		OPENSSL_cleanse(nla->server_name, nla->server_name_cap);
		free(nla->server_name);
	}

	/* Erases and frees the server's key. */
	if (nla->public_key != NULL) {
		OPENSSL_cleanse(nla->public_key, nla->public_key_len);
		free(nla->public_key);
	}

	/* Erases the context itself. */
	OPENSSL_cleanse(nla, sizeof(*nla));
	free(nla);
}

/* Allocates an exact copy of a NUL-terminated string and records its byte capacity. */
static char *
dup_bounded(
	const char *src,
	size_t *out_cap)
{
	size_t len;
	char *copy;

	/* Allocates exact capacity len + 1 so cleansing covers every byte. */
	len = strlen(src);
	copy = (char *)malloc(len + 1U);
	if (copy == NULL)
		return NULL;

	/* Copies the string with its terminator. */
	memcpy(copy, src, len + 1U);
	*out_cap = len + 1U;

	/* Succeeded: caller owns the copied string. */
	return copy;
}

/* Records a failure kind and code when the caller supplied a failure output struct. */
static void
nla_set_failure(
	struct rdp_failure *failure,
	enum rdp_failure_kind kind,
	uint32_t code)
{
	/* Stores both fields when failure is non-NULL. */
	if (failure != NULL) {
		failure->kind = kind;
		failure->code = code;
	}
}

/* Erases all ephemeral secrets held in the NLA client state machine. */
static void
nla_wipe_secrets(
	struct rdp_nla_client *nla)
{
	/* Clears password, NEGOTIATE bytes, client nonce, channel binding, and seal states. */
	if (nla == NULL)
		return;

	/* Erases the password. */
	if (nla->password != NULL)
		OPENSSL_cleanse(nla->password, nla->password_cap);

	/* Erases the NEGOTIATE message, the nonce, the binding and the seal states. */
	rdp_buf_wipe(&nla->neg_msg);
	OPENSSL_cleanse(nla->client_nonce, sizeof(nla->client_nonce));
	OPENSSL_cleanse(nla->channel_binding, sizeof(nla->channel_binding));
	nla->has_channel_binding = 0;
	rdp_ntlm_seal_wipe(&nla->seal_tx);
	rdp_ntlm_seal_wipe(&nla->seal_rx);
}
