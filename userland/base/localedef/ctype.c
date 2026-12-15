/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the LC_CTYPE category of a locale source (XBD 7.3.1) and builds the
 * binary tables of the locale record: the names of the character classes, the
 * ranges of characters of each class, and the upper and lower case mappings.
 */

#include "userland/base/localedef/localedef.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/libc/locale-format.h"

/* How many classes a locale may have, the fixed ones included. */
#define CTYPE_CLASS_MAX		32U

/* How many classes are fixed: the ones the standard names. */
#define CTYPE_FIXED_COUNT	11U

/* The largest code point of ISO/IEC 10646. */
#define CTYPE_CODEPOINT_MAX	0x10ffffU

/*
 * The most ranges and mapping pairs a source may define.
 *
 * Each costs memory while the source is read, so a source that defines more
 * is refused instead of growing without bound.
 */
#define CTYPE_ENTRY_MAX		4194304U

/* The bits of the fixed classes, in the order of the class names of a record. */
#define CTYPE_UPPER		0x00000001U
#define CTYPE_LOWER		0x00000002U
#define CTYPE_ALPHA		0x00000004U
#define CTYPE_DIGIT		0x00000008U
#define CTYPE_SPACE		0x00000010U
#define CTYPE_CNTRL		0x00000020U
#define CTYPE_PUNCT		0x00000040U
#define CTYPE_GRAPH		0x00000080U
#define CTYPE_PRINT		0x00000100U
#define CTYPE_XDIGIT		0x00000200U
#define CTYPE_BLANK		0x00000400U

/* The numbers of the classes that the rules of the standard single out. */
#define CTYPE_INDEX_DIGIT	3U
#define CTYPE_INDEX_PRINT	8U
#define CTYPE_INDEX_XDIGIT	9U
#define CTYPE_INDEX_BLANK	10U

/*
 * A run of characters of one class, from first to last, both included.
 *
 * Runs of different classes may overlap; they are put together when the
 * source is finished.
 */
struct ctype_range {
	uint32_t first;
	uint32_t last;
	uint32_t bit;
};

/* One character and the character it maps to. */
struct ctype_pair {
	uint32_t from;
	uint32_t to;
};

/*
 * One change of the set of classes a character is in, found while the
 * ranges are swept from the lowest character to the highest.
 */
struct ctype_event {
	uint32_t position;
	uint32_t bit;
	int delta;
};

/*
 * What the source said in its LC_CTYPE category.
 *
 * It lives from the start of the command to its end.  A source that never
 * names a class or a mapping leaves it unused and no table is written.
 */
struct ctype_source {
	char *names[CTYPE_CLASS_MAX];
	unsigned name_count;
	uint32_t defined;
	struct ctype_range *ranges;
	size_t range_count;
	size_t range_capacity;
	struct ctype_pair *upper;
	size_t upper_count;
	size_t upper_capacity;
	struct ctype_pair *lower;
	size_t lower_count;
	size_t lower_capacity;
	int upper_defined;
	int lower_defined;
	int used;
};

/* The names of the fixed classes, which are also their keywords. */
static const char *const fixed_names[CTYPE_FIXED_COUNT] = {
	"upper", "lower", "alpha", "digit", "space", "cntrl", "punct",
	"graph", "print", "xdigit", "blank"
};

static int symbol_read(const struct charmap *map, int escape, const char **cursor, uint32_t *codepoint);
static const char *skip_blanks(const char *cursor);
static int range_add(struct ctype_source *ctype, uint32_t first, uint32_t last, uint32_t bit);
static int pair_add(struct ctype_pair **pairs, size_t *count, size_t *capacity, uint32_t from, uint32_t to);
static enum ctype_status class_parse(struct ctype_source *ctype, const struct charmap *map, int escape, unsigned index, const char *value);
static enum ctype_status pairs_parse(struct ctype_source *ctype, const struct charmap *map, int escape, int upper, const char *value);
static enum ctype_status charclass_parse(struct ctype_source *ctype, const char *value);
static int class_find(const struct ctype_source *ctype, const char *keyword);
static int name_valid(const char *name);
static int event_compare(const void *left, const void *right);
static int pair_compare(const void *left, const void *right);
static int pair_inverse_compare(const void *left, const void *right);
static enum ctype_status classes_build(struct ctype_source *ctype, unsigned char **table, size_t *size);
static unsigned char *names_build(const struct ctype_source *ctype, size_t *size);
static enum ctype_status pairs_build(struct ctype_source *ctype, int upper, unsigned char **table, size_t *size);
static unsigned char *pairs_encode(const struct ctype_pair *pairs, size_t count, size_t *size);
static int defaults_add(struct ctype_source *ctype);

/*
 * Creates the state for the LC_CTYPE category of one source.
 *
 * The fixed classes are named from the start.  Returns the state, or NULL
 * when memory is short.
 */
struct ctype_source *
ctype_source_new(void)
{
	struct ctype_source *ctype;
	unsigned index;

	/* Allocates the state, empty. */
	ctype = calloc(1, sizeof(*ctype));
	if (ctype == NULL)
		return NULL;

	/* Names the fixed classes, which come first and in a fixed order. */
	for (index = 0; index < CTYPE_FIXED_COUNT; index++) {
		ctype->names[index] = strdup(fixed_names[index]);
		if (ctype->names[index] == NULL) {
			ctype_source_free(ctype);
			return NULL;
		}
		ctype->name_count++;
	}

	/* Succeeded: the state is ready for the keywords of the category. */
	return ctype;
}

/* Frees the state of the LC_CTYPE category. */
void
ctype_source_free(
	struct ctype_source *ctype)
{
	unsigned index;

	/* Does nothing for a state that was never made. */
	if (ctype == NULL)
		return;

	/* Frees the names, then the ranges and the mappings. */
	for (index = 0; index < ctype->name_count; index++)
		free(ctype->names[index]);
	free(ctype->ranges);
	free(ctype->upper);
	free(ctype->lower);
	free(ctype);
}

/*
 * Reads one keyword of the LC_CTYPE category.
 *
 * The keywords are the names of the classes, charclass, toupper and tolower.
 * Returns CTYPE_NOT_CTYPE for any other keyword, so that the caller can try
 * its own, and otherwise whether the line was read.
 */
enum ctype_status
ctype_keyword(
	struct ctype_source *ctype,
	const struct charmap *map,
	int escape,
	const char *keyword,
	const char *value)
{
	enum ctype_status status;
	int index;

	/* Declares the names of more classes. */
	if (strcmp(keyword, "charclass") == 0) {
		ctype->used = 1;
		status = charclass_parse(ctype, value);
		return status;
	}

	/* Reads a case mapping, which may be given once. */
	if (strcmp(keyword, "toupper") == 0 || strcmp(keyword, "tolower") == 0) {
		ctype->used = 1;
		status = pairs_parse(ctype, map, escape,
				     strcmp(keyword, "toupper") == 0, value);
		return status;
	}

	/* Reads the characters of a class that has the keyword as its name. */
	index = class_find(ctype, keyword);
	if (index < 0)
		return CTYPE_NOT_CTYPE;
	ctype->used = 1;
	status = class_parse(ctype, map, escape, (unsigned)index, value);

	/* Reports whether the class was read. */
	return status;
}

/*
 * Finishes the category: puts the classes together and builds the tables.
 *
 * Every table is returned in new memory, in the order of the keys of the
 * record, and the caller frees them.  A source that named no class and no
 * mapping gives no table (all NULL).  The rules of the standard are applied
 * here, once every class is known.
 */
enum ctype_status
ctype_finish(
	struct ctype_source *ctype,
	unsigned char *tables[CTYPE_TABLE_COUNT],
	size_t sizes[CTYPE_TABLE_COUNT])
{
	enum ctype_status status;
	unsigned index;

	/* Starts with no table. */
	for (index = 0; index < CTYPE_TABLE_COUNT; index++) {
		tables[index] = NULL;
		sizes[index] = 0;
	}

	/* A category that said nothing about classes writes no table. */
	if (!ctype->used)
		return CTYPE_OK;

	/* Adds what a class that was not written stands for. */
	if (defaults_add(ctype) != 0)
		return CTYPE_LIMIT;

	/* Builds the names, then the classes, then the two mappings. */
	tables[0] = names_build(ctype, &sizes[0]);
	if (tables[0] == NULL)
		goto failed;
	status = classes_build(ctype, &tables[1], &sizes[1]);
	if (status != CTYPE_OK)
		goto failed_status;
	status = pairs_build(ctype, 1, &tables[2], &sizes[2]);
	if (status != CTYPE_OK)
		goto failed_status;
	status = pairs_build(ctype, 0, &tables[3], &sizes[3]);
	if (status != CTYPE_OK)
		goto failed_status;

	/* Succeeded: the four tables are built. */
	return CTYPE_OK;

failed:
	status = CTYPE_ERROR;
failed_status:
	for (index = 0; index < CTYPE_TABLE_COUNT; index++) {
		free(tables[index]);
		tables[index] = NULL;
		sizes[index] = 0;
	}

	/* Reports why the tables were not built. */
	return status;
}

/* Skips the spaces and tabs before a token. */
static const char *
skip_blanks(
	const char *cursor)
{
	/* Moves over the blanks. */
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Succeeded: the first character of the token, or the end. */
	return cursor;
}

/*
 * Reads a symbolic name in angle brackets and looks up its character.
 *
 * The cursor is on the opening bracket and is left after the closing one.
 * The escape character quotes a bracket inside the name.  A character beyond
 * ISO/IEC 10646 is refused.  Returns 0, or -1 for a name the map lacks.
 */
static int
symbol_read(
	const struct charmap *map,
	int escape,
	const char **cursor,
	uint32_t *codepoint)
{
	const char *position;
	char name[256];
	size_t length;

	/* The symbol must start with an opening bracket. */
	if (**cursor != '<')
		return -1;

	/* Collects the name up to the closing bracket. */
	position = *cursor + 1;
	length = 0;
	while (*position != '\0' && *position != '>') {
		if ((unsigned char)*position == (unsigned char)escape &&
		    position[1] != '\0')
			position++;
		if (length == sizeof(name) - 1U)
			return -1;
		name[length++] = *position++;
	}
	if (*position != '>' || length == 0)
		return -1;

	/* Finds the character in the character map. */
	if (charmap_lookup(map, name, length, codepoint) != 0)
		return -1;
	if (*codepoint > CTYPE_CODEPOINT_MAX)
		return -1;

	/* Succeeded: the cursor is past the symbol. */
	*cursor = position + 1;
	return 0;
}

/*
 * Adds a run of characters to a class.
 *
 * Returns 0, or -1 when memory is short or the limit of runs is passed.
 */
static int
range_add(
	struct ctype_source *ctype,
	uint32_t first,
	uint32_t last,
	uint32_t bit)
{
	struct ctype_range *grown;
	size_t capacity;

	/* Refuses a source that defines more runs than the limit. */
	if (ctype->range_count >= CTYPE_ENTRY_MAX)
		return -1;

	/* Makes room for one more run. */
	if (ctype->range_count == ctype->range_capacity) {
		capacity = ctype->range_capacity != 0 ? ctype->range_capacity * 2U : 64U;
		grown = realloc(ctype->ranges, capacity * sizeof(*grown));
		if (grown == NULL)
			return -1;
		ctype->ranges = grown;
		ctype->range_capacity = capacity;
	}

	/* Stores the run. */
	ctype->ranges[ctype->range_count].first = first;
	ctype->ranges[ctype->range_count].last = last;
	ctype->ranges[ctype->range_count].bit = bit;
	ctype->range_count++;

	/* Succeeded: the run is kept. */
	return 0;
}

/*
 * Adds a pair to a case mapping.
 *
 * Returns 0, or -1 when memory is short or the limit of pairs is passed.
 */
static int
pair_add(
	struct ctype_pair **pairs,
	size_t *count,
	size_t *capacity,
	uint32_t from,
	uint32_t to)
{
	struct ctype_pair *grown;
	size_t new_capacity;

	/* Refuses a mapping that has more pairs than the limit. */
	if (*count >= CTYPE_ENTRY_MAX)
		return -1;

	/* Makes room for one more pair. */
	if (*count == *capacity) {
		new_capacity = *capacity != 0 ? *capacity * 2U : 64U;
		grown = realloc(*pairs, new_capacity * sizeof(**pairs));
		if (grown == NULL)
			return -1;
		*pairs = grown;
		*capacity = new_capacity;
	}

	/* Stores the pair. */
	(*pairs)[*count].from = from;
	(*pairs)[*count].to = to;
	(*count)++;

	/* Succeeded: the pair is kept. */
	return 0;
}

/*
 * Finds the class whose name is a keyword.
 *
 * Returns the number of the class, or -1 when no class has that name.
 */
static int
class_find(
	const struct ctype_source *ctype,
	const char *keyword)
{
	unsigned index;

	/* Compares the keyword with the name of each class. */
	for (index = 0; index < ctype->name_count; index++) {
		if (strcmp(ctype->names[index], keyword) == 0)
			return (int)index;
	}

	/* No class has that name. */
	return -1;
}

/*
 * Tells whether a name can name a class: letters, digits, the underscore
 * and the hyphen, and not empty.
 */
static int
name_valid(
	const char *name)
{
	const char *cursor;

	/* A name is not empty. */
	if (*name == '\0')
		return 0;

	/* Checks each character of the name. */
	for (cursor = name; *cursor != '\0'; cursor++) {
		if (*cursor >= 'a' && *cursor <= 'z')
			continue;
		if (*cursor >= 'A' && *cursor <= 'Z')
			continue;
		if (*cursor >= '0' && *cursor <= '9')
			continue;
		if (*cursor == '_' || *cursor == '-')
			continue;
		return 0;
	}

	/* Succeeded: the name is made of the permitted characters. */
	return 1;
}

/*
 * Reads the names of classes a charclass keyword declares.
 *
 * The names are separated by semicolons.  A name that is already a class,
 * or alnum (which the library always supplies), is an error; more classes
 * than a locale may have is a limit.
 */
static enum ctype_status
charclass_parse(
	struct ctype_source *ctype,
	const char *value)
{
	const char *cursor;
	const char *end;
	char *name;
	size_t length;

	/* Reads each name up to the next semicolon. */
	cursor = skip_blanks(value);
	for (;;) {
		end = cursor;
		while (*end != '\0' && *end != ';')
			end++;
		length = (size_t)(end - cursor);
		while (length > 0 && (cursor[length - 1U] == ' ' || cursor[length - 1U] == '\t'))
			length--;

		/* Copies the name, which must be a name, new, and not past the limit. */
		name = malloc(length + 1U);
		if (name == NULL)
			return CTYPE_ERROR;
		memcpy(name, cursor, length);
		name[length] = '\0';
		if (!name_valid(name) || strcmp(name, "alnum") == 0 ||
		    class_find(ctype, name) >= 0) {
			fprintf(stderr, "localedef: charclass: bad or repeated name '%s'\n", name);
			free(name);
			return CTYPE_ERROR;
		}
		if (ctype->name_count >= CTYPE_CLASS_MAX) {
			fprintf(stderr, "localedef: charclass: more than %u classes\n", CTYPE_CLASS_MAX);
			free(name);
			return CTYPE_LIMIT;
		}
		ctype->names[ctype->name_count++] = name;

		/* Goes on with the next name, if the list has one. */
		if (*end == '\0')
			break;
		cursor = skip_blanks(end + 1);
	}

	/* Succeeded: the names are declared. */
	return CTYPE_OK;
}

/*
 * Reads the characters of one class.
 *
 * The value is a list of symbols separated by semicolons.  The three dots
 * between two symbols stand for every character from the one after the first
 * to the second, in the order of the code points.  A class is given once.
 * The digit class holds <zero> to <nine> only.
 */
static enum ctype_status
class_parse(
	struct ctype_source *ctype,
	const struct charmap *map,
	int escape,
	unsigned index,
	const char *value)
{
	const char *cursor;
	uint32_t codepoint;
	uint32_t previous;
	size_t position;
	int have_previous;
	int ellipsis;

	/* A class may be defined only once. */
	if ((ctype->defined & (1U << index)) != 0) {
		fprintf(stderr, "localedef: class '%s' is defined twice\n", ctype->names[index]);
		return CTYPE_ERROR;
	}
	ctype->defined |= 1U << index;

	/* Reads the symbols and the ellipses of the list. */
	cursor = skip_blanks(value);
	previous = 0;
	have_previous = 0;
	ellipsis = 0;
	for (;;) {
		/* An ellipsis follows a symbol and is followed by one. */
		if (strncmp(cursor, "...", 3) == 0) {
			if (!have_previous || ellipsis)
				return CTYPE_ERROR;
			ellipsis = 1;
			cursor += 3;
		} else {
			if (symbol_read(map, escape, &cursor, &codepoint) != 0) {
				fprintf(stderr, "localedef: class '%s': bad symbol\n", ctype->names[index]);
				return CTYPE_ERROR;
			}

			/* A symbol after an ellipsis closes a range; it must not go backwards. */
			if (ellipsis && codepoint < previous)
				return CTYPE_ERROR;
			if (ellipsis && codepoint > previous) {
				if (range_add(ctype, previous + 1U, codepoint, index) != 0)
					return CTYPE_LIMIT;
			} else if (!ellipsis) {
				if (range_add(ctype, codepoint, codepoint, index) != 0)
					return CTYPE_LIMIT;
			}
			ellipsis = 0;
			previous = codepoint;
			have_previous = 1;
		}

		/* Goes on after a semicolon, or ends at the end of the value. */
		cursor = skip_blanks(cursor);
		if (*cursor == '\0')
			break;
		if (*cursor != ';')
			return CTYPE_ERROR;
		cursor = skip_blanks(cursor + 1);
		if (*cursor == '\0')
			return CTYPE_ERROR;
	}

	/* A list may not end in an ellipsis. */
	if (ellipsis || !have_previous)
		return CTYPE_ERROR;

	/* The digit class holds only the digits <zero> to <nine>. */
	if (index == CTYPE_INDEX_DIGIT) {
		for (position = 0; position < ctype->range_count; position++) {
			if (ctype->ranges[position].bit != CTYPE_INDEX_DIGIT)
				continue;
			if (ctype->ranges[position].first < 0x30U ||
			    ctype->ranges[position].last > 0x39U) {
				fprintf(stderr, "localedef: digit holds only <zero> to <nine>\n");
				return CTYPE_ERROR;
			}
		}
	}

	/* Succeeded: the class is read. */
	return CTYPE_OK;
}

/*
 * Reads a case mapping: pairs written (<a>,<A>) and separated by semicolons.
 *
 * A mapping is given once, and gives each character one partner.
 */
static enum ctype_status
pairs_parse(
	struct ctype_source *ctype,
	const struct charmap *map,
	int escape,
	int upper,
	const char *value)
{
	struct ctype_pair **pairs;
	size_t *count;
	size_t *capacity;
	int *defined;
	const char *cursor;
	uint32_t from;
	uint32_t to;

	/* Selects the mapping the keyword names. */
	if (upper) {
		pairs = &ctype->upper;
		count = &ctype->upper_count;
		capacity = &ctype->upper_capacity;
		defined = &ctype->upper_defined;
	} else {
		pairs = &ctype->lower;
		count = &ctype->lower_count;
		capacity = &ctype->lower_capacity;
		defined = &ctype->lower_defined;
	}
	if (*defined) {
		fprintf(stderr, "localedef: a case mapping is given twice\n");
		return CTYPE_ERROR;
	}
	*defined = 1;

	/* Reads each pair. */
	cursor = skip_blanks(value);
	for (;;) {
		if (*cursor != '(')
			return CTYPE_ERROR;
		cursor = skip_blanks(cursor + 1);
		if (symbol_read(map, escape, &cursor, &from) != 0)
			return CTYPE_ERROR;
		cursor = skip_blanks(cursor);
		if (*cursor != ',')
			return CTYPE_ERROR;
		cursor = skip_blanks(cursor + 1);
		if (symbol_read(map, escape, &cursor, &to) != 0)
			return CTYPE_ERROR;
		cursor = skip_blanks(cursor);
		if (*cursor != ')')
			return CTYPE_ERROR;
		if (pair_add(pairs, count, capacity, from, to) != 0)
			return CTYPE_LIMIT;

		/* Goes on after a semicolon, or ends at the end of the value. */
		cursor = skip_blanks(cursor + 1);
		if (*cursor == '\0')
			break;
		if (*cursor != ';')
			return CTYPE_ERROR;
		cursor = skip_blanks(cursor + 1);
	}

	/* Succeeded: the mapping is read. */
	return CTYPE_OK;
}

/*
 * Adds what the standard supplies for a class the source did not write:
 * the digits for digit, 0-9A-Fa-f for xdigit, and the space and the tab for
 * blank.  The space is also always a printing character.
 *
 * Every supported coded character set has the ASCII characters at their
 * ASCII values, so the values are written directly.
 */
static int
defaults_add(
	struct ctype_source *ctype)
{
	/* The digits. */
	if ((ctype->defined & (1U << CTYPE_INDEX_DIGIT)) == 0) {
		if (range_add(ctype, 0x30U, 0x39U, CTYPE_INDEX_DIGIT) != 0)
			return -1;
	}

	/* The hexadecimal digits. */
	if ((ctype->defined & (1U << CTYPE_INDEX_XDIGIT)) == 0) {
		if (range_add(ctype, 0x30U, 0x39U, CTYPE_INDEX_XDIGIT) != 0)
			return -1;
		if (range_add(ctype, 0x41U, 0x46U, CTYPE_INDEX_XDIGIT) != 0)
			return -1;
		if (range_add(ctype, 0x61U, 0x66U, CTYPE_INDEX_XDIGIT) != 0)
			return -1;
	}

	/* The blanks: the space and the tab. */
	if ((ctype->defined & (1U << CTYPE_INDEX_BLANK)) == 0) {
		if (range_add(ctype, 0x20U, 0x20U, CTYPE_INDEX_BLANK) != 0)
			return -1;
		if (range_add(ctype, 0x09U, 0x09U, CTYPE_INDEX_BLANK) != 0)
			return -1;
	}

	/* The space prints, whatever the source says. */
	if (range_add(ctype, 0x20U, 0x20U, CTYPE_INDEX_PRINT) != 0)
		return -1;

	/* Succeeded: the defaults are added. */
	return 0;
}

/* Orders the events of the sweep by position. */
static int
event_compare(
	const void *left,
	const void *right)
{
	const struct ctype_event *a;
	const struct ctype_event *b;

	/* Compares the positions. */
	a = left;
	b = right;
	if (a->position < b->position)
		return -1;
	if (a->position > b->position)
		return 1;

	/* Succeeded: the events are at the same position. */
	return 0;
}

/* Orders the pairs of a mapping by their first character. */
static int
pair_compare(
	const void *left,
	const void *right)
{
	const struct ctype_pair *a;
	const struct ctype_pair *b;

	/* Compares the characters that are mapped. */
	a = left;
	b = right;
	if (a->from < b->from)
		return -1;
	if (a->from > b->from)
		return 1;
	if (a->to < b->to)
		return -1;
	if (a->to > b->to)
		return 1;

	/* Succeeded: the pairs are the same. */
	return 0;
}

/* Orders the pairs of an inverted mapping by what they map to. */
static int
pair_inverse_compare(
	const void *left,
	const void *right)
{
	const struct ctype_pair *a;
	const struct ctype_pair *b;

	/* Compares the characters that are reached, then the ones they come from. */
	a = left;
	b = right;
	if (a->to < b->to)
		return -1;
	if (a->to > b->to)
		return 1;
	if (a->from < b->from)
		return -1;
	if (a->from > b->from)
		return 1;

	/* Succeeded: the pairs are the same. */
	return 0;
}

/*
 * Puts the runs of every class together into the table of classes.
 *
 * The runs are swept from the lowest character to the highest, keeping the
 * classes of the character at hand.  Where the classes change, the classes
 * that follow from them are added (the standard puts the letters among the
 * alphabetic characters, those among the graphic ones, and so on), the
 * rules about which classes may not meet are checked, and the stretch is
 * written, joined to the one before it when both have the same classes.
 */
static enum ctype_status
classes_build(
	struct ctype_source *ctype,
	unsigned char **table,
	size_t *size)
{
	struct ctype_event *events;
	struct ctype_range *output;
	size_t event_count;
	size_t output_count;
	size_t index;
	size_t next;
	size_t position;
	int counts[CTYPE_CLASS_MAX];
	uint32_t mask;
	uint32_t closed;
	uint32_t at;
	enum ctype_status status;

	/* Makes two events of each run: where it starts and where it ends. */
	event_count = ctype->range_count * 2U;
	events = malloc(event_count * sizeof(*events));
	output = malloc((event_count + 1U) * sizeof(*output));
	if (events == NULL || output == NULL) {
		free(events);
		free(output);
		return CTYPE_ERROR;
	}
	for (index = 0; index < ctype->range_count; index++) {
		events[index * 2U].position = ctype->ranges[index].first;
		events[index * 2U].bit = ctype->ranges[index].bit;
		events[index * 2U].delta = 1;
		events[index * 2U + 1U].position = ctype->ranges[index].last + 1U;
		events[index * 2U + 1U].bit = ctype->ranges[index].bit;
		events[index * 2U + 1U].delta = -1;
	}
	qsort(events, event_count, sizeof(*events), event_compare);

	/* Sweeps the events, one position at a time. */
	memset(counts, 0, sizeof(counts));
	output_count = 0;
	status = CTYPE_OK;
	index = 0;
	while (index < event_count) {
		at = events[index].position;
		next = index;
		while (next < event_count && events[next].position == at) {
			counts[events[next].bit] += events[next].delta;
			next++;
		}
		index = next;

		/* The classes of the characters from here to the next event. */
		mask = 0;
		for (position = 0; position < CTYPE_CLASS_MAX; position++) {
			if (counts[position] > 0)
				mask |= 1U << position;
		}
		if (mask == 0)
			continue;

		/* The blanks are spaces. */
		closed = mask;
		if ((closed & CTYPE_BLANK) != 0)
			closed |= CTYPE_SPACE;

		/* An upper or lower case letter is not a control, a digit, punctuation or a space. */
		if ((closed & (CTYPE_UPPER | CTYPE_LOWER)) != 0 &&
		    (closed & (CTYPE_CNTRL | CTYPE_DIGIT | CTYPE_PUNCT | CTYPE_SPACE)) != 0) {
			fprintf(stderr, "localedef: U+%04X is a letter of one case and also a control, digit, punctuation or space\n", (unsigned)at);
			status = CTYPE_ERROR;
			break;
		}

		/* The letters are alphabetic; what is alphabetic, a digit or punctuation is graphic; what is graphic prints. */
		if ((closed & (CTYPE_UPPER | CTYPE_LOWER)) != 0)
			closed |= CTYPE_ALPHA;
		if ((closed & (CTYPE_ALPHA | CTYPE_DIGIT | CTYPE_PUNCT | CTYPE_XDIGIT)) != 0)
			closed |= CTYPE_GRAPH;
		if ((closed & CTYPE_GRAPH) != 0)
			closed |= CTYPE_PRINT;

		/* Takes the stretch up to the next event, joined to the previous one when they are alike. */
		if (output_count > 0 &&
		    output[output_count - 1U].last + 1U == at &&
		    output[output_count - 1U].bit == closed) {
			output[output_count - 1U].last = events[index].position - 1U;
		} else {
			output[output_count].first = at;
			output[output_count].last = events[index].position - 1U;
			output[output_count].bit = closed;
			output_count++;
		}
	}
	free(events);
	if (status != CTYPE_OK) {
		free(output);
		return status;
	}

	/* Writes the table: a count, then {first, last, mask} for each stretch. */
	*size = 4U + output_count * 12U;
	*table = malloc(*size);
	if (*table == NULL) {
		free(output);
		return CTYPE_ERROR;
	}
	kern_locale_put32(*table, (uint32_t)output_count);
	for (index = 0; index < output_count; index++) {
		kern_locale_put32(*table + 4U + index * 12U, output[index].first);
		kern_locale_put32(*table + 8U + index * 12U, output[index].last);
		kern_locale_put32(*table + 12U + index * 12U, output[index].bit);
	}
	free(output);

	/* Succeeded: the table of classes is built. */
	return CTYPE_OK;
}

/*
 * Builds the table of class names: a count, then each name and its NUL,
 * padded with NULs to a multiple of 4 bytes.
 */
static unsigned char *
names_build(
	const struct ctype_source *ctype,
	size_t *size)
{
	unsigned char *table;
	size_t length;
	size_t index;
	size_t position;

	/* Adds up the names. */
	length = 4U;
	for (index = 0; index < ctype->name_count; index++)
		length += strlen(ctype->names[index]) + 1U;
	*size = (length + 3U) & ~(size_t)3U;

	/* Writes the count and the names, leaving the padding NUL. */
	table = calloc(1, *size);
	if (table == NULL)
		return NULL;
	kern_locale_put32(table, ctype->name_count);
	position = 4U;
	for (index = 0; index < ctype->name_count; index++) {
		length = strlen(ctype->names[index]) + 1U;
		memcpy(table + position, ctype->names[index], length);
		position += length;
	}

	/* Succeeded: the names are written. */
	return table;
}

/* Writes a mapping as a table: a count, then {from, to} for each pair. */
static unsigned char *
pairs_encode(
	const struct ctype_pair *pairs,
	size_t count,
	size_t *size)
{
	unsigned char *table;
	size_t index;

	/* Allocates the table. */
	*size = 4U + count * 8U;
	table = malloc(*size);
	if (table == NULL)
		return NULL;

	/* Writes the count and the pairs. */
	kern_locale_put32(table, (uint32_t)count);
	for (index = 0; index < count; index++) {
		kern_locale_put32(table + 4U + index * 8U, pairs[index].from);
		kern_locale_put32(table + 8U + index * 8U, pairs[index].to);
	}

	/* Succeeded: the mapping is written. */
	return table;
}

/*
 * Builds one case mapping.
 *
 * A mapping the source wrote is sorted and must give each character one
 * partner.  A mapping it did not write is the letters of the ASCII range;
 * the lower case mapping of a source that wrote only the upper case one is
 * the inverse of it.
 */
static enum ctype_status
pairs_build(
	struct ctype_source *ctype,
	int upper,
	unsigned char **table,
	size_t *size)
{
	struct ctype_pair *pairs;
	size_t count;
	size_t index;
	size_t kept;
	uint32_t letter;
	int own;

	/* Takes the pairs the source wrote, if it wrote the mapping. */
	pairs = NULL;
	own = 0;
	if (upper && ctype->upper_defined) {
		pairs = ctype->upper;
		count = ctype->upper_count;
	} else if (!upper && ctype->lower_defined) {
		pairs = ctype->lower;
		count = ctype->lower_count;
	} else if (!upper && ctype->upper_defined) {
		/* The inverse of the upper case mapping. */
		count = ctype->upper_count;
		pairs = malloc((count != 0 ? count : 1U) * sizeof(*pairs));
		if (pairs == NULL)
			return CTYPE_ERROR;
		own = 1;
		for (index = 0; index < count; index++) {
			pairs[index].from = ctype->upper[index].to;
			pairs[index].to = ctype->upper[index].from;
		}
		if (count > 1U)
			qsort(pairs, count, sizeof(*pairs), pair_inverse_compare);

		/* Keeps the first character that reaches each one. */
		kept = 0;
		for (index = 0; index < count; index++) {
			if (kept > 0 && pairs[kept - 1U].from == pairs[index].from)
				continue;
			pairs[kept++] = pairs[index];
		}
		count = kept;
	} else {
		/* The letters of the ASCII range. */
		count = 26U;
		pairs = malloc(count * sizeof(*pairs));
		if (pairs == NULL)
			return CTYPE_ERROR;
		own = 1;
		for (letter = 0; letter < 26U; letter++) {
			pairs[letter].from = (upper ? 0x61U : 0x41U) + letter;
			pairs[letter].to = (upper ? 0x41U : 0x61U) + letter;
		}
	}

	/* Sorts the pairs by the character they map, and refuses a character given two partners. */
	if (count > 1U)
		qsort(pairs, count, sizeof(*pairs), pair_compare);
	for (index = 1; index < count; index++) {
		if (pairs[index].from == pairs[index - 1U].from) {
			fprintf(stderr, "localedef: U+%04X has two partners\n", (unsigned)pairs[index].from);
			if (own)
				free(pairs);
			return CTYPE_ERROR;
		}
	}

	/* Writes the table. */
	*table = pairs_encode(pairs, count, size);
	if (own)
		free(pairs);
	if (*table == NULL)
		return CTYPE_ERROR;

	/* Succeeded: the mapping is built. */
	return CTYPE_OK;
}
