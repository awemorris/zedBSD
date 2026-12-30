/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of the XML a WebDAV server answers with (xml.h).
 *
 * The whole text is checked first: it must be UTF-8 and hold only characters
 * XML allows.  It is then walked once without recursion; the elements that are
 * open stand on a stack of CS_XML_DEPTH entries.  Every name, value and text
 * the document keeps is copied into one buffer of words, and elements refer to
 * it by offset.  Names are compared by the URI of their name space, never by
 * the prefix the server chose.
 */

#include "userland/desktop/calendarsync/xml.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The name space the prefix "xml" is bound to, without any declaration. */
#define XML_SPACE_URI	"http://www.w3.org/XML/1998/namespace"

/* The name spaces that can be in scope at one time: every attribute of every open element. */
#define XML_BINDINGS	(CS_XML_DEPTH * CS_XML_ATTRIBUTES)

/*
 * A growing run of bytes.
 *
 * The bytes past length are not defined; room is what is allocated.
 */
struct xml_buffer {
	char *bytes;
	size_t length;
	size_t room;
};

/*
 * One element of a document.  Its name, name space and text are offsets into
 * the words; the other elements it refers to are numbers, and 0 means none
 * (the document is never a child or a sibling).
 */
struct xml_element {
	size_t name;
	size_t space;
	size_t text;
	size_t parent;
	size_t first;
	size_t last;
	size_t next;
	size_t attribute;
	size_t attributes;
};

/* One attribute of no name space, as offsets into the words. */
struct xml_attribute {
	size_t name;
	size_t value;
};

/* A document that was read: its elements, their attributes and the words. */
struct cs_xml {
	struct xml_element *elements;
	size_t count;
	size_t room;
	struct xml_attribute *attributes;
	size_t attribute_count;
	size_t attribute_room;
	struct xml_buffer words;
};

/* A prefix in scope and the URI it stands for.  An empty prefix is the default name space. */
struct xml_binding {
	const char *prefix;
	size_t prefix_length;
	size_t uri;
};

/* An element whose end tag has not been read yet. */
struct xml_open {
	const char *name;
	size_t name_length;
	size_t element;
	size_t bindings;
};

/* One attribute of the start tag being read, before the prefixes are resolved. */
struct xml_pending {
	const char *prefix;
	size_t prefix_length;
	const char *local;
	size_t local_length;
	size_t value;
	size_t space;
	int declaration;
};

/*
 * The state of one reading: where it is, what is open and the text gathered
 * for each open level.  The buffers of text are used again by each element of
 * the same depth.
 */
struct xml_reader {
	struct cs_xml *xml;
	const char *at;
	const char *end;
	size_t depth;
	size_t roots;
	struct xml_open open[CS_XML_DEPTH];
	struct xml_buffer text[CS_XML_DEPTH];
	struct xml_binding bindings[XML_BINDINGS];
	size_t binding_count;
	struct xml_pending pending[CS_XML_ATTRIBUTES];
	size_t pending_count;
	size_t xml_space_uri;
};

static int xml_check(const char *bytes, size_t length);
static size_t xml_utf8(const unsigned char *bytes, size_t length, uint32_t *code);
static int xml_character(uint32_t code);
static int xml_declaration(struct xml_reader *reader);
static int xml_step(struct xml_reader *reader);
static int xml_comment(struct xml_reader *reader);
static int xml_cdata(struct xml_reader *reader);
static int xml_text(struct xml_reader *reader);
static int xml_end_tag(struct xml_reader *reader);
static int xml_start_tag(struct xml_reader *reader);
static int xml_attribute(struct xml_reader *reader);
static int xml_value(struct xml_reader *reader, size_t *offset);
static int xml_reference(struct xml_reader *reader, struct xml_buffer *buffer);
static int xml_named(const char *name, size_t length, uint32_t *code);
static int xml_number(const char *digits, size_t length, uint32_t base, uint32_t *code);
static int xml_name(struct xml_reader *reader, const char **name, size_t *length);
static int xml_split(const char *name, size_t length, const char **prefix, size_t *prefix_length, const char **local, size_t *local_length);
static int xml_resolve(struct xml_reader *reader, const char *prefix, size_t length, int element_name, size_t *space);
static int xml_declare(struct xml_reader *reader);
static int xml_open(struct xml_reader *reader, const char *name, size_t length);
static int xml_keep_attributes(struct xml_reader *reader, size_t element);
static int xml_close(struct xml_reader *reader);
static int xml_new_element(struct xml_reader *reader, size_t *number);
static int xml_keep(struct cs_xml *xml, const char *bytes, size_t length, size_t *offset);
static int xml_add(struct xml_buffer *buffer, const char *bytes, size_t length);
static int xml_add_code(struct xml_buffer *buffer, uint32_t code);
static int xml_add_lines(struct xml_buffer *buffer, const char *bytes, size_t length);
static int xml_reserve(struct xml_buffer *buffer, size_t more);
static void xml_space(struct xml_reader *reader);
static int xml_is_space(char byte);
static int xml_name_start(unsigned char byte);
static int xml_name_byte(unsigned char byte);
static int xml_starts(const struct xml_reader *reader, const char *mark);
static int xml_equals(const char *bytes, size_t length, const char *word);

/*
 * Reads a whole XML document into numbered elements.
 *
 * On failure *xml is NULL.  EINVAL tells that the text is not well formed,
 * declares a document type or is not UTF-8; EMSGSIZE that a limit is passed.
 */
int
cs_xml_read(
	const void *bytes,
	size_t length,
	struct cs_xml **xml)
{
	struct xml_reader *reader;
	struct cs_xml *document;
	size_t root;
	size_t empty;
	size_t i;
	int marked;
	int error;

	/* Refuses missing arguments. */
	if (xml == NULL)
		return EINVAL;
	*xml = NULL;
	if (bytes == NULL)
		return EINVAL;

	/* Refuses a document over the limit before anything is walked. */
	if (length > CS_XML_MAX)
		return EMSGSIZE;

	/* Refuses bytes that are not the characters of XML. */
	error = xml_check(bytes, length);
	if (error != 0)
		return error;

	/* Allocates the document that is handed to the caller. */
	document = calloc(1U, sizeof(*document));
	if (document == NULL)
		return ENOMEM;

	/* Allocates the state of the walk, too large for the stack. */
	reader = calloc(1U, sizeof(*reader));
	if (reader == NULL) {
		cs_xml_free(document);
		return ENOMEM;
	}

	/* Prepares the walk: the empty word is at offset 0, the document is element 0. */
	reader->xml = document;
	reader->at = bytes;
	reader->end = (const char *)bytes + length;
	error = xml_keep(document, "", 0U, &empty);
	if (error == 0)
		error = xml_keep(document, XML_SPACE_URI, sizeof(XML_SPACE_URI) - 1U, &reader->xml_space_uri);
	if (error == 0)
		error = xml_new_element(reader, &root);

	/* Skips the byte order mark and reads the declaration of the document. */
	marked = 0;
	if (error == 0)
		marked = xml_starts(reader, "\xef\xbb\xbf");
	if (marked != 0)
		reader->at += 3;
	if (error == 0)
		error = xml_declaration(reader);

	/* Walks the document piece by piece. */
	while (error == 0 && reader->at < reader->end)
		error = xml_step(reader);

	/* A document has one root, and it is closed. */
	if (error == 0 && reader->depth != 0)
		error = EINVAL;
	if (error == 0 && reader->roots != 1)
		error = EINVAL;

	/* Releases the walk's own buffers. */
	for (i = 0; i < CS_XML_DEPTH; i++)
		free(reader->text[i].bytes);
	free(reader);

	/* A refused document leaves nothing behind. */
	if (error != 0) {
		cs_xml_free(document);
		return error;
	}

	/* Succeeded: the caller owns the document. */
	*xml = document;
	return 0;
}

/*
 * Frees a document; NULL is nothing.
 */
void
cs_xml_free(
	struct cs_xml *xml)
{
	/* Nothing was read. */
	if (xml == NULL)
		return;

	free(xml->elements);
	free(xml->attributes);
	free(xml->words.bytes);
	free(xml);
}

/*
 * Finds the next child of an element that has that name in that name space.
 *
 * after is the child found before, or 0 to start from the first one.  A NULL
 * name or a NULL space matches any.  Returns 0 when there is no more.
 */
size_t
cs_xml_next(
	const struct cs_xml *xml,
	size_t parent,
	const char *space,
	const char *name,
	size_t after)
{
	const struct xml_element *element;
	size_t number;
	int differs;

	/* Refuses numbers that are not of this document. */
	if (xml == NULL || parent >= xml->count || after >= xml->count)
		return 0;

	/* Starts at the first child, or behind the one found before. */
	if (after == 0) {
		number = xml->elements[parent].first;
	} else {
		if (xml->elements[after].parent != parent)
			return 0;
		number = xml->elements[after].next;
	}

	/* Walks the siblings until one has the name and the space. */
	for (; number != 0; number = element->next) {
		element = &xml->elements[number];
		if (name != NULL) {
			differs = strcmp(xml->words.bytes + element->name, name);
			if (differs != 0)
				continue;
		}
		if (space != NULL) {
			differs = strcmp(xml->words.bytes + element->space, space);
			if (differs != 0)
				continue;
		}

		/* Succeeded: this is the next one. */
		return number;
	}

	/* No child is left. */
	return 0;
}

/*
 * Tells an element's local name and the URI of its name space.
 *
 * Both are "" for the document and for a number that is not of this document;
 * an element of no name space has "".  space may be NULL.
 */
const char *
cs_xml_name(
	const struct cs_xml *xml,
	size_t element,
	const char **space)
{
	const struct xml_element *found;

	/* Answers nothing for a number that is not of this document. */
	if (xml == NULL || element >= xml->count) {
		if (space != NULL)
			*space = "";
		return "";
	}

	found = &xml->elements[element];
	if (space != NULL)
		*space = xml->words.bytes + found->space;

	/* Succeeded: the name without its prefix. */
	return xml->words.bytes + found->name;
}

/*
 * Tells the text right inside an element, its pieces joined.
 *
 * Text of an element's children is not part of it.  An element with children
 * whose own text is only white space has "".
 */
const char *
cs_xml_text(
	const struct cs_xml *xml,
	size_t element)
{
	/* Answers nothing for a number that is not of this document. */
	if (xml == NULL || element >= xml->count)
		return "";

	/* Succeeded: the text as it was joined. */
	return xml->words.bytes + xml->elements[element].text;
}

/*
 * Finds the value of an element's attribute of no name space; NULL when it has
 * none of that name.
 */
const char *
cs_xml_attribute(
	const struct cs_xml *xml,
	size_t element,
	const char *name)
{
	const struct xml_element *found;
	const struct xml_attribute *attribute;
	size_t i;
	int differs;

	/* Refuses missing arguments and numbers that are not of this document. */
	if (xml == NULL || name == NULL || element >= xml->count)
		return NULL;

	/* Looks at the element's own attributes. */
	found = &xml->elements[element];
	for (i = 0; i < found->attributes; i++) {
		attribute = &xml->attributes[found->attribute + i];
		differs = strcmp(xml->words.bytes + attribute->name, name);
		if (differs == 0)
			return xml->words.bytes + attribute->value;
	}

	/* The element has none of that name. */
	return NULL;
}

/*
 * Writes a text as it stands in XML, in an element or in an attribute between
 * double quotes.
 *
 * Line ends and tabs are written as references so that they read back as they
 * are.  *escaped is the caller's, NULL unless 0.
 */
int
cs_xml_escape(
	const char *text,
	char **escaped)
{
	struct xml_buffer buffer;
	const char *word;
	const char *at;
	size_t length;
	int error;

	/* Refuses missing arguments. */
	if (escaped == NULL)
		return EINVAL;
	*escaped = NULL;
	if (text == NULL)
		return EINVAL;

	/* Refuses text that no XML document may hold. */
	length = strlen(text);
	error = xml_check(text, length);
	if (error != 0)
		return error;

	/* Writes the text byte by byte; only ASCII needs another spelling. */
	memset(&buffer, 0, sizeof(buffer));
	error = xml_add(&buffer, "", 0U);
	for (at = text; error == 0 && *at != '\0'; at++) {
		word = NULL;
		if (*at == '&')
			word = "&amp;";
		else if (*at == '<')
			word = "&lt;";
		else if (*at == '>')
			word = "&gt;";
		else if (*at == '"')
			word = "&quot;";
		else if (*at == '\'')
			word = "&apos;";
		else if (*at == '\t')
			word = "&#9;";
		else if (*at == '\n')
			word = "&#10;";
		else if (*at == '\r')
			word = "&#13;";

		if (word != NULL) {
			length = strlen(word);
			error = xml_add(&buffer, word, length);
		} else {
			error = xml_add(&buffer, at, 1U);
		}
	}

	/* Ends the string. */
	if (error == 0)
		error = xml_add(&buffer, "", 1U);
	if (error != 0) {
		free(buffer.bytes);
		return error;
	}

	/* Succeeded: the caller owns the text. */
	*escaped = buffer.bytes;
	return 0;
}

/* Checks that the bytes are UTF-8 and only characters XML allows. */
static int
xml_check(
	const char *bytes,
	size_t length)
{
	const unsigned char *at;
	uint32_t code;
	size_t used;
	size_t i;
	int good;

	/* Walks the characters. */
	at = (const unsigned char *)bytes;
	for (i = 0; i < length; i += used) {
		used = xml_utf8(at + i, length - i, &code);
		if (used == 0)
			return EINVAL;
		good = xml_character(code);
		if (good == 0)
			return EINVAL;
	}

	/* Succeeded: every character may stand in XML. */
	return 0;
}

/* Reads one UTF-8 character; returns its length in bytes, 0 when it is bad. */
static size_t
xml_utf8(
	const unsigned char *bytes,
	size_t length,
	uint32_t *code)
{
	uint32_t value;
	uint32_t least;
	size_t count;
	size_t i;

	/* The first byte tells how many follow and the smallest value allowed. */
	if (bytes[0] < 0x80U) {
		*code = bytes[0];
		return 1;
	}
	if (bytes[0] >= 0xc2U && bytes[0] <= 0xdfU) {
		count = 2;
		value = bytes[0] & 0x1fU;
		least = 0x80U;
	} else if (bytes[0] >= 0xe0U && bytes[0] <= 0xefU) {
		count = 3;
		value = bytes[0] & 0x0fU;
		least = 0x800U;
	} else if (bytes[0] >= 0xf0U && bytes[0] <= 0xf4U) {
		count = 4;
		value = bytes[0] & 0x07U;
		least = 0x10000U;
	} else {
		return 0;
	}

	/* Refuses a character cut at the end. */
	if (count > length)
		return 0;

	/* Gathers the continuation bytes. */
	for (i = 1; i < count; i++) {
		if ((bytes[i] & 0xc0U) != 0x80U)
			return 0;
		value = (value << 6) | (bytes[i] & 0x3fU);
	}

	/* Refuses a longer spelling than needed, a surrogate and a value past the last one. */
	if (value < least || value > 0x10ffffU)
		return 0;
	if (value >= 0xd800U && value <= 0xdfffU)
		return 0;

	/* Succeeded: the character and its length. */
	*code = value;
	return count;
}

/* Tells whether XML allows the character. */
static int
xml_character(
	uint32_t code)
{
	/* Tab and line ends are the only controls. */
	if (code == 0x09U || code == 0x0aU || code == 0x0dU)
		return 1;
	if (code < 0x20U)
		return 0;

	/* Surrogates, the two noncharacters and values past the last one are not characters. */
	if (code >= 0xd800U && code <= 0xdfffU)
		return 0;
	if (code == 0xfffeU || code == 0xffffU)
		return 0;
	if (code > 0x10ffffU)
		return 0;

	/* Succeeded: it is allowed. */
	return 1;
}

/* Reads "<?xml ... ?>" at the start, when it is there; only UTF-8 is accepted. */
static int
xml_declaration(
	struct xml_reader *reader)
{
	const char *name;
	const char *value;
	size_t name_length;
	size_t value_length;
	char quote;
	int error;
	int is_start;
	int differs;

	/* The declaration is the word "xml" followed by white space. */
	is_start = xml_starts(reader, "<?xml");
	if (is_start == 0 || reader->end - reader->at < 6)
		return 0;
	is_start = xml_is_space(reader->at[5]);
	if (is_start == 0)
		return 0;
	reader->at += 5;

	/* Reads its pseudo attributes until the end mark. */
	for (;;) {
		xml_space(reader);
		is_start = xml_starts(reader, "?>");
		if (is_start != 0)
			break;

		/* One name, an equals sign and a quoted value. */
		error = xml_name(reader, &name, &name_length);
		if (error != 0)
			return error;
		xml_space(reader);
		if (reader->at >= reader->end || *reader->at != '=')
			return EINVAL;
		reader->at++;
		xml_space(reader);
		if (reader->at >= reader->end || (*reader->at != '"' && *reader->at != '\''))
			return EINVAL;
		quote = *reader->at;
		reader->at++;
		value = reader->at;
		while (reader->at < reader->end && *reader->at != quote)
			reader->at++;
		if (reader->at >= reader->end)
			return EINVAL;
		value_length = (size_t)(reader->at - value);
		reader->at++;

		/* The text was already read as UTF-8, so no other encoding may be named. */
		is_start = xml_equals(name, name_length, "encoding");
		if (is_start != 0) {
			differs = 1;
			if (value_length == 5U)
				differs = strncasecmp(value, "UTF-8", 5U);
			if (differs != 0)
				return EINVAL;
		}
	}

	/* Succeeded: the reading stands behind the declaration. */
	reader->at += 2;
	return 0;
}

/* Reads the next piece: a tag, a comment, a CDATA section or text. */
static int
xml_step(
	struct xml_reader *reader)
{
	int error;
	int matches;

	/* Text up to the next mark. */
	if (*reader->at != '<') {
		error = xml_text(reader);
		if (error != 0)
			return error;
		return 0;
	}

	/* A comment is skipped. */
	matches = xml_starts(reader, "<!--");
	if (matches != 0) {
		error = xml_comment(reader);
		if (error != 0)
			return error;
		return 0;
	}

	/* A CDATA section is text. */
	matches = xml_starts(reader, "<![CDATA[");
	if (matches != 0) {
		error = xml_cdata(reader);
		if (error != 0)
			return error;
		return 0;
	}

	/* Document types, entities and processing instructions are refused. */
	matches = xml_starts(reader, "<!");
	if (matches != 0)
		return EINVAL;
	matches = xml_starts(reader, "<?");
	if (matches != 0)
		return EINVAL;

	/* A start or end tag. */
	matches = xml_starts(reader, "</");
	if (matches != 0) {
		error = xml_end_tag(reader);
		if (error != 0)
			return error;
		return 0;
	}
	error = xml_start_tag(reader);
	if (error != 0)
		return error;

	/* Succeeded: the piece was read. */
	return 0;
}

/* Skips a comment; it must end. */
static int
xml_comment(
	struct xml_reader *reader)
{
	int matches;

	/* Walks to the end mark. */
	reader->at += 4;
	while (reader->at < reader->end) {
		matches = xml_starts(reader, "-->");
		if (matches != 0) {
			reader->at += 3;
			return 0;
		}
		reader->at++;
	}

	/* The comment never ends. */
	return EINVAL;
}

/* Adds the bytes of a CDATA section to the text of the open element. */
static int
xml_cdata(
	struct xml_reader *reader)
{
	const char *start;
	size_t length;
	int matches;
	int error;

	/* A section outside the root is no text. */
	if (reader->depth == 0)
		return EINVAL;

	/* Walks to the end mark. */
	reader->at += 9;
	start = reader->at;
	for (;;) {
		if (reader->at >= reader->end)
			return EINVAL;
		matches = xml_starts(reader, "]]>");
		if (matches != 0)
			break;
		reader->at++;
	}

	/* The bytes are the text as they are, except the line ends. */
	length = (size_t)(reader->at - start);
	reader->at += 3;
	error = xml_add_lines(&reader->text[reader->depth - 1], start, length);
	if (error != 0)
		return error;

	/* Succeeded: the section is in the text. */
	return 0;
}

/* Reads the text up to the next mark, resolving references. */
static int
xml_text(
	struct xml_reader *reader)
{
	struct xml_buffer *buffer;
	const char *start;
	int is_space;
	int error;

	/* Outside the root only white space may stand. */
	if (reader->depth == 0) {
		while (reader->at < reader->end && *reader->at != '<') {
			is_space = xml_is_space(*reader->at);
			if (is_space == 0)
				return EINVAL;
			reader->at++;
		}
		return 0;
	}

	/* Takes the runs between references whole. */
	buffer = &reader->text[reader->depth - 1];
	while (reader->at < reader->end && *reader->at != '<') {
		start = reader->at;
		while (reader->at < reader->end && *reader->at != '<' && *reader->at != '&')
			reader->at++;
		error = xml_add_lines(buffer, start, (size_t)(reader->at - start));
		if (error != 0)
			return error;

		/* A reference stands for one character. */
		if (reader->at < reader->end && *reader->at == '&') {
			error = xml_reference(reader, buffer);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the text is in the buffer of the open element. */
	return 0;
}

/* Reads "</name>" and closes the element it names. */
static int
xml_end_tag(
	struct xml_reader *reader)
{
	const struct xml_open *open;
	const char *name;
	size_t length;
	int differs;
	int error;

	/* Reads the name. */
	reader->at += 2;
	error = xml_name(reader, &name, &length);
	if (error != 0)
		return error;
	xml_space(reader);
	if (reader->at >= reader->end || *reader->at != '>')
		return EINVAL;
	reader->at++;

	/* The name must be, byte for byte, the one of the open element. */
	if (reader->depth == 0)
		return EINVAL;
	open = &reader->open[reader->depth - 1];
	if (open->name_length != length)
		return EINVAL;
	differs = memcmp(open->name, name, length);
	if (differs != 0)
		return EINVAL;

	error = xml_close(reader);
	if (error != 0)
		return error;

	/* Succeeded: the element is closed. */
	return 0;
}

/* Reads a start tag with its attributes and opens the element. */
static int
xml_start_tag(
	struct xml_reader *reader)
{
	const char *name;
	size_t length;
	const char *before;
	int empty;
	int error;

	/* Reads the element's name. */
	reader->at++;
	error = xml_name(reader, &name, &length);
	if (error != 0)
		return error;

	/* Reads the attributes until the tag ends; each needs white space before it. */
	reader->pending_count = 0;
	empty = 0;
	for (;;) {
		before = reader->at;
		xml_space(reader);
		if (reader->at >= reader->end)
			return EINVAL;
		if (*reader->at == '>') {
			reader->at++;
			break;
		}
		if (*reader->at == '/') {
			if (reader->end - reader->at < 2 || reader->at[1] != '>')
				return EINVAL;
			reader->at += 2;
			empty = 1;
			break;
		}
		if (reader->at == before)
			return EINVAL;
		error = xml_attribute(reader);
		if (error != 0)
			return error;
	}

	/* The element joins the tree; "<a/>" is closed at once. */
	error = xml_open(reader, name, length);
	if (error != 0)
		return error;
	if (empty != 0) {
		error = xml_close(reader);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tag was read. */
	return 0;
}

/* Reads one attribute of a start tag into the pending ones. */
static int
xml_attribute(
	struct xml_reader *reader)
{
	struct xml_pending *pending;
	const char *name;
	size_t length;
	int error;

	/* One element may have only so many. */
	if (reader->pending_count >= CS_XML_ATTRIBUTES)
		return EMSGSIZE;
	pending = &reader->pending[reader->pending_count];
	memset(pending, 0, sizeof(*pending));

	/* The name, an equals sign and the value. */
	error = xml_name(reader, &name, &length);
	if (error != 0)
		return error;
	error = xml_split(name, length, &pending->prefix, &pending->prefix_length, &pending->local, &pending->local_length);
	if (error != 0)
		return error;
	xml_space(reader);
	if (reader->at >= reader->end || *reader->at != '=')
		return EINVAL;
	reader->at++;
	xml_space(reader);
	error = xml_value(reader, &pending->value);
	if (error != 0)
		return error;

	/* "xmlns" and "xmlns:p" declare name spaces and are not attributes. */
	if (pending->prefix_length == 0U) {
		pending->declaration = xml_equals(pending->local, pending->local_length, "xmlns");
	} else {
		pending->declaration = xml_equals(pending->prefix, pending->prefix_length, "xmlns");
	}

	/* Succeeded: the attribute waits for the end of the tag. */
	reader->pending_count++;
	return 0;
}

/* Reads a quoted attribute value into the words; literal line ends and tabs are spaces. */
static int
xml_value(
	struct xml_reader *reader,
	size_t *offset)
{
	struct xml_buffer *words;
	char quote;
	char byte;
	int error;

	/* The value stands between quotes of one kind. */
	if (reader->at >= reader->end || (*reader->at != '"' && *reader->at != '\''))
		return EINVAL;
	quote = *reader->at;
	reader->at++;

	/* Copies the value byte by byte to the end of the words. */
	words = &reader->xml->words;
	*offset = words->length;
	for (;;) {
		if (reader->at >= reader->end || *reader->at == '<')
			return EINVAL;
		byte = *reader->at;
		if (byte == quote)
			break;
		if (byte == '&') {
			error = xml_reference(reader, words);
			if (error != 0)
				return error;
			continue;
		}

		/* CR LF is one line end, so one space. */
		if (byte == '\r' && reader->end - reader->at > 1 && reader->at[1] == '\n')
			reader->at++;
		if (byte == '\r' || byte == '\n' || byte == '\t')
			byte = ' ';
		error = xml_add(words, &byte, 1U);
		if (error != 0)
			return error;
		reader->at++;
	}
	reader->at++;

	/* Ends the word. */
	error = xml_add(words, "", 1U);
	if (error != 0)
		return error;

	/* Succeeded: the value is at *offset. */
	return 0;
}

/* Reads "&...;" and adds the character it stands for. */
static int
xml_reference(
	struct xml_reader *reader,
	struct xml_buffer *buffer)
{
	const char *name;
	size_t length;
	uint32_t code;
	int error;

	/* Takes the word between "&" and ";"; no real one is long. */
	reader->at++;
	name = reader->at;
	while (reader->at < reader->end && *reader->at != ';' && reader->at - name < 16)
		reader->at++;
	if (reader->at >= reader->end || *reader->at != ';')
		return EINVAL;
	length = (size_t)(reader->at - name);
	reader->at++;

	/* A number names a character directly. */
	if (length > 0U && name[0] == '#') {
		if (length > 1U && name[1] == 'x')
			error = xml_number(name + 2, length - 2U, 16U, &code);
		else
			error = xml_number(name + 1, length - 1U, 10U, &code);
		if (error != 0)
			return error;
	} else {
		error = xml_named(name, length, &code);
		if (error != 0)
			return error;
	}

	error = xml_add_code(buffer, code);
	if (error != 0)
		return error;

	/* Succeeded: the character is added. */
	return 0;
}

/* Gives the character of one of the five names XML has of its own. */
static int
xml_named(
	const char *name,
	size_t length,
	uint32_t *code)
{
	static const struct {
		const char *name;
		char byte;
	} names[] = {
		{ "lt", '<' },
		{ "gt", '>' },
		{ "amp", '&' },
		{ "quot", '"' },
		{ "apos", '\'' },
	};
	size_t i;
	int matches;

	/* Looks the word up among the five. */
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		matches = xml_equals(name, length, names[i].name);
		if (matches != 0) {
			*code = (unsigned char)names[i].byte;
			return 0;
		}
	}

	/* Any other name is declared by the text, which is not allowed. */
	return EINVAL;
}

/* Reads the digits of a character reference; refuses a value XML does not allow. */
static int
xml_number(
	const char *digits,
	size_t length,
	uint32_t base,
	uint32_t *code)
{
	uint32_t value;
	uint32_t digit;
	size_t i;
	int good;

	/* A reference with no digits is none. */
	if (length == 0U)
		return EINVAL;

	/* Adds up the digits, stopping as soon as the value is past every character. */
	value = 0;
	for (i = 0; i < length; i++) {
		if (digits[i] >= '0' && digits[i] <= '9')
			digit = (uint32_t)(digits[i] - '0');
		else if (digits[i] >= 'a' && digits[i] <= 'f')
			digit = (uint32_t)(digits[i] - 'a') + 10U;
		else if (digits[i] >= 'A' && digits[i] <= 'F')
			digit = (uint32_t)(digits[i] - 'A') + 10U;
		else
			return EINVAL;
		if (digit >= base)
			return EINVAL;
		value = value * base + digit;
		if (value > 0x10ffffU)
			return EINVAL;
	}

	/* Zero, a surrogate and a control are refused. */
	good = xml_character(value);
	if (good == 0)
		return EINVAL;

	/* Succeeded: the character. */
	*code = value;
	return 0;
}

/* Reads a name; the reading stands behind it. */
static int
xml_name(
	struct xml_reader *reader,
	const char **name,
	size_t *length)
{
	int good;

	/* The first byte may not be a digit, a point or a dash. */
	if (reader->at >= reader->end)
		return EINVAL;
	good = xml_name_start((unsigned char)*reader->at);
	if (good == 0)
		return EINVAL;

	/* Takes the bytes of the name. */
	*name = reader->at;
	while (reader->at < reader->end) {
		good = xml_name_byte((unsigned char)*reader->at);
		if (good == 0)
			break;
		reader->at++;
	}

	/* Succeeded: the name and its length. */
	*length = (size_t)(reader->at - *name);
	return 0;
}

/* Splits "prefix:local"; at most one colon, and neither part empty. */
static int
xml_split(
	const char *name,
	size_t length,
	const char **prefix,
	size_t *prefix_length,
	const char **local,
	size_t *local_length)
{
	const char *colon;
	const char *again;
	size_t rest;
	int good;

	/* A name without a colon has no prefix. */
	colon = memchr(name, ':', length);
	if (colon == NULL) {
		*prefix = name;
		*prefix_length = 0;
		*local = name;
		*local_length = length;
		return 0;
	}

	/* Refuses an empty part, a second colon and a local part that is no name. */
	*prefix = name;
	*prefix_length = (size_t)(colon - name);
	*local = colon + 1;
	rest = length - *prefix_length - 1U;
	*local_length = rest;
	if (*prefix_length == 0U || rest == 0U)
		return EINVAL;
	again = memchr(*local, ':', rest);
	if (again != NULL)
		return EINVAL;
	good = xml_name_start((unsigned char)**local);
	if (good == 0)
		return EINVAL;

	/* Succeeded: both parts. */
	return 0;
}

/*
 * Finds the URI a prefix stands for.  An element without a prefix takes the
 * default name space; an attribute without one has none.
 */
static int
xml_resolve(
	struct xml_reader *reader,
	const char *prefix,
	size_t length,
	int element_name,
	size_t *space)
{
	const struct xml_binding *binding;
	size_t i;
	int matches;
	int differs;

	/* An attribute without a prefix is in no name space. */
	*space = 0;
	if (length == 0U && element_name == 0)
		return 0;

	/* "xml" is bound without a declaration. */
	matches = xml_equals(prefix, length, "xml");
	if (matches != 0) {
		*space = reader->xml_space_uri;
		return 0;
	}

	/* The innermost declaration of the prefix is in force. */
	for (i = reader->binding_count; i > 0; i--) {
		binding = &reader->bindings[i - 1];
		if (binding->prefix_length != length)
			continue;
		differs = memcmp(binding->prefix, prefix, length);
		if (differs != 0)
			continue;
		*space = binding->uri;
		return 0;
	}

	/* No default name space is no name space; an unknown prefix is an error. */
	if (length == 0U)
		return 0;
	return EINVAL;
}

/* Puts the declarations of the tag being read into force. */
static int
xml_declare(
	struct xml_reader *reader)
{
	const struct xml_pending *pending;
	struct xml_binding *binding;
	const char *uri;
	const char *prefix;
	size_t prefix_length;
	size_t mark;
	size_t i;
	size_t k;
	int matches;
	int differs;

	/* Walks the declarations among the pending attributes. */
	mark = reader->binding_count;
	for (i = 0; i < reader->pending_count; i++) {
		pending = &reader->pending[i];
		if (pending->declaration == 0)
			continue;

		/* "xmlns" names the default space, "xmlns:p" the prefix p. */
		prefix = pending->local;
		prefix_length = pending->local_length;
		if (pending->prefix_length == 0U)
			prefix_length = 0;
		uri = reader->xml->words.bytes + pending->value;

		/* A prefix cannot be taken away, "xmlns" cannot be declared, and "xml" keeps its space. */
		if (prefix_length != 0U && *uri == '\0')
			return EINVAL;
		matches = xml_equals(prefix, prefix_length, "xmlns");
		if (matches != 0 && prefix_length != 0U)
			return EINVAL;
		matches = xml_equals(prefix, prefix_length, "xml");
		if (matches != 0) {
			differs = strcmp(uri, XML_SPACE_URI);
			if (differs != 0)
				return EINVAL;
		}

		/* One element may not declare the same prefix twice. */
		for (k = mark; k < reader->binding_count; k++) {
			binding = &reader->bindings[k];
			if (binding->prefix_length != prefix_length)
				continue;
			differs = memcmp(binding->prefix, prefix, prefix_length);
			if (differs == 0)
				return EINVAL;
		}

		/* The stack is large enough for every attribute of every open element. */
		binding = &reader->bindings[reader->binding_count];
		binding->prefix = prefix;
		binding->prefix_length = prefix_length;
		binding->uri = pending->value;
		reader->binding_count++;
	}

	/* Succeeded: the declarations hold until the element ends. */
	return 0;
}

/* Adds the element of a start tag to the tree and opens it. */
static int
xml_open(
	struct xml_reader *reader,
	const char *name,
	size_t length)
{
	struct xml_element *element;
	struct xml_element *parent;
	struct xml_open *open;
	const char *prefix;
	const char *local;
	size_t prefix_length;
	size_t local_length;
	size_t parent_number;
	size_t number;
	size_t space;
	size_t name_offset;
	size_t mark;
	int matches;
	int error;

	/* Refuses a second root and a tree deeper than the limit. */
	if (reader->depth == 0 && reader->roots != 0)
		return EINVAL;
	if (reader->depth >= CS_XML_DEPTH)
		return EMSGSIZE;

	/* The element's own declarations hold for its own name too. */
	mark = reader->binding_count;
	error = xml_declare(reader);
	if (error != 0)
		return error;
	error = xml_split(name, length, &prefix, &prefix_length, &local, &local_length);
	if (error != 0)
		return error;
	matches = xml_equals(prefix, prefix_length, "xmlns");
	if (matches != 0 && prefix_length != 0U)
		return EINVAL;
	error = xml_resolve(reader, prefix, prefix_length, 1, &space);
	if (error != 0)
		return error;
	error = xml_keep(reader->xml, local, local_length, &name_offset);
	if (error != 0)
		return error;

	/* A new element of the document, behind its earlier siblings. */
	error = xml_new_element(reader, &number);
	if (error != 0)
		return error;
	parent_number = 0;
	if (reader->depth != 0)
		parent_number = reader->open[reader->depth - 1].element;
	element = &reader->xml->elements[number];
	element->name = name_offset;
	element->space = space;
	element->parent = parent_number;
	parent = &reader->xml->elements[parent_number];
	if (parent->last == 0)
		parent->first = number;
	else
		reader->xml->elements[parent->last].next = number;
	parent->last = number;
	if (reader->depth == 0)
		reader->roots++;

	/* Keeps the attributes, then opens the element for its content. */
	error = xml_keep_attributes(reader, number);
	if (error != 0)
		return error;
	open = &reader->open[reader->depth];
	open->name = name;
	open->name_length = length;
	open->element = number;
	open->bindings = mark;
	reader->text[reader->depth].length = 0;
	reader->depth++;

	/* Succeeded: the element is open. */
	return 0;
}

/* Keeps the element's attributes of no name space; two of the same name are refused. */
static int
xml_keep_attributes(
	struct xml_reader *reader,
	size_t element)
{
	struct xml_pending *pending;
	struct xml_pending *earlier;
	struct cs_xml *xml;
	struct xml_attribute *grown;
	size_t room;
	size_t name;
	size_t i;
	size_t k;
	int differs;
	int error;

	/* Resolves each prefix, then refuses the same name in the same space twice. */
	xml = reader->xml;
	xml->elements[element].attribute = xml->attribute_count;
	for (i = 0; i < reader->pending_count; i++) {
		pending = &reader->pending[i];
		if (pending->declaration != 0)
			continue;
		error = xml_resolve(reader, pending->prefix, pending->prefix_length, 0, &pending->space);
		if (error != 0)
			return error;

		for (k = 0; k < i; k++) {
			earlier = &reader->pending[k];
			if (earlier->declaration != 0 || earlier->local_length != pending->local_length)
				continue;
			differs = memcmp(earlier->local, pending->local, pending->local_length);
			if (differs != 0)
				continue;
			differs = strcmp(xml->words.bytes + earlier->space, xml->words.bytes + pending->space);
			if (differs == 0)
				return EINVAL;
		}

		/* Only those without a prefix can be asked for. */
		if (pending->prefix_length != 0U)
			continue;
		error = xml_keep(xml, pending->local, pending->local_length, &name);
		if (error != 0)
			return error;

		/* Grows the list of attributes by doubling. */
		if (xml->attribute_count >= xml->attribute_room) {
			room = xml->attribute_room * 2U + 16U;
			grown = realloc(xml->attributes, room * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			xml->attributes = grown;
			xml->attribute_room = room;
		}
		xml->attributes[xml->attribute_count].name = name;
		xml->attributes[xml->attribute_count].value = pending->value;
		xml->attribute_count++;
		xml->elements[element].attributes++;
	}

	/* Succeeded: the attributes are of the element. */
	return 0;
}

/* Ends the open element: its text is joined and its declarations go. */
static int
xml_close(
	struct xml_reader *reader)
{
	const struct xml_open *open;
	const struct xml_buffer *buffer;
	struct xml_element *element;
	size_t offset;
	size_t i;
	int is_space;
	int keep;
	int error;

	/* The element that ends is the innermost one. */
	open = &reader->open[reader->depth - 1];
	buffer = &reader->text[reader->depth - 1];
	element = &reader->xml->elements[open->element];

	/* White space between the children of an element is layout, not text. */
	keep = 1;
	if (element->first != 0) {
		keep = 0;
		for (i = 0; i < buffer->length; i++) {
			is_space = xml_is_space(buffer->bytes[i]);
			if (is_space == 0) {
				keep = 1;
				break;
			}
		}
	}

	/* The joined text goes into the words; none is the empty word. */
	if (keep != 0 && buffer->length != 0U) {
		error = xml_keep(reader->xml, buffer->bytes, buffer->length, &offset);
		if (error != 0)
			return error;
		element = &reader->xml->elements[open->element];
		element->text = offset;
	}

	reader->binding_count = open->bindings;
	reader->depth--;

	/* Succeeded: the element is complete. */
	return 0;
}

/* Adds an empty element to the document; returns its number. */
static int
xml_new_element(
	struct xml_reader *reader,
	size_t *number)
{
	struct cs_xml *xml;
	struct xml_element *grown;
	size_t room;

	/* The document itself is element 0 and does not count against the limit. */
	xml = reader->xml;
	if (xml->count > CS_XML_ELEMENTS)
		return EMSGSIZE;

	/* Grows the list by doubling. */
	if (xml->count >= xml->room) {
		room = xml->room * 2U + 64U;
		grown = realloc(xml->elements, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		xml->elements = grown;
		xml->room = room;
	}

	*number = xml->count;
	memset(&xml->elements[xml->count], 0, sizeof(xml->elements[0]));
	xml->count++;

	/* Succeeded: the element has no name yet. */
	return 0;
}

/* Copies a word into the words and tells its offset. */
static int
xml_keep(
	struct cs_xml *xml,
	const char *bytes,
	size_t length,
	size_t *offset)
{
	int error;

	/* The word and its end. */
	*offset = xml->words.length;
	error = xml_add(&xml->words, bytes, length);
	if (error != 0)
		return error;
	error = xml_add(&xml->words, "", 1U);
	if (error != 0)
		return error;

	/* Succeeded: the word is at *offset. */
	return 0;
}

/* Adds bytes to a buffer. */
static int
xml_add(
	struct xml_buffer *buffer,
	const char *bytes,
	size_t length)
{
	int error;

	/* Makes the room first. */
	error = xml_reserve(buffer, length);
	if (error != 0)
		return error;
	if (length != 0U) {
		memcpy(buffer->bytes + buffer->length, bytes, length);
		buffer->length += length;
	}

	/* Succeeded: the bytes are added. */
	return 0;
}

/* Adds one character as UTF-8. */
static int
xml_add_code(
	struct xml_buffer *buffer,
	uint32_t code)
{
	char bytes[4];
	size_t length;
	int error;

	/* Spells the character in as few bytes as it needs. */
	if (code < 0x80U) {
		bytes[0] = (char)code;
		length = 1;
	} else if (code < 0x800U) {
		bytes[0] = (char)(0xc0U | (code >> 6));
		bytes[1] = (char)(0x80U | (code & 0x3fU));
		length = 2;
	} else if (code < 0x10000U) {
		bytes[0] = (char)(0xe0U | (code >> 12));
		bytes[1] = (char)(0x80U | ((code >> 6) & 0x3fU));
		bytes[2] = (char)(0x80U | (code & 0x3fU));
		length = 3;
	} else {
		bytes[0] = (char)(0xf0U | (code >> 18));
		bytes[1] = (char)(0x80U | ((code >> 12) & 0x3fU));
		bytes[2] = (char)(0x80U | ((code >> 6) & 0x3fU));
		bytes[3] = (char)(0x80U | (code & 0x3fU));
		length = 4;
	}

	error = xml_add(buffer, bytes, length);
	if (error != 0)
		return error;

	/* Succeeded: the character is added. */
	return 0;
}

/* Adds bytes of the document with every CR LF and CR turned into LF. */
static int
xml_add_lines(
	struct xml_buffer *buffer,
	const char *bytes,
	size_t length)
{
	const char *at;
	const char *end;
	const char *found;
	int error;

	/* Copies the runs between the carriage returns whole. */
	at = bytes;
	end = bytes + length;
	while (at < end) {
		found = memchr(at, '\r', (size_t)(end - at));
		if (found == NULL) {
			error = xml_add(buffer, at, (size_t)(end - at));
			if (error != 0)
				return error;
			break;
		}
		error = xml_add(buffer, at, (size_t)(found - at));
		if (error != 0)
			return error;
		error = xml_add(buffer, "\n", 1U);
		if (error != 0)
			return error;
		at = found + 1;
		if (at < end && *at == '\n')
			at++;
	}

	/* Succeeded: the text is added. */
	return 0;
}

/* Makes room for that many more bytes. */
static int
xml_reserve(
	struct xml_buffer *buffer,
	size_t more)
{
	char *grown;
	size_t room;
	size_t need;

	/* Enough room is there already. */
	if (more > SIZE_MAX - buffer->length)
		return ENOMEM;
	need = buffer->length + more;
	if (need <= buffer->room && buffer->bytes != NULL)
		return 0;

	/* Doubles the room until the bytes fit. */
	room = buffer->room;
	if (room < 64U)
		room = 64U;
	while (room < need) {
		if (room > SIZE_MAX / 2U)
			return ENOMEM;
		room *= 2U;
	}
	grown = realloc(buffer->bytes, room);
	if (grown == NULL)
		return ENOMEM;
	buffer->bytes = grown;
	buffer->room = room;

	/* Succeeded: the bytes fit. */
	return 0;
}

/* Skips white space. */
static void
xml_space(
	struct xml_reader *reader)
{
	int is_space;

	/* Passes the white space. */
	while (reader->at < reader->end) {
		is_space = xml_is_space(*reader->at);
		if (is_space == 0)
			return;
		reader->at++;
	}
}

/* Tells whether the byte is white space of XML. */
static int
xml_is_space(
	char byte)
{
	/* The four of XML. */
	if (byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r')
		return 1;

	/* Any other byte is not. */
	return 0;
}

/* Tells whether a name may start with the byte. */
static int
xml_name_start(
	unsigned char byte)
{
	/* A letter, an underscore, a colon or any byte of a character past ASCII. */
	if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z'))
		return 1;
	if (byte == '_' || byte == ':' || byte >= 0x80U)
		return 1;

	/* Digits, points and dashes may not start a name. */
	return 0;
}

/* Tells whether the byte may stand in a name. */
static int
xml_name_byte(
	unsigned char byte)
{
	int start;

	/* Everything a name starts with, then digits, points and dashes. */
	start = xml_name_start(byte);
	if (start != 0)
		return 1;
	if ((byte >= '0' && byte <= '9') || byte == '-' || byte == '.')
		return 1;

	/* Any other byte ends the name. */
	return 0;
}

/* Tells whether the reading stands at the mark. */
static int
xml_starts(
	const struct xml_reader *reader,
	const char *mark)
{
	size_t length;
	int differs;

	/* The mark must fit in what is left. */
	length = strlen(mark);
	if ((size_t)(reader->end - reader->at) < length)
		return 0;
	differs = memcmp(reader->at, mark, length);
	if (differs != 0)
		return 0;

	/* It stands there. */
	return 1;
}

/* Tells whether the bytes are exactly the word. */
static int
xml_equals(
	const char *bytes,
	size_t length,
	const char *word)
{
	size_t expected;
	int differs;

	/* The length first, then the bytes. */
	expected = strlen(word);
	if (length != expected)
		return 0;
	differs = memcmp(bytes, word, length);
	if (differs != 0)
		return 0;

	/* The word is the same. */
	return 1;
}
