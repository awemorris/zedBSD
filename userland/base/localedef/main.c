/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD localedef userland command.
 */

#include "userland/base/common/command.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/libc/locale-format.h"
#include "userland/base/localedef/localedef.h"

struct key_metadata {
	int category;
	const char *keyword;
	const char *c_value;
	const char *utf8_value;
};

static const struct key_metadata metadata[KERN_LOCALE_KEY_COUNT] = {
    [KERN_LOCALE_KEY_INVALID] = {-1, "", "", ""},
#define LOCALE_METADATA(name, category, keyword, c_value, utf8_value)          \
	[KERN_LOCALE_KEY_##name] = {category, keyword, c_value, utf8_value},
    KERN_LOCALE_KEYS(LOCALE_METADATA)
#undef LOCALE_METADATA
};

static const char *const category_names[] = {
    "LC_CTYPE",	  "LC_NUMERIC",	 "LC_TIME",
    "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES",
};

/*
 * The most bytes one logical line of the source may have, the lines that the
 * escape character joins counted together.
 *
 * A line is read into memory that grows with it, so a source whose lists run
 * over many lines (a character class of a real locale) can be read; a line
 * longer than this is refused instead of growing without bound.
 */
#define SOURCE_LINE_MAX (16U * 1024U * 1024U)

/*
 * The memory one logical line of the source is read into.
 *
 * It lives for one run of parse_source and grows as lines are appended to it.
 */
struct line_buffer {
	char *data;
	size_t capacity;
};

/* How many binary tables a record may hold. */
#define BLOB_COUNT (KERN_LOCALE_BLOB_LIMIT - KERN_LOCALE_BLOB_FIRST)

/*
 * The locale being compiled: the value of every key, the binary tables of a
 * version 2 record, and what the source said about itself.
 *
 * It lives for one run of the command.  The strings start as the defaults of
 * the C locale (or of C.UTF-8) and are replaced by the source; a table
 * exists only when a category's source or a copy of a record set it.
 */
struct locale_source {
	char *values[KERN_LOCALE_KEY_COUNT];
	unsigned seen_keys[KERN_LOCALE_KEY_COUNT];
	unsigned seen_categories[6];
	unsigned char *blobs[BLOB_COUNT];
	size_t blob_sizes[BLOB_COUNT];
	const struct charmap *charmap;
	struct ctype_source *ctype;
	struct collate_source *collate;
	int order[6];
	int order_count;
	int escape_char;
	int comment_char;
	int utf8;
	int force;
	int warnings;
	int unsupported;
};

static char *trim(char *text);
static int source_defaults(struct locale_source *source, int utf8);
static int parse_source(struct locale_source *source, FILE *stream, const char *path);
static void strip_comment(char *line, int comment, int escape);
static int category_index(const char *name);
static char *decode_string(struct locale_source *source, const char *input, int utf8);
static int blob_category(unsigned key);
static int source_set_blob(struct locale_source *source, unsigned key, const unsigned char *data, size_t size);
static void source_clear_blobs(struct locale_source *source, int category);
static char *copy_name(const char *value, int escape);
static int line_read(struct line_buffer *line, FILE *stream, size_t start);
static int continue_line(struct line_buffer *line, int escape, FILE *stream, unsigned long *line_number);
static int copy_locale(struct locale_source *source, int category, const char *name);
static int copy_builtin(struct locale_source *source, int category, const char *name);
static int copy_record(struct locale_source *source, int category, const char *name);
static int name_is_c_utf8(const char *name);
static int is_readable_file(const char *path);
static int locale_path(char path[PATH_MAX + 1U], const char *name);
static int read_file(const char *path, unsigned char **data, size_t *size);
static int source_set(struct locale_source *source, enum kern_locale_key key, const char *value, int duplicate_error);
static int parse_group(struct locale_source *source, enum kern_locale_key first, size_t expected, char *text);
static int split_values(char *text, char **values, size_t maximum, int escape);
static int parse_grouping(struct locale_source *source, enum kern_locale_key key, char *text);
static enum kern_locale_key key_find(const char *keyword, int category);
static enum ctype_status ctype_store(struct locale_source *source);
static enum collate_status collate_store(struct locale_source *source);
static int encode_source(struct locale_source *source, unsigned char **result, size_t *result_size);
static int write_atomic(const char *path, const unsigned char *data, size_t size);
static void source_free(struct locale_source *source);

/*
 * Runs the localedef command.
 *
 * The exit status follows XCU localedef: 0 for a locale written, 1 for one
 * written despite warnings (-c), 2 when a limit was passed or a coded
 * character set is unsupported, and 4 for an error, in which case nothing is
 * written.
 */
int
main(
	int argc,
	char **argv)
{
	struct locale_source source = {0};
	struct charmap map;
	enum charmap_codeset codeset;
	enum charmap_codeset target;
	enum charmap_status loaded;
	const char *charmap_path;
	const char *codeset_name;
	const char *input;
	const char *output;
	unsigned char *encoded;
	size_t encoded_size;
	FILE *stream;
	int index;
	int result;

	charmap_path = NULL;
	codeset_name = NULL;
	input = NULL;
	encoded = NULL;
	encoded_size = 0;
	index = 1;
	result = LOCALEDEF_EXIT_ERROR;
	charmap_init(&map);
	source.escape_char = '\\';
	source.comment_char = '#';

	/* Process each remaining command-line operand. */
	while (index < argc && argv[index][0] == '-' &&
	       argv[index][1] != '\0') {
		/* Handles the selected command-line operation. */
		if (strcmp(argv[index], "--") == 0) {
			index++;
			break;
		}

		/* Handles the selected command-line operation. */
		if (strcmp(argv[index], "-c") == 0)
			source.force = 1;
		else if (strcmp(argv[index], "-v") == 0)
			;
		else if (strcmp(argv[index], "-f") == 0 && ++index < argc)
			charmap_path = argv[index];
		else if (strcmp(argv[index], "-i") == 0 && ++index < argc)
			input = argv[index];
		else if (strcmp(argv[index], "-u") == 0 && ++index < argc)
			codeset_name = argv[index];
		else
			goto usage;
		index++;
	}

	/* Validates the command-line arguments. */
	if (index + 1 != argc)
		goto usage;
	output = argv[index];

	/* Selects the coded character set that -u names. */
	if (codeset_name != NULL &&
	    charmap_codeset_find(codeset_name, &target) != 0) {
		fprintf(stderr, "localedef: %s: unsupported coded character set\n",
			codeset_name);
		result = LOCALEDEF_EXIT_LIMIT;
		goto done;
	}

	/* Reads the character map, or takes the portable character set. */
	if (charmap_path != NULL) {
		loaded = charmap_load(&map, charmap_path);
		if (loaded != CHARMAP_OK) {
			result = loaded == CHARMAP_UNSUPPORTED
				     ? LOCALEDEF_EXIT_LIMIT
				     : LOCALEDEF_EXIT_ERROR;
			goto done;
		}
	} else if (charmap_builtin(&map) != 0) {
		fprintf(stderr, "localedef: %s\n", strerror(errno));
		goto done;
	}

	/* Chooses the coded character set the locale is written in: -u, else the map's. */
	codeset = codeset_name != NULL ? target : map.codeset;
	source.charmap = &map;
	source.warnings = map.warnings;

	/* Handles a failed source defaults operation. */
	if (source_defaults(&source, codeset == CHARMAP_CODESET_UTF8) != 0)
		goto done;
	stream = input == NULL || strcmp(input, "-") == 0 ? stdin
							  : fopen(input, "r");

	/* Handles the stream availability. */
	if (stream == NULL) {
		fprintf(stderr, "localedef: %s: %s\n", input, strerror(errno));
		goto done;
	}

	/* Handles a failed parse source operation. */
	if (parse_source(&source, stream,
			 input != NULL ? input : "standard input") != 0) {
		/* Handles the stream condition. */
		if (stream != stdin)
			(void)fclose(stream);
		if (source.unsupported)
			result = LOCALEDEF_EXIT_LIMIT;
		goto done;
	}

	/* Handles a failed fclose operation. */
	if (stream != stdin && fclose(stream) != 0)
		goto done;

	/* Writes no locale after a warning unless -c asks for it. */
	if (source.warnings > 0 && !source.force) {
		fprintf(stderr,
			"localedef: warnings were issued; no locale written (use -c)\n");
		goto done;
	}

	/* Handles a failed encode source operation. */
	if (encode_source(&source, &encoded, &encoded_size) != 0 ||
	    write_atomic(output, encoded, encoded_size) != 0) {
		fprintf(stderr, "localedef: %s: %s\n", output, strerror(errno));
		goto done;
	}

	/* Reports the categories that were processed, one on each line. */
	for (index = 0; index < source.order_count; index++)
		printf("%s\n", category_names[source.order[index]]);
	result = source.warnings > 0 ? LOCALEDEF_EXIT_WARNING
				     : LOCALEDEF_EXIT_OK;
done:
	free(encoded);
	source_free(&source);
	charmap_free(&map);

	/* Returns the computed result. */
	return result;

usage:
	fprintf(
	    stderr,
	    "usage: localedef [-c] [-v] [-f charmap] [-i sourcefile] [-u code_set_name] name\n");
	charmap_free(&map);

	/* Reports operation failure. */
	return LOCALEDEF_EXIT_ERROR;
}

/* Supports the trim operation. */
static char *
trim(
	char *text)
{
	char *end;

	/* Continue while the operation condition remains true. */
	while (isspace((unsigned char)*text))
		text++;

	/* Continue while the operation condition remains true. */
	end = text + strlen(text);
	while (end != text && isspace((unsigned char)end[-1]))
		end--;
	*end = '\0';
	/* Returns the computed result. */
	return text;
}

/* Supports the source defaults operation. */
static int
source_defaults(
	struct locale_source *source,
	int utf8)
{
	const char *value;
	unsigned key;

	/* Process each remaining element. */
	source->utf8 = utf8;

	/* Prepares the reader of the LC_CTYPE category. */
	source->ctype = ctype_source_new();
	if (source->ctype == NULL)
		return -1;

	/* Prepares the reader of the LC_COLLATE category. */
	source->collate = collate_source_new();
	if (source->collate == NULL)
		return -1;
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++) {
		value = utf8 ? metadata[key].utf8_value : metadata[key].c_value;

		source->values[key] = strdup(value);

		/* Handles the source condition. */
		if (source->values[key] == NULL)
			return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the parse source operation. */
static int
parse_source(
	struct locale_source *source,
	FILE *stream,
	const char *path)
{
	char *decoded_local;
	char *decoded_local1;
	enum kern_locale_key key;
	char *keyword;
	char *value;
	char *space;
	int category;
	struct line_buffer line = {NULL, 0};
	unsigned long line_number;
	enum ctype_status ctype_status;
	enum collate_status collate_status;
	int current;
	int failed;
	int got;

	line_number = 0;
	current = -1;
	failed = 0;

	/* Process input until it is exhausted. */
	for (;;) {
		got = line_read(&line, stream, 0);
		if (got == 0)
			break;
		line_number++;

		/* Refuses a line that does not fit, and joins the lines that the escape character continues. */
		if (got < 0 ||
		    continue_line(&line, source->escape_char, stream,
				  &line_number) != 0) {
			fprintf(stderr, "localedef: %s:%lu: line is too long\n",
				path, line_number);
			free(line.data);

			/* Reports operation failure. */
			return -1;
		}
		strip_comment(line.data, source->comment_char,
			      source->escape_char);
		keyword = trim(line.data);

		/* Handles the keyword condition. */
		if (*keyword == '\0')
			continue;

		/* Continue while the operation condition remains true. */
		space = keyword;
		while (*space != '\0' && !isspace((unsigned char)*space))
			space++;

		/* Handles the space condition. */
		if (*space != '\0')
			*space++ = '\0';
		value = trim(space);

		/* Handles the current condition. */
		if (current < 0 && strcmp(keyword, "comment_char") == 0) {
			/* Validates the current value. */
			if (value[0] == '\0' || value[1] != '\0')
				goto invalid;
			source->comment_char = (unsigned char)value[0];
			continue;
		}

		/* Changes the escape character, which is declared before the first category. */
		if (current < 0 && strcmp(keyword, "escape_char") == 0) {
			if (value[0] == '\0' || value[1] != '\0')
				goto invalid;
			source->escape_char = (unsigned char)value[0];
			continue;
		}

		/* Handles a failed category index operation. */
		if ((category = category_index(keyword)) >= 0) {
			/* Handles the current condition. */
			if (current >= 0 || *value != '\0' ||
			    source->seen_categories[category])
				goto invalid;
			current = category;
			source->seen_categories[category] = 1;
			source->order[source->order_count++] = category;
			continue;
		}

		/* Selects the matching value. */
		if (strcmp(keyword, "END") == 0) {
			/* Handles the current condition. */
			if (current < 0 ||
			    strcmp(value, category_names[current]) != 0)
				goto invalid;

			/* Puts the classes of LC_CTYPE together and keeps their tables. */
			if (current == LC_CTYPE) {
				ctype_status = ctype_store(source);
				if (ctype_status == CTYPE_LIMIT)
					source->unsupported = 1;
				if (ctype_status != CTYPE_OK)
					goto invalid;
			}

			/* Puts the order of LC_COLLATE together and keeps its tables. */
			if (current == LC_COLLATE) {
				collate_status = collate_store(source);
				if (collate_status == COLLATE_LIMIT)
					source->unsupported = 1;
				if (collate_status != COLLATE_OK)
					goto invalid;
			}
			current = -1;
			continue;
		}

		/* Handles the current condition. */
		if (current < 0)
			goto invalid;

		/* Selects the matching value. */
		if (strcmp(keyword, "copy") == 0) {
			decoded_local = copy_name(value, source->escape_char);

			/* Handles a failed copy operation. */
			if (decoded_local == NULL ||
			    copy_locale(source, current, decoded_local) != 0) {
				free(decoded_local);
				goto invalid;
			}
			free(decoded_local);
			continue;
		}

		/* Reads the classes and case mappings of LC_CTYPE; a keyword that is not theirs goes on. */
		if (current == LC_CTYPE) {
			ctype_status = ctype_keyword(source->ctype,
						     source->charmap,
						     source->escape_char,
						     keyword, value);
			if (ctype_status == CTYPE_LIMIT)
				source->unsupported = 1;
			if (ctype_status == CTYPE_LIMIT ||
			    ctype_status == CTYPE_ERROR)
				goto invalid;
			if (ctype_status == CTYPE_OK)
				continue;
		}

		/* Handles the current condition. */
		if (current == LC_TIME && strcmp(keyword, "abday") == 0) {
			/* Handles a failed parse group operation. */
			if (parse_group(source, KERN_LOCALE_KEY_ABDAY_1, 7U,
					value) != 0)
				goto invalid;
			continue;
		}

		/* Handles the current condition. */
		if (current == LC_TIME && strcmp(keyword, "day") == 0) {
			/* Handles a failed parse group operation. */
			if (parse_group(source, KERN_LOCALE_KEY_DAY_1, 7U,
					value) != 0)
				goto invalid;
			continue;
		}

		/* Handles the current condition. */
		if (current == LC_TIME && strcmp(keyword, "abmon") == 0) {
			/* Handles a failed parse group operation. */
			if (parse_group(source, KERN_LOCALE_KEY_ABMON_1, 12U,
					value) != 0)
				goto invalid;
			continue;
		}

		/* Handles the current condition. */
		if (current == LC_TIME && strcmp(keyword, "mon") == 0) {
			/* Handles a failed parse group operation. */
			if (parse_group(source, KERN_LOCALE_KEY_MON_1, 12U,
					value) != 0)
				goto invalid;
			continue;
		}

		/* Handles the current condition. */
		if (current == LC_TIME && strcmp(keyword, "am_pm") == 0) {
			/* Handles a failed parse group operation. */
			if (parse_group(source, KERN_LOCALE_KEY_AM_STR, 2U,
					value) != 0)
				goto invalid;
			continue;
		}

		/* Handles the current condition. */
		if ((current == LC_NUMERIC &&
		     strcmp(keyword, "grouping") == 0) ||
		    (current == LC_MONETARY &&
		     strcmp(keyword, "mon_grouping") == 0)) {
			/* Handles a failed parse grouping operation. */
			if (parse_grouping(source,
					   current == LC_NUMERIC
					       ? KERN_LOCALE_KEY_GROUPING
					       : KERN_LOCALE_KEY_MON_GROUPING,
					   value) != 0)
				goto invalid;
			continue;
		}

		/* Reads the order of LC_COLLATE; order_start also keeps its directives as the string key. */
		if (current == LC_COLLATE) {
			collate_status = collate_keyword(source->collate,
							 source->charmap,
							 source->escape_char,
							 keyword, value);
			if (collate_status == COLLATE_LIMIT)
				source->unsupported = 1;
			if (collate_status == COLLATE_LIMIT ||
			    collate_status == COLLATE_ERROR)
				goto invalid;
			if (collate_status == COLLATE_OK &&
			    strcmp(keyword, "order_start") != 0)
				continue;
		}

		key = key_find(keyword, current);

		/* Handles the selected key. */
		if (key == KERN_LOCALE_KEY_INVALID)
			goto invalid;
		decoded_local1 = decode_string(source, value, source->utf8);

		/* Handles a failed source set operation. */
		if (decoded_local1 == NULL ||
		    source_set(source, key, decoded_local1, 1) != 0) {
			free(decoded_local1);
			goto invalid;
		}
		free(decoded_local1);
		continue;

	invalid:
		fprintf(stderr,
			"localedef: %s:%lu: invalid or unsupported %s\n", path,
			line_number, keyword);
		failed = 1;
	}

	/* Handles the current condition. */
	if (current >= 0) {
		fprintf(stderr, "localedef: %s: missing END %s\n", path,
			category_names[current]);
		failed = 1;
	}

	/* Handles an operation failure. */
	if (ferror(stream))
		failed = 1;
	free(line.data);

	/* Returns the computed result. */
	return failed ? -1 : 0;
}

/*
 * Reads one physical line of the source into the buffer, from a position on.
 *
 * The line is appended at the start position, after what the buffer already
 * holds, and grows the buffer as needed up to the limit of a logical line.
 * The newline, if the line has one, is kept.  Returns 1 for a line read
 * (the last line of a file may have no newline), 0 at the end of the file
 * with nothing read, and -1 when the line is too long or memory is short.
 */
static int
line_read(
	struct line_buffer *line,
	FILE *stream,
	size_t start)
{
	char *grown;
	size_t capacity;
	size_t length;

	length = start;

	/* Reads pieces until the line ends. */
	for (;;) {
		/* Makes room for at least one more character and the end. */
		if (line->capacity - length < 2U) {
			capacity = line->capacity != 0 ? line->capacity * 2U : 4096U;
			if (capacity > SOURCE_LINE_MAX + 2U)
				return -1;
			grown = realloc(line->data, capacity);
			if (grown == NULL)
				return -1;
			line->data = grown;
			line->capacity = capacity;
		}
		line->data[length] = '\0';

		/* Reads as much of the line as fits. */
		if (fgets(line->data + length, (int)(line->capacity - length),
			  stream) == NULL) {
			line->data[length] = '\0';
			return length > start ? 1 : 0;
		}
		length += strlen(line->data + length);

		/* A newline ends the line, and so does the end of the file. */
		if (length > start && line->data[length - 1U] == '\n')
			return 1;
		if (feof(stream))
			return 1;
	}
}

/*
 * Finishes reading one logical line of the source.
 *
 * The first physical line has been read into the buffer.  A line that ends in
 * the escape character (an odd number of them, so that a doubled one quotes
 * itself) goes on in the next line: the escape character is dropped and the
 * next line is appended, the newline between them gone.  Returns 0, or -1
 * when the joined line is too long.
 */
static int
continue_line(
	struct line_buffer *line,
	int escape,
	FILE *stream,
	unsigned long *line_number)
{
	size_t length;
	size_t escapes;
	int got;

	/* Loops while the line ends in an escape character. */
	for (;;) {
		length = strlen(line->data);

		/* Takes the newline off. */
		if (length > 0 && line->data[length - 1U] == '\n')
			length--;
		line->data[length] = '\0';

		/* Counts the escape characters at the end of the line. */
		escapes = 0;
		while (escapes < length &&
		       (unsigned char)line->data[length - 1U - escapes] ==
			   (unsigned char)escape)
			escapes++;
		if (escapes % 2U == 0)
			return 0;

		/* Drops the escape character and appends the next line. */
		length--;
		line->data[length] = '\0';
		got = line_read(line, stream, length);
		if (got < 0)
			return -1;
		if (got == 0)
			return 0;
		(*line_number)++;
	}
}

/* Supports the strip comment operation. */
static void
strip_comment(
	char *line,
	int comment,
	int escape)
{
	int quoted;
	int escaped;
	char *cursor;

	quoted = 0;
	escaped = 0;

	/* Process each element required by the operation. */
	for (cursor = line; *cursor != '\0'; cursor++) {
		/* Handles the escaped condition. */
		if (escaped) {
			escaped = 0;
			continue;
		}

		/* Checks the current cursor position. */
		if ((unsigned char)*cursor == (unsigned char)escape) {
			escaped = 1;
			continue;
		}

		/* Checks the current cursor position. */
		if (*cursor == '"')
			quoted = !quoted;
		else if (!quoted &&
			 (unsigned char)*cursor == (unsigned char)comment) {
			*cursor = '\0';
			break;
		}
	}
}

/* Supports the category index operation. */
static int
category_index(
	const char *name)
{
	int category;

	/* Process each element required by the operation. */
	for (category = 0; category < 6; category++) {
		/* Selects the matching value. */
		if (strcmp(name, category_names[category]) == 0)
			return category;
	}

	/* Reports operation failure. */
	return -1;
}

/*
 * Turns the text of a value into the bytes that are stored.
 *
 * A quoted text loses its quotes.  A symbolic name in angle brackets is
 * looked up in the character map and written in the coded character set the
 * value is stored in (UTF-8 when utf8 is set, else US-ASCII); a name
 * that the map does not have, or that is not a character, is an error.  A
 * character that the coded character set lacks is also an error, and sets
 * the unsupported flag of the source, which is the exit status for a coded
 * character set that is not supported.  An escape (a backslash or a slash)
 * quotes the next character or, as \n, \t and the like, stands for a
 * control character.  Returns the text in new memory, or NULL.
 */
static char *
decode_string(
	struct locale_source *source,
	const char *input,
	int utf8)
{
	const char *cursor;
	enum charmap_codeset codeset;
	char name[256];
	char encoded[4];
	size_t name_length;
	uint32_t codepoint;
	int escape;
	int count;
	size_t length;
	char *result;
	char *output;
	const char *end;
	int quoted;

	length = strlen(input);
	result = malloc(length * 4U + 1U);
	output = result;
	end = input + length;
	quoted = length >= 2U && input[0] == '"' && end[-1] == '"';
	codeset = utf8 ? CHARMAP_CODESET_UTF8 : CHARMAP_CODESET_ASCII;

	/* Handles the result availability. */
	if (result == NULL)
		return NULL;

	/* Handles the quoted condition. */
	if (quoted) {
		input++;
		end--;
	}
	while (input < end) {
		/* Replaces a symbolic name by the bytes of its character. */
		if (*input == '<') {
			cursor = input + 1;
			name_length = 0;

			/* Collects the name up to the closing bracket. */
			while (cursor < end && *cursor != '>') {
				if ((unsigned char)*cursor ==
					(unsigned char)source->escape_char &&
				    cursor + 1 < end)
					cursor++;
				if (name_length == sizeof(name) - 1U)
					goto invalid;
				name[name_length++] = *cursor++;
			}
			if (cursor == end || name_length == 0)
				goto invalid;

			/* Finds the character, then writes it in the coded character set. */
			if (charmap_lookup(source->charmap, name, name_length,
					   &codepoint) != 0)
				goto invalid;
			count = charmap_encode(codeset, codepoint, encoded);
			if (count == CHARMAP_ENCODE_UNREPRESENTABLE)
				source->unsupported = 1;
			if (count <= 0)
				goto invalid;
			memcpy(output, encoded, (size_t)count);
			output += count;
			input = cursor + 1;
			continue;
		}

		/* Validates the current input. */
		if ((unsigned char)*input == (unsigned char)source->escape_char &&
		    input + 1 < end) {
			input++;
			escape = (unsigned char)*input++;

			/* Dispatch the selected operation case. */
			switch (escape) {
			case 'n':
				*output++ = '\n';
				break;
			case 't':
				*output++ = '\t';
				break;
			case 'r':
				*output++ = '\r';
				break;
			case 'b':
				*output++ = '\b';
				break;
			case 'f':
				*output++ = '\f';
				break;
			case 'v':
				*output++ = '\v';
				break;
			default:
				*output++ = (char)escape;
				break;
			}
			continue;
		}

		/* Handles the utf8 condition. */
		if (!utf8 && (unsigned char)*input > 0x7fU)
			goto invalid;
		*output++ = *input++;
	}
	*output = '\0';
	/* Returns the computed result. */
	return result;

invalid:
	free(result);
	errno = EINVAL;

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the copy builtin operation. */
static int
copy_builtin(
	struct locale_source *source,
	int category,
	const char *name)
{
	int utf8;
	unsigned key;

	/* Selects the matching value. */
	if (strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0)
		utf8 = 0;
	else if (name_is_c_utf8(name)) {
		utf8 = 1;
	} else {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}

	/* A built-in locale has no binary tables. */
	source_clear_blobs(source, category);

	/* Process each remaining element. */
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++) {
		/* Handles a failed source set operation. */
		if (metadata[key].category == category &&
		    source_set(source, (enum kern_locale_key)key,
			       utf8 ? metadata[key].utf8_value
				    : metadata[key].c_value,
			       0) != 0)

			/* Reports operation failure. */
			return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Returns the name that a copy statement asks for, without its quotes.
 *
 * The escape character quotes the next one, so a name that is a path (./name)
 * is kept as it is written when the escape character is not the slash.  Returns the name in new memory, or NULL.
 */
static char *
copy_name(
	const char *value,
	int escape)
{
	const char *end;
	char *result;
	char *output;

	/* Allocates room for the name, which is never longer than the text. */
	result = malloc(strlen(value) + 1U);
	if (result == NULL)
		return NULL;
	output = result;
	end = value + strlen(value);

	/* Takes the text between the quotes, if there are quotes. */
	if (end - value >= 2 && value[0] == '"' && end[-1] == '"') {
		value++;
		end--;
	}

	/* Copies the characters, a backslash quoting the next one. */
	while (value < end) {
		if ((unsigned char)*value == (unsigned char)escape &&
		    value + 1 < end)
			value++;
		*output++ = *value++;
	}
	*output = '\0';

	return result;
}

/*
 * Copies one category from a locale: a built-in one, else one that
 * localedef wrote (or any file of the record format).
 */
static int
copy_locale(
	struct locale_source *source,
	int category,
	const char *name)
{
	/* Takes a built-in locale by its name. */
	if (strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0 ||
	    name_is_c_utf8(name))
		return copy_builtin(source, category, name);

	return copy_record(source, category, name);
}

/*
 * Tells whether a name spells the built-in C.UTF-8 locale, as setlocale reads
 * it: "C." and then UTF-8 in any case, with or without the hyphen.
 */
static int
name_is_c_utf8(
	const char *name)
{
	/* Takes "C." in these letters only. */
	if (name[0] != 'C' || name[1] != '.')
		return 0;

	/* Takes either spelling of the codeset. */
	if (strcasecmp(name + 2, "utf8") != 0 &&
	    strcasecmp(name + 2, "utf-8") != 0)
		return 0;

	/* Succeeded: the name is C.UTF-8. */
	return 1;
}

/*
 * Tells whether a path names a readable regular file (a directory is not).
 */
static int
is_readable_file(
	const char *path)
{
	struct stat status;

	/* A directory, a missing path or a special file is not a locale file. */
	if (stat(path, &status) != 0 || !S_ISREG(status.st_mode))
		return 0;

	return access(path, R_OK) == 0;
}

/*
 * Finds the file of a locale by its name, as the C library does: a name with
 * a slash is a path, else the first directory of LOCPATH that holds the
 * locale (as DIRECTORY/NAME/locale.zloc, or as a file DIRECTORY/NAME of its
 * own), else the file of the standard directory.  Returns 1 and sets the
 * path, or 0 when it is too long.
 */
static int
locale_path(
	char path[PATH_MAX + 1U],
	const char *name)
{
	const char *locations;
	const char *begin;
	const char *end;
	size_t length;
	int printed;

	/* A name that has a slash is the path itself. */
	if (strchr(name, '/') != NULL) {
		if (strlen(name) > PATH_MAX)
			return 0;
		(void)strcpy(path, name);
		return 1;
	}

	/* Tries each directory of LOCPATH; an empty element is the current directory. */
	locations = getenv("LOCPATH");
	begin = locations;
	while (begin != NULL) {
		end = strchr(begin, ':');
		length = end != NULL ? (size_t)(end - begin) : strlen(begin);

		/* The directory of the locale, holding locale.zloc. */
		if (length == 0)
			printed = snprintf(path, PATH_MAX + 1U,
					   "./%s/locale.zloc", name);
		else
			printed = snprintf(path, PATH_MAX + 1U,
					   "%.*s/%s/locale.zloc", (int)length,
					   begin, name);
		if (printed >= 0 && (size_t)printed <= PATH_MAX &&
		    is_readable_file(path))
			return 1;

		/* The older form: the file named for the locale itself. */
		if (length == 0)
			printed = snprintf(path, PATH_MAX + 1U, "./%s", name);
		else
			printed = snprintf(path, PATH_MAX + 1U, "%.*s/%s",
					   (int)length, begin, name);
		if (printed >= 0 && (size_t)printed <= PATH_MAX &&
		    is_readable_file(path))
			return 1;
		if (end == NULL)
			break;
		begin = end + 1;
	}

	/* Falls back on the standard directory. */
	printed = snprintf(path, PATH_MAX + 1U, "/usr/share/locale/%s/locale.zloc", name);

	return printed >= 0 && (size_t)printed <= PATH_MAX;
}

/*
 * Reads a whole file into new memory.  Returns 0, or -1 with errno set.
 */
static int
read_file(
	const char *path,
	unsigned char **data,
	size_t *size)
{
	unsigned char *buffer;
	off_t end;
	size_t done;
	ssize_t count;
	int descriptor;

	/* Opens the file without following a link at its end. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return -1;

	/* Takes the size of the file. */
	end = lseek(descriptor, 0, SEEK_END);
	if (end < 0 || (uint64_t)end > UINT32_MAX ||
	    lseek(descriptor, 0, SEEK_SET) != 0) {
		(void)close(descriptor);
		errno = EINVAL;
		return -1;
	}

	/* Allocates the buffer. */
	buffer = malloc(end != 0 ? (size_t)end : 1U);
	if (buffer == NULL) {
		(void)close(descriptor);
		return -1;
	}

	/* Reads until the whole file is in. */
	done = 0;
	while (done < (size_t)end) {
		count = read(descriptor, buffer + done, (size_t)end - done);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			free(buffer);
			(void)close(descriptor);
			errno = EINVAL;
			return -1;
		}
		done += (size_t)count;
	}
	(void)close(descriptor);
	*data = buffer;
	*size = (size_t)end;

	return 0;
}

/*
 * Copies one category from a record file: its strings and its binary tables.
 *
 * The record is checked as the C library checks it, so a file that the
 * library would refuse is refused here.  A key the record lacks takes the
 * value of the C locale, or of C.UTF-8 when the record says it is UTF-8,
 * which is what the library gives it when the record is used.
 */
static int
copy_record(
	struct locale_source *source,
	int category,
	const char *name)
{
	char path[PATH_MAX + 1U];
	unsigned char *data;
	const unsigned char *entry;
	const char *value;
	size_t size;
	uint32_t version;
	uint32_t count;
	uint32_t entries;
	uint32_t strings;
	uint32_t index;
	uint32_t previous;
	uint32_t key;
	uint32_t entry_category;
	uint32_t offset;
	uint32_t length;
	int utf8;
	int error;

	/* Finds and reads the file. */
	if (!locale_path(path, name)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	if (read_file(path, &data, &size) != 0)
		return -1;

	/* Checks the header. */
	error = EINVAL;
	if (size < KERN_LOCALE_HEADER_SIZE ||
	    memcmp(data, KERN_LOCALE_MAGIC, KERN_LOCALE_MAGIC_SIZE) != 0)
		goto failed;
	version = kern_locale_get32(data + 8U);
	count = kern_locale_get32(data + 16U);
	entries = kern_locale_get32(data + 20U);
	strings = kern_locale_get32(data + 24U);
	if (version < KERN_LOCALE_VERSION_MIN || version > KERN_LOCALE_VERSION ||
	    kern_locale_get32(data + 12U) != KERN_LOCALE_HEADER_SIZE ||
	    count > UINT32_MAX / KERN_LOCALE_ENTRY_SIZE ||
	    entries > size || count * KERN_LOCALE_ENTRY_SIZE > size - entries ||
	    strings < entries + count * KERN_LOCALE_ENTRY_SIZE || strings > size)
		goto failed;

	/* Takes the values of the keys that the record lacks from the C locale of its code set. */
	utf8 = 0;
	for (index = 0; index < count; index++) {
		entry = data + entries + index * KERN_LOCALE_ENTRY_SIZE;
		if (kern_locale_get32(entry) != KERN_LOCALE_KEY_CODESET)
			continue;
		offset = kern_locale_get32(entry + 8U);
		length = kern_locale_get32(entry + 12U);
		if (offset < strings || offset > size || length >= size - offset)
			goto failed;
		utf8 = length == 5U && memcmp(data + offset, "UTF-8", 5U) == 0;
	}
	source_clear_blobs(source, category);
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++) {
		if (metadata[key].category != category)
			continue;
		value = utf8 ? metadata[key].utf8_value : metadata[key].c_value;
		error = ENOMEM;
		if (source_set(source, (enum kern_locale_key)key, value, 0) != 0)
			goto failed;
	}

	/* Takes the entries of the category. */
	previous = 0;
	for (index = 0; index < count; index++) {
		entry = data + entries + index * KERN_LOCALE_ENTRY_SIZE;
		key = kern_locale_get32(entry);
		entry_category = kern_locale_get32(entry + 4U);
		offset = kern_locale_get32(entry + 8U);
		length = kern_locale_get32(entry + 12U);

		/* The keys are in ascending order and the value is inside the file. */
		error = EINVAL;
		if (key <= previous || offset < strings || offset > size)
			goto failed;
		previous = key;

		/* A binary table: only a version 2 record has them, a multiple of 4 bytes long. */
		if (key >= KERN_LOCALE_BLOB_FIRST) {
			if (version < 2U || key >= KERN_LOCALE_BLOB_LIMIT ||
			    (int)entry_category != blob_category(key) ||
			    length % 4U != 0 || length > size - offset)
				goto failed;
			if ((int)entry_category != category)
				continue;
			error = ENOMEM;
			if (source_set_blob(source, key, data + offset, length) != 0)
				goto failed;
			continue;
		}

		/* A string: a key of the table, its category, ending in a NUL with none inside. */
		if (key >= KERN_LOCALE_KEY_COUNT ||
		    (int)entry_category != metadata[key].category ||
		    length >= size - offset || data[offset + length] != '\0' ||
		    memchr(data + offset, '\0', length) != NULL)
			goto failed;
		if ((int)entry_category != category)
			continue;
		error = ENOMEM;
		if (source_set(source, (enum kern_locale_key)key,
			       (const char *)data + offset, 0) != 0)
			goto failed;
	}
	free(data);

	return 0;

failed:
	free(data);
	errno = error;

	return -1;
}

/* Returns the category that a binary table belongs to, or -1. */
static int
blob_category(
	unsigned key)
{
	if (key >= KERN_LOCALE_BLOB_CTYPE_CLASS_NAMES &&
	    key <= KERN_LOCALE_BLOB_CTYPE_TOLOWER)
		return LC_CTYPE;
	if (key >= KERN_LOCALE_BLOB_COLLATE_HEADER &&
	    key <= KERN_LOCALE_BLOB_COLLATE_ELEMENTS)
		return LC_COLLATE;

	return -1;
}

/* Stores a copy of a binary table, replacing the one the key had. */
static int
source_set_blob(
	struct locale_source *source,
	unsigned key,
	const unsigned char *data,
	size_t size)
{
	unsigned char *copy;

	/* Copies the table; an empty table still takes one byte so that it exists. */
	copy = malloc(size != 0 ? size : 1U);
	if (copy == NULL)
		return -1;
	memcpy(copy, data, size);

	/* Replaces the table that the key had. */
	free(source->blobs[key - KERN_LOCALE_BLOB_FIRST]);
	source->blobs[key - KERN_LOCALE_BLOB_FIRST] = copy;
	source->blob_sizes[key - KERN_LOCALE_BLOB_FIRST] = size;

	return 0;
}

/* Drops the binary tables of one category. */
static void
source_clear_blobs(
	struct locale_source *source,
	int category)
{
	unsigned index;

	/* Frees each table whose key belongs to the category. */
	for (index = 0; index < BLOB_COUNT; index++) {
		if (blob_category(KERN_LOCALE_BLOB_FIRST + index) != category)
			continue;
		free(source->blobs[index]);
		source->blobs[index] = NULL;
		source->blob_sizes[index] = 0;
	}
}

/* Supports the source set operation. */
static int
source_set(
	struct locale_source *source,
	enum kern_locale_key key,
	const char *value,
	int duplicate_error)
{
	char *copy;

	/* Handles an operation failure. */
	if (duplicate_error && source->seen_keys[key]) {
		errno = EEXIST;

		/* Reports operation failure. */
		return -1;
	}
	copy = strdup(value);

	/* Handles the copy availability. */
	if (copy == NULL)
		return -1;
	free(source->values[key]);
	source->values[key] = copy;
	source->seen_keys[key] = 1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the parse group operation. */
static int
parse_group(
	struct locale_source *source,
	enum kern_locale_key first,
	size_t expected,
	char *text)
{
	char *decoded;
	char *parts[16];
	int count;
	int index;

	count = split_values(text, parts, sizeof(parts) / sizeof(parts[0]),
			     source->escape_char);

	/* Checks the remaining item count. */
	if (count != (int)expected)
		return -1;

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		decoded = decode_string(source, parts[index], source->utf8);

		/* Handles a failed source set operation. */
		if (decoded == NULL ||
		    source_set(source, first + index, decoded, 1) != 0) {
			free(decoded);

			/* Reports operation failure. */
			return -1;
		}
		free(decoded);
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the split values operation. */
static int
split_values(
	char *text,
	char **values,
	size_t maximum,
	int escape)
{
	int terminator;
	size_t count;
	char *begin;
	char *cursor;
	int quoted;
	int escaped;

	count = 0;
	begin = text;
	quoted = 0;
	escaped = 0;

	/* Process each element required by the operation. */
	for (cursor = text;; cursor++) {
		/* Handles the escaped condition. */
		if (escaped)
			escaped = 0;
		else if ((unsigned char)*cursor == (unsigned char)escape)
			escaped = 1;
		else if (*cursor == '"')
			quoted = !quoted;
		else if ((!quoted && *cursor == ';') || *cursor == '\0') {
			terminator = (unsigned char)*cursor;

			/* Checks the remaining item count. */
			if (count == maximum)
				return -1;

			/* Handles the terminator condition. */
			if (terminator != '\0')
				*cursor = '\0';
			values[count++] = trim(begin);

			/* Handles the terminator condition. */
			if (terminator == '\0')
				break;
			begin = cursor + 1;
		}
	}

	/* Returns the computed result. */
	return quoted ? -1 : (int)count;
}

/* Supports the parse grouping operation. */
static int
parse_grouping(
	struct locale_source *source,
	enum kern_locale_key key,
	char *text)
{
	int function_result;
	char *end;
	long value;
	char *parts[32];
	char grouping[33];
	int count;
	int index;

	count = split_values(text, parts, 32U, source->escape_char);

	/* Checks the remaining item count. */
	if (count <= 0)
		return -1;

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		errno = 0;
		value = strtol(parts[index], &end, 10);

		/* Handles the reported system error. */
		if (errno != 0 || *trim(end) != '\0' || value <= 0 ||
		    value > CHAR_MAX)

			/* Reports operation failure. */
			return -1;
		grouping[index] = (char)value;
	}
	grouping[count] = '\0';

	/* Obtains the source set result. */
	function_result = source_set(source, key, grouping, 1);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the key find operation. */
static enum kern_locale_key
key_find(
	const char *keyword,
	int category)
{
	unsigned key;

	/* Process each remaining element. */
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++) {
		/* Handles the metadata condition. */
		if (metadata[key].category == category &&
		    strcmp(metadata[key].keyword, keyword) == 0)

			/* Returns the computed result. */
			return (enum kern_locale_key)key;
	}

	/* Returns the computed result. */
	return KERN_LOCALE_KEY_INVALID;
}

/*
 * Builds the tables of LC_CTYPE from what the source said and keeps them.
 *
 * A source that named no class and no mapping keeps the tables it had (those
 * of a copy), if any.
 */
static enum ctype_status
ctype_store(
	struct locale_source *source)
{
	unsigned char *tables[CTYPE_TABLE_COUNT];
	size_t sizes[CTYPE_TABLE_COUNT];
	enum ctype_status status;
	unsigned index;

	/* Compiles the classes and the mappings. */
	status = ctype_finish(source->ctype, tables, sizes);
	if (status != CTYPE_OK)
		return status;

	/* Replaces the tables of the category with the new ones. */
	if (tables[0] != NULL)
		source_clear_blobs(source, LC_CTYPE);
	for (index = 0; index < CTYPE_TABLE_COUNT; index++) {
		if (tables[index] == NULL)
			continue;
		if (source_set_blob(source,
				    KERN_LOCALE_BLOB_CTYPE_CLASS_NAMES + index,
				    tables[index], sizes[index]) != 0)
			status = CTYPE_ERROR;
		free(tables[index]);
	}

	/* Succeeded when every table was kept. */
	return status;
}

/*
 * Builds the tables of LC_COLLATE from the order the source gave and keeps them.
 *
 * A source with no order keeps the tables it had (those of a copy), if any.
 * The warnings of the order (it is not total) count with the others.
 */
static enum collate_status
collate_store(
	struct locale_source *source)
{
	unsigned char *tables[COLLATE_TABLE_COUNT];
	size_t sizes[COLLATE_TABLE_COUNT];
	enum collate_status status;
	unsigned index;
	int warnings;

	/* Compiles the order. */
	warnings = 0;
	status = collate_finish(source->collate, source->charmap, tables, sizes,
				&warnings);
	if (status != COLLATE_OK)
		return status;
	source->warnings += warnings;

	/* Replaces the tables of the category with the new ones. */
	if (tables[0] != NULL)
		source_clear_blobs(source, LC_COLLATE);
	for (index = 0; index < COLLATE_TABLE_COUNT; index++) {
		if (tables[index] == NULL)
			continue;
		if (source_set_blob(source,
				    KERN_LOCALE_BLOB_COLLATE_HEADER + index,
				    tables[index], sizes[index]) != 0)
			status = COLLATE_ERROR;
		free(tables[index]);
	}

	/* Succeeded when every table was kept. */
	return status;
}

/*
 * Builds the bytes of a version 2 record.
 *
 * The record has the header, the table of entries (a string for every key,
 * then the binary tables that are set, all in the order of their keys), the
 * strings, and the binary tables, each starting at a multiple of 4 bytes.
 * Returns 0 and the bytes in new memory, or -1.
 */
static int
encode_source(
	struct locale_source *source,
	unsigned char **result,
	size_t *result_size)
{
	size_t length;
	unsigned char *entry;
	size_t strings;
	size_t total;
	size_t offset;
	size_t blob_offset;
	unsigned key;
	unsigned blob;
	unsigned blob_total;
	unsigned entry_count;
	unsigned char *data;

	strings = 0;

	/* Adds up the strings. */
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++) {
		length = strlen(source->values[key]) + 1U;

		/* Checks the current data length. */
		if (length > UINT32_MAX - strings) {
			errno = EFBIG;

			/* Reports operation failure. */
			return -1;
		}
		strings += length;
	}

	/* Counts the binary tables that are set. */
	blob_total = 0;
	for (blob = 0; blob < BLOB_COUNT; blob++) {
		if (source->blobs[blob] != NULL)
			blob_total++;
	}
	entry_count = (KERN_LOCALE_KEY_COUNT - 1U) + blob_total;

	/* Finds where each part lies and the size of the whole. */
	offset = KERN_LOCALE_HEADER_SIZE +
		 (size_t)entry_count * KERN_LOCALE_ENTRY_SIZE;
	total = offset + strings;
	for (blob = 0; blob < BLOB_COUNT; blob++) {
		if (source->blobs[blob] == NULL)
			continue;
		total = (total + 3U) & ~(size_t)3U;
		if (source->blob_sizes[blob] > UINT32_MAX - total) {
			errno = EFBIG;
			return -1;
		}
		total += source->blob_sizes[blob];
	}

	/* Handles the total condition. */
	if (total > UINT32_MAX) {
		errno = EFBIG;

		/* Reports operation failure. */
		return -1;
	}
	data = calloc(1, total);

	/* Handles the data availability. */
	if (data == NULL)
		return -1;

	/* Writes the header. */
	memcpy(data, KERN_LOCALE_MAGIC, KERN_LOCALE_MAGIC_SIZE);
	kern_locale_put32(data + 8U, KERN_LOCALE_VERSION);
	kern_locale_put32(data + 12U, KERN_LOCALE_HEADER_SIZE);
	kern_locale_put32(data + 16U, entry_count);
	kern_locale_put32(data + 20U, KERN_LOCALE_HEADER_SIZE);
	kern_locale_put32(data + 24U, (uint32_t)offset);

	/* Writes the entry and the value of each string key. */
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++) {
		entry = data + KERN_LOCALE_HEADER_SIZE +
		       (key - 1U) * KERN_LOCALE_ENTRY_SIZE;
		length = strlen(source->values[key]);

		kern_locale_put32(entry, key);
		kern_locale_put32(entry + 4U, metadata[key].category);
		kern_locale_put32(entry + 8U, (uint32_t)offset);
		kern_locale_put32(entry + 12U, (uint32_t)length);
		memcpy(data + offset, source->values[key], length + 1U);
		offset += length + 1U;
	}

	/* Writes the entry and the words of each binary table, in the order of the keys. */
	entry = data + KERN_LOCALE_HEADER_SIZE +
		(size_t)(KERN_LOCALE_KEY_COUNT - 1U) * KERN_LOCALE_ENTRY_SIZE;
	for (blob = 0; blob < BLOB_COUNT; blob++) {
		if (source->blobs[blob] == NULL)
			continue;
		blob_offset = (offset + 3U) & ~(size_t)3U;
		kern_locale_put32(entry, KERN_LOCALE_BLOB_FIRST + blob);
		kern_locale_put32(entry + 4U, (uint32_t)blob_category(KERN_LOCALE_BLOB_FIRST + blob));
		kern_locale_put32(entry + 8U, (uint32_t)blob_offset);
		kern_locale_put32(entry + 12U, (uint32_t)source->blob_sizes[blob]);
		memcpy(data + blob_offset, source->blobs[blob], source->blob_sizes[blob]);
		offset = blob_offset + source->blob_sizes[blob];
		entry += KERN_LOCALE_ENTRY_SIZE;
	}
	*result = data;
	*result_size = total;
	/* Reports successful completion. */
	return 0;
}

/* Supports the write atomic operation. */
static int
write_atomic(
	const char *path,
	const unsigned char *data,
	size_t size)
{
	char temporary[PATH_MAX + 1U];
	int descriptor;
	int length;
	int error;

	error = 0;

	length = snprintf(temporary, sizeof(temporary), "%s.tmp.%ld", path,
			  (long)getpid());

	/* Checks the current data length. */
	if (length < 0 || (size_t)length >= sizeof(temporary)) {
		errno = ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}
	descriptor =
	    open(temporary,
		 O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;

	/* Handles a failed command write all operation. */
	if (command_write_all(descriptor, data, size) != 0 ||
	    fsync(descriptor) != 0)
		error = errno;

	/* Handles an operation failure. */
	if (close(descriptor) != 0 && error == 0)
		error = errno;

	/* Handles an operation failure. */
	if (error == 0 && rename(temporary, path) == 0)
		return 0;

	/* Handles an operation failure. */
	if (error == 0)
		error = errno;
	(void)unlink(temporary);
	errno = error;

	/* Reports operation failure. */
	return -1;
}

/* Supports the source free operation. */
static void
source_free(
	struct locale_source *source)
{
	unsigned key;

	/* Process each remaining element. */
	for (key = 1; key < KERN_LOCALE_KEY_COUNT; key++)
		free(source->values[key]);

	/* Frees the binary tables. */
	for (key = 0; key < BLOB_COUNT; key++)
		free(source->blobs[key]);
	ctype_source_free(source->ctype);
	collate_source_free(source->collate);
}
