/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AWS Signature Version 4 for the fetch program, for the S3 service.
 *
 * The steps are those of AWS "Signature Version 4 signing process" and, for
 * S3, "Authenticating Requests: Using the Authorization Header (AWS
 * Signature Version 4)":
 *
 *   1. The canonical request: the method, the URI-encoded path, the sorted
 *      and URI-encoded query, the canonical headers, the signed header
 *      names and the hash of the payload, one per line.
 *   2. The string to sign: the algorithm name, the time stamp, the
 *      credential scope (date/region/service/aws4_request) and the hash of
 *      the canonical request.
 *   3. The signing key: four chained HMAC-SHA256 steps over the date, the
 *      region, the service and the text "aws4_request", starting from
 *      "AWS4" followed by the secret key.
 *   4. The signature: HMAC-SHA256 of the string to sign under that key, in
 *      hexadecimal, put in the Authorization field.
 *
 * S3 differs from the other services in that the path is URI-encoded once
 * (not twice) and is not normalised.  A path or query as written in the
 * request is decoded and encoded again here, so that an escape the
 * caller already wrote ends up as the server will read it.  The secret
 * key, and each value derived from it, is cleared as soon as it has been
 * used.
 */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <compat/crypto/evp.h>
#include <compat/crypto/hmac.h>

#include "userland/base/fetch/sigv4.h"

/* The longest request target (path and query) that is signed. */
#define TARGET_MAX		1536U

/* The size of the canonical request: a target all escaped (three bytes each), the headers and a token. */
#define CANONICAL_MAX		10240U

/* The size of the string to sign. */
#define STRING_TO_SIGN_MAX	256U

/* The most query parameters that are signed. */
#define PARAM_MAX		64U

/* The size of a SHA-256 value in bytes. */
#define HASH_BYTES		32U

/* The longest access key. */
#define ACCESS_KEY_MAX		128U

/* The longest secret key. */
#define SECRET_KEY_MAX		256U

/* The longest session token. */
#define TOKEN_MAX		2048U

/* The longest host. */
#define HOST_MAX		300U

/* The longest region or service name. */
#define NAME_LENGTH_MAX		64U

/* The block size the payload file is read in. */
#define READ_BLOCK		16384U

/* What an escape decoded to is written as: the path keeps its slashes, the query turns a plus into a space. */
enum encode_mode {
	ENCODE_PATH,
	ENCODE_QUERY
};

/*
 * One query parameter, already URI-encoded: where its name and its value
 * are in the store the parameters are written to.  It lives as long as the
 * one signature being made.
 */
struct query_param {
	size_t name_offset;
	size_t name_length;
	size_t value_offset;
	size_t value_length;
};

static int hex_value(int c);
static int is_alphanumeric(int c);
static int is_unreserved(int c);
static void hex_text(const unsigned char *bytes, size_t count, char *text);
static int append_bytes(char *buffer, size_t capacity, size_t *used, const char *text, size_t length);
static int append_text(char *buffer, size_t capacity, size_t *used, const char *text);
static int encode_text(char *buffer, size_t capacity, size_t *used, const char *text, size_t length, enum encode_mode mode);
static int param_less(const char *store, const struct query_param *left, const struct query_param *right);
static int build_query(const char *query, char *buffer, size_t capacity, size_t *used);
static int build_canonical_request(const struct sigv4_request *request, const char *date, char *buffer, size_t capacity, size_t *used);
static int make_date(time_t now, char date[SIGV4_DATE_SIZE]);
static int sha256_text(const char *data, size_t length, char hex[SIGV4_HASH_SIZE]);
static int hmac_sha256(const unsigned char *key, size_t key_length, const char *data, size_t data_length, unsigned char *out);
static int derive_key(const struct sigv4_request *request, const char *date, unsigned char key[HASH_BYTES]);
static int make_signature(const struct sigv4_request *request, const char *date, const char *string_to_sign, char hex[SIGV4_HASH_SIZE]);
static int check_request(const struct sigv4_request *request);
static int has_length(const char *text, size_t maximum);

/*
 * Signs one request.
 *
 * Fills signature with the stamp for the x-amz-date field and the value of
 * the Authorization field.  Returns 0, or -1 when a field of the request is
 * missing, has a character that cannot be put in a header or is too long, or
 * the target does not fit.
 */
int
sigv4_sign(
	const struct sigv4_request *request,
	struct sigv4_signature *signature)
{
	char canonical[CANONICAL_MAX];
	char canonical_hash[SIGV4_HASH_SIZE];
	char string_to_sign[STRING_TO_SIGN_MAX];
	char signature_hex[SIGV4_HASH_SIZE];
	const char *signed_headers;
	size_t used;
	int length;
	int error;

	/* Refuses a request that has a field missing, too long or with a byte a header cannot carry. */
	error = check_request(request);
	if (error != 0)
		return -1;

	/* The time stamp of the request, which the credential scope takes its date from. */
	error = make_date(request->now, signature->date);
	if (error != 0)
		return -1;

	/* The canonical request. */
	used = 0;
	error = build_canonical_request(request, signature->date, canonical, sizeof(canonical), &used);
	if (error != 0)
		return -1;

	/* The hash of the canonical request, which the string to sign carries. */
	error = sha256_text(canonical, used, canonical_hash);
	if (error != 0)
		return -1;

	/* The string to sign: the algorithm, the stamp, the credential scope and the hash. */
	length = snprintf(string_to_sign,
			  sizeof(string_to_sign),
			  "AWS4-HMAC-SHA256\n%s\n%.8s/%s/%s/aws4_request\n%s",
			  signature->date,
			  signature->date,
			  request->region,
			  request->service,
			  canonical_hash);
	if (length < 0 || length >= (int)sizeof(string_to_sign))
		return -1;

	/* The signature of the string to sign, under a key that exists only inside this call. */
	error = make_signature(request, signature->date, string_to_sign, signature_hex);
	if (error != 0)
		return -1;

	/* The headers the signature covers, which the token adds one to. */
	signed_headers = "host;x-amz-content-sha256;x-amz-date";
	if (request->session_token != NULL)
		signed_headers = "host;x-amz-content-sha256;x-amz-date;x-amz-security-token";

	/* The Authorization value: the credential, the signed header names and the signature. */
	length = snprintf(signature->authorization,
			  sizeof(signature->authorization),
			  "AWS4-HMAC-SHA256 Credential=%s/%.8s/%s/%s/aws4_request, SignedHeaders=%s, Signature=%s",
			  request->access_key,
			  signature->date,
			  request->region,
			  request->service,
			  signed_headers,
			  signature_hex);
	if (length < 0 || length >= (int)sizeof(signature->authorization))
		return -1;

	/* Succeeded: the stamp and the Authorization value are made. */
	return 0;
}

/*
 * Hashes the contents of a file descriptor.
 *
 * Reads fd from its start to its end, writes the SHA-256 in hexadecimal
 * to hex and the number of bytes read to size, and puts the file offset
 * back at the start so that the same descriptor can then be sent.  Returns
 * 0, or -1 when the file cannot be read or rewound.
 */
int
sigv4_payload_hash(
	int fd,
	char hex[SIGV4_HASH_SIZE],
	unsigned long long *size)
{
	unsigned char block[READ_BLOCK];
	unsigned char digest[EVP_MAX_MD_SIZE];
	EVP_MD_CTX *context;
	unsigned int digest_length;
	unsigned long long total;
	ssize_t count;
	off_t rewound;
	int status;
	int ok;

	/* Starts with the file read from its start. */
	rewound = lseek(fd, 0, SEEK_SET);
	if (rewound != 0)
		return -1;

	/* The digest state. */
	context = EVP_MD_CTX_new();
	if (context == NULL)
		return -1;

	/* Starts a SHA-256 digest. */
	ok = EVP_DigestInit_ex(context, EVP_sha256(), NULL);
	if (ok != 1) {
		EVP_MD_CTX_free(context);
		return -1;
	}

	/* Feeds every block of the file to the digest. */
	total = 0;
	status = 0;
	for (;;) {
		count = read(fd, block, sizeof(block));
		if (count < 0) {
			status = -1;
			break;
		}

		/* The end of the file. */
		if (count == 0)
			break;

		/* Adds the block to the digest. */
		ok = EVP_DigestUpdate(context, block, (size_t)count);
		if (ok != 1) {
			status = -1;
			break;
		}
		total += (unsigned long long)count;
	}

	/* Takes the digest out. */
	digest_length = 0;
	if (status == 0) {
		ok = EVP_DigestFinal_ex(context, digest, &digest_length);
		if (ok != 1)
			status = -1;
	}
	EVP_MD_CTX_free(context);
	if (status != 0)
		return -1;

	/* A SHA-256 digest is 32 bytes. */
	if (digest_length != HASH_BYTES)
		return -1;

	/* Puts the file back at its start for the sender. */
	rewound = lseek(fd, 0, SEEK_SET);
	if (rewound != 0)
		return -1;

	/* The digest in hexadecimal, and how much was hashed. */
	hex_text(digest, HASH_BYTES, hex);
	*size = total;

	/* Succeeded: the file's hash and size are known. */
	return 0;
}

/*
 * Tells whether a text can be a region or a service name in a credential scope.
 *
 * Returns 1 for a short, non-empty text of letters, digits, hyphens, underscores
 * and dots, and 0 for anything else.
 */
int
sigv4_valid_region(
	const char *region)
{
	size_t length;
	size_t index;
	int c;
	int alphanumeric;

	/* A name that is missing, empty or too long. */
	if (region == NULL)
		return 0;
	length = strlen(region);
	if (length == 0 || length > NAME_LENGTH_MAX)
		return 0;

	/* Every byte must be one that a scope can carry. */
	for (index = 0; index < length; index++) {
		c = (unsigned char)region[index];
		alphanumeric = is_alphanumeric(c);
		if (alphanumeric)
			continue;
		if (c == '-' || c == '_' || c == '.')
			continue;
		return 0;
	}

	/* Succeeded: the text is usable. */
	return 1;
}

/*
 * Tells whether a text can be put in a header value as it is.
 *
 * Returns 1 for a non-empty text of printable ASCII without a space, which
 * leaves no way to end the header line or start another, and 0 for anything
 * else.
 */
int
sigv4_valid_value(
	const char *value)
{
	size_t index;
	int c;

	/* A value that is missing or empty. */
	if (value == NULL)
		return 0;
	if (value[0] == '\0')
		return 0;

	/* Every byte must be a visible ASCII character. */
	for (index = 0; value[index] != '\0'; index++) {
		c = (unsigned char)value[index];
		if (c <= 0x20 || c >= 0x7f)
			return 0;
	}

	/* Succeeded: the text is usable. */
	return 1;
}

/* Returns the value of a hexadecimal digit, or -1 when c is not one. */
static int
hex_value(
	int c)
{
	/* Digits. */
	if (c >= '0' && c <= '9')
		return c - '0';

	/* Lower case letters. */
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;

	/* Upper case letters. */
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Tells whether c is an ASCII letter or digit. */
static int
is_alphanumeric(
	int c)
{
	/* Lower case letters. */
	if (c >= 'a' && c <= 'z')
		return 1;

	/* Upper case letters. */
	if (c >= 'A' && c <= 'Z')
		return 1;

	/* Digits. */
	if (c >= '0' && c <= '9')
		return 1;

	/* Anything else. */
	return 0;
}

/* Tells whether c is an unreserved character, which a URI never escapes (RFC 3986 section 2.3). */
static int
is_unreserved(
	int c)
{
	int alphanumeric;

	/* Letters and digits. */
	alphanumeric = is_alphanumeric(c);
	if (alphanumeric)
		return 1;

	/* The four marks: hyphen, period, underscore and tilde. */
	if (c == '-' || c == '.' || c == '_' || c == '~')
		return 1;

	/* Anything else is escaped. */
	return 0;
}

/* Writes bytes as lower case hexadecimal followed by a terminator; text holds 2 * count + 1 bytes. */
static void
hex_text(
	const unsigned char *bytes,
	size_t count,
	char *text)
{
	static const char digits[] = "0123456789abcdef";
	size_t index;

	/* Two digits for each byte. */
	for (index = 0; index < count; index++) {
		text[index * 2U] = digits[bytes[index] >> 4];
		text[index * 2U + 1U] = digits[bytes[index] & 0x0fU];
	}

	/* Ends the text. */
	text[count * 2U] = '\0';
}

/* Appends length bytes to buffer at *used; returns 0, or -1 when they do not fit with a terminator. */
static int
append_bytes(
	char *buffer,
	size_t capacity,
	size_t *used,
	const char *text,
	size_t length)
{
	/* Refuses bytes that would run past the end. */
	if (length >= capacity - *used)
		return -1;

	/* Copies them and keeps the buffer a terminated text. */
	memcpy(buffer + *used, text, length);
	*used += length;
	buffer[*used] = '\0';

	/* Succeeded: the bytes are appended. */
	return 0;
}

/* Appends a terminated text; returns 0 or -1. */
static int
append_text(
	char *buffer,
	size_t capacity,
	size_t *used,
	const char *text)
{
	int error;

	/* The text's bytes. */
	error = append_bytes(buffer, capacity, used, text, strlen(text));
	if (error != 0)
		return -1;

	/* Succeeded: the text is appended. */
	return 0;
}

/*
 * Appends length bytes of a path or a query component, URI-encoded.
 *
 * An escape (%XX) is decoded first, then every byte but the unreserved
 * characters (letters, digits, hyphen, period, underscore and tilde, RFC
 * 3986 section 2.3) is written as %XX in upper case, so that the text is
 * encoded exactly once.  An unescaped slash of a path stays a slash.  In a
 * query a plus is read as the space it stands for.  A percent sign that
 * starts no escape is itself encoded.  Returns 0, or -1 when the result
 * does not fit.
 */
static int
encode_text(
	char *buffer,
	size_t capacity,
	size_t *used,
	const char *text,
	size_t length,
	enum encode_mode mode)
{
	static const char digits[] = "0123456789ABCDEF";
	char piece[3];
	size_t index;
	size_t piece_length;
	int byte;
	int high;
	int low;
	int escaped;
	int unreserved;
	int error;

	/* Encodes each byte, or each escape, in turn. */
	index = 0;
	while (index < length) {
		byte = (unsigned char)text[index];
		escaped = 0;
		index++;

		/* An escape stands for the byte its two digits name. */
		if (byte == '%' && index + 1U < length) {
			high = hex_value((unsigned char)text[index]);
			low = hex_value((unsigned char)text[index + 1U]);
			if (high >= 0 && low >= 0) {
				byte = high * 16 + low;
				escaped = 1;
				index += 2U;
			}
		}

		/* In a query a plus is a space. */
		if (mode == ENCODE_QUERY && !escaped && byte == '+')
			byte = ' ';

		/* Tells whether the byte is one that is never escaped. */
		unreserved = is_unreserved(byte);

		/* Writes it as it is, as a path's slash, or as an escape. */
		if (unreserved) {
			piece[0] = (char)byte;
			piece_length = 1;
		} else if (mode == ENCODE_PATH && !escaped && byte == '/') {
			piece[0] = '/';
			piece_length = 1;
		} else {
			piece[0] = '%';
			piece[1] = digits[byte >> 4];
			piece[2] = digits[byte & 0x0f];
			piece_length = 3;
		}

		/* Appends what was written. */
		error = append_bytes(buffer, capacity, used, piece, piece_length);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the text is encoded and appended. */
	return 0;
}

/* Tells whether a parameter sorts before another: by encoded name, then by encoded value, in byte order. */
static int
param_less(
	const char *store,
	const struct query_param *left,
	const struct query_param *right)
{
	size_t common;
	int order;

	/* The names, over their common length. */
	common = left->name_length;
	if (right->name_length < common)
		common = right->name_length;
	order = memcmp(store + left->name_offset, store + right->name_offset, common);
	if (order != 0)
		return order < 0;

	/* A name that is a prefix of the other comes first. */
	if (left->name_length != right->name_length)
		return left->name_length < right->name_length;

	/* The same name: the values, over their common length. */
	common = left->value_length;
	if (right->value_length < common)
		common = right->value_length;
	order = memcmp(store + left->value_offset, store + right->value_offset, common);
	if (order != 0)
		return order < 0;

	/* A value that is a prefix of the other comes first. */
	return left->value_length < right->value_length;
}

/*
 * Appends the canonical query string of a query: its parameters with
 * names and values URI-encoded, sorted by name, written name=value and joined by '&'.
 * A parameter with no '=' has an empty value.  Returns 0 or -1.
 */
static int
build_query(
	const char *query,
	char *buffer,
	size_t capacity,
	size_t *used)
{
	char store[TARGET_MAX * 3U + 1U];
	struct query_param params[PARAM_MAX];
	struct query_param held;
	size_t store_used;
	size_t count;
	size_t start;
	size_t end;
	size_t equal;
	size_t length;
	size_t index;
	size_t scan;
	int error;
	int before;

	/* Splits the query at each '&' and encodes each parameter's name and value into the store. */
	store[0] = '\0';
	store_used = 0;
	count = 0;
	length = strlen(query);
	start = 0;
	while (start <= length) {
		/* The parameter ends at the next '&' or at the end of the query. */
		end = start;
		while (end < length && query[end] != '&')
			end++;

		/* An empty parameter, as in "a=1&&b=2", is passed over. */
		if (end == start) {
			start = end + 1U;
			continue;
		}

		/* Refuses a query with more parameters than are kept. */
		if (count >= PARAM_MAX)
			return -1;

		/* The name ends at the first '='; a parameter without one has no value. */
		equal = start;
		while (equal < end && query[equal] != '=')
			equal++;

		/* The name, encoded. */
		params[count].name_offset = store_used;
		error = encode_text(store, sizeof(store), &store_used, query + start, equal - start, ENCODE_QUERY);
		if (error != 0)
			return -1;
		params[count].name_length = store_used - params[count].name_offset;

		/* The value, encoded, when there is one. */
		params[count].value_offset = store_used;
		if (equal < end) {
			error = encode_text(store, sizeof(store), &store_used, query + equal + 1U, end - equal - 1U, ENCODE_QUERY);
			if (error != 0)
				return -1;
		}
		params[count].value_length = store_used - params[count].value_offset;

		/* Counts the parameter. */
		count++;
		start = end + 1U;
	}

	/* Sorts the parameters by name, then value, by insertion. */
	for (index = 1; index < count; index++) {
		held = params[index];
		scan = index;
		while (scan > 0) {
			before = param_less(store, &held, &params[scan - 1U]);
			if (!before)
				break;
			params[scan] = params[scan - 1U];
			scan--;
		}
		params[scan] = held;
	}

	/* Writes the parameters in order as name=value joined by '&'. */
	for (index = 0; index < count; index++) {
		if (index != 0) {
			error = append_bytes(buffer, capacity, used, "&", 1);
			if (error != 0)
				return -1;
		}
		error = append_bytes(buffer, capacity, used, store + params[index].name_offset, params[index].name_length);
		if (error != 0)
			return -1;
		error = append_bytes(buffer, capacity, used, "=", 1);
		if (error != 0)
			return -1;
		error = append_bytes(buffer, capacity, used, store + params[index].value_offset, params[index].value_length);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the canonical query is appended. */
	return 0;
}

/*
 * Writes the canonical request into buffer (and its length in *used):
 * method, canonical path, canonical query, canonical headers (one per
 * line, then an empty line), the signed header names and the payload hash.
 * Returns 0 or -1.
 */
static int
build_canonical_request(
	const struct sigv4_request *request,
	const char *date,
	char *buffer,
	size_t capacity,
	size_t *used)
{
	const char *question;
	size_t path_length;
	int error;

	/* Starts an empty request. */
	buffer[0] = '\0';
	*used = 0;

	/* The method, on a line of its own. */
	error = append_text(buffer, capacity, used, request->method);
	if (error != 0)
		return -1;
	error = append_bytes(buffer, capacity, used, "\n", 1);
	if (error != 0)
		return -1;

	/* The path is the target up to its '?'. */
	question = strchr(request->target, '?');
	path_length = strlen(request->target);
	if (question != NULL)
		path_length = (size_t)(question - request->target);

	/* The path, encoded once, which S3 reads as the object's key. */
	error = encode_text(buffer, capacity, used, request->target, path_length, ENCODE_PATH);
	if (error != 0)
		return -1;
	error = append_bytes(buffer, capacity, used, "\n", 1);
	if (error != 0)
		return -1;

	/* The query, which is empty when the target has none. */
	if (question != NULL) {
		error = build_query(question + 1, buffer, capacity, used);
		if (error != 0)
			return -1;
	}
	error = append_bytes(buffer, capacity, used, "\n", 1);
	if (error != 0)
		return -1;

	/* The canonical headers, lower case and in the order of their names. */
	error = append_text(buffer, capacity, used, "host:");
	if (error != 0)
		return -1;
	error = append_text(buffer, capacity, used, request->host);
	if (error != 0)
		return -1;
	error = append_text(buffer, capacity, used, "\nx-amz-content-sha256:");
	if (error != 0)
		return -1;
	error = append_text(buffer, capacity, used, request->payload_hash);
	if (error != 0)
		return -1;
	error = append_text(buffer, capacity, used, "\nx-amz-date:");
	if (error != 0)
		return -1;
	error = append_text(buffer, capacity, used, date);
	if (error != 0)
		return -1;
	error = append_bytes(buffer, capacity, used, "\n", 1);
	if (error != 0)
		return -1;

	/* The session token, which is a header of its own to be signed. */
	if (request->session_token != NULL) {
		error = append_text(buffer, capacity, used, "x-amz-security-token:");
		if (error != 0)
			return -1;
		error = append_text(buffer, capacity, used, request->session_token);
		if (error != 0)
			return -1;
		error = append_bytes(buffer, capacity, used, "\n", 1);
		if (error != 0)
			return -1;
	}

	/* An empty line ends the headers, and the names of the signed ones follow. */
	error = append_bytes(buffer, capacity, used, "\n", 1);
	if (error != 0)
		return -1;
	if (request->session_token != NULL) {
		error = append_text(buffer, capacity, used, "host;x-amz-content-sha256;x-amz-date;x-amz-security-token");
	} else {
		error = append_text(buffer, capacity, used, "host;x-amz-content-sha256;x-amz-date");
	}
	if (error != 0)
		return -1;

	/* The hash of the payload, on the last line. */
	error = append_bytes(buffer, capacity, used, "\n", 1);
	if (error != 0)
		return -1;
	error = append_text(buffer, capacity, used, request->payload_hash);
	if (error != 0)
		return -1;

	/* Succeeded: the canonical request is built. */
	return 0;
}

/* Writes a time as YYYYMMDDTHHMMSSZ in UTC; returns 0 or -1 for a time that has no such form. */
static int
make_date(
	time_t now,
	char date[SIGV4_DATE_SIZE])
{
	struct tm fields;
	struct tm *converted;
	int length;

	/* Breaks the time into UTC fields. */
	converted = gmtime_r(&now, &fields);
	if (converted == NULL)
		return -1;

	/* A year that does not fit four digits cannot be stamped. */
	if (fields.tm_year < 0 || fields.tm_year > 8099)
		return -1;

	/* The stamp. */
	length = snprintf(date,
			  SIGV4_DATE_SIZE,
			  "%04d%02d%02dT%02d%02d%02dZ",
			  fields.tm_year + 1900,
			  fields.tm_mon + 1,
			  fields.tm_mday,
			  fields.tm_hour,
			  fields.tm_min,
			  fields.tm_sec);
	if (length != (int)(SIGV4_DATE_SIZE - 1U))
		return -1;

	/* Succeeded: the stamp is written. */
	return 0;
}

/* Writes the SHA-256 of a text in hexadecimal; returns 0 or -1. */
static int
sha256_text(
	const char *data,
	size_t length,
	char hex[SIGV4_HASH_SIZE])
{
	unsigned char digest[EVP_MAX_MD_SIZE];
	unsigned int digest_length;
	int ok;

	/* One-shot SHA-256. */
	digest_length = 0;
	ok = EVP_Digest(data, length, digest, &digest_length, EVP_sha256(), NULL);
	if (ok != 1)
		return -1;

	/* A SHA-256 digest is 32 bytes. */
	if (digest_length != HASH_BYTES)
		return -1;

	/* The digest as text. */
	hex_text(digest, HASH_BYTES, hex);

	/* Succeeded: the hash is written. */
	return 0;
}

/* Writes HMAC-SHA256 of a text under a key into out (32 bytes); returns 0 or -1. */
static int
hmac_sha256(
	const unsigned char *key,
	size_t key_length,
	const char *data,
	size_t data_length,
	unsigned char *out)
{
	unsigned char *made;
	unsigned int made_length;

	/* The keyed hash. */
	made_length = 0;
	made = HMAC(EVP_sha256(), key, (int)key_length, (const unsigned char *)data, data_length, out, &made_length);
	if (made == NULL)
		return -1;

	/* A SHA-256 HMAC is 32 bytes. */
	if (made_length != HASH_BYTES)
		return -1;

	/* Succeeded: the keyed hash is written. */
	return 0;
}

/*
 * Derives the signing key (AWS "Signature Version 4 signing process", the
 * key derivation): HMAC over the date, the region, the service and
 * "aws4_request", chained, from "AWS4" and the secret key.  The date is
 * the day, the first eight characters of the stamp.  Every intermediate
 * value is cleared before the function returns.  Returns 0 or -1.
 */
static int
derive_key(
	const struct sigv4_request *request,
	const char *date,
	unsigned char key[HASH_BYTES])
{
	unsigned char seed[4U + SECRET_KEY_MAX];
	unsigned char first[HASH_BYTES];
	unsigned char second[HASH_BYTES];
	size_t secret_length;
	int error;
	int status;

	/* Starts with an error until the last step is done. */
	status = -1;

	/* The first key is "AWS4" followed by the secret key. */
	secret_length = strlen(request->secret_key);
	memcpy(seed, "AWS4", 4);
	memcpy(seed + 4, request->secret_key, secret_length);

	/* The day. */
	error = hmac_sha256(seed, 4U + secret_length, date, 8U, first);
	if (error != 0)
		goto cleanup;

	/* The region. */
	error = hmac_sha256(first, HASH_BYTES, request->region, strlen(request->region), second);
	if (error != 0)
		goto cleanup;

	/* The service. */
	error = hmac_sha256(second, HASH_BYTES, request->service, strlen(request->service), first);
	if (error != 0)
		goto cleanup;

	/* The end of the scope, which makes the signing key. */
	error = hmac_sha256(first, HASH_BYTES, "aws4_request", 12U, key);
	if (error != 0)
		goto cleanup;

	/* The key is made. */
	status = 0;

cleanup:
	/* Clears the secret and what was derived from it on the way. */
	explicit_bzero(seed, sizeof(seed));
	explicit_bzero(first, sizeof(first));
	explicit_bzero(second, sizeof(second));

	/* Reports whether the key was made. */
	if (status != 0)
		explicit_bzero(key, HASH_BYTES);
	return status;
}

/* Signs the string to sign; writes the signature in hexadecimal to hex and clears the key. Returns 0 or -1. */
static int
make_signature(
	const struct sigv4_request *request,
	const char *date,
	const char *string_to_sign,
	char hex[SIGV4_HASH_SIZE])
{
	unsigned char key[HASH_BYTES];
	unsigned char raw[HASH_BYTES];
	int error;

	/* The signing key. */
	error = derive_key(request, date, key);
	if (error != 0)
		return -1;

	/* The keyed hash of the string to sign. */
	error = hmac_sha256(key, HASH_BYTES, string_to_sign, strlen(string_to_sign), raw);
	explicit_bzero(key, sizeof(key));
	if (error != 0) {
		explicit_bzero(raw, sizeof(raw));
		return -1;
	}

	/* The signature as text. */
	hex_text(raw, HASH_BYTES, hex);
	explicit_bzero(raw, sizeof(raw));

	/* Succeeded: the signature is written. */
	return 0;
}

/* Tells whether a text is no longer than a bound; a missing text is not. */
static int
has_length(
	const char *text,
	size_t maximum)
{
	size_t length;

	/* A missing text has no length. */
	if (text == NULL)
		return 0;

	/* The text, up to one byte past the bound. */
	length = strnlen(text, maximum + 1U);
	if (length > maximum)
		return 0;

	/* Succeeded: the text is within its bound. */
	return 1;
}

/* Checks the fields of a request; returns 0, or -1 when one is missing, too long or not fit for a header. */
static int
check_request(
	const struct sigv4_request *request)
{
	size_t index;
	int fit;
	int c;
	int digit;

	/* The method, which is a token of capital letters. */
	fit = has_length(request->method, 16U);
	if (!fit)
		return -1;
	for (index = 0; request->method[index] != '\0'; index++) {
		c = (unsigned char)request->method[index];
		if (c < 'A' || c > 'Z')
			return -1;
	}
	if (index == 0)
		return -1;

	/* The target, which starts with the root of the path. */
	fit = has_length(request->target, TARGET_MAX);
	if (!fit)
		return -1;
	if (request->target[0] != '/')
		return -1;

	/* The host the Host field names. */
	fit = has_length(request->host, HOST_MAX);
	if (!fit)
		return -1;
	fit = sigv4_valid_value(request->host);
	if (!fit)
		return -1;

	/* The service and the region, which form the credential scope. */
	fit = sigv4_valid_region(request->service);
	if (!fit)
		return -1;
	fit = sigv4_valid_region(request->region);
	if (!fit)
		return -1;

	/* The credentials. */
	fit = has_length(request->access_key, ACCESS_KEY_MAX);
	if (!fit)
		return -1;
	fit = sigv4_valid_value(request->access_key);
	if (!fit)
		return -1;
	fit = has_length(request->secret_key, SECRET_KEY_MAX);
	if (!fit)
		return -1;
	fit = sigv4_valid_value(request->secret_key);
	if (!fit)
		return -1;

	/* The session token, which is optional. */
	if (request->session_token != NULL) {
		fit = has_length(request->session_token, TOKEN_MAX);
		if (!fit)
			return -1;
		fit = sigv4_valid_value(request->session_token);
		if (!fit)
			return -1;
	}

	/* The payload hash: 64 hexadecimal digits. */
	fit = has_length(request->payload_hash, SIGV4_HASH_SIZE - 1U);
	if (!fit)
		return -1;
	if (strlen(request->payload_hash) != SIGV4_HASH_SIZE - 1U)
		return -1;
	for (index = 0; index < SIGV4_HASH_SIZE - 1U; index++) {
		c = (unsigned char)request->payload_hash[index];
		digit = hex_value(c);
		if (digit < 0)
			return -1;

		/* The hash is written in lower case, as the canonical request needs it. */
		if (c >= 'A' && c <= 'F')
			return -1;
	}

	/* Succeeded: the request can be signed. */
	return 0;
}
