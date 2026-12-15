/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the LC_COLLATE category of a locale source (XBD 7.3.2) and builds the
 * binary tables of the locale record: the levels of the collating sequence
 * and what each does, the weights of the characters, and the collating
 * elements.
 *
 * Every symbol of the ordered lines (a character, a collating element or a
 * collating symbol) is numbered from 1 in the order it appears.  A weight of
 * a level is the number of the symbol the line gives for that level, its own
 * number when the line gives none, and 0 for IGNORE.
 */

#include "userland/base/localedef/localedef.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/libc/locale-format.h"

/*
 * The most ordered lines a source may have, ranges included.
 *
 * Each costs memory while the source is read, so a source that orders more is
 * refused instead of growing without bound.
 */
#define COLLATE_LINE_MAX		4194304U

/* The most collating elements and symbols a source may declare. */
#define COLLATE_NAME_MAX		65536U

/* The most characters of one collating element. */
#define COLLATE_ELEMENT_CHARS_MAX	32U

/* The longest symbolic name, and the longest one item of a line. */
#define COLLATE_NAME_LENGTH		256U
#define COLLATE_ITEM_LENGTH		1024U

/* The largest code point of ISO/IEC 10646. */
#define COLLATE_CODEPOINT_MAX		0x10ffffU

/* The bits of a level's directive in the record. */
#define COLLATE_DIRECTIVE_BACKWARD	1U
#define COLLATE_DIRECTIVE_POSITION	2U

/* What an ordered line orders. */
enum collate_line_kind {
	COLLATE_LINE_CHAR,
	COLLATE_LINE_NAME,
	COLLATE_LINE_UNDEFINED
};

/* What a weight of a level is made from. */
enum collate_ref_kind {
	COLLATE_REF_OWN,
	COLLATE_REF_IGNORE,
	COLLATE_REF_CHAR,
	COLLATE_REF_NAME
};

/*
 * One weight a line gives, before the symbol it names has a number.
 *
 * A character is named by its code point and a collating element or symbol by
 * its place in the table of names.
 */
struct collate_ref {
	uint32_t kind;
	uint32_t value;
};

/*
 * One line of the order: the symbol it orders and the weights it gives.
 *
 * The number of the symbol is the place of its line, counting from 1.
 */
struct collate_line {
	uint32_t kind;
	uint32_t value;
	struct collate_ref refs[COLLATE_LEVEL_MAX];
};

/*
 * One collating element or collating symbol the source declared.
 *
 * An element has the characters it stands for; a symbol has none.  The line
 * that orders it is found when the order is read.
 */
struct collate_name {
	char *name;
	uint32_t *sequence;
	uint32_t length;
	int has_line;
	uint32_t line;
};

/* A character of the order and the line that orders it, to find it by code point. */
struct collate_index {
	uint32_t codepoint;
	uint32_t line;
};

/* A collating element of the order, to write the elements sorted by their characters. */
struct collate_element {
	const uint32_t *sequence;
	uint32_t length;
	uint32_t line;
};

/*
 * What the source said in its LC_COLLATE category.
 *
 * It lives from the start of the command to its end.  A source with no order
 * leaves it unused and no table is written.
 */
struct collate_source {
	unsigned levels;
	unsigned directives[COLLATE_LEVEL_MAX];
	int started;
	int in_order;
	int pending_ellipsis;
	int has_undefined;
	struct collate_name *names;
	size_t name_count;
	size_t name_capacity;
	struct collate_line *lines;
	size_t line_count;
	size_t line_capacity;
};

static const char *skip_blanks(const char *cursor);
static int name_read(int escape, const char **cursor, char *name, size_t size, size_t *length);
static size_t name_find(const struct collate_source *collate, const char *name, int *found);
static int symbol_resolve(const struct collate_source *collate, const struct charmap *map, const char *name, size_t length, uint32_t *kind, uint32_t *value);
static int name_add(struct collate_source *collate, const char *name, uint32_t *sequence, uint32_t length);
static int line_add(struct collate_source *collate, uint32_t kind, uint32_t value, const struct collate_ref refs[COLLATE_LEVEL_MAX]);
static enum collate_status order_start(struct collate_source *collate, const char *value);
static enum collate_status order_end(struct collate_source *collate, const char *value);
static int directive_parse(const char *text, size_t length, unsigned *directive);
static enum collate_status symbol_declare(struct collate_source *collate, const struct charmap *map, int escape, const char *value);
static enum collate_status element_declare(struct collate_source *collate, const struct charmap *map, int escape, const char *value);
static enum collate_status line_parse(struct collate_source *collate, const struct charmap *map, int escape, const char *keyword, const char *value);
static enum collate_status weights_parse(struct collate_source *collate, const struct charmap *map, int escape, const char *value, struct collate_ref refs[COLLATE_LEVEL_MAX]);
static enum collate_status weight_parse(struct collate_source *collate, const struct charmap *map, int escape, char *item, struct collate_ref *ref);
static enum collate_status range_add(struct collate_source *collate, uint32_t first, uint32_t last);
static int index_compare(const void *left, const void *right);
static int element_compare(const void *left, const void *right);
static int index_find(const struct collate_index *index, size_t count, uint32_t codepoint, uint32_t *line);
static enum collate_status weights_resolve(const struct collate_source *collate, const struct collate_index *index, size_t count, uint32_t *weights);
static void totality_check(const struct collate_source *collate, const struct charmap *map, const struct collate_index *index, size_t count, int *warnings);
static unsigned char *header_build(const struct collate_source *collate, size_t *size);
static unsigned char *chars_build(const struct collate_source *collate, const struct collate_index *index, size_t count, const uint32_t *weights, size_t *size);
static enum collate_status elements_build(const struct collate_source *collate, const uint32_t *weights, unsigned char **table, size_t *size);
static size_t utf8_encode(uint32_t codepoint, unsigned char *output);

/*
 * Creates the state for the LC_COLLATE category of one source.
 *
 * Returns the state, or NULL when memory is short.
 */
struct collate_source *
collate_source_new(void)
{
	struct collate_source *collate;

	/* Allocates the state, empty. */
	collate = calloc(1, sizeof(*collate));
	if (collate == NULL)
		return NULL;

	/* A source with no directive has one forward level. */
	collate->levels = 1;

	/* Succeeded: the state is ready for the keywords of the category. */
	return collate;
}

/* Frees the state of the LC_COLLATE category. */
void
collate_source_free(
	struct collate_source *collate)
{
	size_t index;

	/* Does nothing for a state that was never made. */
	if (collate == NULL)
		return;

	/* Frees the names, then the lines. */
	for (index = 0; index < collate->name_count; index++) {
		free(collate->names[index].name);
		free(collate->names[index].sequence);
	}
	free(collate->names);
	free(collate->lines);
	free(collate);
}

/*
 * Reads one keyword or line of the LC_COLLATE category.
 *
 * Before the order, the keywords are collating-element and collating-symbol;
 * order_start opens the order, whose lines are read up to order_end.  Returns
 * COLLATE_NOT_COLLATE for any other keyword outside the order, so that the
 * caller can try its own, and otherwise whether the line was read.
 */
enum collate_status
collate_keyword(
	struct collate_source *collate,
	const struct charmap *map,
	int escape,
	const char *keyword,
	const char *value)
{
	enum collate_status status;

	/* Opens and closes the order. */
	if (strcmp(keyword, "order_start") == 0) {
		status = order_start(collate, value);
		return status;
	}
	if (strcmp(keyword, "order_end") == 0) {
		status = order_end(collate, value);
		return status;
	}

	/* Every line inside the order is a line of the order. */
	if (collate->in_order) {
		status = line_parse(collate, map, escape, keyword, value);
		return status;
	}

	/* Declares a collating symbol or element, which comes before the order. */
	if (strcmp(keyword, "collating-symbol") == 0 ||
	    strcmp(keyword, "collating-element") == 0) {
		if (collate->started) {
			fprintf(stderr, "localedef: %s comes after order_start\n", keyword);
			return COLLATE_ERROR;
		}
		if (strcmp(keyword, "collating-symbol") == 0)
			status = symbol_declare(collate, map, escape, value);
		else
			status = element_declare(collate, map, escape, value);
		return status;
	}

	/* Any other keyword is not the category's own. */
	return COLLATE_NOT_COLLATE;
}

/*
 * Finishes the category: resolves the weights and builds the tables.
 *
 * Every table is returned in new memory, in the order of the keys of the
 * record, and the caller frees them.  A source with no order gives no table
 * (all NULL).  A character of the map that the order leaves out, with no
 * UNDEFINED to take it, is a warning; the number of warnings is added to
 * the count the caller gives.
 */
enum collate_status
collate_finish(
	struct collate_source *collate,
	const struct charmap *map,
	unsigned char *tables[COLLATE_TABLE_COUNT],
	size_t sizes[COLLATE_TABLE_COUNT],
	int *warnings)
{
	struct collate_index *index;
	uint32_t *weights;
	enum collate_status status;
	size_t count;
	size_t position;
	unsigned slot;

	/* Starts with no table. */
	for (slot = 0; slot < COLLATE_TABLE_COUNT; slot++) {
		tables[slot] = NULL;
		sizes[slot] = 0;
	}

	/* An order that was opened must be closed. */
	if (collate->in_order) {
		fprintf(stderr, "localedef: LC_COLLATE: order_end is missing\n");
		return COLLATE_ERROR;
	}

	/* A category with no ordered line writes no table. */
	if (!collate->started || collate->line_count == 0)
		return COLLATE_OK;

	/* Sorts the characters of the order by code point; a character in the order twice is an error. */
	index = malloc(collate->line_count * sizeof(*index));
	weights = malloc(collate->line_count * collate->levels * sizeof(*weights));
	if (index == NULL || weights == NULL) {
		free(index);
		free(weights);
		return COLLATE_ERROR;
	}
	count = 0;
	for (position = 0; position < collate->line_count; position++) {
		if (collate->lines[position].kind != COLLATE_LINE_CHAR)
			continue;
		index[count].codepoint = collate->lines[position].value;
		index[count].line = (uint32_t)position;
		count++;
	}
	qsort(index, count, sizeof(*index), index_compare);
	for (position = 1; position < count; position++) {
		if (index[position].codepoint == index[position - 1U].codepoint) {
			fprintf(stderr, "localedef: LC_COLLATE: U+%04lX is ordered twice\n",
				(unsigned long)index[position].codepoint);
			status = COLLATE_ERROR;
			goto done;
		}
	}

	/* Gives every weight its number. */
	status = weights_resolve(collate, index, count, weights);
	if (status != COLLATE_OK)
		goto done;

	/* Warns about characters that the order cannot place. */
	totality_check(collate, map, index, count, warnings);

	/* Builds the header, the characters and the collating elements. */
	tables[0] = header_build(collate, &sizes[0]);
	tables[1] = chars_build(collate, index, count, weights, &sizes[1]);
	status = elements_build(collate, weights, &tables[2], &sizes[2]);
	if (status == COLLATE_OK && (tables[0] == NULL || tables[1] == NULL))
		status = COLLATE_ERROR;
	if (status != COLLATE_OK) {
		for (slot = 0; slot < COLLATE_TABLE_COUNT; slot++) {
			free(tables[slot]);
			tables[slot] = NULL;
			sizes[slot] = 0;
		}
	}

done:
	free(index);
	free(weights);

	/* Reports whether the tables were built. */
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
 * Reads a symbolic name in angle brackets.
 *
 * The cursor is on the opening bracket and is left after the closing one.
 * The escape character quotes a bracket inside the name.  Returns 0, or -1
 * for a name that is not closed, is empty, or does not fit.
 */
static int
name_read(
	int escape,
	const char **cursor,
	char *name,
	size_t size,
	size_t *length)
{
	const char *position;
	size_t count;

	/* The symbol must start with an opening bracket. */
	if (**cursor != '<')
		return -1;

	/* Collects the name up to the closing bracket. */
	position = *cursor + 1;
	count = 0;
	while (*position != '\0' && *position != '>') {
		if ((unsigned char)*position == (unsigned char)escape &&
		    position[1] != '\0')
			position++;
		if (count == size - 1U)
			return -1;
		name[count++] = *position++;
	}
	if (*position != '>' || count == 0)
		return -1;
	name[count] = '\0';

	/* Succeeded: the cursor is past the symbol. */
	*cursor = position + 1;
	*length = count;
	return 0;
}

/*
 * Finds a declared name in the sorted table of names.
 *
 * Returns the place of the name, and 1 in found; when there is no such name,
 * the place it would take and 0.
 */
static size_t
name_find(
	const struct collate_source *collate,
	const char *name,
	int *found)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	low = 0;
	high = collate->name_count;

	/* Searches the names, which are sorted. */
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = strcmp(name, collate->names[middle].name);
		if (order < 0) {
			high = middle;
		} else if (order > 0) {
			low = middle + 1U;
		} else {
			*found = 1;
			return middle;
		}
	}

	/* The name is not declared. */
	*found = 0;
	return low;
}

/*
 * Finds what a symbolic name stands for: a collating element or symbol that
 * the source declared, else a character of the map.
 *
 * Returns 0 with the kind (a name or a character) and its value, or -1.
 */
static int
symbol_resolve(
	const struct collate_source *collate,
	const struct charmap *map,
	const char *name,
	size_t length,
	uint32_t *kind,
	uint32_t *value)
{
	size_t place;
	int found;

	/* A declared name comes first. */
	place = name_find(collate, name, &found);
	if (found) {
		*kind = COLLATE_REF_NAME;
		*value = (uint32_t)place;
		return 0;
	}

	/* Else a character of the map. */
	if (charmap_lookup(map, name, length, value) != 0)
		return -1;
	if (*value > COLLATE_CODEPOINT_MAX)
		return -1;
	*kind = COLLATE_REF_CHAR;

	/* Succeeded: a character. */
	return 0;
}

/*
 * Declares a name (a collating symbol, or an element with its characters).
 *
 * Takes over the sequence.  Returns 0, 1 when there are too many names, or
 * -1 when memory is short or the name is declared already.
 */
static int
name_add(
	struct collate_source *collate,
	const char *name,
	uint32_t *sequence,
	uint32_t length)
{
	struct collate_name *grown;
	size_t capacity;
	size_t place;
	int found;

	/* A name is declared once. */
	place = name_find(collate, name, &found);
	if (found)
		return -1;
	if (collate->name_count >= COLLATE_NAME_MAX)
		return 1;

	/* Makes room for one more name. */
	if (collate->name_count == collate->name_capacity) {
		capacity = collate->name_capacity != 0 ? collate->name_capacity * 2U : 16U;
		grown = realloc(collate->names, capacity * sizeof(*grown));
		if (grown == NULL)
			return -1;
		collate->names = grown;
		collate->name_capacity = capacity;
	}

	/* Keeps the table sorted. */
	memmove(collate->names + place + 1U, collate->names + place,
		(collate->name_count - place) * sizeof(*collate->names));
	collate->names[place].name = strdup(name);
	if (collate->names[place].name == NULL) {
		memmove(collate->names + place, collate->names + place + 1U,
			(collate->name_count - place) * sizeof(*collate->names));
		return -1;
	}
	collate->names[place].sequence = sequence;
	collate->names[place].length = length;
	collate->names[place].has_line = 0;
	collate->names[place].line = 0;
	collate->name_count++;

	/* Succeeded: the name is declared. */
	return 0;
}

/*
 * Adds a line to the order.
 *
 * Returns 0, 1 when the order has more lines than the limit, or -1 when
 * memory is short.
 */
static int
line_add(
	struct collate_source *collate,
	uint32_t kind,
	uint32_t value,
	const struct collate_ref refs[COLLATE_LEVEL_MAX])
{
	struct collate_line *grown;
	struct collate_line *line;
	size_t capacity;
	unsigned level;

	/* Refuses an order that has more lines than the limit. */
	if (collate->line_count >= COLLATE_LINE_MAX)
		return 1;

	/* Makes room for one more line. */
	if (collate->line_count == collate->line_capacity) {
		capacity = collate->line_capacity != 0 ? collate->line_capacity * 2U : 256U;
		grown = realloc(collate->lines, capacity * sizeof(*grown));
		if (grown == NULL)
			return -1;
		collate->lines = grown;
		collate->line_capacity = capacity;
	}

	/* Stores the line. */
	line = &collate->lines[collate->line_count];
	line->kind = kind;
	line->value = value;
	for (level = 0; level < COLLATE_LEVEL_MAX; level++) {
		if (refs != NULL) {
			line->refs[level] = refs[level];
		} else {
			line->refs[level].kind = COLLATE_REF_OWN;
			line->refs[level].value = 0;
		}
	}
	collate->line_count++;

	/* Succeeded: the line is kept. */
	return 0;
}

/*
 * Opens the order: reads the directives, one for each level.
 *
 * A directive is forward, backward, position or two of them with a comma (not
 * forward with backward); levels are separated by semicolons.  A source with
 * no directive has one forward level.  More levels than the C library keeps
 * is a limit.
 */
static enum collate_status
order_start(
	struct collate_source *collate,
	const char *value)
{
	const char *cursor;
	const char *end;
	unsigned directive;
	unsigned level;

	/* The order is opened once. */
	if (collate->started) {
		fprintf(stderr, "localedef: order_start is given twice\n");
		return COLLATE_ERROR;
	}

	/* Reads the directive of each level. */
	cursor = skip_blanks(value);
	level = 0;
	if (*cursor == '\0') {
		collate->levels = 1;
		collate->directives[0] = 0;
	} else {
		for (;;) {
			end = cursor;
			while (*end != '\0' && *end != ';')
				end++;
			if (level == COLLATE_LEVEL_MAX) {
				fprintf(stderr, "localedef: more than %u levels of weights\n", COLLATE_LEVEL_MAX);
				return COLLATE_LIMIT;
			}
			if (directive_parse(cursor, (size_t)(end - cursor), &directive) != 0) {
				fprintf(stderr, "localedef: bad order_start directive\n");
				return COLLATE_ERROR;
			}
			collate->directives[level++] = directive;
			if (*end == '\0')
				break;
			cursor = end + 1;
		}
		collate->levels = level;
	}

	/* Succeeded: the order is open. */
	collate->started = 1;
	collate->in_order = 1;
	return COLLATE_OK;
}

/* Closes the order. */
static enum collate_status
order_end(
	struct collate_source *collate,
	const char *value)
{
	/* The line has no operand, and closes an order that is open. */
	if (*skip_blanks(value) != '\0' || !collate->in_order) {
		fprintf(stderr, "localedef: order_end does not close an order\n");
		return COLLATE_ERROR;
	}

	/* The three dots must have a character after them. */
	if (collate->pending_ellipsis) {
		fprintf(stderr, "localedef: the order ends after '...'\n");
		return COLLATE_ERROR;
	}

	/* Succeeded: the order is closed. */
	collate->in_order = 0;
	return COLLATE_OK;
}

/*
 * Reads the directive of one level: the words forward, backward and position,
 * separated by commas.  Returns 0 and the bits, or -1.
 */
static int
directive_parse(
	const char *text,
	size_t length,
	unsigned *directive)
{
	char word[16];
	size_t count;
	size_t start;
	size_t position;
	unsigned bits;
	int direction;

	bits = 0;
	direction = 0;
	start = 0;

	/* Reads the words of the directive. */
	for (;;) {
		position = start;
		while (position < length && text[position] != ',')
			position++;

		/* Trims the blanks around the word. */
		while (start < position && (text[start] == ' ' || text[start] == '\t'))
			start++;
		count = position;
		while (count > start && (text[count - 1U] == ' ' || text[count - 1U] == '\t'))
			count--;
		if (count - start == 0 || count - start >= sizeof(word))
			return -1;
		memcpy(word, text + start, count - start);
		word[count - start] = '\0';

		/* Takes the direction or the position. */
		if (strcmp(word, "forward") == 0) {
			if (direction != 0 && direction != 1)
				return -1;
			direction = 1;
		} else if (strcmp(word, "backward") == 0) {
			if (direction != 0 && direction != 2)
				return -1;
			direction = 2;
			bits |= COLLATE_DIRECTIVE_BACKWARD;
		} else if (strcmp(word, "position") == 0) {
			bits |= COLLATE_DIRECTIVE_POSITION;
		} else {
			return -1;
		}
		if (position >= length)
			break;
		start = position + 1U;
	}

	/* Succeeded: the bits of the level. */
	*directive = bits;
	return 0;
}

/* Declares a collating symbol: a name that has a place in the order and is no character. */
static enum collate_status
symbol_declare(
	struct collate_source *collate,
	const struct charmap *map,
	int escape,
	const char *value)
{
	char name[COLLATE_NAME_LENGTH];
	const char *cursor;
	size_t length;
	uint32_t codepoint;
	int added;

	/* Reads the name; nothing follows it. */
	cursor = skip_blanks(value);
	if (name_read(escape, &cursor, name, sizeof(name), &length) != 0 ||
	    *skip_blanks(cursor) != '\0') {
		fprintf(stderr, "localedef: bad collating-symbol\n");
		return COLLATE_ERROR;
	}

	/* The name must not be a character of the map. */
	if (charmap_lookup(map, name, length, &codepoint) == 0) {
		fprintf(stderr, "localedef: collating-symbol <%s> is a character\n", name);
		return COLLATE_ERROR;
	}

	/* Declares it. */
	added = name_add(collate, name, NULL, 0);
	if (added > 0) {
		fprintf(stderr, "localedef: more than %u collating names\n", COLLATE_NAME_MAX);
		return COLLATE_LIMIT;
	}
	if (added < 0) {
		fprintf(stderr, "localedef: collating-symbol <%s> is declared twice\n", name);
		return COLLATE_ERROR;
	}

	/* Succeeded: the symbol is declared. */
	return COLLATE_OK;
}

/*
 * Declares a collating element: <name> from "<c><h>".
 *
 * The characters are symbols of the map; there are at least two and at most
 * COLLATE_ELEMENT_CHARS_MAX.
 */
static enum collate_status
element_declare(
	struct collate_source *collate,
	const struct charmap *map,
	int escape,
	const char *value)
{
	char name[COLLATE_NAME_LENGTH];
	char part[COLLATE_NAME_LENGTH];
	const char *cursor;
	uint32_t *sequence;
	size_t length;
	size_t part_length;
	uint32_t codepoint;
	uint32_t count;
	int added;

	sequence = NULL;

	/* Reads the name, then the word from. */
	cursor = skip_blanks(value);
	if (name_read(escape, &cursor, name, sizeof(name), &length) != 0)
		goto bad;
	if (charmap_lookup(map, name, length, &codepoint) == 0) {
		fprintf(stderr, "localedef: collating-element <%s> is a character\n", name);
		return COLLATE_ERROR;
	}
	if (*cursor != ' ' && *cursor != '\t')
		goto bad;
	cursor = skip_blanks(cursor);
	if (strncmp(cursor, "from", 4) != 0 || (cursor[4] != ' ' && cursor[4] != '\t'))
		goto bad;
	cursor = skip_blanks(cursor + 4);

	/* Reads the quoted characters. */
	if (*cursor != '"')
		goto bad;
	cursor++;
	sequence = malloc(COLLATE_ELEMENT_CHARS_MAX * sizeof(*sequence));
	if (sequence == NULL)
		return COLLATE_ERROR;
	count = 0;
	while (*cursor == '<') {
		if (count == COLLATE_ELEMENT_CHARS_MAX) {
			free(sequence);
			fprintf(stderr, "localedef: collating-element <%s> has more than %u characters\n", name, COLLATE_ELEMENT_CHARS_MAX);
			return COLLATE_LIMIT;
		}
		if (name_read(escape, &cursor, part, sizeof(part), &part_length) != 0)
			goto bad;
		if (charmap_lookup(map, part, part_length, &codepoint) != 0 ||
		    codepoint > COLLATE_CODEPOINT_MAX ||
		    (codepoint >= 0xd800U && codepoint <= 0xdfffU))
			goto bad;
		sequence[count++] = codepoint;
	}
	if (*cursor != '"' || *skip_blanks(cursor + 1) != '\0' || count < 2U)
		goto bad;

	/* Declares it; the sequence belongs to the table of names from here. */
	added = name_add(collate, name, sequence, count);
	if (added > 0) {
		free(sequence);
		fprintf(stderr, "localedef: more than %u collating names\n", COLLATE_NAME_MAX);
		return COLLATE_LIMIT;
	}
	if (added < 0) {
		free(sequence);
		fprintf(stderr, "localedef: collating-element <%s> is declared twice\n", name);
		return COLLATE_ERROR;
	}

	/* Succeeded: the element is declared. */
	return COLLATE_OK;

bad:
	free(sequence);
	fprintf(stderr, "localedef: bad collating-element\n");
	return COLLATE_ERROR;
}

/*
 * Reads one line of the order.
 *
 * A line is UNDEFINED, three dots (every character between the previous line
 * and the next), or a symbol with the weights it gives.
 */
static enum collate_status
line_parse(
	struct collate_source *collate,
	const struct charmap *map,
	int escape,
	const char *keyword,
	const char *value)
{
	struct collate_ref refs[COLLATE_LEVEL_MAX];
	char name[COLLATE_NAME_LENGTH];
	const char *cursor;
	enum collate_status status;
	size_t length;
	uint32_t kind;
	uint32_t symbol;
	uint32_t previous;
	int added;

	/* UNDEFINED orders the characters that no line orders; it gives no weight. */
	if (strcmp(keyword, "UNDEFINED") == 0) {
		if (*skip_blanks(value) != '\0' || collate->has_undefined ||
		    collate->pending_ellipsis) {
			fprintf(stderr, "localedef: bad UNDEFINED line\n");
			return COLLATE_ERROR;
		}
		added = line_add(collate, COLLATE_LINE_UNDEFINED, 0, NULL);
		if (added != 0)
			return added > 0 ? COLLATE_LIMIT : COLLATE_ERROR;
		collate->has_undefined = 1;
		return COLLATE_OK;
	}

	/* Three dots follow a character and are followed by one. */
	if (strcmp(keyword, "...") == 0) {
		if (*skip_blanks(value) != '\0' || collate->pending_ellipsis ||
		    collate->line_count == 0 ||
		    collate->lines[collate->line_count - 1U].kind != COLLATE_LINE_CHAR) {
			fprintf(stderr, "localedef: bad '...' line\n");
			return COLLATE_ERROR;
		}
		collate->pending_ellipsis = 1;
		return COLLATE_OK;
	}

	/* Any other line starts with the symbol it orders. */
	cursor = keyword;
	if (name_read(escape, &cursor, name, sizeof(name), &length) != 0 ||
	    *cursor != '\0' ||
	    symbol_resolve(collate, map, name, length, &kind, &symbol) != 0) {
		fprintf(stderr, "localedef: LC_COLLATE: unknown symbol '%s'\n", keyword);
		return COLLATE_ERROR;
	}
	status = weights_parse(collate, map, escape, value, refs);
	if (status != COLLATE_OK)
		return status;

	/* The characters between the one before the dots and this one are ordered next to it. */
	if (collate->pending_ellipsis) {
		previous = collate->lines[collate->line_count - 1U].value;
		if (kind != COLLATE_REF_CHAR || symbol <= previous) {
			fprintf(stderr, "localedef: '...' needs a character after it, above the one before\n");
			return COLLATE_ERROR;
		}
		status = range_add(collate, previous + 1U, symbol - 1U);
		if (status != COLLATE_OK)
			return status;
		collate->pending_ellipsis = 0;
	}

	/* Orders a character, or a collating element or symbol that is ordered once. */
	if (kind == COLLATE_REF_CHAR) {
		added = line_add(collate, COLLATE_LINE_CHAR, symbol, refs);
	} else {
		if (collate->names[symbol].has_line) {
			fprintf(stderr, "localedef: LC_COLLATE: <%s> is ordered twice\n", name);
			return COLLATE_ERROR;
		}
		collate->names[symbol].has_line = 1;
		collate->names[symbol].line = (uint32_t)collate->line_count;
		added = line_add(collate, COLLATE_LINE_NAME, symbol, refs);
	}
	if (added != 0)
		return added > 0 ? COLLATE_LIMIT : COLLATE_ERROR;

	/* Succeeded: the line is part of the order. */
	return COLLATE_OK;
}

/* Adds a run of characters, each ordered by itself, for three dots. */
static enum collate_status
range_add(
	struct collate_source *collate,
	uint32_t first,
	uint32_t last)
{
	uint32_t codepoint;
	int added;

	/* Refuses a run that would pass the limit before it is made. */
	if (first > last)
		return COLLATE_OK;
	if (last - first >= COLLATE_LINE_MAX ||
	    collate->line_count + (last - first) >= COLLATE_LINE_MAX) {
		fprintf(stderr, "localedef: LC_COLLATE: more than %u ordered lines\n", COLLATE_LINE_MAX);
		return COLLATE_LIMIT;
	}

	/* Adds each character. */
	for (codepoint = first; codepoint <= last; codepoint++) {
		added = line_add(collate, COLLATE_LINE_CHAR, codepoint, NULL);
		if (added != 0)
			return added > 0 ? COLLATE_LIMIT : COLLATE_ERROR;
	}

	/* Succeeded: the run is in the order. */
	return COLLATE_OK;
}

/*
 * Reads the weights of a line: up to one for each level, separated by
 * semicolons.  A level the line does not give a weight for is the symbol's own.
 */
static enum collate_status
weights_parse(
	struct collate_source *collate,
	const struct charmap *map,
	int escape,
	const char *value,
	struct collate_ref refs[COLLATE_LEVEL_MAX])
{
	char item[COLLATE_ITEM_LENGTH];
	const char *cursor;
	const char *end;
	enum collate_status status;
	size_t length;
	unsigned level;
	int quoted;

	/* A level with no weight orders by the symbol itself. */
	for (level = 0; level < COLLATE_LEVEL_MAX; level++) {
		refs[level].kind = COLLATE_REF_OWN;
		refs[level].value = 0;
	}
	cursor = skip_blanks(value);
	if (*cursor == '\0')
		return COLLATE_OK;

	/* Reads each weight up to the next semicolon outside quotes. */
	level = 0;
	for (;;) {
		end = cursor;
		quoted = 0;
		while (*end != '\0' && (quoted || *end != ';')) {
			if ((unsigned char)*end == (unsigned char)escape && end[1] != '\0')
				end++;
			else if (*end == '"')
				quoted = !quoted;
			end++;
		}
		length = (size_t)(end - cursor);
		if (level == collate->levels || length >= sizeof(item)) {
			fprintf(stderr, "localedef: LC_COLLATE: more weights than levels\n");
			return COLLATE_ERROR;
		}
		memcpy(item, cursor, length);
		item[length] = '\0';
		status = weight_parse(collate, map, escape, item, &refs[level]);
		if (status != COLLATE_OK)
			return status;
		level++;
		if (*end == '\0')
			break;
		cursor = end + 1;
	}

	/* Succeeded: the weights are read. */
	return COLLATE_OK;
}

/*
 * Reads one weight: IGNORE, a symbol, or a string of symbols in quotes.
 *
 * A string of two or more symbols (one weight made of several) is beyond
 * what the tables hold, and is a limit.
 */
static enum collate_status
weight_parse(
	struct collate_source *collate,
	const struct charmap *map,
	int escape,
	char *item,
	struct collate_ref *ref)
{
	char name[COLLATE_NAME_LENGTH];
	const char *cursor;
	char *end;
	size_t length;
	size_t symbols;
	uint32_t kind;
	uint32_t value;

	/* Trims the blanks around the weight. */
	cursor = skip_blanks(item);
	end = item + strlen(item);
	while (end > cursor && (end[-1] == ' ' || end[-1] == '\t'))
		end--;
	*end = '\0';

	/* IGNORE orders the symbol out of the level. */
	if (strcmp(cursor, "IGNORE") == 0) {
		ref->kind = COLLATE_REF_IGNORE;
		ref->value = 0;
		return COLLATE_OK;
	}

	/* A string of symbols: one is a weight, more are not supported. */
	if (*cursor == '"') {
		cursor++;
		symbols = 0;
		while (*cursor == '<') {
			if (name_read(escape, &cursor, name, sizeof(name), &length) != 0)
				goto bad;
			if (symbols == 0 &&
			    symbol_resolve(collate, map, name, length, &kind, &value) != 0)
				goto bad;
			symbols++;
		}
		if (*cursor != '"' || cursor[1] != '\0' || symbols == 0)
			goto bad;
		if (symbols > 1U) {
			fprintf(stderr, "localedef: LC_COLLATE: a weight of several symbols is not supported\n");
			return COLLATE_LIMIT;
		}
	} else {
		/* A symbol by itself. */
		if (name_read(escape, &cursor, name, sizeof(name), &length) != 0 ||
		    *cursor != '\0' ||
		    symbol_resolve(collate, map, name, length, &kind, &value) != 0)
			goto bad;
	}

	/* Succeeded: the weight is the number of this symbol. */
	ref->kind = kind == COLLATE_REF_CHAR ? COLLATE_REF_CHAR : COLLATE_REF_NAME;
	ref->value = value;
	return COLLATE_OK;

bad:
	fprintf(stderr, "localedef: LC_COLLATE: bad weight '%s'\n", item);
	return COLLATE_ERROR;
}

/* Compares two entries of the characters of the order by code point. */
static int
index_compare(
	const void *left,
	const void *right)
{
	const struct collate_index *first;
	const struct collate_index *second;

	first = left;
	second = right;
	if (first->codepoint < second->codepoint)
		return -1;
	if (first->codepoint > second->codepoint)
		return 1;
	return 0;
}

/* Compares two collating elements by their characters. */
static int
element_compare(
	const void *left,
	const void *right)
{
	const struct collate_element *first;
	const struct collate_element *second;
	uint32_t shorter;
	uint32_t position;

	first = left;
	second = right;
	shorter = first->length < second->length ? first->length : second->length;

	/* Finds the first character that differs. */
	for (position = 0; position < shorter; position++) {
		if (first->sequence[position] < second->sequence[position])
			return -1;
		if (first->sequence[position] > second->sequence[position])
			return 1;
	}

	/* The shorter comes first when it is the start of the longer. */
	if (first->length < second->length)
		return -1;
	if (first->length > second->length)
		return 1;
	return 0;
}

/* Finds the line that orders a character; returns 1 and the line, or 0. */
static int
index_find(
	const struct collate_index *index,
	size_t count,
	uint32_t codepoint,
	uint32_t *line)
{
	size_t low;
	size_t high;
	size_t middle;

	low = 0;
	high = count;

	/* Searches the characters, which are sorted. */
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (codepoint < index[middle].codepoint) {
			high = middle;
		} else if (codepoint > index[middle].codepoint) {
			low = middle + 1U;
		} else {
			*line = index[middle].line;
			return 1;
		}
	}

	/* The order does not have the character. */
	return 0;
}

/*
 * Works out the weight of every line at every level.
 *
 * The weights of a line are at weights[line * levels]; the number of a symbol
 * is the place of its line, counting from 1.  A symbol that a weight names but
 * no line orders is an error.
 */
static enum collate_status
weights_resolve(
	const struct collate_source *collate,
	const struct collate_index *index,
	size_t count,
	uint32_t *weights)
{
	const struct collate_line *line;
	const struct collate_ref *ref;
	size_t position;
	unsigned level;
	uint32_t target;

	/* Resolves each weight of each line. */
	for (position = 0; position < collate->line_count; position++) {
		line = &collate->lines[position];
		for (level = 0; level < collate->levels; level++) {
			ref = &line->refs[level];
			if (line->kind == COLLATE_LINE_UNDEFINED) {
				weights[position * collate->levels + level] = (uint32_t)position + 1U;
				continue;
			}
			switch (ref->kind) {
			case COLLATE_REF_IGNORE:
				weights[position * collate->levels + level] = 0;
				break;
			case COLLATE_REF_CHAR:
				if (!index_find(index, count, ref->value, &target)) {
					fprintf(stderr, "localedef: LC_COLLATE: U+%04lX is a weight but is not ordered\n", (unsigned long)ref->value);
					return COLLATE_ERROR;
				}
				weights[position * collate->levels + level] = target + 1U;
				break;
			case COLLATE_REF_NAME:
				if (!collate->names[ref->value].has_line) {
					fprintf(stderr, "localedef: LC_COLLATE: <%s> is a weight but is not ordered\n", collate->names[ref->value].name);
					return COLLATE_ERROR;
				}
				weights[position * collate->levels + level] = collate->names[ref->value].line + 1U;
				break;
			default:
				weights[position * collate->levels + level] = (uint32_t)position + 1U;
				break;
			}
		}
	}

	/* Succeeded: every weight has its number. */
	return COLLATE_OK;
}

/*
 * Warns when the order is not total: a character of the map that no line
 * orders, and no UNDEFINED line to take the characters the lines leave out.
 */
static void
totality_check(
	const struct collate_source *collate,
	const struct charmap *map,
	const struct collate_index *index,
	size_t count,
	int *warnings)
{
	size_t position;
	size_t missing;
	uint32_t line;

	/* UNDEFINED orders every character the lines leave out. */
	if (collate->has_undefined)
		return;

	/* Looks for a character of the map that the order lacks. */
	missing = 0;
	for (position = 0; position < map->count; position++) {
		if (index_find(index, count, map->symbols[position].codepoint, &line))
			continue;
		if (missing < 3U)
			fprintf(stderr, "localedef: LC_COLLATE: <%s> is not ordered\n", map->symbols[position].name);
		missing++;
	}
	if (missing == 0)
		return;

	/* One warning for the order as a whole. */
	fprintf(stderr, "localedef: LC_COLLATE: %lu characters are not ordered (the order is not total)\n", (unsigned long)missing);
	(*warnings)++;
}

/* Builds the header: the levels, their directives, and the weights of UNDEFINED. */
static unsigned char *
header_build(
	const struct collate_source *collate,
	size_t *size)
{
	unsigned char *table;
	size_t position;
	unsigned level;
	uint32_t undefined;

	/* A number of levels, then the directive and the weight of UNDEFINED of each. */
	*size = 4U + (size_t)collate->levels * 8U;
	table = calloc(1, *size);
	if (table == NULL)
		return NULL;
	kern_locale_put32(table, collate->levels);
	undefined = 0;
	for (position = 0; position < collate->line_count; position++) {
		if (collate->lines[position].kind == COLLATE_LINE_UNDEFINED)
			undefined = (uint32_t)position + 1U;
	}
	for (level = 0; level < collate->levels; level++) {
		kern_locale_put32(table + 4U + level * 4U, collate->directives[level]);
		kern_locale_put32(table + 4U + (collate->levels + level) * 4U, undefined);
	}

	/* Succeeded: the header. */
	return table;
}

/* Builds the table of characters: a count, then each code point with its weights, ascending. */
static unsigned char *
chars_build(
	const struct collate_source *collate,
	const struct collate_index *index,
	size_t count,
	const uint32_t *weights,
	size_t *size)
{
	unsigned char *table;
	unsigned char *entry;
	size_t position;
	unsigned level;

	/* A count, then a code point and a weight for each level of each character. */
	*size = 4U + count * (1U + collate->levels) * 4U;
	table = calloc(1, *size);
	if (table == NULL)
		return NULL;
	kern_locale_put32(table, (uint32_t)count);
	for (position = 0; position < count; position++) {
		entry = table + 4U + position * (1U + collate->levels) * 4U;
		kern_locale_put32(entry, index[position].codepoint);
		for (level = 0; level < collate->levels; level++)
			kern_locale_put32(entry + 4U + level * 4U,
					  weights[(size_t)index[position].line * collate->levels + level]);
	}

	/* Succeeded: the characters. */
	return table;
}

/*
 * Builds the table of collating elements: a count, then for each element
 * (sorted by its characters) the place and length of its UTF-8 characters and
 * its weights, then the characters, the whole padded to a multiple of 4.
 */
static enum collate_status
elements_build(
	const struct collate_source *collate,
	const uint32_t *weights,
	unsigned char **table,
	size_t *size)
{
	struct collate_element *elements;
	unsigned char scratch[4];
	unsigned char *result;
	unsigned char *entry;
	size_t count;
	size_t position;
	size_t characters;
	size_t stride;
	size_t offset;
	size_t used;
	size_t total;
	uint32_t index;
	unsigned level;
	enum collate_status status;

	/* Collects the elements the order lists. */
	*table = NULL;
	*size = 0;
	elements = malloc((collate->name_count != 0 ? collate->name_count : 1U) * sizeof(*elements));
	if (elements == NULL)
		return COLLATE_ERROR;
	count = 0;
	characters = 0;
	for (position = 0; position < collate->name_count; position++) {
		if (collate->names[position].sequence == NULL ||
		    !collate->names[position].has_line)
			continue;
		elements[count].sequence = collate->names[position].sequence;
		elements[count].length = collate->names[position].length;
		elements[count].line = collate->names[position].line;
		for (index = 0; index < elements[count].length; index++)
			characters += utf8_encode(elements[count].sequence[index], scratch);
		count++;
	}
	qsort(elements, count, sizeof(*elements), element_compare);

	/* Two elements with the same characters cannot both be matched. */
	status = COLLATE_OK;
	for (position = 1; position < count; position++) {
		if (element_compare(&elements[position - 1U], &elements[position]) == 0) {
			fprintf(stderr, "localedef: LC_COLLATE: two collating elements have the same characters\n");
			status = COLLATE_ERROR;
		}
	}
	if (status != COLLATE_OK) {
		free(elements);
		return status;
	}

	/* Lays the table out: the count, the entries, then the characters. */
	stride = (2U + (size_t)collate->levels) * 4U;
	total = (4U + count * stride + characters + 3U) & ~(size_t)3U;
	result = calloc(1, total);
	if (result == NULL) {
		free(elements);
		return COLLATE_ERROR;
	}
	kern_locale_put32(result, (uint32_t)count);
	offset = 4U + count * stride;
	for (position = 0; position < count; position++) {
		entry = result + 4U + position * stride;
		used = 0;
		for (index = 0; index < elements[position].length; index++)
			used += utf8_encode(elements[position].sequence[index], result + offset + used);
		kern_locale_put32(entry, (uint32_t)offset);
		kern_locale_put32(entry + 4U, (uint32_t)used);
		for (level = 0; level < collate->levels; level++)
			kern_locale_put32(entry + 8U + level * 4U,
					  weights[(size_t)elements[position].line * collate->levels + level]);
		offset += used;
	}
	free(elements);

	/* Succeeded: the elements. */
	*table = result;
	*size = total;
	return COLLATE_OK;
}

/* Writes a code point as UTF-8 and returns how many bytes it took. */
static size_t
utf8_encode(
	uint32_t codepoint,
	unsigned char *output)
{
	/* One byte up to 0x7f, and so on. */
	if (codepoint < 0x80U) {
		output[0] = (unsigned char)codepoint;
		return 1;
	}
	if (codepoint < 0x800U) {
		output[0] = (unsigned char)(0xc0U | (codepoint >> 6));
		output[1] = (unsigned char)(0x80U | (codepoint & 0x3fU));
		return 2;
	}
	if (codepoint < 0x10000U) {
		output[0] = (unsigned char)(0xe0U | (codepoint >> 12));
		output[1] = (unsigned char)(0x80U | ((codepoint >> 6) & 0x3fU));
		output[2] = (unsigned char)(0x80U | (codepoint & 0x3fU));
		return 3;
	}
	output[0] = (unsigned char)(0xf0U | (codepoint >> 18));
	output[1] = (unsigned char)(0x80U | ((codepoint >> 12) & 0x3fU));
	output[2] = (unsigned char)(0x80U | ((codepoint >> 6) & 0x3fU));
	output[3] = (unsigned char)(0x80U | (codepoint & 0x3fU));
	return 4;
}
