/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a location typed into the URL's field means (see location.h).  The
 * text is taken, in this order, for an absolute path of a file (which is
 * never taken for a scheme: "C:/x"), a URL that carries its scheme, a host
 * name or an address (which takes https:// or, for a machine of the user's
 * own, http://), and otherwise words to search for.  There is no table of
 * top-level domains, so a file's name such as "index.html" is a host name.
 */

#include "shell/location.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest port, in digits. */
#define LOCATION_PORT_DIGITS	5U

/* The schemes whose URLs are opened as typed even without "//". */
static const char *const location_schemes[] = {
	"http", "https", "file", "about", "data", "blob", "javascript", "mailto", "view-source"
};

/* The output being written: its bytes, size and how many are used. */
struct location_out {
	char *bytes;
	size_t size;
	size_t used;
	int full;
};

/* Appends bytes to the output; an output that is too small is marked full. */
static void
location_put(
	struct location_out *out,
	const char *bytes,
	size_t length)
{
	/* The terminating NUL needs a byte. */
	if (out->full || length >= out->size - out->used) {
		out->full = 1;
		return;
	}
	memcpy(out->bytes + out->used, bytes, length);
	out->used += length;
	out->bytes[out->used] = '\0';
}

/* Appends a string to the output. */
static void
location_puts(
	struct location_out *out,
	const char *text)
{
	location_put(out, text, strlen(text));
}

/*
 * Tells whether a typed location is an absolute path: from the root
 * ("/usr/..."), a drive's ("C:\x" or "C:/x") or a network share's
 * ("\\host\x").  Both forms are paths on every system; nobody types a
 * URL of that shape.
 */
static int
location_is_absolute_path(
	const char *typed)
{
	/* From the root. */
	if (typed[0] == '/')
		return 1;

	/* A network share: two separators. */
	if (typed[0] == '\\' && (typed[1] == '\\' || typed[1] == '/'))
		return 1;

	/* A drive: a letter, a colon and a separator. */
	if (isalpha((unsigned char)typed[0]) && typed[1] == ':' && (typed[2] == '\\' || typed[2] == '/'))
		return 1;

	/* Anything else is not a path. */
	return 0;
}

/*
 * Writes an absolute path as a file: URL.  A drive's path is /C:/x with its
 * separators turned, a network share's is //host/x.
 */
static void
location_put_path(
	struct location_out *out,
	const char *typed)
{
	size_t start;

	/* The scheme, with what makes the path an authority and a path. */
	if (typed[0] == '/') {
		location_puts(out, "file://");
	} else if (typed[0] == '\\') {
		location_puts(out, "file:");
	} else {
		location_puts(out, "file:///");
	}

	/* The path; the separators of a drive's or a share's are turned. */
	start = out->used;
	location_puts(out, typed);
	if (typed[0] != '/' && !out->full) {
		for (; start < out->used; start++) {
			if (out->bytes[start] == '\\')
				out->bytes[start] = '/';
		}
	}
}

/* Compares a name with a word, ignoring the case of the name. */
static int
location_word_is(
	const char *name,
	size_t length,
	const char *word)
{
	size_t index;

	/* The same length. */
	if (strlen(word) != length)
		return 0;

	/* The same letters. */
	for (index = 0; index < length; index++) {
		if (tolower((unsigned char)name[index]) != word[index])
			return 0;
	}
	return 1;
}

/* Tells whether a name ends with a suffix (ignoring the case of the name) that is not all of it. */
static int
location_ends_with(
	const char *name,
	size_t length,
	const char *suffix)
{
	size_t tail;

	/* A longer name than the suffix, whose end is it. */
	tail = strlen(suffix);
	if (length <= tail)
		return 0;
	return location_word_is(name + length - tail, tail, suffix);
}

/* Tells whether the bytes are 1 to LOCATION_PORT_DIGITS digits. */
static int
location_is_port(
	const char *bytes,
	size_t length)
{
	size_t index;

	/* One to five digits. */
	if (length == 0U || length > LOCATION_PORT_DIGITS)
		return 0;
	for (index = 0; index < length; index++) {
		if (!isdigit((unsigned char)bytes[index]))
			return 0;
	}
	return 1;
}

/* Tells whether a name is an IPv4 address: four numbers of up to 255 in decimal. */
static int
location_is_ipv4(
	const char *name,
	size_t length)
{
	unsigned fields;
	unsigned digits;
	unsigned value;
	size_t index;

	/* Four fields of one to three digits each. */
	fields = 1U;
	digits = 0U;
	value = 0U;
	for (index = 0; index < length; index++) {
		if (name[index] == '.') {
			if (digits == 0U)
				return 0;
			fields++;
			digits = 0U;
			value = 0U;
			continue;
		}
		if (!isdigit((unsigned char)name[index]))
			return 0;
		digits++;
		value = value * 10U + (unsigned)(name[index] - '0');
		if (digits > 3U || value > 255U)
			return 0;
	}
	return fields == 4U && digits != 0U;
}

/* Tells whether a name is a domain name: dotted labels of letters, digits, hyphens and non-ASCII bytes, the last not only digits. */
static int
location_is_domain(
	const char *name,
	size_t length)
{
	size_t label_start;
	size_t label_digits;
	size_t index;
	size_t last;
	int dotted;
	unsigned char byte;

	/* One trailing dot is allowed ("example.com."). */
	if (length > 0U && name[length - 1U] == '.')
		length--;
	if (length == 0U)
		return 0;

	/* Each label is not empty and made of the allowed bytes; the last label's digits are counted. */
	dotted = 0;
	label_start = 0U;
	label_digits = 0U;
	last = 0U;
	for (index = 0; index <= length; index++) {
		if (index == length || name[index] == '.') {
			if (index == label_start)
				return 0;
			last = index - label_start;
			if (index != length) {
				dotted = 1;
				label_digits = 0U;
			}
			label_start = index + 1U;
			continue;
		}
		byte = (unsigned char)name[index];
		if (byte < 0x80U && !isalnum(byte) && byte != '-')
			return 0;
		if (isdigit(byte))
			label_digits++;
	}

	/* A dot is needed, and the last label is not a number. */
	if (!dotted)
		return 0;
	return label_digits != last;
}

/* The scheme's length when the text begins with a scheme and its colon (0 when it does not). */
static size_t
location_scheme_length(
	const char *typed)
{
	size_t index;

	/* A letter, then letters, digits and + . -, then the colon. */
	if (!isalpha((unsigned char)typed[0]))
		return 0U;
	for (index = 1U; typed[index] != '\0'; index++) {
		if (typed[index] == ':')
			return index;
		if (!isalnum((unsigned char)typed[index]) && typed[index] != '+' && typed[index] != '.' && typed[index] != '-')
			return 0U;
	}
	return 0U;
}

/* Tells whether the text after a colon is a port followed by the path, the query, the fragment or the end. */
static int
location_is_port_then_path(
	const char *after)
{
	size_t digits;

	/* One to five digits, then the end or a delimiter. */
	for (digits = 0U; isdigit((unsigned char)after[digits]); digits++)
		;
	if (digits == 0U || digits > LOCATION_PORT_DIGITS)
		return 0;
	return after[digits] == '\0' || after[digits] == '/' || after[digits] == '?' || after[digits] == '#';
}

/*
 * Tells what a host name or an address (the authority of the typed text,
 * authority bytes long) is taken for: HOST with *secure set for https://,
 * or SEARCH when the text is no host.  An authority with a port or a
 * bracket is split here.
 */
static enum shell_typed_kind
location_host_kind(
	const char *authority,
	size_t length,
	int *secure)
{
	const char *host;
	size_t host_length;
	size_t index;
	size_t colon;
	int has_port;

	/* No host takes the https scheme unless it is a domain name. */
	*secure = 0;
	if (length == 0U)
		return SHELL_TYPED_SEARCH;
	for (index = 0U; index < length; index++) {
		if (isspace((unsigned char)authority[index]) || authority[index] == '@')
			return SHELL_TYPED_SEARCH;
	}

	/* An IPv6 address in brackets, with a port or without. */
	if (authority[0] == '[') {
		for (index = 1U; index < length && authority[index] != ']'; index++) {
			if (!isxdigit((unsigned char)authority[index]) && authority[index] != ':' && authority[index] != '.')
				return SHELL_TYPED_SEARCH;
		}
		if (index == length || index == 1U)
			return SHELL_TYPED_SEARCH;
		index++;
		if (index == length)
			return SHELL_TYPED_HOST;
		if (authority[index] != ':' || !location_is_port(authority + index + 1U, length - index - 1U))
			return SHELL_TYPED_SEARCH;
		return SHELL_TYPED_HOST;
	}

	/* A port: after the only colon. */
	host = authority;
	host_length = length;
	has_port = 0;
	colon = length;
	for (index = 0U; index < length; index++) {
		if (authority[index] == ':') {
			if (colon != length)
				return SHELL_TYPED_SEARCH;
			colon = index;
		}
	}
	if (colon != length) {
		if (!location_is_port(authority + colon + 1U, length - colon - 1U))
			return SHELL_TYPED_SEARCH;
		host_length = colon;
		has_port = 1;
	}
	if (host_length == 0U)
		return SHELL_TYPED_SEARCH;

	/* A machine of the user's own, or an address, is reached without TLS. */
	if (location_word_is(host, host_length, "localhost") || location_ends_with(host, host_length, ".localhost") || location_ends_with(host, host_length, ".local") || location_is_ipv4(host, host_length))
		return SHELL_TYPED_HOST;

	/* A domain name is a site on the Internet. */
	if (location_is_domain(host, host_length)) {
		*secure = 1;
		return SHELL_TYPED_HOST;
	}

	/* A name of one word with a port is a machine of the user's network; one without is a word. */
	if (has_port && memchr(host, '.', host_length) == NULL)
		return SHELL_TYPED_HOST;
	return SHELL_TYPED_SEARCH;
}

/* Appends the text encoded for the query of a search: a space is +, a byte but the unreserved ones %XX. */
static void
location_put_query(
	struct location_out *out,
	const char *text)
{
	static const char digits[] = "0123456789ABCDEF";
	char bytes[3];
	unsigned char byte;
	size_t index;

	/* Each byte of the UTF-8 text. */
	for (index = 0U; text[index] != '\0'; index++) {
		byte = (unsigned char)text[index];
		if (isalnum(byte) && byte < 0x80U) {
			bytes[0] = (char)byte;
			location_put(out, bytes, 1U);
		} else if (byte == '-' || byte == '_' || byte == '.' || byte == '~') {
			bytes[0] = (char)byte;
			location_put(out, bytes, 1U);
		} else if (byte == ' ') {
			location_put(out, "+", 1U);
		} else {
			bytes[0] = '%';
			bytes[1] = digits[byte >> 4];
			bytes[2] = digits[byte & 15U];
			location_put(out, bytes, 3U);
		}
	}
}

/* The name of a kind for the diagnostic line. */
const char *
shell_location_kind_name(
	enum shell_typed_kind kind)
{
	switch (kind) {
	case SHELL_TYPED_PATH:
		return "path";
	case SHELL_TYPED_URL:
		return "url";
	case SHELL_TYPED_HOST:
		return "host";
	case SHELL_TYPED_SEARCH:
		return "search";
	case SHELL_TYPED_NONE:
		break;
	}
	return "none";
}

/*
 * Tells what the text (trimmed, not empty) is taken for, and for a host
 * whether it takes https:// and how long its authority is.
 */
static enum shell_typed_kind
location_kind(
	const char *text,
	int *secure,
	size_t *authority)
{
	size_t scheme;
	size_t index;

	/* An absolute path is a file, before anything is taken for a scheme. */
	*secure = 0;
	*authority = 0U;
	if (location_is_absolute_path(text))
		return SHELL_TYPED_PATH;

	/* A scheme: with "//" or a known one the URL is opened as typed. */
	scheme = location_scheme_length(text);
	if (scheme != 0U) {
		if (text[scheme + 1U] == '/' && text[scheme + 2U] == '/')
			return SHELL_TYPED_URL;
		for (index = 0U; index < sizeof(location_schemes) / sizeof(location_schemes[0]); index++) {
			if (location_word_is(text, scheme, location_schemes[index]))
				return SHELL_TYPED_URL;
		}

		/* Not a port after a host name: words ("note: buy milk"). */
		if (!location_is_port_then_path(text + scheme + 1U))
			return SHELL_TYPED_SEARCH;
	}

	/* A host name or an address, up to the path. */
	*authority = strcspn(text, "/?#");
	return location_host_kind(text, *authority, secure);
}

/* See location.h. */
int
shell_location_typed(
	const char *typed,
	const char *search,
	char *out,
	size_t size,
	enum shell_typed_kind *kind)
{
	struct location_out result;
	char *text;
	enum shell_typed_kind found;
	size_t length;
	size_t authority;
	int secure;

	/* Nothing is opened until the text is taken for something. */
	*kind = SHELL_TYPED_NONE;
	if (size == 0U)
		return EINVAL;
	out[0] = '\0';
	result.bytes = out;
	result.size = size;
	result.used = 0U;
	result.full = 0;

	/* The text without the white space around it; a text longer than a location is not cut into another one. */
	while (isspace((unsigned char)*typed))
		typed++;
	length = strlen(typed);
	while (length > 0U && isspace((unsigned char)typed[length - 1U]))
		length--;
	if (length == 0U || length > SHELL_LOCATION_MAX)
		return EINVAL;

	/* Its own copy, without the white space. */
	text = malloc(length + 1U);
	if (text == NULL)
		return ENOMEM;
	memcpy(text, typed, length);
	text[length] = '\0';

	/* What it is, and so what is opened. */
	found = location_kind(text, &secure, &authority);
	switch (found) {
	case SHELL_TYPED_PATH:
		location_put_path(&result, text);
		break;
	case SHELL_TYPED_URL:
		location_puts(&result, text);
		break;
	case SHELL_TYPED_HOST:
		location_puts(&result, secure ? "https://" : "http://");
		location_puts(&result, text);

		/* A name alone is the site's root. */
		if (secure && text[authority] == '\0')
			location_puts(&result, "/");
		break;
	case SHELL_TYPED_SEARCH:
	case SHELL_TYPED_NONE:
		location_puts(&result, search);
		location_put_query(&result, text);
		break;
	}

	/* The copy is done with. */
	free(text);

	/* A result that does not fit is not opened. */
	if (result.full) {
		out[0] = '\0';
		return EINVAL;
	}
	*kind = found;
	return 0;
}
