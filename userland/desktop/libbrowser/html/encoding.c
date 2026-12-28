/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HTML Standard's prescan of a byte stream for its encoding, and the
 * whole of "determining the character encoding".
 *
 * The start of the document is read byte by byte for tags, skipping
 * comments; the attributes of each meta element are read to find a charset
 * or a Content-Type pragma that names the encoding.  Nothing is allocated
 * by the prescan: a name and a value are ranges of the bytes read.  The
 * last step, a guess from the bytes themselves, decodes them twice.
 */

#include "base/base.h"
#include "base/encoding.h"
#include "html/encoding.h"

#include <stddef.h>
#include <stdint.h>

/* The most bytes of a document the guess from the bytes reads for Shift_JIS and EUC-JP. */
#define DETECT_WINDOW_MAX	HTML_ENCODING_DETECT_MAX

/* How many times as much as the fewer errors of the two decoders the non-ASCII bytes must be for the text to be Japanese. */
#define DETECT_ERROR_WEIGHT	8UL

/* What one error of a decoder costs in the score of a guess, against one half-width katakana. */
#define DETECT_ERROR_COST	4UL

/*
 * Where the prescan has got to.
 *
 * One cursor lives for the one call that reads the bytes; it never owns them.
 */
struct prescan_cursor {
	const unsigned char *bytes;	/* the document's bytes */
	size_t limit;			/* how many of them are read */
	size_t position;		/* the next byte to read */
};

/*
 * One attribute of a tag, as ranges of the bytes.
 *
 * The name and the value are not changed; a reader compares them without
 * regard to the case of ASCII letters.
 */
struct prescan_attribute {
	size_t name_start;	/* where the name starts */
	size_t name_length;
	size_t value_start;	/* where the value starts; its length 0 for a value that is empty */
	size_t value_length;
};

/*
 * What a meta element has said about the encoding so far.
 *
 * The three attributes that matter are read once each; a second one of the
 * same name is ignored.
 */
struct prescan_meta {
	int seen_http_equiv;	/* 1 once an http-equiv was read */
	int seen_content;	/* 1 once a content was read */
	int seen_charset;	/* 1 once a charset was read */
	int got_pragma;		/* 1 when http-equiv is content-type */
	int need_pragma;	/* -1 when no charset was found yet, 1 when it came from content (a pragma is needed), 0 when from charset */
	int charset_assigned;	/* 1 when charset was set, even to nothing */
	int charset;		/* the encoding named, or WB_ENCODING_NONE */
};

static int prescan_is_space(unsigned char byte);
static int prescan_is_alpha(unsigned char byte);
static unsigned char prescan_lower(unsigned char byte);
static int prescan_equals(const unsigned char *bytes, size_t length, const char *lower);
static int prescan_attribute_get(struct prescan_cursor *cursor, struct prescan_attribute *attribute);
static int prescan_attribute_value(struct prescan_cursor *cursor, struct prescan_attribute *attribute);
static int prescan_extract(const unsigned char *value, size_t length);
static void prescan_meta_attribute(struct prescan_meta *meta, const unsigned char *bytes, const struct prescan_attribute *attribute);
static int prescan_meta(struct prescan_cursor *cursor, int *encoding);
static int prescan_run(const unsigned char *bytes, size_t length, size_t limit, int head);
static int prescan_head_continues(const unsigned char *bytes, size_t length, size_t start);
static int detect_guess(const unsigned char *bytes, size_t length);
static int detect_scan(const unsigned char *bytes, size_t length, int *valid_utf8);
static int detect_japanese(const unsigned char *bytes, size_t length);

/*
 * Reads the encoding a meta element names in the first 1024 bytes.
 *
 * Returns WB_ENCODING_NONE when none does, or when the bytes end in the
 * middle of a tag.
 */
int
html_encoding_prescan(
	const unsigned char *bytes,
	size_t length)
{
	/* The standard's prescan reads 1024 bytes and does not stop at the end of the head. */
	return prescan_run(bytes, length, HTML_ENCODING_PRESCAN_MAX, 0);
}

/*
 * Reads the encoding a meta element names anywhere in the head.
 *
 * It stands in for the standard's "change the encoding": the whole
 * document is in hand, so the meta past the first 1024 bytes is read here
 * instead of by parsing again.  It reads up to HTML_ENCODING_HEAD_MAX
 * bytes and stops at the first tag that is not one of a head.
 */
int
html_encoding_prescan_head(
	const unsigned char *bytes,
	size_t length)
{
	return prescan_run(bytes, length, HTML_ENCODING_HEAD_MAX, 1);
}

/*
 * Determines the encoding of a document, as the HTML Standard's "determining
 * the character encoding" does with the whole document in hand.
 *
 * The steps run in the standard's order: the byte order mark, the transport
 * layer's charset, the prescan, the encoding of the parent (when the caller
 * says the document is of the same origin), and then a guess from the bytes.
 */
int
html_encoding_determine(
	const unsigned char *bytes,
	size_t length,
	const char *content_type,
	size_t content_type_length,
	int parent)
{
	size_t skip;
	int encoding;

	/* A byte order mark decides. */
	encoding = wb_encoding_bom(bytes, length, &skip);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* The transport layer's charset, UTF-16 as it says. */
	encoding = wb_encoding_from_content_type(content_type, content_type_length);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* A meta in the first 1024 bytes, and then one in the rest of the head. */
	encoding = html_encoding_prescan(bytes, length);
	if (encoding != WB_ENCODING_NONE)
		return encoding;
	encoding = html_encoding_prescan_head(bytes, length);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* The encoding of the parent document, which an iframe of the same origin takes. */
	if (parent != WB_ENCODING_NONE && parent != WB_ENCODING_UTF_16BE && parent != WB_ENCODING_UTF_16LE)
		return parent;

	/* Succeeded: the encoding the bytes themselves suggest. */
	return detect_guess(bytes, length);
}

/*
 * Determines the encoding of a text that is not markup: its byte order mark, then the Content-Type's charset, then a
 * guess from the bytes (no element in it names one).
 */
int
html_encoding_determine_text(
	const unsigned char *bytes,
	size_t length,
	const char *content_type,
	size_t content_type_length)
{
	size_t skip;
	int encoding;

	/* A byte order mark decides. */
	encoding = wb_encoding_bom(bytes, length, &skip);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* The transport layer's charset, UTF-16 as it says. */
	encoding = wb_encoding_from_content_type(content_type, content_type_length);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* Succeeded: the encoding the bytes themselves suggest. */
	return detect_guess(bytes, length);
}

/*
 * Determines the encoding of an XML document: its byte order mark, then the Content-Type's charset, then the encoding
 * its XML declaration names, and UTF-8 when none of them does (a meta element says nothing in XML, and no other encoding
 * is guessed).
 */
int
html_encoding_determine_xml(
	const unsigned char *bytes,
	size_t length,
	const char *content_type,
	size_t content_type_length)
{
	size_t skip;
	int encoding;

	/* A byte order mark decides. */
	encoding = wb_encoding_bom(bytes, length, &skip);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* The transport layer's charset, UTF-16 as it says. */
	encoding = wb_encoding_from_content_type(content_type, content_type_length);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* The declaration at the start of the document. */
	encoding = wb_encoding_xml_declared(bytes, length);
	if (encoding != WB_ENCODING_NONE)
		return encoding;

	/* Succeeded: XML that names no encoding is UTF-8. */
	return WB_ENCODING_UTF_8;
}

/* Guesses the encoding of bytes that declare none. */
static int
detect_guess(
	const unsigned char *bytes,
	size_t length)
{
	int valid_utf8;
	int nonascii;
	size_t index;
	int encoding;

	/* The guess: bytes that are valid UTF-8 and not all ASCII are UTF-8. */
	nonascii = detect_scan(bytes, length, &valid_utf8);
	if (nonascii && valid_utf8)
		return WB_ENCODING_UTF_8;

	/* Text of ASCII only is ISO-2022-JP when it holds an escape into a Japanese set, else the default. */
	if (!nonascii) {
		for (index = 0; index + 2U < length; index++) {
			if (bytes[index] != 0x1BU)
				continue;
			if (bytes[index + 1U] == (unsigned char)'$' && (bytes[index + 2U] == (unsigned char)'B'
			    || bytes[index + 2U] == (unsigned char)'@'))
				return WB_ENCODING_ISO_2022_JP;
			if (bytes[index + 1U] == (unsigned char)'(' && bytes[index + 2U] == (unsigned char)'J')
				return WB_ENCODING_ISO_2022_JP;
		}
		return HTML_ENCODING_DEFAULT;
	}

	/* Non-ASCII bytes that are not UTF-8: Shift_JIS, EUC-JP or a single-byte text. */
	encoding = detect_japanese(bytes, length);

	/* Succeeded: the guess of the two Japanese decoders. */
	return encoding;
}

/*
 * Reads the bytes of a document for the start of the head's tags and the
 * encoding a meta element names in them.
 *
 * With head set, the scan stops at the first tag that a head does not hold.
 * Returns WB_ENCODING_NONE when none is named, or when the bytes end in
 * the middle of a tag.
 */
static int
prescan_run(
	const unsigned char *bytes,
	size_t length,
	size_t limit,
	int head)
{
	struct prescan_cursor cursor;
	struct prescan_attribute attribute;
	size_t search;
	size_t position;
	int encoding;
	int found;
	int result;

	/* Reads only the start of the bytes. */
	cursor.bytes = bytes;
	cursor.limit = length < limit ? length : limit;
	cursor.position = 0;

	/* Reads each byte; only a tag is of interest. */
	while (cursor.position < cursor.limit) {
		position = cursor.position;
		if (bytes[position] != (unsigned char)'<') {
			cursor.position++;
			continue;
		}

		/* A comment: skips to the end of it; a comment that does not end in the bytes read hides the rest. */
		if (position + 4U <= cursor.limit && bytes[position + 1U] == (unsigned char)'!'
		    && bytes[position + 2U] == (unsigned char)'-' && bytes[position + 3U] == (unsigned char)'-') {
			found = 0;
			for (search = position + 2U; search + 2U < cursor.limit; search++) {
				if (bytes[search] == (unsigned char)'-' && bytes[search + 1U] == (unsigned char)'-'
				    && bytes[search + 2U] == (unsigned char)'>') {
					found = 1;
					break;
				}
			}
			if (!found)
				return WB_ENCODING_NONE;
			cursor.position = search + 3U;
			continue;
		}

		/* A meta element: reads its attributes. */
		if (position + 6U <= cursor.limit && prescan_equals(bytes + position + 1U, 4U, "meta")
		    && (prescan_is_space(bytes[position + 5U]) || bytes[position + 5U] == (unsigned char)'/')) {
			cursor.position = position + 5U;
			result = prescan_meta(&cursor, &encoding);
			if (result < 0)
				return WB_ENCODING_NONE;
			if (result > 0)
				return encoding;
			cursor.position++;
			continue;
		}

		/* Another tag, opening or closing: skips its name and reads its attributes, which are of no interest. */
		if (position + 1U < cursor.limit && (prescan_is_alpha(bytes[position + 1U])
		    || (bytes[position + 1U] == (unsigned char)'/' && position + 2U < cursor.limit
		    && prescan_is_alpha(bytes[position + 2U])))) {
			/* In the head, a tag that is not of a head ends the search. */
			if (head && !prescan_head_continues(bytes, cursor.limit, position + 1U))
				return WB_ENCODING_NONE;
			cursor.position = position + 1U;
			while (cursor.position < cursor.limit && !prescan_is_space(bytes[cursor.position])
			    && bytes[cursor.position] != (unsigned char)'>')
				cursor.position++;
			if (cursor.position >= cursor.limit)
				return WB_ENCODING_NONE;
			do {
				result = prescan_attribute_get(&cursor, &attribute);
			} while (result > 0);
			if (result < 0)
				return WB_ENCODING_NONE;
			cursor.position++;
			continue;
		}

		/* A declaration, a closing tag with no name or a processing instruction: skips to its end. */
		if (position + 1U < cursor.limit && (bytes[position + 1U] == (unsigned char)'!'
		    || bytes[position + 1U] == (unsigned char)'/' || bytes[position + 1U] == (unsigned char)'?')) {
			while (cursor.position < cursor.limit && bytes[cursor.position] != (unsigned char)'>')
				cursor.position++;
			cursor.position++;
			continue;
		}

		/* A less-than sign that starts nothing. */
		cursor.position++;
	}

	/* The bytes ended with no encoding named. */
	return WB_ENCODING_NONE;
}

/*
 * Tells whether the tag whose name starts at start (just past its less-than
 * sign, a slash or not) may be in the head.
 *
 * A closing head or body tag, and an opening tag that is not one of the
 * elements a head holds, end the head.
 */
static int
prescan_head_continues(
	const unsigned char *bytes,
	size_t length,
	size_t start)
{
	static const char *const allowed[] = {
		"html", "head", "title", "base", "link", "style", "script", "noscript", "template", "meta"
	};
	size_t index;
	size_t end;
	int closing;

	/* A closing tag. */
	closing = 0;
	if (bytes[start] == (unsigned char)'/') {
		closing = 1;
		start++;
	}

	/* The name runs to white space, a slash or the end of the tag. */
	end = start;
	while (end < length && !prescan_is_space(bytes[end]) && bytes[end] != (unsigned char)'>'
	    && bytes[end] != (unsigned char)'/')
		end++;

	/* A closing head or body tag ends the head. */
	if (closing && (prescan_equals(bytes + start, end - start, "head") || prescan_equals(bytes + start, end - start, "body")))
		return 0;

	/* A closing tag of anything else is skipped. */
	if (closing)
		return 1;

	/* An opening tag is one a head holds, or it ends the head. */
	for (index = 0; index < sizeof(allowed) / sizeof(allowed[0]); index++) {
		if (prescan_equals(bytes + start, end - start, allowed[index]))
			return 1;
	}
	return 0;
}

/*
 * Reads the bytes of a document for non-ASCII bytes and whether they are UTF-8.
 *
 * Returns 1 when a byte is not ASCII, else 0; *valid_utf8 is 1 when every
 * sequence is UTF-8 (a real U+FFFD, EF BF BD, is one).
 */
static int
detect_scan(
	const unsigned char *bytes,
	size_t length,
	int *valid_utf8)
{
	size_t offset;
	size_t used;
	uint32_t code_point;
	int nonascii;

	/* Reads each sequence. */
	nonascii = 0;
	*valid_utf8 = 1;
	offset = 0;
	while (offset < length) {
		if (bytes[offset] < 0x80U) {
			offset++;
			continue;
		}
		nonascii = 1;
		used = wb_utf8_decode(bytes + offset, length - offset, &code_point);

		/* A replacement character that the bytes did not spell is a malformed sequence. */
		if (code_point == 0xFFFDU && !(used == 3U && bytes[offset] == 0xEFU && bytes[offset + 1U] == 0xBFU
		    && bytes[offset + 2U] == 0xBDU)) {
			*valid_utf8 = 0;
			return nonascii;
		}
		offset += used;
	}
	return nonascii;
}

/*
 * Guesses between Shift_JIS, EUC-JP and windows-1252 for bytes that are not UTF-8.
 *
 * The start of the bytes is read by both Japanese decoders.  A text that
 * both read with many errors for its non-ASCII bytes is not Japanese; one of
 * them read it well otherwise, where the half-width katakana, which a
 * Shift_JIS reading makes of the bytes of EUC-JP, count against Shift_JIS.
 */
static int
detect_japanese(
	const unsigned char *bytes,
	size_t length)
{
	struct wb_decoder decoder;
	struct wb_units sjis_text;
	struct wb_units euc_text;
	unsigned long sjis_errors;
	unsigned long euc_errors;
	unsigned long sjis_score;
	unsigned long euc_score;
	unsigned long nonascii;
	unsigned long fewer;
	size_t window;
	size_t index;
	int error;

	/* The window the guess reads. */
	window = length < DETECT_WINDOW_MAX ? length : DETECT_WINDOW_MAX;
	nonascii = 0;
	for (index = 0; index < window; index++) {
		if (bytes[index] >= 0x80U)
			nonascii++;
	}

	/* Reads the window as Shift_JIS. */
	wb_units_init(&sjis_text);
	wb_decoder_init(&decoder, WB_ENCODING_SHIFT_JIS);
	error = wb_decoder_feed(&decoder, bytes, window, 1, &sjis_text);
	sjis_errors = decoder.errors;
	if (error != 0) {
		wb_units_release(&sjis_text);
		return HTML_ENCODING_DEFAULT;
	}

	/* And as EUC-JP. */
	wb_units_init(&euc_text);
	wb_decoder_init(&decoder, WB_ENCODING_EUC_JP);
	error = wb_decoder_feed(&decoder, bytes, window, 1, &euc_text);
	euc_errors = decoder.errors;
	wb_units_release(&euc_text);
	if (error != 0) {
		wb_units_release(&sjis_text);
		return HTML_ENCODING_DEFAULT;
	}

	/* The half-width katakana of the Shift_JIS reading count against it. */
	sjis_score = sjis_errors * DETECT_ERROR_COST;
	for (index = 0; index < sjis_text.length; index++) {
		if (sjis_text.data[index] >= 0xFF61U && sjis_text.data[index] <= 0xFF9FU)
			sjis_score++;
	}
	wb_units_release(&sjis_text);
	euc_score = euc_errors * DETECT_ERROR_COST;

	/* Many errors in both: a single-byte text. */
	fewer = sjis_errors < euc_errors ? sjis_errors : euc_errors;
	if (fewer * DETECT_ERROR_WEIGHT > nonascii)
		return WB_ENCODING_WINDOWS_1252;

	/* The reading with the lower score; a tie is Shift_JIS. */
	if (euc_score < sjis_score)
		return WB_ENCODING_EUC_JP;
	return WB_ENCODING_SHIFT_JIS;
}

/* Tells whether a byte is the ASCII white space of HTML. */
static int
prescan_is_space(
	unsigned char byte)
{
	/* Tab, line feed, form feed, carriage return and space. */
	return byte == 0x09U || byte == 0x0AU || byte == 0x0CU || byte == 0x0DU || byte == 0x20U;
}

/* Tells whether a byte is an ASCII letter. */
static int
prescan_is_alpha(
	unsigned char byte)
{
	return (byte >= (unsigned char)'a' && byte <= (unsigned char)'z') || (byte >= (unsigned char)'A' && byte <= (unsigned char)'Z');
}

/* Returns an ASCII letter in lower case; any other byte is itself. */
static unsigned char
prescan_lower(
	unsigned char byte)
{
	if (byte >= (unsigned char)'A' && byte <= (unsigned char)'Z')
		return (unsigned char)(byte - (unsigned char)'A' + (unsigned char)'a');
	return byte;
}

/* Tells whether the bytes are the lower-case name, without regard to the case of the bytes' ASCII letters. */
static int
prescan_equals(
	const unsigned char *bytes,
	size_t length,
	const char *lower)
{
	size_t index;

	/* Compares each byte, and then the length. */
	for (index = 0; index < length; index++) {
		if (lower[index] == '\0')
			return 0;
		if (prescan_lower(bytes[index]) != (unsigned char)lower[index])
			return 0;
	}
	return lower[length] == '\0';
}

/*
 * Reads the next attribute of a tag.
 *
 * Returns 1 with the attribute, 0 when the tag ends (the cursor is at its
 * '>'), or -1 when the bytes end first.
 */
static int
prescan_attribute_get(
	struct prescan_cursor *cursor,
	struct prescan_attribute *attribute)
{
	unsigned char byte;

	/* Skips the white space and slashes before an attribute. */
	for (;;) {
		if (cursor->position >= cursor->limit)
			return -1;
		byte = cursor->bytes[cursor->position];
		if (!prescan_is_space(byte) && byte != (unsigned char)'/')
			break;
		cursor->position++;
	}

	/* The end of the tag: there is no attribute. */
	if (byte == (unsigned char)'>')
		return 0;

	/* Starts the attribute with an empty value. */
	attribute->name_start = cursor->position;
	attribute->name_length = 0;
	attribute->value_start = 0;
	attribute->value_length = 0;

	/* Reads the name: it ends at an equals sign (not at its start), at white space, a slash or the end of the tag. */
	for (;;) {
		if (cursor->position >= cursor->limit)
			return -1;
		byte = cursor->bytes[cursor->position];
		if (byte == (unsigned char)'=' && cursor->position > attribute->name_start) {
			attribute->name_length = cursor->position - attribute->name_start;
			cursor->position++;
			return prescan_attribute_value(cursor, attribute);
		}
		if (prescan_is_space(byte))
			break;
		if (byte == (unsigned char)'/' || byte == (unsigned char)'>') {
			attribute->name_length = cursor->position - attribute->name_start;
			return 1;
		}
		cursor->position++;
	}
	attribute->name_length = cursor->position - attribute->name_start;

	/* White space after the name: a value follows only when an equals sign does. */
	while (cursor->position < cursor->limit && prescan_is_space(cursor->bytes[cursor->position]))
		cursor->position++;
	if (cursor->position >= cursor->limit)
		return -1;
	if (cursor->bytes[cursor->position] != (unsigned char)'=')
		return 1;
	cursor->position++;
	return prescan_attribute_value(cursor, attribute);
}

/* Reads the value of an attribute, after its equals sign: quoted, or up to white space or the end of the tag. */
static int
prescan_attribute_value(
	struct prescan_cursor *cursor,
	struct prescan_attribute *attribute)
{
	unsigned char byte;
	unsigned char quote;

	/* Skips the white space before the value. */
	for (;;) {
		if (cursor->position >= cursor->limit)
			return -1;
		byte = cursor->bytes[cursor->position];
		if (!prescan_is_space(byte))
			break;
		cursor->position++;
	}

	/* The end of the tag: the value is empty. */
	if (byte == (unsigned char)'>')
		return 1;

	/* A quoted value runs to the same quote. */
	if (byte == (unsigned char)'"' || byte == (unsigned char)'\'') {
		quote = byte;
		cursor->position++;
		attribute->value_start = cursor->position;
		for (;;) {
			if (cursor->position >= cursor->limit)
				return -1;
			if (cursor->bytes[cursor->position] == quote)
				break;
			cursor->position++;
		}
		attribute->value_length = cursor->position - attribute->value_start;
		cursor->position++;
		return 1;
	}

	/* An unquoted value runs to white space or the end of the tag. */
	attribute->value_start = cursor->position;
	for (;;) {
		if (cursor->position >= cursor->limit)
			return -1;
		byte = cursor->bytes[cursor->position];
		if (prescan_is_space(byte) || byte == (unsigned char)'>')
			break;
		cursor->position++;
	}
	attribute->value_length = cursor->position - attribute->value_start;
	return 1;
}

/*
 * Reads the encoding of a meta element's content value.
 *
 * This is the standard's "extract a character encoding from a meta
 * element": the word charset, an equals sign and a label, which may be
 * quoted.  Returns WB_ENCODING_NONE when there is none.
 */
static int
prescan_extract(
	const unsigned char *value,
	size_t length)
{
	size_t position;
	size_t start;
	unsigned char quote;

	/* Looks for the word charset, and an equals sign after it. */
	position = 0;
	for (;;) {
		while (position + 7U <= length && !prescan_equals(value + position, 7U, "charset"))
			position++;
		if (position + 7U > length)
			return WB_ENCODING_NONE;
		position += 7U;
		while (position < length && prescan_is_space(value[position]))
			position++;
		if (position < length && value[position] == (unsigned char)'=')
			break;
	}

	/* Skips the white space after the equals sign. */
	position++;
	while (position < length && prescan_is_space(value[position]))
		position++;
	if (position >= length)
		return WB_ENCODING_NONE;

	/* A quoted label runs to the same quote, and must have the closing one. */
	if (value[position] == (unsigned char)'"' || value[position] == (unsigned char)'\'') {
		quote = value[position];
		position++;
		start = position;
		while (position < length && value[position] != quote)
			position++;
		if (position >= length)
			return WB_ENCODING_NONE;
		return wb_encoding_from_ascii(value + start, position - start);
	}

	/* An unquoted label runs to white space, a semicolon or the end. */
	start = position;
	while (position < length && !prescan_is_space(value[position]) && value[position] != (unsigned char)';')
		position++;
	return wb_encoding_from_ascii(value + start, position - start);
}

/* Takes one attribute of a meta element into what it has said so far. */
static void
prescan_meta_attribute(
	struct prescan_meta *meta,
	const unsigned char *bytes,
	const struct prescan_attribute *attribute)
{
	const unsigned char *name;
	const unsigned char *value;
	size_t value_length;
	int extracted;

	/* The ranges of the bytes. */
	name = bytes + attribute->name_start;
	value = bytes + attribute->value_start;
	value_length = attribute->value_length;

	/* http-equiv: the pragma is Content-Type. */
	if (prescan_equals(name, attribute->name_length, "http-equiv")) {
		if (meta->seen_http_equiv)
			return;
		meta->seen_http_equiv = 1;
		if (prescan_equals(value, value_length, "content-type"))
			meta->got_pragma = 1;
		return;
	}

	/* content: the label may be in it, if no charset was found yet. */
	if (prescan_equals(name, attribute->name_length, "content")) {
		if (meta->seen_content)
			return;
		meta->seen_content = 1;
		if (meta->charset_assigned)
			return;
		extracted = prescan_extract(value, value_length);
		if (extracted != WB_ENCODING_NONE) {
			meta->charset = extracted;
			meta->charset_assigned = 1;
			meta->need_pragma = 1;
		}
		return;
	}

	/* charset: the label, which needs no pragma. */
	if (prescan_equals(name, attribute->name_length, "charset")) {
		if (meta->seen_charset)
			return;
		meta->seen_charset = 1;
		meta->charset = wb_encoding_from_ascii(value, value_length);
		meta->charset_assigned = 1;
		meta->need_pragma = 0;
	}
}

/*
 * Reads the attributes of a meta element, from just after "<meta".
 *
 * Returns 1 with the encoding it names, 0 when it names none (the cursor is
 * at the '>' that ends the tag), or -1 when the bytes end first.
 */
static int
prescan_meta(
	struct prescan_cursor *cursor,
	int *encoding)
{
	struct prescan_meta meta;
	struct prescan_attribute attribute;
	int result;

	/* Nothing is known yet. */
	meta.seen_http_equiv = 0;
	meta.seen_content = 0;
	meta.seen_charset = 0;
	meta.got_pragma = 0;
	meta.need_pragma = -1;
	meta.charset_assigned = 0;
	meta.charset = WB_ENCODING_NONE;

	/* Reads each attribute. */
	for (;;) {
		result = prescan_attribute_get(cursor, &attribute);
		if (result < 0)
			return -1;
		if (result == 0)
			break;
		prescan_meta_attribute(&meta, cursor->bytes, &attribute);
	}

	/* A charset needs the pragma when it came from content. */
	if (meta.need_pragma < 0)
		return 0;
	if (meta.need_pragma > 0 && !meta.got_pragma)
		return 0;
	if (meta.charset == WB_ENCODING_NONE)
		return 0;

	/* The bytes are not UTF-16, whatever the meta says; x-user-defined is read as windows-1252. */
	*encoding = meta.charset;
	if (*encoding == WB_ENCODING_UTF_16BE || *encoding == WB_ENCODING_UTF_16LE)
		*encoding = WB_ENCODING_UTF_8;
	if (*encoding == WB_ENCODING_X_USER_DEFINED)
		*encoding = WB_ENCODING_WINDOWS_1252;
	return 1;
}
