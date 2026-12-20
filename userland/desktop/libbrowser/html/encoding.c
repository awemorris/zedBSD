/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HTML Standard's prescan of a byte stream for its encoding.
 *
 * The start of the document is read byte by byte for tags, skipping
 * comments; the attributes of each meta element are read to find a charset
 * or a Content-Type pragma that names the encoding.  Nothing is allocated:
 * a name and a value are ranges of the bytes read.
 */

#include "base/base.h"
#include "base/encoding.h"
#include "html/encoding.h"

#include <stddef.h>

/*
 * Where the prescan has got to.
 *
 * One cursor lives for the one call that reads the bytes; it never owns them.
 */
struct prescan_cursor {
	const unsigned char *bytes;	/* the document's bytes */
	size_t limit;			/* how many of them are read: at most HTML_ENCODING_PRESCAN_MAX */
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
	struct prescan_cursor cursor;
	struct prescan_attribute attribute;
	size_t search;
	size_t position;
	int encoding;
	int found;
	int result;

	/* Reads only the start of the bytes. */
	cursor.bytes = bytes;
	cursor.limit = length < HTML_ENCODING_PRESCAN_MAX ? length : HTML_ENCODING_PRESCAN_MAX;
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
