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
#define RESOURCE_SNIFF_LENGTH	PAGE_DOCUMENT_SNIFF_BYTES

/* What a declared Content-Type says of a response's type: all of it, nothing, or only that a server sent it for any file. */
#define RESOURCE_DECLARED	0
#define RESOURCE_UNKNOWN	1
#define RESOURCE_VAGUE		2

/* How a row of the sniffing table compares its bytes. */
#define RESOURCE_SNIFF_SPACED	0x01U	/* leading white space is passed over */
#define RESOURCE_SNIFF_FOLD	0x02U	/* ASCII case is not compared (the row's bytes are lowercase) */
#define RESOURCE_SNIFF_TAG	0x04U	/* the byte after must be a space or '>' (no other white space) */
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
 * img_sniff before them.  The audio and video types are those the MIME Sniffing Standard names.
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
	{ 0, "ID3", 3, 0, "audio/mpeg" },
	{ 0, "OggS\0", 5, 0, "application/ogg" },
	{ 0, "MThd\0\0\0\006", 8, 0, "audio/midi" },
	{ 0, "RIFF\0\0\0\0WAVE", 12, RESOURCE_SNIFF_SIZED, "audio/wave" },
	{ 0, "RIFF\0\0\0\0AVI ", 12, RESOURCE_SNIFF_SIZED, "video/avi" },
	{ 0, "FORM\0\0\0\0AIFF", 12, RESOURCE_SNIFF_SIZED, "audio/aiff" },
	{ 0, "\x1a\x45\xdf\xa3", 4, 0, "video/webm" },
	{ 4, "ftyp", 4, 0, "video/mp4" },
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

static int resource_essence(const char *mime, size_t length, size_t *start, size_t *slash, size_t *end, size_t *limit);
static size_t resource_value_end(const char *mime, size_t length, size_t position);
static int resource_value_essence(const char *mime, size_t first, size_t last, size_t *start, size_t *slash, size_t *end, size_t *limit);
static int resource_declaration(const char *mime, size_t mime_length, int nosniff, size_t *start, size_t *end, size_t *limit);
static const char *resource_computed(const char *mime, size_t mime_length, int nosniff, const unsigned char *bytes, size_t length, size_t *computed_length);
static const char *resource_sniff(const unsigned char *bytes, size_t length, int nosniff);
static int resource_matches(const struct resource_pattern *pattern, const unsigned char *bytes, size_t length);
static int resource_mp3(const unsigned char *bytes, size_t length);
static size_t resource_mp3_frame(const unsigned char *bytes);
static int resource_binary(const unsigned char *bytes, size_t length);
static int resource_shows(const char *type, size_t length);
static int resource_image(const char *type);
static int resource_media(const char *type);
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
	size_t limit;
	int same;
	int error;

	/* Missing declaration storage or output is not a default HTML resource. */
	if (mime == NULL || content == NULL)
		return EINVAL;

	/* Finds the declared essence; a declaration that is not one is refused. */
	error = resource_essence(mime, length, &start, &slash, &end, &limit);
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
 * Decides how the bytes of a response become a document.
 *
 * mime is the whole declared Content-Type, or NULL for what is not a response (that is HTML); nosniff says the
 * response forbids sniffing and bytes is the body (its first bytes are enough).  The declared value choice names
 * points into mime, which must live as long as it is used.
 */
void
page_document_choose(
	const char *mime,
	size_t mime_length,
	int nosniff,
	const unsigned char *bytes,
	size_t length,
	struct page_document_choice *choice)
{
	const char *computed;
	size_t computed_length;
	size_t start;
	size_t slash;
	size_t end;
	size_t limit;
	size_t index;
	unsigned char character;
	int shown;
	int image;
	int media;
	int pdf;
	int error;

	/* What is not a response is an HTML document. */
	memset(choice, 0, sizeof(*choice));
	choice->kind = PAGE_DOCUMENT_HTML;
	choice->content = DOM_CONTENT_HTML;
	choice->shown = 1;
	if (mime == NULL) {
		memcpy(choice->type, "text/html", sizeof("text/html"));
		return;
	}

	/* The declared value the type and the charset are read from, when there is one. */
	error = resource_essence(mime, mime_length, &start, &slash, &end, &limit);
	if (error == 0) {
		choice->declared = mime + start;
		choice->declared_length = limit - start;
	}

	/* Decides the type the response has. */
	computed = resource_computed(mime, mime_length, nosniff, bytes, length, &computed_length);

	/* Keeps what of it fits, lowercase. */
	for (index = 0; index < computed_length && index + 1 < PAGE_DOCUMENT_TYPE_MAX; index++) {
		character = (unsigned char)computed[index];
		if (character >= 'A' && character <= 'Z')
			character += 'a' - 'A';
		choice->type[index] = (char)character;
	}
	choice->type[index] = '\0';

	/* The whole type decides whether it is shown, however long it is. */
	shown = resource_shows(computed, computed_length);
	choice->shown = shown;

	/* A PDF is not shown as a document: the viewer shows it, where there is one. */
	pdf = resource_equal(computed, computed_length, "application/pdf");
	if (!pdf)
		pdf = resource_equal(computed, computed_length, "text/pdf");
	if (pdf)
		choice->pdf = page_pdf_available();

	/* The type decided selects the parser; a picture, sound or video shown gets a document of its own, what else is not markup is text. */
	error = page_document_content(computed, computed_length, &choice->content);
	if (error != 0 || !shown) {
		choice->kind = PAGE_DOCUMENT_TEXT;
		choice->content = DOM_CONTENT_HTML;
		image = resource_image(choice->type);
		if (shown && image)
			choice->kind = PAGE_DOCUMENT_IMAGE;
		media = resource_media(choice->type);
		if (shown && media)
			choice->kind = PAGE_DOCUMENT_MEDIA;
		return;
	}

	/* Every other markup type than HTML is read by the XML parser. */
	if (choice->content != DOM_CONTENT_HTML)
		choice->kind = PAGE_DOCUMENT_XML;
}

/*
 * Tells whether a response's first bytes are needed to decide its type: the
 * declaration is missing or says nothing, or is one servers send for any
 * file and sniffing is not forbidden.  Such a response is decided once
 * PAGE_DOCUMENT_SNIFF_BYTES bytes or all of it came.
 */
int
page_document_sniffs(
	const char *mime,
	size_t mime_length,
	int nosniff)
{
	size_t start;
	size_t end;
	size_t limit;
	int declared;

	/* What the declaration says alone. */
	declared = resource_declaration(mime, mime_length, nosniff, &start, &end, &limit);

	/* Succeeded: the bytes matter unless it names the type. */
	return declared != RESOURCE_DECLARED;
}

/*
 * Finds the essence of a declared Content-Type: the type and the subtype, without its parameters.
 *
 * Of a list of values separated by commas, the last one that names a type is the declared one.  *start and *end get the
 * essence's bounds within mime.  Returns 0, or EINVAL when no value names a type.
 */
int
page_mime_essence(
	const char *mime,
	size_t length,
	size_t *start,
	size_t *end)
{
	size_t slash;
	size_t limit;
	int error;

	/* Reads the values, keeping the last that names a type. */
	error = resource_essence(mime, length, start, &slash, end, &limit);
	if (error != 0)
		return error;

	/* Succeeded: the essence's bounds are known. */
	return 0;
}

/*
 * Finds the essence of a declared MIME type: where it starts, where its slash is, where it ends and where its value
 * ends.  A Content-Type may list several values separated by commas (a comma in quotes does not separate); the last
 * one that names a type is the declared one.
 */
static int
resource_essence(
	const char *mime,
	size_t length,
	size_t *start,
	size_t *slash,
	size_t *end,
	size_t *limit)
{
	size_t first;
	size_t last;
	size_t found_start;
	size_t found_slash;
	size_t found_end;
	size_t found_limit;
	int error;
	int found;

	/* Reads each value of the list, keeping the last that names a type. */
	found = 0;
	first = 0;
	for (;;) {
		last = resource_value_end(mime, length, first);
		error = resource_value_essence(mime, first, last, &found_start, &found_slash, &found_end, &found_limit);
		if (error == 0) {
			found = 1;
			*start = found_start;
			*slash = found_slash;
			*end = found_end;
			*limit = found_limit;
		}

		/* The last value of the list ends the header. */
		if (last >= length)
			break;
		first = last + 1;
	}

	/* A header in which no value names a type declares nothing. */
	if (!found)
		return EINVAL;

	/* Succeeded: the essence's bounds are known. */
	return 0;
}

/* Finds where one value of a comma-separated list, starting at position, ends: at its comma or at the header's end. */
static size_t
resource_value_end(
	const char *mime,
	size_t length,
	size_t position)
{
	int quoted;

	/* A comma inside a quoted string is part of the value, and a backslash there takes the next byte with it. */
	quoted = 0;
	while (position < length) {
		if (quoted && mime[position] == '\\') {
			position++;
		} else if (mime[position] == '"') {
			quoted = !quoted;
		} else if (mime[position] == ',' && !quoted) {
			break;
		}
		position++;
	}

	/* A backslash at the very end takes no byte past the header. */
	if (position > length)
		position = length;

	/* Succeeded: the end of the value. */
	return position;
}

/* Finds the essence of the one value of a Content-Type that stands between first and last (EINVAL when it names none). */
static int
resource_value_essence(
	const char *mime,
	size_t first,
	size_t last,
	size_t *start,
	size_t *slash,
	size_t *end,
	size_t *limit)
{
	size_t middle;
	size_t stop;
	int space;
	int token;
	int same;
	char after;

	/* Only the HTTP white space around the value is passed over. */
	while (first < last) {
		space = resource_space((unsigned char)mime[first]);
		if (!space)
			break;
		first++;
	}
	while (last > first) {
		space = resource_space((unsigned char)mime[last - 1]);
		if (!space)
			break;
		last--;
	}

	/* The type ends at the first slash; every byte of it must be an HTTP token. */
	middle = first;
	while (middle < last && mime[middle] != '/') {
		token = resource_token((unsigned char)mime[middle]);
		if (!token)
			return EINVAL;
		middle++;
	}

	/* An empty type or a missing slash names no type. */
	if (middle == first || middle == last)
		return EINVAL;

	/* The subtype is the tokens that follow the slash. */
	stop = middle + 1;
	while (stop < last) {
		token = resource_token((unsigned char)mime[stop]);
		if (!token)
			break;
		stop++;
	}
	if (stop == middle + 1)
		return EINVAL;

	/* What ends the subtype is a parameter, white space, a comment or the end of the value. */
	if (stop < last) {
		after = mime[stop];
		if (after != ';' &&
		    after != ' ' &&
		    after != '\t' &&
		    after != '(')
			return EINVAL;
	}

	/* The wildcard of an Accept header names no type. */
	same = resource_equal(mime + first, stop - first, "*/*");
	if (same)
		return EINVAL;

	/* Succeeded: the essence's bounds are known. */
	*start = first;
	*slash = middle;
	*end = stop;
	*limit = last;
	return 0;
}

/* Tells what a declared Content-Type says of a response's type, with the essence's bounds when it says anything. */
static int
resource_declaration(
	const char *mime,
	size_t mime_length,
	int nosniff,
	size_t *start,
	size_t *end,
	size_t *limit)
{
	size_t slash;
	size_t index;
	size_t count;
	size_t vague_length;
	int same;
	int differs;
	int error;

	/* A missing, empty or unreadable declaration says nothing. */
	error = EINVAL;
	if (mime != NULL && mime_length != 0)
		error = resource_essence(mime, mime_length, start, &slash, end, limit);
	if (error != 0)
		return RESOURCE_UNKNOWN;

	/* Nor does a declaration that names no type. */
	count = sizeof(resource_unknown_types) / sizeof(resource_unknown_types[0]);
	for (index = 0; index < count; index++) {
		same = resource_equal(mime + *start, *end - *start, resource_unknown_types[index]);
		if (same)
			return RESOURCE_UNKNOWN;
	}

	/* A response that forbids sniffing keeps what it declares. */
	if (nosniff)
		return RESOURCE_DECLARED;

	/* Whether the declared value is one of those servers send for any file. */
	count = sizeof(resource_vague_text) / sizeof(resource_vague_text[0]);
	for (index = 0; index < count; index++) {
		vague_length = strlen(resource_vague_text[index]);
		if (vague_length != *limit - *start)
			continue;
		differs = memcmp(mime + *start, resource_vague_text[index], vague_length);
		if (differs == 0)
			return RESOURCE_VAGUE;
	}

	/* Succeeded: the declaration says the type. */
	return RESOURCE_DECLARED;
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
	size_t end;
	size_t limit;
	int declared;
	int binary;

	/* What the declaration says; when it says nothing, the bytes alone tell the type. */
	declared = resource_declaration(mime, mime_length, nosniff, &start, &end, &limit);
	if (declared == RESOURCE_UNKNOWN) {
		computed = resource_sniff(bytes, length, nosniff);
		*computed_length = strlen(computed);
		return computed;
	}

	/* A response sent as text for any file is text unless its first bytes hold a binary one (a byte order mark is text). */
	if (declared == RESOURCE_VAGUE) {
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
	switch (kind) {
	case IMG_JPEG:
		return "image/jpeg";
	case IMG_PNG:
		return "image/png";
	case IMG_GIF:
		return "image/gif";
	case IMG_WEBP:
		return "image/webp";
	case IMG_UNKNOWN:
		break;
	}

	/* Tries each pattern in turn; markup is not looked for when the response forbids it. */
	count = sizeof(resource_patterns) / sizeof(resource_patterns[0]);
	for (index = 0; index < count; index++) {
		if (nosniff && (resource_patterns[index].flags & RESOURCE_SNIFF_MARKUP) != 0U)
			continue;
		matched = resource_matches(&resource_patterns[index], bytes, length);
		if (matched)
			return resource_patterns[index].type;
	}

	/* An MP3 without an ID3 tag: two frames in a row (MIME Sniffing Standard). */
	matched = resource_mp3(bytes, length);
	if (matched)
		return "audio/mpeg";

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
		if (character != ' ' && character != '>')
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

/* Tells whether a type, lowercase, is a picture's. */
static int
resource_image(
	const char *type)
{
	int differs;

	/* The family is what comes before the slash. */
	differs = strncmp(type, "image/", 6);
	if (differs != 0)
		return 0;

	/* Succeeded: it is a picture's. */
	return 1;
}

/* Tells whether a type, lowercase, is a sound's or a video's. */
static int
resource_media(
	const char *type)
{
	int differs;

	/* The family is what comes before the slash, or Ogg's own name. */
	differs = strncmp(type, "audio/", 6);
	if (differs != 0)
		differs = strncmp(type, "video/", 6);
	if (differs != 0)
		differs = strcmp(type, "application/ogg");
	if (differs != 0)
		return 0;

	/* Succeeded: it is a sound's or a video's. */
	return 1;
}

/*
 * Tells whether bytes are an MP3 without an ID3 tag: a Layer III frame's
 * header, and at the frame's end another of the same version, layer and rate.
 */
static int
resource_mp3(
	const unsigned char *bytes,
	size_t length)
{
	size_t size;
	size_t second;

	/* The first frame's header. */
	if (length < 4U)
		return 0;

	/* The frame must fit with a header after it. */
	size = resource_mp3_frame(bytes);
	if (size == 0U || size > length - 4U)
		return 0;

	/* The second's, where the first ends. */
	second = resource_mp3_frame(bytes + size);
	if (second == 0U)
		return 0;

	/* The second frame must be of the same version, layer and rate. */
	if (bytes[size + 1U] != bytes[1])
		return 0;

	/* The same sample rate. */
	if ((bytes[size + 2U] & 0x0cU) != (bytes[2] & 0x0cU))
		return 0;

	/* Succeeded: two frames in a row. */
	return 1;
}

/*
 * Returns the size of the Layer III frame a four-byte header starts (ISO/IEC
 * 11172-3 2.4.2.3 and 13818-3 2.4.2.3), or 0 for bytes that are no such
 * header or the free format.
 */
static size_t
resource_mp3_frame(
	const unsigned char *bytes)
{
	static const unsigned short high[15] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
	static const unsigned short low[15] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 };
	static const unsigned rates[3] = { 44100U, 48000U, 32000U };
	unsigned version;
	unsigned index;
	unsigned rate_index;
	unsigned rate;
	unsigned padding;

	/* The eleven sync bits, a version, Layer III, a bit rate and a sampling rate. */
	if (bytes[0] != 0xffU || (bytes[1] & 0xe0U) != 0xe0U)
		return 0U;

	/* The version, the bit rate's index and the sampling rate's. */
	version = (bytes[1] >> 3) & 3U;
	index = bytes[2] >> 4;
	rate_index = (bytes[2] >> 2) & 3U;
	if (version == 1U ||
	    ((bytes[1] >> 1) & 3U) != 1U ||
	    index == 0U ||
	    index == 15U ||
	    rate_index == 3U)
		return 0U;

	/* MPEG-1 has 1152 samples a frame; MPEG-2 halves the rate and MPEG-2.5 quarters it, with 576. */
	rate = rates[rate_index];
	padding = (bytes[2] >> 1) & 1U;
	if (version == 3U)
		return (size_t)144000U * high[index] / rate + padding;

	/* The low rates: half the rate, and a quarter for MPEG-2.5. */
	rate /= 2U;
	if (version == 0U)
		rate /= 2U;

	/* The frame's bytes, with its padding slot. */
	return (size_t)72000U * low[index] / rate + padding;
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
