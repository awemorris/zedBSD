/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of WebAuthn that need neither the script engine nor the host
 * (bind/webauthn-core.h).
 */

#include "bind/webauthn-core.h"
#include "net/psl.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The length of a COSE key of ES256, and the most a key handle may be (a byte holds its length in U2F). */
#define WEBAUTHN_COSE_ES256_LENGTH	77U
#define WEBAUTHN_KEY_HANDLE_MAX		255U

static int webauthn_cbor_header(struct webauthn_bytes *out, unsigned major, size_t value);
static int webauthn_cbor_text(struct webauthn_bytes *out, const char *text);
static int webauthn_cbor_bytes(struct webauthn_bytes *out, const unsigned char *data, size_t length);
static int webauthn_ends_with(const char *text, const char *suffix);
static void webauthn_json_text(struct webauthn_bytes *out, const char *text);
static int webauthn_next_word(const char **cursor, const char *end, const char **word, size_t *length);
static int webauthn_word_is(const char *word, size_t length, const char *text);
static int webauthn_word_is_keyword(const char *word, size_t length, const char *keyword);
static int webauthn_allowlist_permits(const char *cursor, const char *end, const char *origin, const char *src_origin, const char *self_origin);

/* Starts an empty buffer. */
void
webauthn_bytes_init(
	struct webauthn_bytes *bytes)
{
	memset(bytes, 0, sizeof(*bytes));
}

/* Frees a buffer's memory and empties it. */
void
webauthn_bytes_release(
	struct webauthn_bytes *bytes)
{
	free(bytes->data);
	memset(bytes, 0, sizeof(*bytes));
}

/* Appends bytes; a refused one (memory) is remembered. */
int
webauthn_bytes_append(
	struct webauthn_bytes *bytes,
	const void *data,
	size_t length)
{
	unsigned char *grown;
	size_t capacity;

	/* An earlier failure stands. */
	if (bytes->error != 0)
		return bytes->error;
	if (length == 0)
		return 0;

	/* Room for the new bytes, doubling. */
	if (bytes->length + length > bytes->capacity) {
		capacity = bytes->capacity == 0 ? 256U : bytes->capacity;
		while (capacity < bytes->length + length)
			capacity *= 2U;
		grown = realloc(bytes->data, capacity);
		if (grown == NULL) {
			bytes->error = ENOMEM;
			return ENOMEM;
		}
		bytes->data = grown;
		bytes->capacity = capacity;
	}
	memcpy(bytes->data + bytes->length, data, length);
	bytes->length += length;
	return 0;
}

/* Appends one byte. */
int
webauthn_bytes_byte(
	struct webauthn_bytes *bytes,
	unsigned byte)
{
	unsigned char one;

	one = (unsigned char)byte;
	return webauthn_bytes_append(bytes, &one, 1);
}

/* The length of the base64url text of length bytes. */
size_t
webauthn_base64url_length(
	size_t length)
{
	return (length / 3U) * 4U + (length % 3U == 0 ? 0U : length % 3U + 1U);
}

/* Writes the base64url text of bytes. */
void
webauthn_base64url_encode(
	const unsigned char *data,
	size_t length,
	char *text)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	unsigned long group;
	size_t index;
	size_t out;

	/* Each three bytes make four characters; the last one or two bytes make two or three. */
	out = 0;
	for (index = 0; index + 3U <= length; index += 3U) {
		group = ((unsigned long)data[index] << 16) | ((unsigned long)data[index + 1U] << 8) | data[index + 2U];
		text[out++] = alphabet[(group >> 18) & 63U];
		text[out++] = alphabet[(group >> 12) & 63U];
		text[out++] = alphabet[(group >> 6) & 63U];
		text[out++] = alphabet[group & 63U];
	}
	if (length - index == 1U) {
		group = (unsigned long)data[index] << 16;
		text[out++] = alphabet[(group >> 18) & 63U];
		text[out++] = alphabet[(group >> 12) & 63U];
	} else if (length - index == 2U) {
		group = ((unsigned long)data[index] << 16) | ((unsigned long)data[index + 1U] << 8);
		text[out++] = alphabet[(group >> 18) & 63U];
		text[out++] = alphabet[(group >> 12) & 63U];
		text[out++] = alphabet[(group >> 6) & 63U];
	}
}

/* Appends a JSON string (with its quotes) of text. */
static void
webauthn_json_text(
	struct webauthn_bytes *out,
	const char *text)
{
	char piece[8];
	size_t index;

	webauthn_bytes_byte(out, '"');
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] == '"' || text[index] == '\\') {
			webauthn_bytes_byte(out, '\\');
			webauthn_bytes_byte(out, (unsigned char)text[index]);
		} else if ((unsigned char)text[index] < 0x20U) {
			(void)snprintf(piece, sizeof(piece), "\\u%04x", (unsigned)(unsigned char)text[index]);
			webauthn_bytes_append(out, piece, 6);
		} else {
			webauthn_bytes_byte(out, (unsigned char)text[index]);
		}
	}
	webauthn_bytes_byte(out, '"');
}

/* The client data's JSON. */
size_t
webauthn_client_data_json(
	char *out,
	size_t size,
	const char *type,
	const unsigned char *challenge,
	size_t challenge_length,
	const char *origin,
	int cross_origin,
	const char *top_origin)
{
	struct webauthn_bytes json;
	size_t length;
	char *text;
	size_t text_length;

	/* Each member in its place. */
	webauthn_bytes_init(&json);
	webauthn_bytes_append(&json, "{\"type\":", 8);
	webauthn_json_text(&json, type);
	webauthn_bytes_append(&json, ",\"challenge\":\"", 14);
	text_length = webauthn_base64url_length(challenge_length);
	text = malloc(text_length + 1U);
	if (text == NULL) {
		webauthn_bytes_release(&json);
		return 0;
	}
	webauthn_base64url_encode(challenge, challenge_length, text);
	webauthn_bytes_append(&json, text, text_length);
	free(text);
	webauthn_bytes_append(&json, "\",\"origin\":", 11);
	webauthn_json_text(&json, origin);
	webauthn_bytes_append(&json, ",\"crossOrigin\":", 15);
	if (cross_origin)
		webauthn_bytes_append(&json, "true", 4);
	else
		webauthn_bytes_append(&json, "false", 5);
	if (top_origin != NULL) {
		webauthn_bytes_append(&json, ",\"topOrigin\":", 13);
		webauthn_json_text(&json, top_origin);
	}
	webauthn_bytes_byte(&json, '}');

	/* What fits goes out; the length is the whole's (0 when memory ran out). */
	length = json.error != 0 ? 0 : json.length;
	if (length != 0 && size != 0)
		memcpy(out, json.data, length < size ? length : size);
	webauthn_bytes_release(&json);
	return length;
}

/* Tells whether text ends with suffix. */
static int
webauthn_ends_with(
	const char *text,
	const char *suffix)
{
	size_t text_length;
	size_t suffix_length;

	text_length = strlen(text);
	suffix_length = strlen(suffix);
	return text_length >= suffix_length && memcmp(text + text_length - suffix_length, suffix, suffix_length) == 0;
}

/* Tells whether a host is a domain. */
int
webauthn_host_is_domain(
	const char *host)
{
	const char *last;
	size_t index;
	int numeric;

	/* Some text of the characters of a host. */
	if (host[0] == '\0' || host[0] == '.' || host[strlen(host) - 1U] == '.')
		return 0;
	for (index = 0; host[index] != '\0'; index++) {
		if (!((host[index] >= 'a' && host[index] <= 'z') || (host[index] >= '0' && host[index] <= '9') || host[index] == '-' ||
		    host[index] == '.' || host[index] == '_'))
			return 0;
		if (host[index] == '.' && host[index + 1U] == '.')
			return 0;
	}

	/* A last label of digits only makes an IPv4 address (the URL standard's "ends in a number"). */
	last = strrchr(host, '.');
	last = last == NULL ? host : last + 1;
	numeric = 1;
	for (index = 0; last[index] != '\0'; index++) {
		if (last[index] < '0' || last[index] > '9')
			numeric = 0;
	}
	return !numeric;
}

/* The registrable domain of a host. */
const char *
webauthn_registrable_domain(
	const char *host)
{
	size_t public_labels;
	size_t labels;
	size_t index;
	const char *cursor;

	/* The labels of the host, and how many of them the public suffix and one more make. */
	public_labels = net_psl_suffix_labels(host);
	if (public_labels == 0)
		return NULL;
	labels = 1;
	for (index = 0; host[index] != '\0'; index++) {
		if (host[index] == '.')
			labels++;
	}
	if (labels <= public_labels)
		return NULL;

	/* The place where the last public_labels + 1 labels start. */
	cursor = host;
	for (index = labels - (public_labels + 1U); index > 0; index--)
		cursor = strchr(cursor, '.') + 1;
	return cursor;
}

/* Tells whether an appid is allowed for a page. */
int
webauthn_appid_allowed(
	const char *appid,
	const char *origin_host,
	const char *rp_id)
{
	static const char prefix[] = "https://";
	const char *host;
	const char *end;
	const char *own;
	const char *other;
	char name[256];
	size_t length;

	/* An https URL of a host with a port or a path. */
	if (strncmp(appid, prefix, sizeof(prefix) - 1U) != 0)
		return 0;
	if (strcmp(appid, "https://www.gstatic.com/securitykey/origins.json") == 0 && strcmp(rp_id, "google.com") == 0)
		return 1;
	host = appid + sizeof(prefix) - 1U;
	end = host;
	while (*end != '\0' && *end != '/' && *end != ':' && *end != '?' && *end != '#')
		end++;
	length = (size_t)(end - host);
	if (length == 0 || length >= sizeof(name))
		return 0;
	memcpy(name, host, length);
	name[length] = '\0';
	if (!webauthn_host_is_domain(name) || !webauthn_host_is_domain(origin_host))
		return 0;

	/* The page's own host, or the same registrable domain as the page. */
	if (strcmp(name, origin_host) == 0)
		return 1;
	own = webauthn_registrable_domain(origin_host);
	other = webauthn_registrable_domain(name);
	return own != NULL && other != NULL && strcmp(own, other) == 0;
}

/* Tells whether a relying party's ID is usable by a host. */
int
webauthn_rp_id_valid(
	const char *rp_id,
	const char *host)
{
	if (!webauthn_host_is_domain(host) || !webauthn_host_is_domain(rp_id))
		return 0;
	return net_psl_registrable_suffix(rp_id, host);
}

/* Tells whether a scheme and a host make a secure context. */
int
webauthn_secure_context(
	const char *scheme,
	const char *host)
{
	unsigned a;
	unsigned b;
	unsigned c;
	unsigned d;
	char tail;

	if (strcmp(scheme, "https") == 0 || strcmp(scheme, "file") == 0)
		return 1;
	if (strcmp(scheme, "http") != 0)
		return 0;
	if (strcmp(host, "localhost") == 0 || webauthn_ends_with(host, ".localhost") || strcmp(host, "[::1]") == 0)
		return 1;
	return sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) == 4 && a == 127U;
}

/* Tells whether a byte is ASCII white space. */
int
webauthn_ascii_space(
	char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\f' || byte == '\r';
}

/* Finds the next word of the text from the cursor to end (words are apart by white space); 0 when there is none. */
static int
webauthn_next_word(
	const char **cursor,
	const char *end,
	const char **word,
	size_t *length)
{
	const char *at;
	int space;

	/* The white space before it. */
	for (at = *cursor; at < end; at++) {
		space = webauthn_ascii_space(*at);
		if (!space)
			break;
	}
	*word = at;

	/* Its bytes, whatever they are (a NUL is one of them). */
	for (; at < end; at++) {
		space = webauthn_ascii_space(*at);
		if (space)
			break;
	}
	*length = (size_t)(at - *word);
	*cursor = at;
	return *length != 0;
}

/* Tells whether a word is a text. */
static int
webauthn_word_is(
	const char *word,
	size_t length,
	const char *text)
{
	size_t size;
	int differs;

	size = strlen(text);
	if (length != size)
		return 0;
	differs = memcmp(word, text, length);
	return differs == 0;
}

/* Tells whether a word is a keyword (written in small letters), its ASCII letters in either case. */
static int
webauthn_word_is_keyword(
	const char *word,
	size_t length,
	const char *keyword)
{
	size_t size;
	size_t at;
	char byte;

	size = strlen(keyword);
	if (length != size)
		return 0;
	for (at = 0; at < length; at++) {
		byte = word[at];
		if (byte >= 'A' && byte <= 'Z')
			byte = (char)(byte - 'A' + 'a');
		if (byte != keyword[at])
			return 0;
	}
	return 1;
}

/* Tells whether the allowlist of a directive, the words from the cursor to end, gives the feature to the document. */
static int
webauthn_allowlist_permits(
	const char *cursor,
	const char *end,
	const char *origin,
	const char *src_origin,
	const char *self_origin)
{
	const char *word;
	size_t length;
	int compared;
	int tuple;
	int at_src;
	int at_self;
	int words;
	int permitted;
	int found;
	int is_star;
	int is_src;
	int is_self;
	int is_origin;

	/* An opaque origin ("null") is the same as no origin the list names, the embedding document's one included. */
	compared = strcmp(origin, "null");
	tuple = compared != 0;
	compared = strcmp(origin, src_origin);
	at_src = compared == 0;
	compared = strcmp(origin, self_origin);
	at_self = tuple && compared == 0;

	/* Any one word of the list that takes in the document gives it. */
	words = 0;
	permitted = 0;
	for (;;) {
		found = webauthn_next_word(&cursor, end, &word, &length);
		if (!found)
			break;
		words++;
		is_star = webauthn_word_is(word, length, "*");
		is_src = webauthn_word_is_keyword(word, length, "'src'");
		is_self = webauthn_word_is_keyword(word, length, "'self'");
		is_origin = tuple && webauthn_word_is(word, length, origin);
		if (is_star || is_origin)
			permitted = 1;
		if (is_src && at_src)
			permitted = 1;
		if (is_self && at_self)
			permitted = 1;
	}

	/* No allowlist at all means the source's origin. */
	if (words == 0)
		return at_src;
	return permitted;
}

/* Tells whether an iframe's allow attribute gives a feature to the document of an origin in it (-1: it does not name it). */
int
webauthn_allow_permits(
	const char *allow,
	size_t allow_length,
	const char *feature,
	const char *origin,
	const char *src_origin,
	const char *self_origin)
{
	const char *cursor;
	const char *end;
	const char *stop;
	const char *at;
	const char *word;
	size_t length;
	int found;
	int named;

	/* Each directive up to its semicolon: the first one that names the feature decides, the later ones say nothing. */
	end = allow + allow_length;
	for (cursor = allow; cursor < end; cursor = stop + 1) {
		stop = memchr(cursor, ';', (size_t)(end - cursor));
		if (stop == NULL)
			stop = end;

		/* The feature's name first, then the allowlist. */
		at = cursor;
		named = 0;
		found = webauthn_next_word(&at, stop, &word, &length);
		if (found)
			named = webauthn_word_is(word, length, feature);
		if (named)
			return webauthn_allowlist_permits(at, stop, origin, src_origin, self_origin);
		if (stop == end)
			break;
	}

	/* A feature no directive names is left to the default, which the caller knows. */
	return -1;
}

/* The authenticator data of a U2F assertion. */
void
webauthn_u2f_auth_data(
	const unsigned char *application,
	unsigned presence,
	uint32_t counter,
	unsigned char *out)
{
	memcpy(out, application, 32);
	out[32] = (unsigned char)(presence & WEBAUTHN_FLAG_UP);
	out[33] = (unsigned char)(counter >> 24);
	out[34] = (unsigned char)(counter >> 16);
	out[35] = (unsigned char)(counter >> 8);
	out[36] = (unsigned char)counter;
}

/* Writes the head of a CBOR item: its major type and its length or value. */
static int
webauthn_cbor_header(
	struct webauthn_bytes *out,
	unsigned major,
	size_t value)
{
	unsigned char head[3];

	if (value < 24U)
		return webauthn_bytes_byte(out, (major << 5) | (unsigned)value);
	if (value < 256U) {
		head[0] = (unsigned char)((major << 5) | 24U);
		head[1] = (unsigned char)value;
		return webauthn_bytes_append(out, head, 2);
	}
	head[0] = (unsigned char)((major << 5) | 25U);
	head[1] = (unsigned char)(value >> 8);
	head[2] = (unsigned char)value;
	return webauthn_bytes_append(out, head, 3);
}

/* Writes a CBOR text. */
static int
webauthn_cbor_text(
	struct webauthn_bytes *out,
	const char *text)
{
	webauthn_cbor_header(out, 3, strlen(text));
	return webauthn_bytes_append(out, text, strlen(text));
}

/* Writes a CBOR byte string. */
static int
webauthn_cbor_bytes(
	struct webauthn_bytes *out,
	const unsigned char *data,
	size_t length)
{
	webauthn_cbor_header(out, 2, length);
	return webauthn_bytes_append(out, data, length);
}

/* The attestation object of a U2F registration. */
int
webauthn_u2f_attestation(
	const unsigned char *application,
	const unsigned char *public_key,
	const unsigned char *key_handle,
	size_t key_handle_length,
	const unsigned char *certificate,
	size_t certificate_length,
	const unsigned char *signature,
	size_t signature_length,
	struct webauthn_bytes *out,
	struct webauthn_bytes *auth_data)
{
	static const unsigned char cose_head[] = { 0xa5, 0x01, 0x02, 0x03, 0x26, 0x20, 0x01, 0x21, 0x58, 0x20 };
	static const unsigned char cose_y[] = { 0x22, 0x58, 0x20 };
	static const unsigned char zeros[16] = { 0 };
	struct webauthn_bytes data;
	unsigned char fixed[WEBAUTHN_AUTH_DATA_BASE + sizeof(zeros) + 2U];
	int error;

	/* A key that is a point, and a handle a byte can count. */
	if (public_key[0] != 0x04U || key_handle_length > WEBAUTHN_KEY_HANDLE_MAX)
		return EINVAL;

	/* The authenticator data: the application, UP and AT, a counter of 0, no AAGUID, the key handle, the COSE key. */
	webauthn_bytes_init(&data);
	webauthn_u2f_auth_data(application, WEBAUTHN_FLAG_UP, 0, fixed);
	fixed[32] = WEBAUTHN_FLAG_UP | WEBAUTHN_FLAG_AT;
	memcpy(fixed + WEBAUTHN_AUTH_DATA_BASE, zeros, sizeof(zeros));
	fixed[WEBAUTHN_AUTH_DATA_BASE + sizeof(zeros)] = (unsigned char)(key_handle_length >> 8);
	fixed[WEBAUTHN_AUTH_DATA_BASE + sizeof(zeros) + 1U] = (unsigned char)key_handle_length;
	webauthn_bytes_append(&data, fixed, sizeof(fixed));
	webauthn_bytes_append(&data, key_handle, key_handle_length);
	webauthn_bytes_append(&data, cose_head, sizeof(cose_head));
	webauthn_bytes_append(&data, public_key + 1, 32);
	webauthn_bytes_append(&data, cose_y, sizeof(cose_y));
	webauthn_bytes_append(&data, public_key + 33, 32);

	/* The object: fmt, attStmt (sig, x5c), authData. */
	webauthn_cbor_header(out, 5, 3);
	webauthn_cbor_text(out, "fmt");
	webauthn_cbor_text(out, "fido-u2f");
	webauthn_cbor_text(out, "attStmt");
	webauthn_cbor_header(out, 5, 2);
	webauthn_cbor_text(out, "sig");
	webauthn_cbor_bytes(out, signature, signature_length);
	webauthn_cbor_text(out, "x5c");
	webauthn_cbor_header(out, 4, 1);
	webauthn_cbor_bytes(out, certificate, certificate_length);
	webauthn_cbor_text(out, "authData");
	webauthn_cbor_bytes(out, data.data, data.length);
	error = out->error != 0 ? out->error : data.error;
	if (error == 0 && auth_data != NULL)
		error = webauthn_bytes_append(auth_data, data.data, data.length);
	webauthn_bytes_release(&data);
	return error;
}

/* The attestation object of CTAP2. */
int
webauthn_attestation_object(
	const char *format,
	const unsigned char *statement,
	size_t statement_length,
	const unsigned char *auth_data,
	size_t auth_data_length,
	struct webauthn_bytes *out)
{
	webauthn_cbor_header(out, 5, 3);
	webauthn_cbor_text(out, "fmt");
	webauthn_cbor_text(out, format);
	webauthn_cbor_text(out, "attStmt");
	if (statement == NULL)
		webauthn_bytes_byte(out, 0xa0);
	else
		webauthn_bytes_append(out, statement, statement_length);
	webauthn_cbor_text(out, "authData");
	webauthn_cbor_bytes(out, auth_data, auth_data_length);
	return out->error;
}

/* Zeroes the AAGUID of authenticator data. */
int
webauthn_auth_data_anonymous(
	unsigned char *auth_data,
	size_t length)
{
	if (length < WEBAUTHN_AUTH_DATA_BASE)
		return EINVAL;
	if ((auth_data[32] & WEBAUTHN_FLAG_AT) == 0)
		return 0;
	if (length < WEBAUTHN_AUTH_DATA_BASE + 16U)
		return EINVAL;
	memset(auth_data + WEBAUTHN_AUTH_DATA_BASE, 0, 16);
	return 0;
}

/* The credential ID of the authenticator data of a registration. */
int
webauthn_auth_data_credential_id(
	const unsigned char *auth_data,
	size_t length,
	const unsigned char **id,
	size_t *id_length)
{
	size_t size;

	if (length < WEBAUTHN_AUTH_DATA_BASE + 18U || (auth_data[32] & WEBAUTHN_FLAG_AT) == 0)
		return EINVAL;
	size = ((size_t)auth_data[WEBAUTHN_AUTH_DATA_BASE + 16U] << 8) | auth_data[WEBAUTHN_AUTH_DATA_BASE + 17U];
	if (length < WEBAUTHN_AUTH_DATA_BASE + 18U + size)
		return EINVAL;
	*id = auth_data + WEBAUTHN_AUTH_DATA_BASE + 18U;
	*id_length = size;
	return 0;
}

/* Starts reading a record. */
void
webauthn_reader_init(
	struct webauthn_reader *reader,
	const unsigned char *data,
	size_t length)
{
	reader->data = data;
	reader->length = length;
	reader->position = 0;
}

/* Reads the next item of a record. */
int
webauthn_reader_next(
	struct webauthn_reader *reader,
	unsigned *tag,
	const unsigned char **bytes,
	size_t *length)
{
	size_t size;

	if (reader->position == reader->length)
		return 0;
	if (reader->length - reader->position < 5U)
		return -1;
	size = ((size_t)reader->data[reader->position + 1U] << 24) | ((size_t)reader->data[reader->position + 2U] << 16) |
	    ((size_t)reader->data[reader->position + 3U] << 8) | reader->data[reader->position + 4U];
	if (size > reader->length - reader->position - 5U)
		return -1;
	*tag = reader->data[reader->position];
	*bytes = reader->data + reader->position + 5U;
	*length = size;
	reader->position += 5U + size;
	return 1;
}

/* Writes an item of a record. */
int
webauthn_item(
	struct webauthn_bytes *out,
	unsigned tag,
	const void *bytes,
	size_t length)
{
	unsigned char head[5];

	head[0] = (unsigned char)tag;
	head[1] = (unsigned char)(length >> 24);
	head[2] = (unsigned char)(length >> 16);
	head[3] = (unsigned char)(length >> 8);
	head[4] = (unsigned char)length;
	webauthn_bytes_append(out, head, sizeof(head));
	return webauthn_bytes_append(out, bytes, length);
}
