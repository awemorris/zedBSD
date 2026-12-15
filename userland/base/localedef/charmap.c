/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the character maps of the localedef command.
 *
 * A character map names the characters of a coded character set so that a
 * locale source can write <A> or <U00E9> instead of the bytes of the
 * character.  This file holds the table that translates such names to code
 * points, the reader of a map file (XBD 6.4), the portable character set
 * that is known without a file (XBD 6.1) and the writer of one code point
 * in a coded character set.
 */

#include "userland/base/localedef/localedef.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The longest symbolic name of a character map, not counting the brackets. */
#define CHARMAP_NAME_MAX	255U

/* The most bytes that one encoding of a character map may have. */
#define CHARMAP_ENCODING_MAX	8U

/* The longest line of a character map file, with its newline. */
#define CHARMAP_LINE_MAX	4096U

/* The part of a character map file that the reader is in. */
enum charmap_state {
	CHARMAP_STATE_HEADER,		/* before CHARMAP */
	CHARMAP_STATE_BODY,		/* between CHARMAP and END CHARMAP */
	CHARMAP_STATE_WIDTH,		/* between WIDTH and END WIDTH */
	CHARMAP_STATE_AFTER		/* after END CHARMAP */
};

/*
 * The place a reader of a character map file has reached.
 *
 * One instance lives for the reading of one file; it carries what the
 * messages need (the file and the line) and what the lines depend on (the
 * part of the file and the part to go back to after a WIDTH section).
 */
struct charmap_reader {
	struct charmap *map;
	const char *path;
	unsigned long line;
	enum charmap_state state;
	enum charmap_state width_return;
	int saw_charmap;
};

/* A symbolic name of the portable character set and its code point. */
struct builtin_symbol {
	const char *name;
	uint32_t codepoint;
};

/*
 * The portable character set (XBD 6.1) other than the letters.
 *
 * The letters <A> to <Z> and <a> to <z> are named by themselves and are
 * added by code.  Names that the standard gives as alternatives for one
 * character have an entry each.
 */
static const struct builtin_symbol builtin_symbols[] = {
    {"NUL", 0x00U},
    {"alert", 0x07U},
    {"backspace", 0x08U},
    {"tab", 0x09U},
    {"newline", 0x0aU},
    {"vertical-tab", 0x0bU},
    {"form-feed", 0x0cU},
    {"carriage-return", 0x0dU},
    {"space", 0x20U},
    {"exclamation-mark", 0x21U},
    {"quotation-mark", 0x22U},
    {"number-sign", 0x23U},
    {"dollar-sign", 0x24U},
    {"percent-sign", 0x25U},
    {"ampersand", 0x26U},
    {"apostrophe", 0x27U},
    {"left-parenthesis", 0x28U},
    {"right-parenthesis", 0x29U},
    {"asterisk", 0x2aU},
    {"plus-sign", 0x2bU},
    {"comma", 0x2cU},
    {"hyphen", 0x2dU},
    {"hyphen-minus", 0x2dU},
    {"period", 0x2eU},
    {"full-stop", 0x2eU},
    {"slash", 0x2fU},
    {"solidus", 0x2fU},
    {"zero", 0x30U},
    {"one", 0x31U},
    {"two", 0x32U},
    {"three", 0x33U},
    {"four", 0x34U},
    {"five", 0x35U},
    {"six", 0x36U},
    {"seven", 0x37U},
    {"eight", 0x38U},
    {"nine", 0x39U},
    {"colon", 0x3aU},
    {"semicolon", 0x3bU},
    {"less-than-sign", 0x3cU},
    {"equals-sign", 0x3dU},
    {"greater-than-sign", 0x3eU},
    {"question-mark", 0x3fU},
    {"commercial-at", 0x40U},
    {"left-square-bracket", 0x5bU},
    {"backslash", 0x5cU},
    {"reverse-solidus", 0x5cU},
    {"right-square-bracket", 0x5dU},
    {"circumflex", 0x5eU},
    {"circumflex-accent", 0x5eU},
    {"underscore", 0x5fU},
    {"low-line", 0x5fU},
    {"grave-accent", 0x60U},
    {"left-brace", 0x7bU},
    {"left-curly-bracket", 0x7bU},
    {"vertical-line", 0x7cU},
    {"right-brace", 0x7dU},
    {"right-curly-bracket", 0x7dU},
    {"tilde", 0x7eU},
};

/* The coded character sets and the names that select them. */
struct codeset_name {
	const char *name;
	enum charmap_codeset codeset;
};

/*
 * The names that select a coded character set.
 *
 * They are compared without regard to case, so one entry covers UTF-8,
 * utf-8 and the like.
 */
static const struct codeset_name codeset_names[] = {
    {"UTF-8", CHARMAP_CODESET_UTF8},
    {"UTF8", CHARMAP_CODESET_UTF8},
    {"US-ASCII", CHARMAP_CODESET_ASCII},
    {"ASCII", CHARMAP_CODESET_ASCII},
    {"ANSI_X3.4-1968", CHARMAP_CODESET_ASCII},
};

/* The forward declarations of the file-local functions. */
static int symbol_add(struct charmap *map, const char *name, size_t length, uint32_t codepoint, unsigned long line);
static int symbol_compare(const void *left, const void *right);
static int name_equal(const char *left, const char *right);
static int hex_digit(int character);
static int decode_bytes(enum charmap_codeset codeset, const unsigned char *bytes, size_t length, uint32_t *codepoint);
static void reader_error(const struct charmap_reader *reader, const char *message);
static char *skip_space(char *text);
static char *trim_end(char *text);
static int parse_name(const struct charmap_reader *reader, char *text, char *name, size_t *length, char **end);
static int parse_number(const char *text, unsigned long *value);
static enum charmap_status parse_header_line(struct charmap_reader *reader, char *text);
static enum charmap_status parse_keyword_line(struct charmap_reader *reader, char *text);
static enum charmap_status parse_symbol_line(struct charmap_reader *reader, char *text);
static int parse_encoding(const struct charmap_reader *reader, char *text, unsigned char *bytes, size_t *length, char **end);
static enum charmap_status define_range(struct charmap_reader *reader, const char *first, size_t first_length, const char *last, size_t last_length, const unsigned char *bytes, size_t byte_count);
static int split_number(const char *name, size_t length, size_t *prefix_length, unsigned long *value, size_t *digits);
static enum charmap_status finish(struct charmap *map, const char *path);
static enum charmap_status read_lines(struct charmap_reader *reader, FILE *stream);

/*
 * Prepares an empty character map with the default escape and comment characters.
 */
void
charmap_init(
	struct charmap *map)
{
	/* Starts from nothing: no symbols and no coded character set yet. */
	memset(map, 0, sizeof(*map));
	map->codeset = CHARMAP_CODESET_ASCII;
	map->escape_char = '\\';
	map->comment_char = '#';
}

/*
 * Releases the symbols of a character map.
 */
void
charmap_free(
	struct charmap *map)
{
	size_t index;

	/* Frees each name, then the table itself. */
	for (index = 0; index < map->count; index++)
		free(map->symbols[index].name);
	free(map->symbols);
	map->symbols = NULL;
	map->count = 0;
	map->capacity = 0;
}

/*
 * Finds the coded character set that a name selects.
 *
 * Returns 0 and sets the set, or -1 when the name is not one that the
 * command can write.
 */
int
charmap_codeset_find(
	const char *name,
	enum charmap_codeset *codeset)
{
	size_t index;

	/* Compares the name with each name that selects a set. */
	for (index = 0; index < sizeof(codeset_names) / sizeof(codeset_names[0]); index++) {
		/* Takes the set of the first name that matches. */
		if (name_equal(name, codeset_names[index].name)) {
			*codeset = codeset_names[index].codeset;
			return 0;
		}
	}

	return -1;
}

/*
 * Returns the name that a coded character set is stored under in a record.
 */
const char *
charmap_codeset_name(
	enum charmap_codeset codeset)
{
	if (codeset == CHARMAP_CODESET_UTF8)
		return "UTF-8";

	return "US-ASCII";
}

/*
 * Fills a character map with the portable character set.
 *
 * This is the map used when no map file is given.  The <Uxxxx> names need
 * no entries because charmap_lookup reads them as code points.  Returns 0,
 * or -1 when memory is short.
 */
int
charmap_builtin(
	struct charmap *map)
{
	char name[2];
	unsigned letter;
	size_t index;

	/* Adds the named characters of the portable set. */
	for (index = 0; index < sizeof(builtin_symbols) / sizeof(builtin_symbols[0]); index++) {
		/* Stops at the first entry that cannot be stored. */
		if (symbol_add(map, builtin_symbols[index].name,
			       strlen(builtin_symbols[index].name),
			       builtin_symbols[index].codepoint, 0) != 0)
			return -1;
	}

	/* Adds the letters, each named by itself. */
	name[1] = '\0';
	for (letter = 'A'; letter <= 'Z'; letter++) {
		name[0] = (char)letter;
		if (symbol_add(map, name, 1U, letter, 0) != 0)
			return -1;
		name[0] = (char)tolower((int)letter);
		if (symbol_add(map, name, 1U, tolower((int)letter), 0) != 0)
			return -1;
	}

	/* Sorts the table so that a lookup can search it. */
	qsort(map->symbols, map->count, sizeof(map->symbols[0]), symbol_compare);
	map->has_codeset = 1;
	map->mb_cur_max = 1U;
	map->mb_cur_min = 1U;

	return 0;
}

/*
 * Reads a character map file (XBD 6.4) into a character map.
 *
 * The header keywords, the CHARMAP section with its ranges and encodings
 * in the three forms, and the WIDTH sections are read; the WIDTH sections
 * and WIDTH_DEFAULT only have to be well formed, because the width of a
 * character is not part of a compiled locale.  A message is written for
 * every problem.  Returns CHARMAP_OK, CHARMAP_ERROR for a map that is
 * wrong or cannot be read, or CHARMAP_UNSUPPORTED for a coded character
 * set that the command cannot write or a map with too many symbols.
 */
enum charmap_status
charmap_load(
	struct charmap *map,
	const char *path)
{
	struct charmap_reader reader;
	enum charmap_status status;
	FILE *stream;

	/* Opens the file of the map. */
	stream = fopen(path, "r");
	if (stream == NULL) {
		fprintf(stderr, "localedef: %s: %s\n", path, strerror(errno));
		return CHARMAP_ERROR;
	}

	/* Starts a reader at the first line. */
	reader.map = map;
	reader.path = path;
	reader.line = 0;
	reader.state = CHARMAP_STATE_HEADER;
	reader.width_return = CHARMAP_STATE_HEADER;
	reader.saw_charmap = 0;

	/* Reads every line of the file. */
	status = read_lines(&reader, stream);
	if (status == CHARMAP_OK && ferror(stream)) {
		fprintf(stderr, "localedef: %s: read error\n", path);
		status = CHARMAP_ERROR;
	}
	if (fclose(stream) != 0 && status == CHARMAP_OK) {
		fprintf(stderr, "localedef: %s: %s\n", path, strerror(errno));
		status = CHARMAP_ERROR;
	}

	/* Checks that the file ended where a map may end. */
	if (status == CHARMAP_OK && reader.state == CHARMAP_STATE_BODY) {
		reader_error(&reader, "missing END CHARMAP");
		status = CHARMAP_ERROR;
	}
	if (status == CHARMAP_OK && reader.state == CHARMAP_STATE_WIDTH) {
		reader_error(&reader, "missing END WIDTH");
		status = CHARMAP_ERROR;
	}
	if (status == CHARMAP_OK && !reader.saw_charmap) {
		reader_error(&reader, "no CHARMAP section");
		status = CHARMAP_ERROR;
	}

	/* Sorts the symbols and reports the names that were defined twice. */
	if (status == CHARMAP_OK)
		status = finish(map, path);

	return status;
}

/*
 * Finds the code point of a symbolic name.
 *
 * The name is given without its brackets and is not NUL terminated.  A name
 * of the map is looked up first; a name of the form Uxxxx to Uxxxxxxxx (4 to
 * 8 hexadecimal digits) that the map does not define stands for that
 * position of ISO/IEC 10646.  Returns 0 and sets the code point, or -1.
 */
int
charmap_lookup(
	const struct charmap *map,
	const char *name,
	size_t length,
	uint32_t *codepoint)
{
	const struct charmap_symbol *symbol;
	size_t low;
	size_t high;
	size_t middle;
	size_t common;
	size_t index;
	uint32_t value;
	int order;
	int digit;

	/* Searches the sorted table by halves. */
	low = 0;
	high = map->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		symbol = &map->symbols[middle];
		common = strlen(symbol->name);
		order = memcmp(name, symbol->name, length < common ? length : common);
		if (order == 0 && length != common)
			order = length < common ? -1 : 1;
		if (order == 0) {
			*codepoint = symbol->codepoint;
			return 0;
		}
		if (order < 0)
			high = middle;
		else
			low = middle + 1U;
	}

	/* Reads a name that is not in the table as a position of ISO/IEC 10646. */
	if (length < 5U || length > 9U || name[0] != 'U')
		return -1;
	value = 0;
	for (index = 1; index < length; index++) {
		digit = hex_digit((unsigned char)name[index]);
		if (digit < 0)
			return -1;
		value = value * 16U + (uint32_t)digit;
	}
	*codepoint = value;

	return 0;
}

/*
 * Writes the encoding of one code point in a coded character set.
 *
 * The bytes go to the output, which has room for 4.  Returns the number of
 * bytes, CHARMAP_ENCODE_UNREPRESENTABLE when the set has no such character
 * (it is a character that exists but not in this set) or
 * CHARMAP_ENCODE_INVALID when the value is not a character (NUL, which a
 * string cannot hold, a surrogate, or a value beyond 10FFFF).
 */
int
charmap_encode(
	enum charmap_codeset codeset,
	uint32_t codepoint,
	char *output)
{
	/* Refuses what is no character in any coded character set. */
	if (codepoint == 0 || codepoint > 0x10ffffU ||
	    (codepoint >= 0xd800U && codepoint <= 0xdfffU))
		return CHARMAP_ENCODE_INVALID;

	/* Writes a character of US-ASCII as one byte. */
	if (codeset == CHARMAP_CODESET_ASCII) {
		if (codepoint > 0x7fU)
			return CHARMAP_ENCODE_UNREPRESENTABLE;
		output[0] = (char)codepoint;
		return 1;
	}

	/* Writes a character of UTF-8 as one to four bytes. */
	if (codepoint < 0x80U) {
		output[0] = (char)codepoint;
		return 1;
	}
	if (codepoint < 0x800U) {
		output[0] = (char)(0xc0U | (codepoint >> 6));
		output[1] = (char)(0x80U | (codepoint & 0x3fU));
		return 2;
	}
	if (codepoint < 0x10000U) {
		output[0] = (char)(0xe0U | (codepoint >> 12));
		output[1] = (char)(0x80U | ((codepoint >> 6) & 0x3fU));
		output[2] = (char)(0x80U | (codepoint & 0x3fU));
		return 3;
	}
	output[0] = (char)(0xf0U | (codepoint >> 18));
	output[1] = (char)(0x80U | ((codepoint >> 12) & 0x3fU));
	output[2] = (char)(0x80U | ((codepoint >> 6) & 0x3fU));
	output[3] = (char)(0x80U | (codepoint & 0x3fU));

	return 4;
}

/* Adds one symbol to the table, copying its name; returns 0 or -1 when memory is short. */
static int
symbol_add(
	struct charmap *map,
	const char *name,
	size_t length,
	uint32_t codepoint,
	unsigned long line)
{
	struct charmap_symbol *grown;
	size_t capacity;
	char *copy;

	/* Makes room for one more symbol. */
	if (map->count == map->capacity) {
		capacity = map->capacity == 0 ? 256U : map->capacity * 2U;
		grown = realloc(map->symbols, capacity * sizeof(map->symbols[0]));
		if (grown == NULL)
			return -1;
		map->symbols = grown;
		map->capacity = capacity;
	}

	/* Copies the name. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return -1;
	memcpy(copy, name, length);
	copy[length] = '\0';

	/* Appends the symbol; the table is sorted later. */
	map->symbols[map->count].name = copy;
	map->symbols[map->count].codepoint = codepoint;
	map->symbols[map->count].line = line;
	map->count++;

	return 0;
}

/* Orders symbols by name and, for one name, by the line that defined it. */
static int
symbol_compare(
	const void *left,
	const void *right)
{
	const struct charmap_symbol *first = left;
	const struct charmap_symbol *second = right;
	int order;

	/* Compares the names. */
	order = strcmp(first->name, second->name);
	if (order != 0)
		return order;

	/* Puts the earlier definition of a name first. */
	if (first->line < second->line)
		return -1;
	if (first->line > second->line)
		return 1;

	return 0;
}

/* Tells whether two names are equal without regard to the case of letters. */
static int
name_equal(
	const char *left,
	const char *right)
{
	/* Compares one letter at a time. */
	while (*left != '\0' && *right != '\0') {
		if (tolower((unsigned char)*left) != tolower((unsigned char)*right))
			return 0;
		left++;
		right++;
	}

	return *left == *right;
}

/* Returns the value of a hexadecimal digit, or -1. */
static int
hex_digit(
	int character)
{
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	return -1;
}

/*
 * Turns the bytes of one encoding into a code point.
 *
 * US-ASCII has one byte up to 0x7f.  UTF-8 follows the rules of the C
 * library: the shortest form only, no surrogate, nothing above 10FFFF.
 * Returns 0 and sets the code point, or -1 for bytes that are no character.
 */
static int
decode_bytes(
	enum charmap_codeset codeset,
	const unsigned char *bytes,
	size_t length,
	uint32_t *codepoint)
{
	uint32_t value;
	uint32_t minimum;
	size_t expected;
	size_t index;

	/* Reads a character of US-ASCII. */
	if (codeset == CHARMAP_CODESET_ASCII) {
		if (length != 1U || bytes[0] > 0x7fU)
			return -1;
		*codepoint = bytes[0];
		return 0;
	}

	/* Finds how long the character of UTF-8 must be from its first byte. */
	if (length == 0)
		return -1;
	if (bytes[0] < 0x80U) {
		expected = 1U;
		value = bytes[0];
		minimum = 0;
	} else if (bytes[0] >= 0xc2U && bytes[0] <= 0xdfU) {
		expected = 2U;
		value = bytes[0] & 0x1fU;
		minimum = 0x80U;
	} else if (bytes[0] >= 0xe0U && bytes[0] <= 0xefU) {
		expected = 3U;
		value = bytes[0] & 0x0fU;
		minimum = 0x800U;
	} else if (bytes[0] >= 0xf0U && bytes[0] <= 0xf4U) {
		expected = 4U;
		value = bytes[0] & 0x07U;
		minimum = 0x10000U;
	} else {
		return -1;
	}
	if (length != expected)
		return -1;

	/* Adds the continuation bytes. */
	for (index = 1; index < length; index++) {
		if ((bytes[index] & 0xc0U) != 0x80U)
			return -1;
		value = (value << 6) | (bytes[index] & 0x3fU);
	}

	/* Refuses a longer form than needed, a surrogate and a value beyond 10FFFF. */
	if (value < minimum || value > 0x10ffffU ||
	    (value >= 0xd800U && value <= 0xdfffU))
		return -1;
	*codepoint = value;

	return 0;
}

/* Writes a message about the line the reader is at. */
static void
reader_error(
	const struct charmap_reader *reader,
	const char *message)
{
	fprintf(stderr, "localedef: %s:%lu: %s\n", reader->path, reader->line, message);
}

/* Skips the white space at the start of a text. */
static char *
skip_space(
	char *text)
{
	while (*text == ' ' || *text == '\t')
		text++;

	return text;
}

/* Cuts the white space, and the newline, at the end of a text. */
static char *
trim_end(
	char *text)
{
	char *end;

	end = text + strlen(text);
	while (end != text && isspace((unsigned char)end[-1]))
		end--;
	*end = '\0';

	return text;
}

/*
 * Reads a symbolic name: <, the characters (the escape character quotes the
 * next one) and >.  The name goes to the buffer, which holds
 * CHARMAP_NAME_MAX + 1 bytes, without its brackets.  Returns 0 and sets
 * the length and the place after the >, or -1.
 */
static int
parse_name(
	const struct charmap_reader *reader,
	char *text,
	char *name,
	size_t *length,
	char **end)
{
	size_t count;

	/* Expects the opening bracket. */
	if (text[0] != '<')
		return -1;
	text++;

	/* Collects characters up to the closing bracket. */
	count = 0;
	while (*text != '>') {
		if (*text == '\0' || *text == ' ' || *text == '\t' || *text == '\n')
			return -1;
		if ((unsigned char)*text == (unsigned)reader->map->escape_char) {
			text++;
			if (*text == '\0' || *text == '\n')
				return -1;
		}
		if (count == CHARMAP_NAME_MAX)
			return -1;
		name[count++] = *text++;
	}
	name[count] = '\0';

	/* A name has at least one character. */
	if (count == 0)
		return -1;
	*length = count;
	*end = text + 1;

	return 0;
}

/* Reads a decimal number made only of digits; returns 0 and sets it, or -1. */
static int
parse_number(
	const char *text,
	unsigned long *value)
{
	unsigned long result;

	/* Needs at least one digit. */
	if (*text == '\0')
		return -1;

	/* Accumulates digits, refusing a number too large to matter. */
	result = 0;
	while (*text != '\0') {
		if (*text < '0' || *text > '9' || result > 100000000UL)
			return -1;
		result = result * 10UL + (unsigned long)(*text - '0');
		text++;
	}
	*value = result;

	return 0;
}

/*
 * Reads the lines of a file.  Returns the first status that is not OK.
 */
static enum charmap_status
read_lines(
	struct charmap_reader *reader,
	FILE *stream)
{
	char line[CHARMAP_LINE_MAX];
	enum charmap_status status;
	char *text;

	/* Handles one line at a time. */
	while (fgets(line, sizeof(line), stream) != NULL) {
		reader->line++;

		/* Refuses a line that does not fit the buffer. */
		if (strchr(line, '\n') == NULL && !feof(stream)) {
			reader_error(reader, "line is too long");
			return CHARMAP_ERROR;
		}

		/* Skips a blank line and a comment line. */
		text = skip_space(trim_end(line));
		if (*text == '\0' || (unsigned char)*text == (unsigned)reader->map->comment_char)
			continue;

		/* Dispatches by the part of the file. */
		if (reader->state == CHARMAP_STATE_HEADER ||
		    reader->state == CHARMAP_STATE_AFTER)
			status = parse_header_line(reader, text);
		else
			status = parse_keyword_line(reader, text);
		if (status != CHARMAP_OK)
			return status;
	}

	return CHARMAP_OK;
}

/*
 * Reads a line outside the CHARMAP section: a header keyword in angle
 * brackets, or CHARMAP, WIDTH, WIDTH_DEFAULT.
 */
static enum charmap_status
parse_header_line(
	struct charmap_reader *reader,
	char *text)
{
	char name[CHARMAP_NAME_MAX + 1U];
	size_t length;
	char *end;
	char *value;
	unsigned long number;
	struct charmap *map = reader->map;

	/* Reads a keyword of the form <name> value. */
	if (text[0] == '<') {
		if (reader->state != CHARMAP_STATE_HEADER) {
			reader_error(reader, "a header keyword after CHARMAP");
			return CHARMAP_ERROR;
		}
		if (parse_name(reader, text, name, &length, &end) != 0) {
			reader_error(reader, "bad header keyword");
			return CHARMAP_ERROR;
		}
		value = skip_space(end);

		/* The name of the coded character set, which may be quoted. */
		if (strcmp(name, "code_set_name") == 0) {
			if (*value == '"') {
				value++;
				end = strchr(value, '"');
				if (end == NULL) {
					reader_error(reader, "unterminated name");
					return CHARMAP_ERROR;
				}
				*end = '\0';
			} else {
				end = value;
				while (*end != '\0' && *end != ' ' && *end != '\t')
					end++;
				*end = '\0';
			}
			if (charmap_codeset_find(value, &map->codeset) != 0) {
				fprintf(stderr, "localedef: %s:%lu: unsupported coded character set %s\n",
					reader->path, reader->line, value);
				return CHARMAP_UNSUPPORTED;
			}
			map->has_codeset = 1;
			return CHARMAP_OK;
		}

		/* The longest and the shortest encoding, in bytes. */
		if (strcmp(name, "mb_cur_max") == 0 || strcmp(name, "mb_cur_min") == 0) {
			if (parse_number(value, &number) != 0 || number == 0 || number > CHARMAP_ENCODING_MAX) {
				reader_error(reader, "bad byte count");
				return CHARMAP_ERROR;
			}
			if (strcmp(name, "mb_cur_max") == 0)
				map->mb_cur_max = number;
			else
				map->mb_cur_min = number;
			return CHARMAP_OK;
		}

		/* The escape and comment characters, one character each. */
		if (strcmp(name, "escape_char") == 0 || strcmp(name, "comment_char") == 0) {
			if (value[0] == '\0' || value[1] != '\0') {
				reader_error(reader, "expected one character");
				return CHARMAP_ERROR;
			}
			if (strcmp(name, "escape_char") == 0)
				map->escape_char = (unsigned char)value[0];
			else
				map->comment_char = (unsigned char)value[0];
			return CHARMAP_OK;
		}

		reader_error(reader, "unknown header keyword");
		return CHARMAP_ERROR;
	}

	/* Reads the keywords that have no angle brackets. */
	return parse_keyword_line(reader, text);
}

/*
 * Reads a line made of keywords: CHARMAP, WIDTH, WIDTH_DEFAULT and the END
 * lines, or, inside the CHARMAP section, a symbol.
 */
static enum charmap_status
parse_keyword_line(
	struct charmap_reader *reader,
	char *text)
{
	char *word;
	char *rest;
	unsigned long number;

	/* Inside the CHARMAP section a line that starts with a bracket is a symbol. */
	if (reader->state == CHARMAP_STATE_BODY && text[0] == '<')
		return parse_symbol_line(reader, text);

	/* Splits off the first word. */
	word = text;
	rest = text;
	while (*rest != '\0' && *rest != ' ' && *rest != '\t')
		rest++;
	if (*rest != '\0')
		*rest++ = '\0';
	rest = skip_space(rest);

	/* Leaves a WIDTH section at its END line and ignores everything inside. */
	if (reader->state == CHARMAP_STATE_WIDTH) {
		if (strcmp(word, "END") == 0 && strcmp(rest, "WIDTH") == 0)
			reader->state = reader->width_return;
		return CHARMAP_OK;
	}

	/* Leaves the CHARMAP section at its END line. */
	if (reader->state == CHARMAP_STATE_BODY) {
		if (strcmp(word, "END") == 0 && strcmp(rest, "CHARMAP") == 0) {
			reader->state = CHARMAP_STATE_AFTER;
			return CHARMAP_OK;
		}
		reader_error(reader, "expected a symbol or END CHARMAP");
		return CHARMAP_ERROR;
	}

	/* Starts the CHARMAP section, which needs the coded character set. */
	if (strcmp(word, "CHARMAP") == 0 && *rest == '\0' &&
	    reader->state == CHARMAP_STATE_HEADER) {
		if (!reader->map->has_codeset) {
			reader_error(reader, "CHARMAP before <code_set_name>");
			return CHARMAP_ERROR;
		}
		reader->state = CHARMAP_STATE_BODY;
		reader->saw_charmap = 1;
		return CHARMAP_OK;
	}

	/* Starts a WIDTH section, which is read and dropped. */
	if (strcmp(word, "WIDTH") == 0 && *rest == '\0') {
		reader->width_return = reader->state;
		reader->state = CHARMAP_STATE_WIDTH;
		return CHARMAP_OK;
	}

	/* Reads the default width, which is dropped. */
	if (strcmp(word, "WIDTH_DEFAULT") == 0) {
		if (parse_number(rest, &number) != 0) {
			reader_error(reader, "bad WIDTH_DEFAULT");
			return CHARMAP_ERROR;
		}
		return CHARMAP_OK;
	}

	reader_error(reader, "unknown keyword");

	return CHARMAP_ERROR;
}

/*
 * Reads one line of the CHARMAP section: a name and its encoding, or a range
 * of names (<j0101>...<j0104>) and the encoding of the first.
 */
static enum charmap_status
parse_symbol_line(
	struct charmap_reader *reader,
	char *text)
{
	char first[CHARMAP_NAME_MAX + 1U];
	char last[CHARMAP_NAME_MAX + 1U];
	unsigned char bytes[CHARMAP_ENCODING_MAX];
	size_t first_length;
	size_t last_length;
	size_t byte_count;
	uint32_t codepoint;
	char *end;
	int is_range;

	/* Reads the name, and the second name of a range. */
	if (parse_name(reader, text, first, &first_length, &end) != 0) {
		reader_error(reader, "bad symbolic name");
		return CHARMAP_ERROR;
	}
	is_range = 0;
	if (strncmp(end, "...", 3U) == 0) {
		is_range = 1;
		if (parse_name(reader, end + 3, last, &last_length, &end) != 0) {
			reader_error(reader, "bad end of a range");
			return CHARMAP_ERROR;
		}
	}

	/* Reads the encoding, which starts after white space. */
	if (*end != ' ' && *end != '\t') {
		reader_error(reader, "expected white space after the name");
		return CHARMAP_ERROR;
	}
	end = skip_space(end);
	if (parse_encoding(reader, end, bytes, &byte_count, &end) != 0) {
		reader_error(reader, "bad encoding");
		return CHARMAP_ERROR;
	}
	if (reader->map->mb_cur_max != 0 && byte_count > reader->map->mb_cur_max) {
		reader_error(reader, "encoding longer than mb_cur_max");
		return CHARMAP_ERROR;
	}

	/* Defines every name of a range. */
	if (is_range)
		return define_range(reader, first, first_length, last, last_length, bytes, byte_count);

	/* Defines the one name. */
	if (decode_bytes(reader->map->codeset, bytes, byte_count, &codepoint) != 0) {
		reader_error(reader, "the encoding is no character of the coded character set");
		return CHARMAP_ERROR;
	}
	if (reader->map->count >= CHARMAP_SYMBOL_MAX) {
		reader_error(reader, "too many symbols");
		return CHARMAP_UNSUPPORTED;
	}
	if (symbol_add(reader->map, first, first_length, codepoint, reader->line) != 0) {
		reader_error(reader, "out of memory");
		return CHARMAP_ERROR;
	}

	return CHARMAP_OK;
}

/*
 * Reads the encoding of a symbol: a run of escape sequences with nothing
 * between them, each a byte as \xNN (hexadecimal), \dNNN (decimal) or \NNN
 * (octal), where the escape character is the one of the map.  What follows
 * the run, after white space, is a comment.  Returns 0 and sets the bytes,
 * their number and the place after the run, or -1.
 */
static int
parse_encoding(
	const struct charmap_reader *reader,
	char *text,
	unsigned char *bytes,
	size_t *length,
	char **end)
{
	unsigned long value;
	unsigned digits;
	unsigned limit;
	unsigned base;
	int digit;
	size_t count;

	/* Reads one byte for every escape character. */
	count = 0;
	while ((unsigned char)*text == (unsigned)reader->map->escape_char) {
		text++;
		if (count == CHARMAP_ENCODING_MAX)
			return -1;

		/* Chooses the base and the number of digits by the letter after the escape. */
		if (*text == 'x') {
			base = 16U;
			limit = 2U;
			text++;
		} else if (*text == 'd') {
			base = 10U;
			limit = 3U;
			text++;
		} else {
			base = 8U;
			limit = 3U;
		}

		/* Reads the digits of the byte. */
		value = 0;
		digits = 0;
		while (digits < limit) {
			digit = hex_digit((unsigned char)*text);
			if (digit < 0 || (unsigned)digit >= base)
				break;
			value = value * base + (unsigned long)digit;
			digits++;
			text++;
		}
		if (digits == 0 || value > 0xffUL)
			return -1;
		bytes[count++] = (unsigned char)value;
	}

	/* The run is not empty and ends at white space or the end of the line. */
	if (count == 0 || (*text != '\0' && *text != ' ' && *text != '\t'))
		return -1;
	*length = count;
	*end = text;

	return 0;
}

/*
 * Splits a name into what comes before its trailing decimal digits and the
 * number they make.  Returns 0, or -1 when the name has no digits at the end
 * or more than 9.
 */
static int
split_number(
	const char *name,
	size_t length,
	size_t *prefix_length,
	unsigned long *value,
	size_t *digits)
{
	size_t start;
	size_t index;

	/* Finds where the run of digits at the end begins. */
	start = length;
	while (start > 0 && name[start - 1U] >= '0' && name[start - 1U] <= '9')
		start--;
	if (start == length || length - start > 9U)
		return -1;

	/* Reads the number. */
	*value = 0;
	for (index = start; index < length; index++)
		*value = *value * 10UL + (unsigned long)(name[index] - '0');
	*prefix_length = start;
	*digits = length - start;

	return 0;
}

/*
 * Defines the names of a range.
 *
 * The two names have the same text before their final decimal number, and
 * the number of the second is not below that of the first.  The names are
 * the numbers between, written with as many digits as the first has (with
 * leading zeros), and each stands for the encoding of the first name with
 * the last byte raised by the distance from the first.
 */
static enum charmap_status
define_range(
	struct charmap_reader *reader,
	const char *first,
	size_t first_length,
	const char *last,
	size_t last_length,
	const unsigned char *bytes,
	size_t byte_count)
{
	char name[CHARMAP_NAME_MAX + 1U];
	unsigned char current[CHARMAP_ENCODING_MAX];
	unsigned long first_value;
	unsigned long last_value;
	unsigned long step;
	size_t first_prefix;
	size_t last_prefix;
	size_t first_digits;
	size_t last_digits;
	size_t length;
	uint32_t codepoint;
	int printed;

	/* Checks that the names make a range. */
	if (split_number(first, first_length, &first_prefix, &first_value, &first_digits) != 0 ||
	    split_number(last, last_length, &last_prefix, &last_value, &last_digits) != 0 ||
	    first_prefix != last_prefix || memcmp(first, last, first_prefix) != 0 ||
	    last_value < first_value) {
		reader_error(reader, "the names of a range differ in more than the number");
		return CHARMAP_ERROR;
	}

	/* Defines the names one by one. */
	for (step = 0; step <= last_value - first_value; step++) {
		/* The last byte of the encoding rises with the name. */
		memcpy(current, bytes, byte_count);
		if (step > 0xffUL - current[byte_count - 1U]) {
			reader_error(reader, "the encodings of a range pass the last byte value");
			return CHARMAP_ERROR;
		}
		current[byte_count - 1U] = (unsigned char)(current[byte_count - 1U] + step);
		if (decode_bytes(reader->map->codeset, current, byte_count, &codepoint) != 0) {
			reader_error(reader, "an encoding of the range is no character of the coded character set");
			return CHARMAP_ERROR;
		}

		/* Writes the name with the number padded to the width of the first. */
		memcpy(name, first, first_prefix);
		printed = snprintf(name + first_prefix, sizeof(name) - first_prefix, "%0*lu", (int)first_digits, first_value + step);
		if (printed < 0 || (size_t)printed >= sizeof(name) - first_prefix) {
			reader_error(reader, "a name of the range is too long");
			return CHARMAP_ERROR;
		}
		length = first_prefix + (size_t)printed;

		/* Adds the symbol, within the limit of the table. */
		if (reader->map->count >= CHARMAP_SYMBOL_MAX) {
			reader_error(reader, "too many symbols");
			return CHARMAP_UNSUPPORTED;
		}
		if (symbol_add(reader->map, name, length, codepoint, reader->line) != 0) {
			reader_error(reader, "out of memory");
			return CHARMAP_ERROR;
		}
	}

	return CHARMAP_OK;
}

/*
 * Sorts the table by name and drops the later definition of a name that is
 * defined twice, with a warning for each.
 */
static enum charmap_status
finish(
	struct charmap *map,
	const char *path)
{
	size_t read;
	size_t write;

	/* Puts the symbols in the order the lookup searches. */
	qsort(map->symbols, map->count, sizeof(map->symbols[0]), symbol_compare);

	/* Keeps the first definition of each name. */
	write = 0;
	for (read = 0; read < map->count; read++) {
		if (write > 0 && strcmp(map->symbols[write - 1U].name, map->symbols[read].name) == 0) {
			fprintf(stderr, "localedef: %s:%lu: warning: symbol <%s> is already defined at line %lu\n",
				path, map->symbols[read].line,
				map->symbols[read].name,
				map->symbols[write - 1U].line);
			map->warnings++;
			free(map->symbols[read].name);
			continue;
		}
		map->symbols[write++] = map->symbols[read];
	}
	map->count = write;

	return CHARMAP_OK;
}
