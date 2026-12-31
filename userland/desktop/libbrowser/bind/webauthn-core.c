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

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The length of a COSE key of ES256, and the most a key handle may be (a byte holds its length in U2F). */
#define WEBAUTHN_COSE_ES256_LENGTH	77U
#define WEBAUTHN_KEY_HANDLE_MAX		255U

/* The features a Permissions-Policy declaration is kept for. */
#define WEBAUTHN_POLICY_FEATURES	4U

/* The most digits of a structured field's integer, and of a decimal's whole and fractional parts. */
#define WEBAUTHN_INTEGER_DIGITS		15U
#define WEBAUTHN_DECIMAL_DIGITS		12U
#define WEBAUTHN_FRACTION_DIGITS	3U

/* What a structured field's bare item is, as far as an allowlist asks. */
enum webauthn_item_kind {
	WEBAUTHN_ITEM_TOKEN,
	WEBAUTHN_ITEM_STRING,
	WEBAUTHN_ITEM_OTHER
};

static const char *const webauthn_policy_names[WEBAUTHN_POLICY_FEATURES] = {
	"publickey-credentials-get",
	"publickey-credentials-create",
	"clipboard-read",
	"fullscreen"
};

static int webauthn_cbor_header(struct webauthn_bytes *out, unsigned major, size_t value);
static int webauthn_cbor_text(struct webauthn_bytes *out, const char *text);
static int webauthn_cbor_bytes(struct webauthn_bytes *out, const unsigned char *data, size_t length);
static int webauthn_ends_with(const char *text, const char *suffix);
static void webauthn_json_text(struct webauthn_bytes *out, const char *text);
static int webauthn_next_word(const char **cursor, const char *end, const char **word, size_t *length);
static int webauthn_word_is(const char *word, size_t length, const char *text);
static int webauthn_word_is_keyword(const char *word, size_t length, const char *keyword);
static int webauthn_allowlist_permits(const char *cursor, const char *end, const char *origin, const char *src_origin, const char *self_origin);
static int webauthn_policy_members(const char *cursor, const char *end, int (*read_origin)(const char *, size_t, struct webauthn_bytes *), struct webauthn_bytes *words, int *present);
static int webauthn_policy_value(const char **cursor, const char *end, int (*read_origin)(const char *, size_t, struct webauthn_bytes *), struct webauthn_bytes *words);
static int webauthn_policy_word(const char **cursor, const char *end, int (*read_origin)(const char *, size_t, struct webauthn_bytes *), struct webauthn_bytes *words);
static int webauthn_policy_wildcard(const char *text, size_t length, struct webauthn_bytes *words);
static int webauthn_field_key(const char **cursor, const char *end, const char **key, size_t *length);
static int webauthn_field_item(const char **cursor, const char *end, enum webauthn_item_kind *kind, struct webauthn_bytes *text);
static int webauthn_field_number(const char **cursor, const char *end);
static int webauthn_field_parameters(const char **cursor, const char *end);
static void webauthn_field_space(const char **cursor, const char *end, int tabs);
static int webauthn_field_token_byte(char byte);
static int webauthn_wildcard_covers(const char *pattern, size_t length, const char *origin);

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

/* Reads a Permissions-Policy header's value into the declarations of the features it names. */
int
webauthn_policy_parse(
	const char *value,
	size_t length,
	int (*read_origin)(const char *text, size_t length, struct webauthn_bytes *out),
	struct webauthn_bytes *out)
{
	struct webauthn_bytes words[WEBAUTHN_POLICY_FEATURES];
	int present[WEBAUTHN_POLICY_FEATURES];
	size_t index;
	int error;

	/* Each feature's words, gathered as the dictionary is read. */
	for (index = 0; index < WEBAUTHN_POLICY_FEATURES; index++) {
		webauthn_bytes_init(&words[index]);
		present[index] = 0;
	}
	error = webauthn_policy_members(value, value + length, read_origin, words, present);

	/* The declarations of a dictionary that was read whole. */
	for (index = 0; index < WEBAUTHN_POLICY_FEATURES && error == 0; index++) {
		if (!present[index])
			continue;
		error = webauthn_bytes_append(out, webauthn_policy_names[index], strlen(webauthn_policy_names[index]));
		if (error == 0)
			error = webauthn_bytes_append(out, words[index].data, words[index].length);
		if (error == 0)
			error = webauthn_bytes_byte(out, ';');
	}
	for (index = 0; index < WEBAUTHN_POLICY_FEATURES; index++)
		webauthn_bytes_release(&words[index]);
	if (error != 0)
		return error;

	/* Succeeded: the declarations are written. */
	return 0;
}

/* Tells whether declarations let a document of an origin use a feature (-1: not declared). */
int
webauthn_policy_permits(
	const char *policy,
	size_t length,
	const char *feature,
	const char *origin,
	const char *self_origin)
{
	const char *cursor;
	const char *end;
	const char *stop;
	const char *at;
	const char *word;
	size_t size;
	int compared;
	int found;
	int named;
	int opaque;

	/* Each declaration up to its semicolon; a feature has at most one. */
	compared = strcmp(origin, "null");
	opaque = compared == 0;
	end = policy + length;
	for (cursor = policy; cursor < end; cursor = stop + 1) {
		stop = memchr(cursor, ';', (size_t)(end - cursor));
		if (stop == NULL)
			stop = end;
		at = cursor;
		named = 0;
		found = webauthn_next_word(&at, stop, &word, &size);
		if (found)
			named = webauthn_word_is(word, size, feature);
		if (!named) {
			if (stop == end)
				break;
			continue;
		}

		/* Any one word of its list that takes in the origin lets it use the feature. */
		for (;;) {
			found = webauthn_next_word(&at, stop, &word, &size);
			if (!found)
				return 0;
			named = webauthn_word_is(word, size, "*");
			if (named)
				return 1;
			if (opaque)
				continue;
			named = webauthn_word_is(word, size, "'self'");
			if (named) {
				compared = strcmp(origin, self_origin);
				if (compared == 0)
					return 1;
				continue;
			}
			named = webauthn_word_is(word, size, origin);
			if (!named)
				named = webauthn_wildcard_covers(word, size, origin);
			if (named)
				return 1;
		}
	}

	/* A feature nothing declares is left to the default. */
	return -1;
}

/* Reads the members of a dictionary, keeping the words of the features (words and present, one for each of them). */
static int
webauthn_policy_members(
	const char *cursor,
	const char *end,
	int (*read_origin)(const char *, size_t, struct webauthn_bytes *),
	struct webauthn_bytes *words,
	int *present)
{
	struct webauthn_bytes *kept;
	const char *key;
	size_t length;
	size_t index;
	int same;
	int error;

	/* An empty value is an empty dictionary. */
	webauthn_field_space(&cursor, end, 0);
	if (cursor == end)
		return 0;
	for (;;) {
		error = webauthn_field_key(&cursor, end, &key, &length);
		if (error != 0)
			return error;

		/* A feature named again says only what it says last. */
		kept = NULL;
		for (index = 0; index < WEBAUTHN_POLICY_FEATURES; index++) {
			same = webauthn_word_is(key, length, webauthn_policy_names[index]);
			if (same) {
				present[index] = 1;
				words[index].length = 0;
				kept = &words[index];
			}
		}

		/* A key with no value is true, which lists nothing. */
		if (cursor < end && *cursor == '=') {
			cursor++;
			error = webauthn_policy_value(&cursor, end, read_origin, kept);
		} else {
			error = webauthn_field_parameters(&cursor, end);
		}
		if (error != 0)
			return error;

		/* A comma parts the members, and none ends the last one. */
		webauthn_field_space(&cursor, end, 1);
		if (cursor == end)
			break;
		if (*cursor != ',')
			return EINVAL;
		cursor++;
		webauthn_field_space(&cursor, end, 1);
		if (cursor == end)
			return EINVAL;
	}

	/* Succeeded: the whole value was a dictionary. */
	return 0;
}

/* Reads a member's value, an item or an inner list of items, with its parameters, adding its words (words NULL: none). */
static int
webauthn_policy_value(
	const char **cursor,
	const char *end,
	int (*read_origin)(const char *, size_t, struct webauthn_bytes *),
	struct webauthn_bytes *words)
{
	int error;

	/* One item. */
	if (*cursor == end || **cursor != '(') {
		error = webauthn_policy_word(cursor, end, read_origin, words);
		return error;
	}

	/* The items of a list, parted by spaces. */
	(*cursor)++;
	for (;;) {
		webauthn_field_space(cursor, end, 0);
		if (*cursor == end)
			return EINVAL;
		if (**cursor == ')')
			break;
		error = webauthn_policy_word(cursor, end, read_origin, words);
		if (error != 0)
			return error;
		if (*cursor == end || (**cursor != ' ' && **cursor != ')'))
			return EINVAL;
	}
	(*cursor)++;
	error = webauthn_field_parameters(cursor, end);
	return error;
}

/* Reads one item of an allowlist with its parameters, adding the word it says (words NULL or an item that says none: nothing). */
static int
webauthn_policy_word(
	const char **cursor,
	const char *end,
	int (*read_origin)(const char *, size_t, struct webauthn_bytes *),
	struct webauthn_bytes *words)
{
	enum webauthn_item_kind kind;
	struct webauthn_bytes text;
	struct webauthn_bytes origin;
	const char *word;
	const char *quoted;
	const char *mark;
	int star;
	int self;
	int wildcard;
	int error;

	/* The item, its text kept for a token or a string. */
	webauthn_bytes_init(&text);
	webauthn_bytes_init(&origin);
	error = webauthn_field_item(cursor, end, &kind, &text);
	if (error == 0)
		error = webauthn_field_parameters(cursor, end);

	/* The token "*" or "self". */
	word = NULL;
	if (error == 0 && words != NULL && kind == WEBAUTHN_ITEM_TOKEN) {
		star = webauthn_word_is((const char *)text.data, text.length, "*");
		self = webauthn_word_is((const char *)text.data, text.length, "self");
		if (star)
			word = " *";
		else if (self)
			word = " 'self'";
		if (word != NULL)
			error = webauthn_bytes_append(words, word, strlen(word));
	}

	/* A string is a URL, whose origin it says, or an origin with a wildcard host; an empty one has no bytes of its own. */
	if (error == 0 && words != NULL && kind == WEBAUTHN_ITEM_STRING) {
		quoted = "";
		if (text.length != 0)
			quoted = (const char *)text.data;
		wildcard = webauthn_policy_wildcard(quoted, text.length, words);
		if (!wildcard) {
			error = read_origin(quoted, text.length, &origin);

			/* A host with the mark that ends a declaration is no origin that can be said in one. */
			mark = NULL;
			if (error == 0 && origin.length != 0)
				mark = memchr(origin.data, ';', origin.length);
			if (mark != NULL)
				error = EINVAL;
			if (error == 0)
				error = webauthn_bytes_byte(words, ' ');
			if (error == 0)
				error = webauthn_bytes_append(words, origin.data, origin.length);
			if (error == EINVAL)
				error = 0;
		}
		if (error == 0)
			error = words->error;
	}
	webauthn_bytes_release(&text);
	webauthn_bytes_release(&origin);
	if (error != 0)
		return error;

	/* Succeeded: the item was read. */
	return 0;
}

/*
 * Adds the word of an origin whose host starts with "*." (with anything after
 * the host and port left out, and a default port too), which the URL parser
 * does not read; returns 0 when the text is no such thing.
 */
static int
webauthn_policy_wildcard(
	const char *text,
	size_t length,
	struct webauthn_bytes *words)
{
	const char *end;
	const char *star;
	const char *stop;
	const char *port;
	const char *at;
	size_t scheme;
	char lower;
	int letter;
	int differs;

	/* The scheme, then the mark of a wildcard host. */
	end = text + length;
	for (at = text; at < end && *at != ':'; at++) {
		letter = (*at >= 'a' && *at <= 'z') || (*at >= 'A' && *at <= 'Z');
		if (!letter)
			return 0;
	}
	scheme = (size_t)(at - text);
	if (scheme == 0 || (size_t)(end - at) < 5U)
		return 0;
	differs = memcmp(at, "://*.", 5U);
	if (differs != 0)
		return 0;
	star = at + 5;

	/* The host and its port end at a path, a query or a fragment; ';' would end the declaration the word goes into. */
	for (stop = star; stop < end && *stop != '/' && *stop != '?' && *stop != '#'; stop++) {
		if (*stop == '@' || *stop == ';' || webauthn_ascii_space(*stop))
			return 1;
	}
	port = memchr(star, ':', (size_t)(stop - star));
	if (port == star || stop == star)
		return 1;
	if (port != NULL && ((stop - port == 3 && memcmp(port, ":80", 3U) == 0 && scheme == 4U) || (stop - port == 4 && memcmp(port, ":443", 4U) == 0 && scheme == 5U)))
		stop = port;

	/* The word, in the lower case origins are written in. */
	(void)webauthn_bytes_byte(words, ' ');
	for (at = text; at < stop; at++) {
		lower = *at;
		if (lower >= 'A' && lower <= 'Z')
			lower = (char)(lower - 'A' + 'a');
		(void)webauthn_bytes_byte(words, (unsigned char)lower);
	}
	return 1;
}

/* Reads a dictionary's or a parameter's key. */
static int
webauthn_field_key(
	const char **cursor,
	const char *end,
	const char **key,
	size_t *length)
{
	const char *at;

	/* A lower case letter or "*", then letters, digits and "_-.*". */
	at = *cursor;
	if (at == end || (!(*at >= 'a' && *at <= 'z') && *at != '*'))
		return EINVAL;
	while (at < end && ((*at >= 'a' && *at <= 'z') || (*at >= '0' && *at <= '9') || *at == '_' || *at == '-' || *at == '.' || *at == '*'))
		at++;
	*key = *cursor;
	*length = (size_t)(at - *cursor);
	*cursor = at;

	/* Succeeded: the key is read. */
	return 0;
}

/* Reads a bare item; text receives that of a token or a string. */
static int
webauthn_field_item(
	const char **cursor,
	const char *end,
	enum webauthn_item_kind *kind,
	struct webauthn_bytes *text)
{
	const char *at;
	int more;
	int padded;
	int error;

	*kind = WEBAUTHN_ITEM_OTHER;
	at = *cursor;
	if (at == end)
		return EINVAL;

	/* A string, in which only '"' and '\' are escaped. */
	if (*at == '"') {
		*kind = WEBAUTHN_ITEM_STRING;
		for (at++; at < end && *at != '"'; at++) {
			if (*at == '\\') {
				at++;
				if (at == end || (*at != '"' && *at != '\\'))
					return EINVAL;
			} else if ((unsigned char)*at < 0x20U || (unsigned char)*at > 0x7eU) {
				return EINVAL;
			}
			(void)webauthn_bytes_byte(text, (unsigned char)*at);
		}
		if (at == end)
			return EINVAL;
		*cursor = at + 1;
		return text->error;
	}

	/* A token. */
	if ((*at >= 'a' && *at <= 'z') || (*at >= 'A' && *at <= 'Z') || *at == '*') {
		*kind = WEBAUTHN_ITEM_TOKEN;
		for (; at < end; at++) {
			more = webauthn_field_token_byte(*at);
			if (!more)
				break;
			(void)webauthn_bytes_byte(text, (unsigned char)*at);
		}
		*cursor = at;
		return text->error;
	}

	/* Bytes in base64 between colons, nothing but padding after the padding starts. */
	if (*at == ':') {
		padded = 0;
		for (at++; at < end && *at != ':'; at++) {
			if (*at == '=')
				padded = 1;
			else if (padded)
				return EINVAL;
			if (!(*at >= 'a' && *at <= 'z') && !(*at >= 'A' && *at <= 'Z') && !(*at >= '0' && *at <= '9') && *at != '+' && *at != '/' && *at != '=')
				return EINVAL;
		}
		if (at == end)
			return EINVAL;
		*cursor = at + 1;
		return 0;
	}

	/* A boolean. */
	if (*at == '?') {
		at++;
		if (at == end || (*at != '0' && *at != '1'))
			return EINVAL;
		*cursor = at + 1;
		return 0;
	}

	/* A number; a date ("@") and a display string ("%") are of a later form of the field, which other browsers refuse here too. */
	error = webauthn_field_number(cursor, end);
	return error;
}

/* Reads an integer or a decimal. */
static int
webauthn_field_number(
	const char **cursor,
	const char *end)
{
	const char *at;
	size_t whole;
	size_t fraction;

	/* A sign and the whole part. */
	at = *cursor;
	if (at < end && *at == '-')
		at++;
	for (whole = 0; at < end && *at >= '0' && *at <= '9'; at++)
		whole++;
	if (whole == 0 || whole > WEBAUTHN_INTEGER_DIGITS)
		return EINVAL;

	/* A decimal's fraction. */
	if (at < end && *at == '.') {
		if (whole > WEBAUTHN_DECIMAL_DIGITS)
			return EINVAL;
		at++;
		for (fraction = 0; at < end && *at >= '0' && *at <= '9'; at++)
			fraction++;
		if (fraction == 0 || fraction > WEBAUTHN_FRACTION_DIGITS)
			return EINVAL;
	}
	*cursor = at;

	/* Succeeded: the number was read. */
	return 0;
}

/* Reads the parameters that follow an item or a list, which nothing here asks about. */
static int
webauthn_field_parameters(
	const char **cursor,
	const char *end)
{
	enum webauthn_item_kind kind;
	struct webauthn_bytes text;
	const char *key;
	size_t length;
	int error;

	/* Each ";key" or ";key=item". */
	webauthn_bytes_init(&text);
	error = 0;
	while (error == 0 && *cursor < end && **cursor == ';') {
		(*cursor)++;
		webauthn_field_space(cursor, end, 0);
		error = webauthn_field_key(cursor, end, &key, &length);
		if (error == 0 && *cursor < end && **cursor == '=') {
			(*cursor)++;
			error = webauthn_field_item(cursor, end, &kind, &text);
		}
	}
	webauthn_bytes_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the parameters were passed over. */
	return 0;
}

/* Moves the cursor past spaces (and tabs, where the field allows them). */
static void
webauthn_field_space(
	const char **cursor,
	const char *end,
	int tabs)
{
	while (*cursor < end && (**cursor == ' ' || (tabs && **cursor == '\t')))
		(*cursor)++;
}

/* Tells whether a byte goes on a token (a tchar, ':' or '/'). */
static int
webauthn_field_token_byte(
	char byte)
{
	const char *found;

	if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9'))
		return 1;
	if (byte == '\0')
		return 0;
	found = strchr("!#$%&'*+-.^_`|~:/", byte);
	return found != NULL;
}

/* Tells whether a word with a wildcard host takes in an origin: the same scheme and port, and a host below that one. */
static int
webauthn_wildcard_covers(
	const char *pattern,
	size_t length,
	const char *origin)
{
	const char *end;
	const char *star;
	const char *host;
	const char *port;
	const char *origin_port;
	size_t prefix;
	size_t suffix;
	size_t host_length;
	size_t port_length;
	size_t at;
	int differs;

	/* Where the wildcard host starts. */
	end = pattern + length;
	star = NULL;
	for (at = 0; at + 5U <= length; at++) {
		differs = memcmp(pattern + at, "://*.", 5U);
		if (differs == 0) {
			star = pattern + at;
			break;
		}
	}
	if (star == NULL)
		return 0;

	/* The origin has the same scheme. */
	prefix = (size_t)(star - pattern) + 3U;
	differs = strncmp(origin, pattern, prefix);
	if (differs != 0)
		return 0;

	/* The host ends with a '.' and the pattern's, and is longer; the ports are the same. */
	host = star + 5;
	port = memchr(host, ':', (size_t)(end - host));
	if (port == NULL)
		port = end;
	suffix = (size_t)(port - host);
	origin += prefix;
	origin_port = strchr(origin, ':');
	if (origin_port == NULL)
		origin_port = origin + strlen(origin);
	host_length = (size_t)(origin_port - origin);
	port_length = (size_t)(end - port);
	if (host_length <= suffix + 1U || origin[host_length - suffix - 1U] != '.' || strlen(origin_port) != port_length)
		return 0;
	differs = memcmp(origin + host_length - suffix, host, suffix);
	if (differs == 0)
		differs = memcmp(origin_port, port, port_length);
	return differs == 0;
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
