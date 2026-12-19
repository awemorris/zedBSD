/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The software authenticator of the tests (bind/webauthn-virtual.h).
 *
 * It keeps up to VIRTUAL_MAX credentials, each with a P-256 key pair made by libcrypto-compat's key generation, and
 * signs with ECDSA (FIPS 186-5 6.4.1) over the same library's Montgomery arithmetic: the library's public interface
 * has no signing for an EC key, so this uses its inner calls (cryc_*), which the engine's builds link.
 */

#include "bind/webauthn-virtual.h"

#include "userland/base/libcrypto-compat/cryc-bn.h"
#include "userland/base/libcrypto-compat/cryc-ecc.h"
#include "userland/base/libcrypto-compat/cryc-hash.h"
#include "userland/base/libcrypto-compat/cryc-os.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many credentials it keeps, and the longest a relying party's ID is kept. */
#define VIRTUAL_MAX		64U
#define VIRTUAL_RP_MAX		256U

/* The AAGUID it puts in a registration's authenticator data (the "none" attestation anonymizes it). */
static const unsigned char virtual_aaguid[16] = { 'v', 'i', 'r', 't', 'u', 'a', 'l', '-', 'a', 'u', 't', 'h', 0, 0, 0, 1 };

/* A credential: its ID, relying party, key pair, the user handle of a resident one and its signature counter. */
struct virtual_credential {
	int used;
	int resident;
	unsigned char id[32];
	char rp_id[VIRTUAL_RP_MAX];
	unsigned char user_handle[64];
	size_t user_handle_length;
	unsigned char private_key[32];
	unsigned char public_key[65];
	uint32_t counter;
	unsigned sequence;
};

static struct virtual_credential virtual_credentials[VIRTUAL_MAX];
static unsigned virtual_sequence;
static struct cryc_ecp virtual_ec;
static int virtual_ec_ready;

static const struct cryc_ecp *virtual_curve(void);

static int virtual_sign(const unsigned char *private_key, const unsigned char *message, size_t length, struct webauthn_bytes *der);
static int virtual_der_integer(struct webauthn_bytes *out, const unsigned char *value, size_t length);
static struct virtual_credential *virtual_find(const char *rp_id, const unsigned char *id, size_t length);
static int virtual_has(const struct browser_authenticator_request *request, unsigned char byte);

/* The curve P-256, prepared once. */
static const struct cryc_ecp *
virtual_curve(void)
{
	if (!virtual_ec_ready) {
		if (cryc_ecp_init(&virtual_ec, CRYC_CURVE_P256) != 0)
			return NULL;
		virtual_ec_ready = 1;
	}
	return &virtual_ec;
}

/* Tells whether the environment asks for the software authenticator. */
int
webauthn_virtual_enabled(void)
{
	const char *value;

	value = getenv("BROWSER_WEBAUTHN_VIRTUAL");
	return value != NULL && strcmp(value, "1") == 0;
}

/* Lets what an answer owns go. */
void
webauthn_virtual_release(
	struct webauthn_virtual_answer *answer)
{
	webauthn_bytes_release(&answer->auth_data);
	webauthn_bytes_release(&answer->signature);
	memset(answer, 0, sizeof(*answer));
}

/* Finds a credential of a relying party by its ID. */
static struct virtual_credential *
virtual_find(
	const char *rp_id,
	const unsigned char *id,
	size_t length)
{
	size_t index;

	if (length != 32U)
		return NULL;
	for (index = 0; index < VIRTUAL_MAX; index++) {
		if (virtual_credentials[index].used && strcmp(virtual_credentials[index].rp_id, rp_id) == 0 &&
		    memcmp(virtual_credentials[index].id, id, 32) == 0)
			return &virtual_credentials[index];
	}
	return NULL;
}

/* Tells whether a request lists a credential of one byte. */
static int
virtual_has(
	const struct browser_authenticator_request *request,
	unsigned char byte)
{
	size_t index;

	for (index = 0; index < request->credential_count; index++) {
		if (request->credentials[index].id_length == 1U && request->credentials[index].id[0] == byte)
			return 1;
	}
	return 0;
}

/* Writes a DER INTEGER of a big-endian unsigned value. */
static int
virtual_der_integer(
	struct webauthn_bytes *out,
	const unsigned char *value,
	size_t length)
{
	while (length > 1U && value[0] == 0) {
		value++;
		length--;
	}
	webauthn_bytes_byte(out, 0x02);
	webauthn_bytes_byte(out, (unsigned)(length + ((value[0] & 0x80U) != 0 ? 1U : 0U)));
	if ((value[0] & 0x80U) != 0)
		webauthn_bytes_byte(out, 0);
	return webauthn_bytes_append(out, value, length);
}

/*
 * Signs a message with ECDSA on P-256 and SHA-256, the signature as DER (Ecdsa-Sig-Value).  The nonce comes from
 * the library's key generation; the arithmetic is the library's constant-time one.
 */
static int
virtual_sign(
	const unsigned char *private_key,
	const unsigned char *message,
	size_t length,
	struct webauthn_bytes *der)
{
	const struct cryc_ecp *curve;
	struct webauthn_bytes body;
	unsigned char hash[32];
	unsigned char nonce[32];
	unsigned char point[65];
	unsigned char order[32];
	unsigned char r_bytes[32];
	unsigned char s_bytes[32];
	uint32_t e[8];
	uint32_t r[8];
	uint32_t d[8];
	uint32_t k[8];
	uint32_t t[8];
	uint32_t s[8];
	int attempt;
	int error;

	/* The curve. */
	curve = virtual_curve();
	if (curve == NULL)
		return EIO;
	if (cryc_hash_digest(CRYC_HASH_SHA256, message, length, hash) != 0)
		return EIO;
	cryc_bn_decode(e, 8, hash, 32);
	cryc_bn_reduce_once(e, e, &curve->order);
	cryc_bn_decode(d, 8, private_key, 32);

	/* n - 2, the exponent of the inverse. */
	cryc_bn_encode(curve->order.modulus, 8, order, 32);
	order[31] = (unsigned char)(order[31] - 2U);

	for (attempt = 0; attempt < 16; attempt++) {
		/* R = k * G; r = x(R) mod n. */
		error = cryc_ecc_keygen(curve, nonce, point, cryc_os_random, NULL);
		if (error != 0)
			return error;
		cryc_bn_decode(r, 8, point + 1, 32);
		cryc_bn_reduce_once(r, r, &curve->order);
		if (cryc_bn_is_zero(r, 8) != 0)
			continue;

		/* s = k^-1 (e + r d) mod n, in Montgomery form. */
		cryc_bn_decode(k, 8, nonce, 32);
		cryc_bn_to_mont(k, k, &curve->order);
		cryc_bn_mont_exp(k, k, order, 32, &curve->order);
		cryc_bn_to_mont(t, r, &curve->order);
		cryc_bn_to_mont(s, d, &curve->order);
		cryc_bn_mont_mul(t, t, s, &curve->order);
		cryc_bn_to_mont(s, e, &curve->order);
		cryc_bn_mod_add(t, t, s, &curve->order);
		cryc_bn_mont_mul(s, k, t, &curve->order);
		cryc_bn_from_mont(s, s, &curve->order);
		if (cryc_bn_is_zero(s, 8) != 0)
			continue;

		/* The signature as DER. */
		cryc_bn_encode(r, 8, r_bytes, 32);
		cryc_bn_encode(s, 8, s_bytes, 32);
		webauthn_bytes_init(&body);
		virtual_der_integer(&body, r_bytes, 32);
		virtual_der_integer(&body, s_bytes, 32);
		webauthn_bytes_byte(der, 0x30);
		webauthn_bytes_byte(der, (unsigned)body.length);
		webauthn_bytes_append(der, body.data, body.length);
		error = body.error != 0 ? body.error : der->error;
		webauthn_bytes_release(&body);
		cryc_wipe(nonce, sizeof(nonce));
		return error;
	}
	return EIO;
}

/* Answers a request. */
int
webauthn_virtual_handle(
	const struct browser_authenticator_request *request,
	struct webauthn_virtual_answer *answer)
{
	static const unsigned char cose_head[] = { 0xa5, 0x01, 0x02, 0x03, 0x26, 0x20, 0x01, 0x21, 0x58, 0x20 };
	static const unsigned char cose_y[] = { 0x22, 0x58, 0x20 };
	struct virtual_credential *credential;
	struct webauthn_bytes message;
	unsigned char hash[32];
	unsigned char fixed[WEBAUTHN_AUTH_DATA_BASE];
	unsigned char id_length[2];
	unsigned flags;
	size_t index;
	size_t oldest;
	int supported;
	int error;

	memset(answer, 0, sizeof(*answer));
	answer->result.attachment = BROWSER_AUTHENTICATOR_ATTACHMENT_CROSS_PLATFORM;
	answer->result.transports = BROWSER_AUTHENTICATOR_TRANSPORT_USB;
	answer->result.resident_key = BROWSER_AUTHENTICATOR_OPTION_UNSET;
	if (cryc_hash_digest(CRYC_HASH_SHA256, (const uint8_t *)request->rp_id, strlen(request->rp_id), hash) != 0)
		return EIO;
	flags = WEBAUTHN_FLAG_UP;
	if (request->user_verification != BROWSER_AUTHENTICATOR_DISCOURAGED)
		flags |= WEBAUTHN_FLAG_UV;

	if (request->operation == BROWSER_AUTHENTICATOR_GET) {
		/* A request that is never answered; then the credential: one of the list, or the latest resident one. */
		if (virtual_has(request, 0x00))
			return 1;
		credential = NULL;
		for (index = 0; credential == NULL && index < request->credential_count; index++)
			credential = virtual_find(request->rp_id, request->credentials[index].id, request->credentials[index].id_length);
		if (request->credential_count == 0) {
			for (index = 0; index < VIRTUAL_MAX; index++) {
				if (virtual_credentials[index].used && virtual_credentials[index].resident &&
				    strcmp(virtual_credentials[index].rp_id, request->rp_id) == 0 &&
				    (credential == NULL || virtual_credentials[index].sequence > credential->sequence))
					credential = &virtual_credentials[index];
			}
		}
		if (credential == NULL) {
			answer->result.status = BROWSER_AUTHENTICATOR_NOT_ALLOWED;
			return 0;
		}

		/* The authenticator data, signed with the client data's hash after it. */
		credential->counter++;
		memcpy(fixed, hash, 32);
		fixed[32] = (unsigned char)flags;
		fixed[33] = (unsigned char)(credential->counter >> 24);
		fixed[34] = (unsigned char)(credential->counter >> 16);
		fixed[35] = (unsigned char)(credential->counter >> 8);
		fixed[36] = (unsigned char)credential->counter;
		webauthn_bytes_init(&answer->auth_data);
		webauthn_bytes_init(&answer->signature);
		webauthn_bytes_append(&answer->auth_data, fixed, sizeof(fixed));
		webauthn_bytes_init(&message);
		webauthn_bytes_append(&message, fixed, sizeof(fixed));
		webauthn_bytes_append(&message, request->client_data_hash, 32);
		error = message.error;
		if (error == 0)
			error = virtual_sign(credential->private_key, message.data, message.length, &answer->signature);
		webauthn_bytes_release(&message);
		if (error != 0 || answer->auth_data.error != 0) {
			webauthn_virtual_release(answer);
			return error != 0 ? error : ENOMEM;
		}
		memcpy(answer->credential_id, credential->id, 32);
		answer->result.credential_id = answer->credential_id;
		answer->result.credential_id_length = 32;
		answer->result.authenticator_data = answer->auth_data.data;
		answer->result.authenticator_data_length = answer->auth_data.length;
		answer->result.signature = answer->signature.data;
		answer->result.signature_length = answer->signature.length;
		if (credential->resident) {
			memcpy(answer->user_handle, credential->user_handle, credential->user_handle_length);
			answer->result.user_handle = answer->user_handle;
			answer->result.user_handle_length = credential->user_handle_length;
		}
		return 0;
	}

	/* A create: only ES256, and a user ID of one byte 0x00 is never answered. */
	if (request->user_id_length == 1U && request->user_id[0] == 0x00)
		return 1;
	supported = 0;
	for (index = 0; index < request->algorithm_count; index++) {
		if (request->algorithms[index] == -7)
			supported = 1;
	}
	if (!supported) {
		answer->result.status = BROWSER_AUTHENTICATOR_NOT_SUPPORTED;
		return 0;
	}
	for (index = 0; index < request->credential_count; index++) {
		if (virtual_find(request->rp_id, request->credentials[index].id, request->credentials[index].id_length) != NULL) {
			answer->result.status = BROWSER_AUTHENTICATOR_INVALID_STATE;
			return 0;
		}
	}
	if (strlen(request->rp_id) >= VIRTUAL_RP_MAX || request->user_id_length > sizeof(credential->user_handle)) {
		answer->result.status = BROWSER_AUTHENTICATOR_UNKNOWN;
		return 0;
	}

	/* A slot: a free one, else the oldest. */
	credential = NULL;
	oldest = 0;
	for (index = 0; index < VIRTUAL_MAX; index++) {
		if (!virtual_credentials[index].used) {
			credential = &virtual_credentials[index];
			break;
		}
		if (virtual_credentials[index].sequence < virtual_credentials[oldest].sequence)
			oldest = index;
	}
	if (credential == NULL)
		credential = &virtual_credentials[oldest];
	memset(credential, 0, sizeof(*credential));
	error = cryc_os_random(NULL, credential->id, sizeof(credential->id));
	if (error == 0)
		error = cryc_ecc_keygen(virtual_curve(), credential->private_key, credential->public_key, cryc_os_random, NULL);
	if (error != 0)
		return EIO;
	credential->used = 1;
	credential->sequence = ++virtual_sequence;
	credential->resident = request->resident_key_option == BROWSER_AUTHENTICATOR_OPTION_TRUE;
	strcpy(credential->rp_id, request->rp_id);
	memcpy(credential->user_handle, request->user_id, request->user_id_length);
	credential->user_handle_length = request->user_id_length;

	/* The authenticator data: the relying party's hash, UP, UV and AT, the counter 0, the AAGUID, the ID and the COSE key. */
	webauthn_bytes_init(&answer->auth_data);
	webauthn_bytes_append(&answer->auth_data, hash, 32);
	webauthn_bytes_byte(&answer->auth_data, flags | WEBAUTHN_FLAG_AT);
	webauthn_bytes_append(&answer->auth_data, "\0\0\0\0", 4);
	webauthn_bytes_append(&answer->auth_data, virtual_aaguid, sizeof(virtual_aaguid));
	id_length[0] = 0;
	id_length[1] = (unsigned char)sizeof(credential->id);
	webauthn_bytes_append(&answer->auth_data, id_length, 2);
	webauthn_bytes_append(&answer->auth_data, credential->id, sizeof(credential->id));
	webauthn_bytes_append(&answer->auth_data, cose_head, sizeof(cose_head));
	webauthn_bytes_append(&answer->auth_data, credential->public_key + 1, 32);
	webauthn_bytes_append(&answer->auth_data, cose_y, sizeof(cose_y));
	webauthn_bytes_append(&answer->auth_data, credential->public_key + 33, 32);
	if (answer->auth_data.error != 0) {
		webauthn_virtual_release(answer);
		return ENOMEM;
	}
	memcpy(answer->credential_id, credential->id, 32);
	answer->result.credential_id = answer->credential_id;
	answer->result.credential_id_length = 32;
	answer->result.authenticator_data = answer->auth_data.data;
	answer->result.authenticator_data_length = answer->auth_data.length;
	answer->result.attestation_format = "none";
	answer->result.resident_key = credential->resident ? BROWSER_AUTHENTICATOR_OPTION_TRUE : BROWSER_AUTHENTICATOR_OPTION_FALSE;
	return 0;
}
