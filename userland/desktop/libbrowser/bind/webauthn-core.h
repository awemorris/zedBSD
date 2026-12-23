/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of WebAuthn that need neither the script engine nor the host
 * (webauthn-core.c): base64url, the client data, the check of an iframe's
 * permission, the authenticator data of a U2F answer, the attestation
 * object, and the records that carry a request and an answer between the
 * prelude and the natives (the checks of a relying party's ID and of an
 * appid are in website/webauthn-rules.h, included here).  Each is a
 * function of its arguments, tested with fixed vectors.
 */

#ifndef KEILAND_BROWSER_BIND_WEBAUTHN_CORE_H
#define KEILAND_BROWSER_BIND_WEBAUTHN_CORE_H

#include "userland/desktop/website/webauthn-rules.h"

#include <stddef.h>
#include <stdint.h>

/* A buffer of bytes that grows (failure of memory is remembered in error and every later append is refused). */
struct webauthn_bytes {
	unsigned char *data;
	size_t length;
	size_t capacity;
	int error;
};

void webauthn_bytes_init(struct webauthn_bytes *bytes);
void webauthn_bytes_release(struct webauthn_bytes *bytes);
int webauthn_bytes_append(struct webauthn_bytes *bytes, const void *data, size_t length);
int webauthn_bytes_byte(struct webauthn_bytes *bytes, unsigned byte);

/*
 * base64url without padding (RFC 4648 section 5): the length of the text
 * for length bytes, and the text itself (not ended by a NUL).
 */
size_t webauthn_base64url_length(size_t length);
void webauthn_base64url_encode(const unsigned char *data, size_t length, char *text);

/*
 * The client data (the JSON the authenticator signs the hash of): type is
 * "webauthn.get" or "webauthn.create", the members come in the order type,
 * challenge, origin, crossOrigin and, for a frame of another origin
 * (top_origin not NULL), topOrigin.  Writes up to size bytes (no NUL) and
 * returns the length the whole needs, as snprintf does.
 */
size_t webauthn_client_data_json(char *out, size_t size, const char *type, const unsigned char *challenge, size_t challenge_length,
    const char *origin, int cross_origin, const char *top_origin);

/* Tells whether a scheme and a host make a secure context: https, or http for the machine itself (localhost, its subdomains, 127.x.x.x, [::1]), or a file. */
int webauthn_secure_context(const char *scheme, const char *host);

/* Tells whether a byte is ASCII white space, which parts the words of an allow attribute. */
int webauthn_ascii_space(char byte);

/*
 * Tells whether the allow attribute of an iframe gives a feature to the
 * document in it: the attribute (allow_length bytes) is a list of directives
 * separated by semicolons, each a feature and an allowlist ("*", 'src',
 * 'self', 'none' or origins; empty means 'src').  The first directive that
 * names the feature decides.  origin is the origin of the frame's document,
 * src_origin that of the URL the frame's src or srcdoc names and self_origin
 * the embedding document's; an origin in the list is written as origins are,
 * and an opaque origin ("null") is none of them.  Returns 1 (given), 0 (named
 * and not given) or -1 (no directive names the feature).
 */
int webauthn_allow_permits(const char *allow, size_t allow_length, const char *feature, const char *origin, const char *src_origin, const char *self_origin);

/*
 * Reads the value of a Permissions-Policy header, a structured field's
 * dictionary (RFC 9651) of features and allowlists, into the declarations of
 * the two WebAuthn features it names: "<feature> <word>...;" each, a word
 * being "*", "'self'", an origin or an origin whose host starts with "*.".  A
 * feature named again replaces what it said; one not named has no declaration; an item of an
 * allowlist that is none of those is left out.  read_origin writes the origin
 * of a URL (0), tells it names none (EINVAL) or reports ENOMEM.  Returns 0,
 * EINVAL (the value is not a dictionary: nothing is written) or ENOMEM.
 */
int webauthn_policy_parse(const char *value, size_t length, int (*read_origin)(const char *text, size_t length, struct webauthn_bytes *out),
    struct webauthn_bytes *out);

/*
 * Tells whether such declarations let a document of an origin use a feature:
 * 1, 0, or -1 (the feature is not declared).  self_origin is the origin of
 * the document that declared them; an opaque origin ("null") is taken in by
 * "*" only.
 */
int webauthn_policy_permits(const char *policy, size_t length, const char *feature, const char *origin, const char *self_origin);

/* The length of the authenticator data of an assertion made from a U2F answer, and of its parts. */
#define WEBAUTHN_AUTH_DATA_BASE		37U
#define WEBAUTHN_FLAG_UP		0x01U
#define WEBAUTHN_FLAG_UV		0x04U
#define WEBAUTHN_FLAG_AT		0x40U
#define WEBAUTHN_FLAG_ED		0x80U

/*
 * The authenticator data of an assertion made of a U2F authentication: the
 * SHA-256 of the application parameter (the relying party's ID, or the
 * appid), the flags (the user presence's bit 0 is the UP flag; nothing
 * else is set) and the counter, 37 bytes.  The U2F signature then signs
 * exactly what WebAuthn's does (the application parameter, the flags, the
 * counter, the SHA-256 of the client data), so it goes on as it is.
 */
void webauthn_u2f_auth_data(const unsigned char *application, unsigned presence, uint32_t counter, unsigned char *out);

/*
 * The attestation object of a U2F registration (the format "fido-u2f"):
 * the authenticator data has the application parameter, the flags UP and
 * AT, the counter 0, an AAGUID of zeros, the key handle and the public key
 * as a COSE key (ES256); the statement has the signature and the
 * certificate.  public_key is the 65 bytes of the point (0x04, x, y).  The
 * object is CBOR, written to out (and the authenticator data to auth_data,
 * which may be NULL).  Returns 0, EINVAL (a point not starting with 0x04, a
 * key handle over 255 bytes) or ENOMEM.
 */
int webauthn_u2f_attestation(const unsigned char *application, const unsigned char *public_key, const unsigned char *key_handle,
    size_t key_handle_length, const unsigned char *certificate, size_t certificate_length, const unsigned char *signature,
    size_t signature_length, struct webauthn_bytes *out, struct webauthn_bytes *auth_data);

/*
 * The attestation object of CTAP2: the CBOR map with fmt (format, a text),
 * attStmt (statement, CBOR as it is; NULL for an empty map) and authData.
 * Returns 0 or ENOMEM.
 */
int webauthn_attestation_object(const char *format, const unsigned char *statement, size_t statement_length,
    const unsigned char *auth_data, size_t auth_data_length, struct webauthn_bytes *out);

/*
 * Authenticator data without the AAGUID of the credential in it (the
 * attestation "none" says nothing of who made it): a copy of the data with
 * the 16 bytes of the AAGUID zeroed when the AT flag is set.  Returns
 * 0, or EINVAL for data that is shorter than its flags say.
 */
int webauthn_auth_data_anonymous(unsigned char *auth_data, size_t length);

/*
 * The credential ID, from the authenticator data of a registration (its AT
 * flag set): points into the data.  Returns 0, or EINVAL.
 */
int webauthn_auth_data_credential_id(const unsigned char *auth_data, size_t length, const unsigned char **id, size_t *id_length);

/*
 * The records between the prelude and the natives: a sequence of items,
 * each a tag (1 byte), a length (4 bytes, big-endian) and that many bytes.
 */
struct webauthn_reader {
	const unsigned char *data;
	size_t length;
	size_t position;
};

void webauthn_reader_init(struct webauthn_reader *reader, const unsigned char *data, size_t length);

/* Reads the next item: 1 with its tag and bytes, 0 at the end, -1 for a record that is cut short. */
int webauthn_reader_next(struct webauthn_reader *reader, unsigned *tag, const unsigned char **bytes, size_t *length);

/* Writes an item. */
int webauthn_item(struct webauthn_bytes *out, unsigned tag, const void *bytes, size_t length);

#endif
