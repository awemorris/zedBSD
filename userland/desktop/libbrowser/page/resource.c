/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declared MIME essence selects the native document parser independently of resource names or contents.  Whether a
 * response is shown as a document at all is told from the type it declares and, when that says too little, from its
 * first bytes (the computed type of the MIME Sniffing Standard, as far as it is needed).
 */

#include "page/page.h"

#include <errno.h>
#include <string.h>

/* How many leading bytes of a body tell its type. */
#define RESOURCE_SNIFF_LENGTH	1445U

/* How a row of the sniffing table compares its bytes. */
#define RESOURCE_SNIFF_SPACED	0x01U	/* leading white space is passed over */
#define RESOURCE_SNIFF_FOLD	0x02U	/* ASCII case is not compared (the row's bytes are lowercase) */
#define RESOURCE_SNIFF_TAG	0x04U	/* the byte after must end a tag's name: white space or '>' */
#define RESOURCE_SNIFF_MARKUP	0x08U	/* not looked for when the response forbids sniffing */
#define RESOURCE_SNIFF_SIZED	0x10U	/* bytes 4 to 7 are a chunk's size, not compared */

/* One leading pattern of a body and the type that bytes matching it have. */
struct resource_pattern {
	/* Where the bytes stand, after any white space passed over. */
	size_t offset;
	const char *bytes;
	size_t length;
	/* How they are compared (RESOURCE_SNIFF_*). */
	unsigned flags;
	const char *type;
};

/*
 * The patterns that tell the type of a body that declares none, in the order they are tried.  Images are told by
 * img_sniff before them; "video/x-known" stands for any audio or video the page shows as media.
 */
static const struct resource_pattern resource_patterns[] = {
	{ 0, "<!doctype html", 14, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<html", 5, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<head", 5, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<script", 7, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<iframe", 7, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<h1", 3, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<div", 4, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<font", 5, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<table", 6, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<a", 2, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<style", 6, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<title", 6, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<b", 2, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<body", 5, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<br", 3, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<p", 2, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_FOLD | RESOURCE_SNIFF_TAG | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<!--", 4, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_MARKUP, "text/html" },
	{ 0, "<?xml", 5, RESOURCE_SNIFF_SPACED | RESOURCE_SNIFF_MARKUP, "text/xml" },
	{ 0, "%PDF-", 5, RESOURCE_SNIFF_MARKUP, "application/pdf" },
	{ 0, "%!PS-Adobe-", 11, 0, "application/postscript" },
	{ 0, "\xfe\xff", 2, 0, "text/plain" },
	{ 0, "\xff\xfe", 2, 0, "text/plain" },
	{ 0, "\xef\xbb\xbf", 3, 0, "text/plain" },
	{ 0, "ID3", 3, 0, "video/x-known" },
	{ 0, "OggS\0", 5, 0, "video/x-known" },
	{ 0, "MThd\0\0\0\006", 8, 0, "video/x-known" },
	{ 0, "RIFF\0\0\0\0WAVE", 12, RESOURCE_SNIFF_SIZED, "video/x-known" },
	{ 0, "RIFF\0\0\0\0AVI ", 12, RESOURCE_SNIFF_SIZED, "video/x-known" },
	{ 0, "FORM\0\0\0\0AIFF", 12, RESOURCE_SNIFF_SIZED, "video/x-known" },
	{ 0, "\x1a\x45\xdf\xa3", 4, 0, "video/x-known" },
	{ 4, "ftyp", 4, 0, "video/x-known" },
	{ 0, "\x1f\x8b\x08", 3, 0, "application/gzip" },
	{ 0, "PK\003\004", 4, 0, "application/zip" },
	{ 0, "Rar \x1a\x07\0", 7, 0, "application/x-rar-compressed" },
};

/* The declared Content-Type values that some servers send for any file: their bytes decide between text and binary. */
static const char *const resource_vague_text[] = {
	"text/plain",
	"text/plain; charset=ISO-8859-1",
	"text/plain; charset=iso-8859-1",
	"text/plain; charset=UTF-8",
};

/* The declared essences that say nothing: the bytes decide. */
static const char *const resource_unknown_types[] = {
	"unknown/unknown",
	"application/unknown",
	"*/*",
};

/* The types shown as a document beyond the families of text, images, audio and video and the XML and JSON suffixes. */
static const char *const resource_shown_types[] = {
	"application/ogg",
	"application/vnd.apple.mpegurl",
	"application/x-mpegurl",
	"application/xml",
	"application/json",
	"application/javascript",
	"application/ecmascript",
	"application/x-javascript",
	"application/x-ecmascript",
	"multipart/x-mixed-replace",
};

static int resource_essence(const char *mime, size_t length, size_t *start, size_t *slash, size_t *end);
static const char *resource_computed(const char *mime, size_t mime_length, int nosniff, const unsigned char *bytes, size_t length, size_t *computed_length);
static const char *resource_sniff(const unsigned char *bytes, size_t length, int nosniff);
static int resource_matches(const struct resource_pattern *pattern, const unsigned char *bytes, size_t length);
static int resource_binary(const unsigned char *bytes, size_t length);
static int resource_shows(const char *type, size_t length);
static int resource_sniff_space(unsigned char character);
static int resource_space(unsigned char character);
static int resource_token(unsigned char character);
static int resource_equal(const char *mime, size_t length, const char *expected);

/*
 * Selects a supported document kind from a validated declared MIME essence.
 *
 * Parameters do not change the essence; invalid or unsupported declarations
 * preserve the caller's output instead of inventing a parser or sniffed type.
 */
int
page_document_content(
	const char *mime,
	size_t length,
	enum dom_document_content *content)
{
	size_t start;
	size_t end;
	size_t slash;
	int same;
	int error;

	/* Missing declaration storage or output is not a default HTML resource. */
	if (mime == NULL || content == NULL)
		return EINVAL;

	/* Finds the declared essence; a declaration that is not one is refused. */
	error = resource_essence(mime, length, &start, &slash, &end);
	if (error != 0)
		return error;

	/* Supported specialized processing models take precedence over the general XML suffix group. */
	same = resource_equal(mime + start, end - start, "text/html");
	if (same) {
		*content = DOM_CONTENT_HTML;
		return 0;
	}

	/* XHTML remains an XML parser input with its actual declared content identity. */
	same = resource_equal(mime + start, end - start, "application/xhtml+xml");
	if (same) {
		*content = DOM_CONTENT_XHTML;
		return 0;
	}

	/* Only the genuine SVG MIME essence selects the SVG document content kind. */
	same = resource_equal(mime + start, end - start, "image/svg+xml");
	if (same) {
		*content = DOM_CONTENT_SVG;
		return 0;
	}

	/* Ordinary XML declarations and any valid subtype ending in +xml share the strict XML parser. */
	same = resource_equal(mime + start, end - start, "text/xml");
	if (!same)
		same = resource_equal(mime + start, end - start, "application/xml");
	if (!same && end - slash - 1 >= 4)
		same = resource_equal(mime + end - 4, 4, "+xml");
	if (!same)
		return ENOTSUP;

	/* Publish ordinary XML processing only after its complete declared essence is recognized. */
	*content = DOM_CONTENT_XML;

	/* Succeeded: validated actual metadata supplies this processing model. */
	return 0;
}

/*
 * Tells whether a response is shown as a document, rather than a file to save that the browser cannot open.
 *
 * mime is the whole declared Content-Type, nosniff says the response forbids sniffing and bytes is the response's
 * body (its first bytes are enough).  type (PAGE_DOCUMENT_TYPE_MAX bytes) gets the type decided, lowercase and with no
 * parameter, cut when it is longer.  Returns 1 for a document to show and 0 otherwise.
 */
int
page_response_shown(
	const char *mime,
	size_t mime_length,
	int nosniff,
	const unsigned char *bytes,
	size_t length,
	char *type)
{
	const char *computed;
	size_t computed_length;
	size_t index;
	unsigned char character;
	int shown;

	/* Decides the type the response has. */
	computed = resource_computed(mime, mime_length, nosniff, bytes, length, &computed_length);

	/* Keeps what of it fits, lowercase, for the console. */
	for (index = 0; index < computed_length && index + 1 < PAGE_DOCUMENT_TYPE_MAX; index++) {
		character = (unsigned char)computed[index];
		if (character >= 'A' && character <= 'Z')
			character += 'a' - 'A';
		type[index] = (char)character;
	}
	type[index] = '\0';

	/* The whole type decides, however long it is. */
	shown = resource_shows(computed, computed_length);

	/* Succeeded: reports whether the response is a document. */
	return shown;
}

/* Finds the essence of a declared MIME type: where it starts, where its slash is and where it ends. */
static int
resource_essence(
	const char *mime,
	size_t length,
	size_t *start,
	size_t *slash,
	size_t *end)
{
	size_t first;
	size_t middle;
	size_t last;
	size_t index;
	int space;
	int token;

	/* Skip only the leading HTTP whitespace permitted before a declared MIME type. */
	first = 0;
	while (first < length) {
		space = resource_space((unsigned char)mime[first]);
		if (!space)
			break;
		first++;
	}

	/* The type ends at the first real slash; every code point must be an HTTP token. */
	middle = first;
	while (middle < length && mime[middle] != '/') {
		token = resource_token((unsigned char)mime[middle]);
		if (!token)
			return EINVAL;
		middle++;
	}

	/* Empty type or absent separator rejects this declaration before subtype inspection. */
	if (middle == first || middle == length)
		return EINVAL;

	/* Locate the subtype boundary before optional MIME parameters. */
	last = middle + 1;
	while (last < length && mime[last] != ';')
		last++;

	/* MIME parsing removes trailing HTTP whitespace from the subtype, never leading whitespace. */
	while (last > middle + 1) {
		space = resource_space((unsigned char)mime[last - 1]);
		if (!space)
			break;
		last--;
	}

	/* Every actual subtype character must be a token; another slash or embedded NUL is invalid. */
	if (last == middle + 1)
		return EINVAL;

	/* Validate every remaining subtype byte before recognizing any supported processing model. */
	for (index = middle + 1; index < last; index++) {
		token = resource_token((unsigned char)mime[index]);
		if (!token)
			return EINVAL;
	}

	/* Succeeded: the essence's bounds are known. */
	*start = first;
	*slash = middle;
	*end = last;
	return 0;
}

/* Decides the type of a response: the declared one, or one its bytes tell.  The result has no parameter. */
static const char *
resource_computed(
	const char *mime,
	size_t mime_length,
	int nosniff,
	const unsigned char *bytes,
	size_t length,
	size_t *computed_length)
{
	const char *computed;
	size_t start;
	size_t slash;
	size_t end;
	size_t index;
	size_t count;
	size_t vague_length;
	int unknown;
	int vague;
	int same;
	int binary;
	int differs;
	int error;

	/* A missing, empty or unreadable declaration says nothing. */
	error = EINVAL;
	if (mime != NULL && mime_length != 0)
		error = resource_essence(mime, mime_length, &start, &slash, &end);

	/* Nor does a declaration that names no type. */
	unknown = 1;
	if (error == 0) {
		unknown = 0;
		count = sizeof(resource_unknown_types) / sizeof(resource_unknown_types[0]);
		for (index = 0; index < count; index++) {
			same = resource_equal(mime + start, end - start, resource_unknown_types[index]);
			if (same)
				unknown = 1;
		}
	}

	/* The bytes alone tell the type then. */
	if (unknown) {
		computed = resource_sniff(bytes, length, nosniff);
		*computed_length = strlen(computed);
		return computed;
	}

	/* Whether the whole declaration is one of the values servers send for any file. */
	vague = 0;
	count = sizeof(resource_vague_text) / sizeof(resource_vague_text[0]);
	for (index = 0; index < count; index++) {
		vague_length = strlen(resource_vague_text[index]);
		if (vague_length != mime_length)
			continue;
		differs = memcmp(mime, resource_vague_text[index], mime_length);
		if (differs == 0)
			vague = 1;
	}

	/* A response that forbids sniffing keeps what it declares. */
	if (nosniff)
		vague = 0;

	/* Such a response is text unless its first bytes hold a binary one (a byte order mark is text). */
	if (vague) {
		binary = resource_binary(bytes, length);
		computed = "text/plain";
		if (binary)
			computed = "application/octet-stream";
		*computed_length = strlen(computed);
		return computed;
	}

	/* Succeeded: the declared essence stands. */
	*computed_length = end - start;
	return mime + start;
}

/* Tells the type of a body that declares none from its first bytes. */
static const char *
resource_sniff(
	const unsigned char *bytes,
	size_t length,
	int nosniff)
{
	enum img_kind kind;
	size_t index;
	size_t count;
	int matched;
	int binary;

	/* Only the first bytes are looked at. */
	if (length > RESOURCE_SNIFF_LENGTH)
		length = RESOURCE_SNIFF_LENGTH;

	/* An image the page decodes stays an image (no pattern tried before it matches an image's first bytes). */
	kind = img_sniff(bytes, length);
	if (kind != IMG_UNKNOWN)
		return "image/x-known";

	/* Tries each pattern in turn; markup is not looked for when the response forbids it. */
	count = sizeof(resource_patterns) / sizeof(resource_patterns[0]);
	for (index = 0; index < count; index++) {
		if (nosniff && (resource_patterns[index].flags & RESOURCE_SNIFF_MARKUP) != 0U)
			continue;
		matched = resource_matches(&resource_patterns[index], bytes, length);
		if (matched)
			return resource_patterns[index].type;
	}

	/* Text holds no binary byte (nor does an empty body). */
	binary = resource_binary(bytes, length);
	if (binary)
		return "application/octet-stream";

	/* Succeeded: the body is text. */
	return "text/plain";
}

/* Tells whether the first bytes of a body match a pattern. */
static int
resource_matches(
	const struct resource_pattern *pattern,
	const unsigned char *bytes,
	size_t length)
{
	size_t position;
	size_t index;
	unsigned char character;
	int space;

	/* Passes over the white space a markup pattern allows before it. */
	position = 0;
	if ((pattern->flags & RESOURCE_SNIFF_SPACED) != 0U) {
		while (position < length) {
			space = resource_sniff_space(bytes[position]);
			if (!space)
				break;
			position++;
		}
	}
	position += pattern->offset;

	/* The body must hold all of the pattern. */
	if (position > length || pattern->length > length - position)
		return 0;

	/* Compares byte by byte. */
	for (index = 0; index < pattern->length; index++) {
		if ((pattern->flags & RESOURCE_SNIFF_SIZED) != 0U && index >= 4 && index < 8)
			continue;
		character = bytes[position + index];
		if ((pattern->flags & RESOURCE_SNIFF_FOLD) != 0U && character >= 'A' && character <= 'Z')
			character += 'a' - 'A';
		if (character != (unsigned char)pattern->bytes[index])
			return 0;
	}

	/* A tag's name must end there. */
	if ((pattern->flags & RESOURCE_SNIFF_TAG) != 0U) {
		position += pattern->length;
		if (position >= length)
			return 0;
		character = bytes[position];
		space = resource_sniff_space(character);
		if (!space && character != '>')
			return 0;
	}

	/* Succeeded: the pattern is there. */
	return 1;
}

/* Tells whether the first bytes of a body hold one that no text has; one that starts with a byte order mark is text. */
static int
resource_binary(
	const unsigned char *bytes,
	size_t length)
{
	size_t index;
	unsigned char character;

	/* A byte order mark names the text's encoding: UTF-16 of either order, then UTF-8. */
	if (length >= 2 && bytes[0] == 0xfeU && bytes[1] == 0xffU)
		return 0;
	if (length >= 2 && bytes[0] == 0xffU && bytes[1] == 0xfeU)
		return 0;
	if (length >= 3 &&
	    bytes[0] == 0xefU &&
	    bytes[1] == 0xbbU &&
	    bytes[2] == 0xbfU)
		return 0;

	/* Only the first bytes are looked at. */
	if (length > RESOURCE_SNIFF_LENGTH)
		length = RESOURCE_SNIFF_LENGTH;

	/* The control bytes text does not use (tab, line feed, form feed, carriage return and escape are used). */
	for (index = 0; index < length; index++) {
		character = bytes[index];
		if (character <= 0x08U || character == 0x0bU)
			return 1;
		if (character >= 0x0eU && character <= 0x1aU)
			return 1;
		if (character >= 0x1cU && character <= 0x1fU)
			return 1;
	}

	/* Succeeded: every byte is a text's. */
	return 0;
}

/* Tells whether a computed type is shown as a document. */
static int
resource_shows(
	const char *type,
	size_t length)
{
	static const char *const families[] = { "text/", "image/", "audio/", "video/" };
	size_t index;
	size_t count;
	size_t family_length;
	int same;

	/* PDF under its old name is not text that can be shown. */
	same = resource_equal(type, length, "text/pdf");
	if (same)
		return 0;

	/* Every other text, image, audio and video is shown. */
	count = sizeof(families) / sizeof(families[0]);
	for (index = 0; index < count; index++) {
		family_length = strlen(families[index]);
		if (length < family_length)
			continue;
		same = resource_equal(type, family_length, families[index]);
		if (same)
			return 1;
	}

	/* XML and JSON by their suffix. */
	if (length >= 4) {
		same = resource_equal(type + length - 4, 4, "+xml");
		if (same)
			return 1;
	}
	if (length >= 5) {
		same = resource_equal(type + length - 5, 5, "+json");
		if (same)
			return 1;
	}

	/* The other types the browser opens. */
	count = sizeof(resource_shown_types) / sizeof(resource_shown_types[0]);
	for (index = 0; index < count; index++) {
		same = resource_equal(type, length, resource_shown_types[index]);
		if (same)
			return 1;
	}

	/* Succeeded: anything else is a file the browser cannot open. */
	return 0;
}

/* Recognizes the white space that may stand before markup: HTTP's and the form feed. */
static int
resource_sniff_space(
	unsigned char character)
{
	int space;

	/* The form feed is white space to markup, though not to a MIME declaration. */
	if (character == '\f')
		return 1;

	/* HTTP's white space is the rest. */
	space = resource_space(character);

	/* Succeeded: reports whether the byte is white space. */
	return space;
}

/* Recognizes the exact HTTP whitespace used by native MIME parsing. */
static int
resource_space(
	unsigned char character)
{
	/* MIME whitespace excludes form feed and other arbitrary control characters. */
	if (character == '\t' ||
	    character == '\n' ||
	    character == '\r' ||
	    character == ' ')
		return 1;

	/* This byte belongs to the actual MIME declaration rather than surrounding whitespace. */
	return 0;
}

/* Recognizes HTTP token bytes without locale-dependent character classification. */
static int
resource_token(
	unsigned char character)
{
	/* ASCII alphanumeric characters are token bytes independently of process locale. */
	if (character >= 'A' && character <= 'Z')
		return 1;

	/* Lowercase ASCII letters have the same HTTP-token membership as uppercase letters. */
	if (character >= 'a' && character <= 'z')
		return 1;

	/* Decimal digits are the remaining alphanumeric HTTP-token bytes. */
	if (character >= '0' && character <= '9')
		return 1;

	/* These remaining literal token bytes cannot admit a slash, space or control byte. */
	switch (character) {
	case '!':
	case '#':
	case '$':
	case '%':
	case '&':
	case '\'':
	case '*':
	case '+':
	case '-':
	case '.':
	case '^':
	case '_':
	case '`':
	case '|':
	case '~':
		return 1;
	default:
		return 0;
	}
}

/* Compares an already validated native essence with an ASCII canonical processing type. */
static int
resource_equal(
	const char *mime,
	size_t length,
	const char *expected)
{
	size_t expected_length;
	size_t index;
	unsigned char character;

	/* Complete length equality prevents prefix or trailing-garbage MIME matches. */
	expected_length = strlen(expected);
	if (length != expected_length)
		return 0;

	/* Compare the whole declared essence after folding only ASCII uppercase bytes. */
	for (index = 0; index < length; index++) {
		character = (unsigned char)mime[index];
		if (character >= 'A' && character <= 'Z')
			character += 'a' - 'A';

		/* Any differing canonical byte rejects this complete MIME essence. */
		if (character != (unsigned char)expected[index])
			return 0;
	}

	/* Succeeded: the actual complete essence matches without allocation or locale effects. */
	return 1;
}
