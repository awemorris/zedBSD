/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The client side of NTLMv2 (MS-NLMP).
 *
 * The section numbers in the comments of this file are those of MS-NLMP.
 *
 * Untrusted input.  Every byte of a CHALLENGE comes from the network: its
 * fields are checked against the message before they are read, and the AV
 * pairs are walked with their lengths checked against the list.
 *
 * Secrets.  The password, the NT hash and the keys are wiped from the working
 * copies before each function returns.  Signatures are compared with
 * cryc_ct_equal.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libcrypto/cryc.h"
#include "userland/base/libntlm/ntlm.h"

/* The signature every message starts with, 8 bytes with its terminator. */
#define NTLM_SIGNATURE_TEXT		"NTLMSSP"

/* The message types (2.2.1). */
#define NTLM_TYPE_NEGOTIATE		1U
#define NTLM_TYPE_CHALLENGE		2U
#define NTLM_TYPE_AUTHENTICATE		3U

/* The bytes of a CHALLENGE up to the end of its target info field, and of the fixed part of an AUTHENTICATE with its MIC. */
#define CHALLENGE_FIXED			48U
#define AUTHENTICATE_FIXED		88U

/* The places of the fields of an AUTHENTICATE (2.2.1.3). */
#define FIELD_LM			12U
#define FIELD_NT			20U
#define FIELD_DOMAIN			28U
#define FIELD_USER			36U
#define FIELD_WORKSTATION		44U
#define FIELD_SESSION_KEY		52U
#define AT_FLAGS			60U
#define AT_VERSION			64U
#define AT_MIC				72U

/* The ids of the AV pairs (2.2.2.1). */
#define AV_END				0U
#define AV_COMPUTER_NAME		1U
#define AV_DOMAIN_NAME			2U
#define AV_FLAGS			6U
#define AV_TIMESTAMP			7U
#define AV_TARGET_NAME			9U
#define AV_CHANNEL_BINDINGS		10U

/* The most pairs a list may hold, the terminator apart. */
#define AV_COUNT_MAX			64U

/* The bit of the AV flags that says the AUTHENTICATE carries a MIC. */
#define AV_FLAG_MIC			0x00000002U

/* The bytes of a timestamp, a channel binding, the LM response and a client challenge. */
#define TIMESTAMP_SIZE			8U
#define BINDING_SIZE			16U
#define LM_SIZE				24U
#define CHALLENGE_SIZE			8U

/* The bytes of the blob of the NT response before the target info, and after it (3.3.2). */
#define BLOB_HEAD			28U
#define BLOB_TAIL			4U

/* The most bytes a field of a message can hold: its length has 16 bits. */
#define FIELD_MAX			0xffffU

/* The version of the client: Windows 10, build 0, NTLM revision 15. */
static const uint8_t client_version[8] = { 0x0aU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x0fU };

/* The strings the signing and sealing keys are derived with, their terminators included (3.4.5.2, 3.4.5.3). */
static const char magic_sign_to_server[] = "session key to client-to-server signing key magic constant";
static const char magic_sign_to_client[] = "session key to server-to-client signing key magic constant";
static const char magic_seal_to_server[] = "session key to client-to-server sealing key magic constant";
static const char magic_seal_to_client[] = "session key to server-to-client sealing key magic constant";

/* Writes text as UTF-16LE, or only counts it when out is NULL. */
static int utf16_from_utf8(const char *text, uint8_t *out, size_t *size);

/* Makes the letters of UTF-16LE upper case in place. */
static void utf16_upper(uint8_t *units, size_t size);

/* Returns the upper case of one code unit. */
static uint16_t upper_unit(uint16_t unit);

/* Reads a little-endian 16-bit number. */
static uint32_t load16(const uint8_t *bytes);

/* Reads a little-endian 32-bit number. */
static uint32_t load32(const uint8_t *bytes);

/* Writes a little-endian 16-bit number. */
static void store16(uint8_t *bytes, uint32_t value);

/* Writes a little-endian 32-bit number. */
static void store32(uint8_t *bytes, uint32_t value);

/* Finds the bytes of a field of a message. */
static int read_field(const uint8_t *message, size_t size, size_t at, const uint8_t **bytes, size_t *length);

/* Walks the AV pairs of a CHALLENGE and notes its names and its timestamp. */
static int read_pairs(const uint8_t *list, size_t size, struct ntlm_challenge *challenge);

/* Writes an AV pair, or only counts it when out is NULL. */
static size_t put_pair(uint8_t *out, size_t at, unsigned id, const uint8_t *value, size_t size);

/* Writes the target info the client sends, or only counts it when out is NULL. */
static int client_pairs(const struct ntlm_exchange *exchange, int with_mic, uint8_t *out, size_t *size);

/* Writes a field of an AUTHENTICATE and returns where its bytes go. */
static uint8_t *put_field(uint8_t *message, size_t field, size_t size, size_t *offset);

/*
 * Makes the NT hash of a password: the MD4 of its UTF-16LE form.
 */
int
ntlm_password_hash(
	const char *password,
	uint8_t *nt_hash)
{
	uint8_t *units;
	size_t size;
	int error;

	/* Counts the bytes of the password as UTF-16. */
	error = utf16_from_utf8(password, NULL, &size);
	if (error != 0)
		return error;

	/* One byte more, so that the empty password does not ask for nothing. */
	units = malloc(size + 1U);
	if (units == NULL)
		return ENOMEM;

	/* Hashes it. */
	utf16_from_utf8(password, units, &size);
	ntlm_md4(units, size, nt_hash);
	cryc_wipe(units, size);
	free(units);

	/* Succeeded: nt_hash holds 16 bytes. */
	return 0;
}

/*
 * Makes the response key NTOWFv2: HMAC-MD5 of the user name in upper case and
 * the domain name, both UTF-16LE, under the NT hash (3.3.2).
 */
int
ntlm_response_key(
	const uint8_t *nt_hash,
	const char *user,
	const char *domain,
	uint8_t *key)
{
	struct ntlm_part part;
	uint8_t *units;
	size_t user_size;
	size_t domain_size;
	int error;

	/* Counts the two names as UTF-16. */
	error = utf16_from_utf8(user, NULL, &user_size);
	if (error != 0)
		return error;
	error = utf16_from_utf8(domain, NULL, &domain_size);
	if (error != 0)
		return error;

	units = malloc(user_size + domain_size + 1U);
	if (units == NULL)
		return ENOMEM;

	/* The two names one after the other, the user's in upper case. */
	utf16_from_utf8(user, units, &user_size);
	utf16_upper(units, user_size);
	utf16_from_utf8(domain, units + user_size, &domain_size);

	part.data = units;
	part.size = user_size + domain_size;
	ntlm_hmac_md5(nt_hash, NTLM_KEY_SIZE, &part, 1U, key);

	cryc_wipe(units, user_size + domain_size);
	free(units);

	/* Succeeded: key holds 16 bytes. */
	return 0;
}

/*
 * Makes NTProofStr and the SessionBaseKey (3.3.2).
 */
void
ntlm_proof(
	const uint8_t *response_key,
	const uint8_t *server_challenge,
	const uint8_t *blob,
	size_t size,
	uint8_t *proof,
	uint8_t *session_key)
{
	struct ntlm_part parts[2];

	/* NTProofStr is over the server's challenge and the blob. */
	parts[0].data = server_challenge;
	parts[0].size = CHALLENGE_SIZE;
	parts[1].data = blob;
	parts[1].size = size;
	ntlm_hmac_md5(response_key, NTLM_KEY_SIZE, parts, 2U, proof);

	/* The SessionBaseKey is over NTProofStr. */
	parts[0].data = proof;
	parts[0].size = NTLM_KEY_SIZE;
	ntlm_hmac_md5(response_key, NTLM_KEY_SIZE, parts, 1U, session_key);
}

/*
 * Writes the NEGOTIATE message (2.2.1.1): the flags and the version, with no
 * domain and no workstation.
 */
void
ntlm_negotiate(
	uint32_t flags,
	uint8_t *out)
{
	/* The domain and workstation fields stay zero. */
	memset(out, 0, NTLM_NEGOTIATE_SIZE);
	memcpy(out, NTLM_SIGNATURE_TEXT, sizeof(NTLM_SIGNATURE_TEXT));
	store32(out + 8, NTLM_TYPE_NEGOTIATE);
	store32(out + 12, flags);
	memcpy(out + 32, client_version, sizeof(client_version));
}

/*
 * Reads a CHALLENGE message (2.2.1.2).
 */
int
ntlm_challenge_read(
	const uint8_t *message,
	size_t size,
	struct ntlm_challenge *challenge)
{
	const uint8_t *bytes;
	const uint32_t needed = NTLM_FLAG_UNICODE | NTLM_FLAG_EXTENDED_SECURITY | NTLM_FLAG_TARGET_INFO;
	size_t length;
	uint32_t type;
	int differs;
	int error;

	/* The size, the signature and the type. */
	memset(challenge, 0, sizeof(*challenge));
	if (size < CHALLENGE_FIXED || size > NTLM_CHALLENGE_MAX)
		return EPROTO;
	differs = memcmp(message, NTLM_SIGNATURE_TEXT, sizeof(NTLM_SIGNATURE_TEXT));
	if (differs != 0)
		return EPROTO;
	type = load32(message + 8);
	if (type != NTLM_TYPE_CHALLENGE)
		return EPROTO;

	/* The server must speak UTF-16, NTLM2 session security and send its target info. */
	challenge->flags = load32(message + 20);
	if ((challenge->flags & needed) != needed)
		return EPROTONOSUPPORT;

	memcpy(challenge->server_challenge, message + 24, CHALLENGE_SIZE);

	/* The target name is not used but must lie in the message. */
	error = read_field(message, size, 12U, &bytes, &length);
	if (error != 0)
		return error;

	error = read_field(message, size, 40U, &bytes, &length);
	if (error != 0)
		return error;

	/* The AV pairs: the two names, the timestamp and the terminator. */
	error = read_pairs(bytes, length, challenge);
	if (error != 0)
		return error;

	/* Succeeded: the challenge is decoded. */
	return 0;
}

/*
 * Writes the AUTHENTICATE message (2.2.1.3, 3.1.5.1.2) and the key of the
 * session.  Nothing is written when an error is returned.
 */
int
ntlm_authenticate(
	const struct ntlm_identity *identity,
	const struct ntlm_exchange *exchange,
	uint8_t *out,
	size_t room,
	size_t *size,
	uint8_t *session_key)
{
	const struct ntlm_challenge *challenge;
	struct ntlm_part parts[3];
	struct ntlm_rc4 rc4;
	uint8_t response_key[16];
	uint8_t base_key[16];
	uint8_t mic[16];
	uint8_t *lm;
	uint8_t *nt;
	uint8_t *blob;
	uint8_t *domain;
	uint8_t *user;
	uint8_t *workstation;
	uint8_t *wrapped;
	uint64_t time_value;
	uint32_t flags;
	size_t domain_size;
	size_t user_size;
	size_t workstation_size;
	size_t list_size;
	size_t lm_size;
	size_t nt_size;
	size_t key_size;
	size_t total;
	size_t offset;
	unsigned index;
	int anonymous;
	int exchanged;
	int with_mic;
	int error;

	challenge = exchange->challenge;
	anonymous = identity->anonymous;

	/*
	 * The flags both sides asked for.  An anonymous user has no key to
	 * exchange: both sides then use the base key, which is zero.
	 */
	flags = challenge->flags & (NTLM_CLIENT_FLAGS | NTLM_FLAG_TARGET_INFO);
	if (anonymous) {
		flags |= NTLM_FLAG_ANONYMOUS;
		flags &= ~NTLM_FLAG_KEY_EXCHANGE;
	}

	/* A new key is exchanged when the server wants one for signing or sealing (3.1.5.1.2). */
	exchanged = 0;
	if (!anonymous && (challenge->flags & NTLM_FLAG_KEY_EXCHANGE) != 0U) {
		if ((challenge->flags & (NTLM_FLAG_SIGN | NTLM_FLAG_SEAL)) != 0U)
			exchanged = 1;
	}

	/* A MIC is sent when the server sends the time, which makes it check one. */
	with_mic = 0;
	if (!anonymous && challenge->has_timestamp)
		with_mic = 1;

	/* The sizes of the parts: the anonymous response is one zero byte of LM and no NT. */
	error = utf16_from_utf8(identity->workstation, NULL, &workstation_size);
	if (error != 0)
		return error;

	domain_size = 0U;
	user_size = 0U;
	list_size = 0U;
	lm_size = 1U;
	nt_size = 0U;
	if (!anonymous) {
		error = utf16_from_utf8(identity->domain, NULL, &domain_size);
		if (error != 0)
			return error;
		error = utf16_from_utf8(identity->user, NULL, &user_size);
		if (error != 0)
			return error;
		error = client_pairs(exchange, with_mic, NULL, &list_size);
		if (error != 0)
			return error;
		lm_size = LM_SIZE;
		nt_size = NTLM_KEY_SIZE + BLOB_HEAD + list_size + BLOB_TAIL;
	}

	key_size = 0U;
	if (exchanged)
		key_size = NTLM_KEY_SIZE;

	/* Every field has a 16-bit length, and the whole must fit the room. */
	if (workstation_size > FIELD_MAX || domain_size > FIELD_MAX || user_size > FIELD_MAX || nt_size > FIELD_MAX)
		return EINVAL;
	total = AUTHENTICATE_FIXED + domain_size + user_size + workstation_size + lm_size + nt_size + key_size;
	if (total > room)
		return EMSGSIZE;

	/* The response key is made before anything is written, as it may fail. */
	if (!anonymous) {
		error = ntlm_response_key(identity->nt_hash, identity->user, identity->domain, response_key);
		if (error != 0)
			return error;
	}

	/* The fixed part: signature, type, flags and version; the MIC stays zero until the end. */
	memset(out, 0, AUTHENTICATE_FIXED);
	memcpy(out, NTLM_SIGNATURE_TEXT, sizeof(NTLM_SIGNATURE_TEXT));
	store32(out + 8, NTLM_TYPE_AUTHENTICATE);
	store32(out + AT_FLAGS, flags);
	memcpy(out + AT_VERSION, client_version, sizeof(client_version));

	/* The fields, their bytes in this order. */
	offset = AUTHENTICATE_FIXED;
	domain = put_field(out, FIELD_DOMAIN, domain_size, &offset);
	user = put_field(out, FIELD_USER, user_size, &offset);
	workstation = put_field(out, FIELD_WORKSTATION, workstation_size, &offset);
	lm = put_field(out, FIELD_LM, lm_size, &offset);
	nt = put_field(out, FIELD_NT, nt_size, &offset);
	wrapped = put_field(out, FIELD_SESSION_KEY, key_size, &offset);

	utf16_from_utf8(identity->workstation, workstation, &workstation_size);

	/* An anonymous user sends one zero byte and no key at all. */
	if (anonymous) {
		lm[0] = 0U;
		cryc_wipe(session_key, NTLM_KEY_SIZE);
		*size = total;
		return 0;
	}

	utf16_from_utf8(identity->domain, domain, &domain_size);
	utf16_from_utf8(identity->user, user, &user_size);

	/* The blob: the versions, the time, the client challenge and the target info (3.3.2). */
	blob = nt + NTLM_KEY_SIZE;
	memset(blob, 0, nt_size - NTLM_KEY_SIZE);
	blob[0] = 1U;
	blob[1] = 1U;
	if (challenge->has_timestamp) {
		memcpy(blob + 8, challenge->timestamp, TIMESTAMP_SIZE);
	} else {
		time_value = exchange->time;
		for (index = 0U; index < TIMESTAMP_SIZE; index++)
			blob[8U + index] = (uint8_t)(time_value >> (8U * index));
	}
	memcpy(blob + 16, exchange->client_challenge, CHALLENGE_SIZE);
	client_pairs(exchange, with_mic, blob + BLOB_HEAD, &list_size);

	ntlm_proof(response_key, challenge->server_challenge, blob, nt_size - NTLM_KEY_SIZE, nt, base_key);

	/* The LM response is zero when the time was given, LMv2 otherwise. */
	memset(lm, 0, LM_SIZE);
	if (!challenge->has_timestamp) {
		parts[0].data = challenge->server_challenge;
		parts[0].size = CHALLENGE_SIZE;
		parts[1].data = exchange->client_challenge;
		parts[1].size = CHALLENGE_SIZE;
		ntlm_hmac_md5(response_key, NTLM_KEY_SIZE, parts, 2U, lm);
		memcpy(lm + NTLM_KEY_SIZE, exchange->client_challenge, CHALLENGE_SIZE);
	}

	/* The key of the session: a new one sent under the base key, or the base key itself. */
	if (exchanged) {
		memcpy(session_key, exchange->session_key, NTLM_KEY_SIZE);
		ntlm_rc4_init(&rc4, base_key, NTLM_KEY_SIZE);
		ntlm_rc4_xor(&rc4, session_key, wrapped, NTLM_KEY_SIZE);
		cryc_wipe(&rc4, sizeof(rc4));
	} else {
		memcpy(session_key, base_key, NTLM_KEY_SIZE);
	}

	/* The MIC is over the three messages, its own field still zero. */
	if (with_mic) {
		parts[0].data = exchange->negotiate;
		parts[0].size = exchange->negotiate_size;
		parts[1].data = exchange->challenge_message;
		parts[1].size = exchange->challenge_message_size;
		parts[2].data = out;
		parts[2].size = total;
		ntlm_hmac_md5(session_key, NTLM_KEY_SIZE, parts, 3U, mic);
		memcpy(out + AT_MIC, mic, sizeof(mic));
	}

	cryc_wipe(response_key, sizeof(response_key));
	cryc_wipe(base_key, sizeof(base_key));

	/* Succeeded: the message and the key are written. */
	*size = total;
	return 0;
}

/*
 * Starts the signing of one direction of a session (3.4.5).
 */
void
ntlm_signer_init(
	struct ntlm_signer *signer,
	const uint8_t *session_key,
	enum ntlm_direction direction,
	uint32_t flags)
{
	struct ntlm_part parts[2];
	uint8_t seal_key[16];
	const char *sign_magic;
	const char *seal_magic;
	size_t sign_size;
	size_t seal_size;
	size_t key_bytes;

	/* The strings of the direction, their terminators included. */
	sign_magic = magic_sign_to_client;
	sign_size = sizeof(magic_sign_to_client);
	seal_magic = magic_seal_to_client;
	seal_size = sizeof(magic_seal_to_client);
	if (direction == NTLM_TO_SERVER) {
		sign_magic = magic_sign_to_server;
		sign_size = sizeof(magic_sign_to_server);
		seal_magic = magic_seal_to_server;
		seal_size = sizeof(magic_seal_to_server);
	}

	memset(signer, 0, sizeof(*signer));

	/* The checksum of a signature is encrypted when a key was exchanged (3.4.4.2). */
	if ((flags & NTLM_FLAG_KEY_EXCHANGE) != 0U)
		signer->encrypt = 1;

	/* The signing key. */
	parts[0].data = session_key;
	parts[0].size = NTLM_KEY_SIZE;
	parts[1].data = (const uint8_t *)sign_magic;
	parts[1].size = sign_size;
	ntlm_md5(parts, 2U, signer->key);

	/* The sealing key is made from less of the session key when the server offers fewer bits (3.4.5.3). */
	key_bytes = 5U;
	if ((flags & NTLM_FLAG_56) != 0U)
		key_bytes = 7U;
	if ((flags & NTLM_FLAG_128) != 0U)
		key_bytes = NTLM_KEY_SIZE;
	parts[0].size = key_bytes;
	parts[1].data = (const uint8_t *)seal_magic;
	parts[1].size = seal_size;
	ntlm_md5(parts, 2U, seal_key);
	ntlm_rc4_init(&signer->rc4, seal_key, sizeof(seal_key));
	cryc_wipe(seal_key, sizeof(seal_key));
}

/*
 * Writes the signature of the next message (3.4.4.2).
 */
void
ntlm_sign(
	struct ntlm_signer *signer,
	const uint8_t *data,
	size_t size,
	uint8_t *signature)
{
	struct ntlm_part parts[2];
	uint8_t number[4];
	uint8_t checksum[16];

	/* HMAC-MD5 of the sequence number and the message. */
	store32(number, signer->sequence);
	parts[0].data = number;
	parts[0].size = sizeof(number);
	parts[1].data = data;
	parts[1].size = size;
	ntlm_hmac_md5(signer->key, sizeof(signer->key), parts, 2U, checksum);

	/* Only the first 8 bytes are kept, encrypted when a key was exchanged. */
	if (signer->encrypt)
		ntlm_rc4_xor(&signer->rc4, checksum, checksum, 8U);

	/* The version 1, the checksum and the sequence number. */
	store32(signature, 1U);
	memcpy(signature + 4, checksum, 8U);
	memcpy(signature + 12, number, sizeof(number));
	signer->sequence++;
	cryc_wipe(checksum, sizeof(checksum));
}

/*
 * Checks the signature of the next message.
 */
int
ntlm_verify(
	struct ntlm_signer *signer,
	const uint8_t *data,
	size_t size,
	const uint8_t *signature)
{
	uint8_t expected[NTLM_SIGNATURE_SIZE];
	int equal;

	/* The signature the message should carry, compared in constant time. */
	ntlm_sign(signer, data, size, expected);
	equal = cryc_ct_equal(expected, signature, NTLM_SIGNATURE_SIZE);
	cryc_wipe(expected, sizeof(expected));
	if (!equal)
		return EBADMSG;

	/* Succeeded: the signature is right. */
	return 0;
}

/*
 * Wipes a signer.
 */
void
ntlm_signer_clear(
	struct ntlm_signer *signer)
{
	/* The keys and the key stream are secret. */
	cryc_wipe(signer, sizeof(*signer));
}

/*
 * Writes a UTF-8 string as UTF-16LE into out, or only counts its bytes when
 * out is NULL.  Overlong forms, surrogates, values above U+10FFFF and cut
 * characters are refused with EINVAL.
 */
static int
utf16_from_utf8(
	const char *text,
	uint8_t *out,
	size_t *size)
{
	const uint8_t *at;
	uint32_t code;
	uint32_t least;
	size_t count;
	size_t index;
	size_t written;

	written = 0U;

	/* Each character in turn. */
	for (at = (const uint8_t *)text; at[0] != 0U; at += count) {
		/* The first byte says how long the character is and how small its value may be. */
		if (at[0] < 0x80U) {
			code = at[0];
			count = 1U;
			least = 0U;
		} else if ((at[0] & 0xe0U) == 0xc0U) {
			code = at[0] & 0x1fU;
			count = 2U;
			least = 0x80U;
		} else if ((at[0] & 0xf0U) == 0xe0U) {
			code = at[0] & 0x0fU;
			count = 3U;
			least = 0x800U;
		} else if ((at[0] & 0xf8U) == 0xf0U) {
			code = at[0] & 0x07U;
			count = 4U;
			least = 0x10000U;
		} else {
			return EINVAL;
		}

		/* The rest; the terminator is no continuation byte, so a cut character ends the loop here. */
		for (index = 1U; index < count; index++) {
			if ((at[index] & 0xc0U) != 0x80U)
				return EINVAL;
			code = (code << 6) | (at[index] & 0x3fU);
		}
		if (code < least || code > 0x10ffffU)
			return EINVAL;
		if (code >= 0xd800U && code <= 0xdfffU)
			return EINVAL;

		/* A value past the first plane takes a pair of surrogates. */
		if (code < 0x10000U) {
			if (out != NULL)
				store16(out + written, code);
			written += 2U;
		} else {
			code -= 0x10000U;
			if (out != NULL) {
				store16(out + written, 0xd800U | (code >> 10));
				store16(out + written + 2U, 0xdc00U | (code & 0x3ffU));
			}
			written += 4U;
		}
	}

	/* Succeeded: reports the size in bytes. */
	*size = written;
	return 0;
}

/* Makes each code unit of UTF-16LE upper case in place. */
static void
utf16_upper(
	uint8_t *units,
	size_t size)
{
	size_t index;

	/* Surrogates are in no range upper_unit changes. */
	for (index = 0U; index + 1U < size; index += 2U)
		store16(units + index, upper_unit((uint16_t)load16(units + index)));
}

/*
 * Returns the upper case of a code unit, for the ASCII, Latin-1, Latin
 * Extended-A, Greek, Cyrillic and fullwidth Latin letters; every other value
 * is returned as it is.
 */
static uint16_t
upper_unit(
	uint16_t unit)
{
	/* ASCII and Latin-1, where the division sign at U+00F7 has no case. */
	if (unit >= 0x0061U && unit <= 0x007aU)
		return (uint16_t)(unit - 0x0020U);
	if (unit >= 0x00e0U && unit <= 0x00feU && unit != 0x00f7U)
		return (uint16_t)(unit - 0x0020U);
	if (unit == 0x00ffU)
		return 0x0178U;

	/* Latin Extended-A: the small letters are the odd values in some blocks and the even ones in others; the dotless i has none. */
	if (((unit >= 0x0101U && unit <= 0x0137U && unit != 0x0131U) ||
	     (unit >= 0x014bU && unit <= 0x0177U)) &&
	    (unit & 1U) != 0U)
		return (uint16_t)(unit - 1U);
	if (((unit >= 0x013aU && unit <= 0x0148U) ||
	     (unit >= 0x017aU && unit <= 0x017eU)) &&
	    (unit & 1U) == 0U)
		return (uint16_t)(unit - 1U);

	/* Greek, with the final sigma and the letters with a tonos or a dialytika. */
	if (unit == 0x03c2U)
		return 0x03a3U;
	if (unit >= 0x03b1U && unit <= 0x03c9U)
		return (uint16_t)(unit - 0x0020U);
	if (unit == 0x03acU)
		return 0x0386U;
	if (unit >= 0x03adU && unit <= 0x03afU)
		return (uint16_t)(unit - 0x0025U);
	if (unit == 0x03caU || unit == 0x03cbU)
		return (uint16_t)(unit - 0x0020U);
	if (unit == 0x03ccU)
		return 0x038cU;
	if (unit == 0x03cdU || unit == 0x03ceU)
		return (uint16_t)(unit - 0x003fU);

	/* Cyrillic. */
	if (unit >= 0x0430U && unit <= 0x044fU)
		return (uint16_t)(unit - 0x0020U);
	if (unit >= 0x0450U && unit <= 0x045fU)
		return (uint16_t)(unit - 0x0050U);

	/* Fullwidth Latin. */
	if (unit >= 0xff41U && unit <= 0xff5aU)
		return (uint16_t)(unit - 0x0020U);

	/* Succeeded: the unit has no upper case here. */
	return unit;
}

/* Reads a little-endian 16-bit number. */
static uint32_t
load16(
	const uint8_t *bytes)
{
	/* The low byte comes first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}

/* Reads a little-endian 32-bit number. */
static uint32_t
load32(
	const uint8_t *bytes)
{
	/* The low half comes first. */
	return load16(bytes) | (load16(bytes + 2) << 16);
}

/* Writes a little-endian 16-bit number. */
static void
store16(
	uint8_t *bytes,
	uint32_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Writes a little-endian 32-bit number. */
static void
store32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The low half comes first. */
	store16(bytes, value);
	store16(bytes + 2, value >> 16);
}

/* Finds the bytes of the field at "at" (its length, maximum and offset) inside the message. */
static int
read_field(
	const uint8_t *message,
	size_t size,
	size_t at,
	const uint8_t **bytes,
	size_t *length)
{
	uint32_t count;
	uint32_t offset;

	/* The offset and the length are checked without a sum that could wrap. */
	count = load16(message + at);
	offset = load32(message + at + 4U);
	if ((size_t)offset > size || (size_t)count > size - (size_t)offset)
		return EPROTO;

	/* Succeeded: the field lies in the message. */
	*bytes = message + offset;
	*length = count;
	return 0;
}

/*
 * Walks the AV pairs of a CHALLENGE: every pair inside the list, at most 64
 * of them, the terminator with no value, both names, and a timestamp of 8
 * bytes.  The target info kept for the answer is the list without the
 * terminator.
 */
static int
read_pairs(
	const uint8_t *list,
	size_t size,
	struct ntlm_challenge *challenge)
{
	size_t at;
	size_t length;
	unsigned id;
	unsigned count;
	int computer;
	int domain;

	at = 0U;
	count = 0U;
	computer = 0;
	domain = 0;

	/* Each pair up to the terminator. */
	for (;;) {
		/* A list without a terminator runs out here. */
		if (size - at < 4U)
			return EPROTO;
		id = load16(list + at);
		length = load16(list + at + 2U);
		if (size - at - 4U < length)
			return EPROTO;
		if (id == AV_END)
			break;

		count++;
		if (count > AV_COUNT_MAX)
			return EPROTO;

		/* The pairs the answer depends on. */
		if (id == AV_COMPUTER_NAME)
			computer = 1;
		if (id == AV_DOMAIN_NAME)
			domain = 1;
		if (id == AV_TIMESTAMP) {
			if (length != TIMESTAMP_SIZE)
				return EPROTO;
			memcpy(challenge->timestamp, list + at + 4U, TIMESTAMP_SIZE);
			challenge->has_timestamp = 1;
		}
		at += 4U + length;
	}

	/* The terminator holds nothing, and a server names itself. */
	if (length != 0U)
		return EPROTO;
	if (!computer || !domain)
		return EPROTO;

	/* Succeeded: the list is well formed. */
	challenge->target_info = list;
	challenge->target_info_size = at;
	return 0;
}

/* Writes a pair at "at" and returns the place after it; only counts when out is NULL. */
static size_t
put_pair(
	uint8_t *out,
	size_t at,
	unsigned id,
	const uint8_t *value,
	size_t size)
{
	/* The id, the length and the value. */
	if (out != NULL) {
		store16(out + at, id);
		store16(out + at + 2U, (uint32_t)size);
		if (size != 0U)
			memcpy(out + at + 4U, value, size);
	}

	/* Succeeded: reports where the list goes on. */
	return at + 4U + size;
}

/*
 * Writes the target info the client sends (3.1.5.1.2): the server's pairs but
 * the flags, the target name and the channel bindings; then the flags, the
 * channel bindings, the target name and the terminator.  With out NULL only
 * the size is counted.
 */
static int
client_pairs(
	const struct ntlm_exchange *exchange,
	int with_mic,
	uint8_t *out,
	size_t *size)
{
	const struct ntlm_challenge *challenge;
	const uint8_t *list;
	const uint8_t *binding;
	uint8_t zero_binding[BINDING_SIZE];
	uint8_t flag_bytes[4];
	uint32_t flags;
	size_t list_size;
	size_t at;
	size_t end;
	size_t length;
	size_t name_size;
	unsigned id;
	int error;

	challenge = exchange->challenge;
	list = challenge->target_info;
	list_size = challenge->target_info_size;
	at = 0U;
	end = 0U;
	flags = 0U;

	/* Copies the server's pairs, keeping the value of its flags. */
	while (list_size - at >= 4U) {
		id = load16(list + at);
		length = load16(list + at + 2U);
		if (list_size - at - 4U < length)
			return EINVAL;
		if (id == AV_FLAGS && length == 4U)
			flags = load32(list + at + 4U);
		if (id != AV_FLAGS && id != AV_TARGET_NAME && id != AV_CHANNEL_BINDINGS)
			end = put_pair(out, end, id, list + at + 4U, length);
		at += 4U + length;
	}

	/* The flags, which say a MIC follows. */
	if (with_mic)
		flags |= AV_FLAG_MIC;
	if (flags != 0U) {
		store32(flag_bytes, flags);
		end = put_pair(out, end, AV_FLAGS, flag_bytes, sizeof(flag_bytes));
	}

	/* The channel bindings, zeros when the transport has none. */
	memset(zero_binding, 0, sizeof(zero_binding));
	binding = exchange->channel_binding;
	if (binding == NULL)
		binding = zero_binding;
	end = put_pair(out, end, AV_CHANNEL_BINDINGS, binding, BINDING_SIZE);

	/* The service the client means to reach. */
	error = utf16_from_utf8(exchange->target_name, NULL, &name_size);
	if (error != 0)
		return error;
	if (name_size > FIELD_MAX)
		return EINVAL;
	if (out != NULL) {
		store16(out + end, AV_TARGET_NAME);
		store16(out + end + 2U, (uint32_t)name_size);
		utf16_from_utf8(exchange->target_name, out + end + 4U, &name_size);
	}
	end += 4U + name_size;

	/* The terminator. */
	end = put_pair(out, end, AV_END, NULL, 0U);

	/* Succeeded: reports the size. */
	*size = end;
	return 0;
}

/* Writes the length and offset of a field, returns the place of its bytes and moves the offset past them. */
static uint8_t *
put_field(
	uint8_t *message,
	size_t field,
	size_t size,
	size_t *offset)
{
	uint8_t *bytes;

	/* The length, the maximum length (the same) and the offset. */
	store16(message + field, (uint32_t)size);
	store16(message + field + 2U, (uint32_t)size);
	store32(message + field + 4U, (uint32_t)*offset);
	bytes = message + *offset;
	*offset += size;

	/* Succeeded: reports where the bytes go. */
	return bytes;
}
