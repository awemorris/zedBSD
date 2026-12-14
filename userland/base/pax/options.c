/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The -o options of pax and the extended header records they speak of.
 *
 * An -o argument is a list of keywords, each keyword, keyword=value or
 * keyword:=value.  The keywords with a meaning of their own (delete,
 * exthdr.name, globexthdr.name, invalid, linkdata, listopt, times) set a
 * field of pax_options.  The four owner keywords (uid, gid, uname, gname)
 * also replace the owner fields of the headers written.  Any other keyword
 * of the pax extended header is kept as a record, to be written at the
 * head of the archive (keyword=value) or in every file's extended header
 * (keyword:=value), or to act as if the archive held it when it is read.
 */

#include <ctype.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "userland/base/pax/archive.h"

/* The largest ID the seven octal digits of a ustar uid or gid field hold. */
#define OWNER_ID_MAX 2097151U

/* What kind of keyword a name is. */
enum keyword_kind {
	KEYWORD_UNKNOWN,
	KEYWORD_DELETE,
	KEYWORD_EXTHDR_NAME,
	KEYWORD_GLOBEXTHDR_NAME,
	KEYWORD_INVALID,
	KEYWORD_LINKDATA,
	KEYWORD_LISTOPT,
	KEYWORD_TIMES,
	KEYWORD_OWNER,
	KEYWORD_RECORD
};

/*
 * One -o delete= pattern.  The patterns are additive: a keyword that any
 * of them matches is left out of the records.
 */
struct delete_pattern {
	char *pattern;
	struct delete_pattern *next;
};

/*
 * The owner fields -o replaced, all zero until a keyword is given.  Read
 * for every member header written and never changed after the command
 * line is parsed.
 */
struct owner_override owner_override;

/*
 * What the -o options asked for.  Filled while the command line is
 * parsed, so that every later reader sees all of them; zero means that
 * no -o was given.
 */
struct pax_options pax_options;

/* The -o delete= patterns given, newest first. */
static struct delete_pattern *delete_patterns;

/* The keywords of the pax extended header a -o option may set, besides the owner fields. */
static const char *const record_keywords[] = {
	"atime", "charset", "comment", "hdrcharset", "linkpath", "mtime", "path", "size", NULL
};

/* The keyword prefixes the standard reserves, which are kept and not looked at. */
static const char *const record_prefixes[] = {
	"realtime.", "security.", NULL
};

static enum keyword_kind classify_keyword(const char *keyword);
static int store_option(const char *keyword, int forced, int has_value, const char *value, size_t value_length);
static int store_owner_option(const char *keyword, int forced, const char *value, size_t value_length);
static int store_delete_pattern(const char *value);
static int store_invalid_action(const char *value);
static int store_listopt(const char *value, size_t value_length);
static int store_name_format(char **target, const char *value);
static int parse_owner_id(const char *value, uint64_t *id);
static int parse_owner_name(const char *value, size_t length, char *field, size_t field_size);

/*
 * Takes the argument of one -o.
 *
 * The keywords are separated by commas, a comma that belongs to a value is
 * written \, and white space before a keyword and a comma at the end are
 * ignored.  listopt= takes the rest of the argument as its format.
 * Returns 0 when every keyword was taken, else -1 after saying why on
 * standard error.
 */
int
parse_pax_option(
	const char *argument)
{
	const char *cursor;
	const char *keyword_start;
	const char *keyword_end;
	char *keyword;
	char *value;
	size_t value_length;
	size_t keyword_length;
	int forced;
	int has_value;
	int is_listopt;
	int error;

	/* Takes each keyword of the argument in turn. */
	cursor = argument;
	for (;;) {
		/* White space before a keyword is ignored. */
		while (isspace((unsigned char)*cursor))
			cursor++;

		/* The end of the argument, or only a final comma, ends the list. */
		if (*cursor == '\0')
			break;

		/* The keyword runs to its equals sign or its comma. */
		keyword_start = cursor;
		while (*cursor != '\0' && *cursor != '=' && *cursor != ',')
			cursor++;

		keyword_end = cursor;

		/* keyword:=value forces the value on every file. */
		forced = 0;
		has_value = 0;
		if (*cursor == '=') {
			has_value = 1;
			if (keyword_end > keyword_start && keyword_end[-1] == ':') {
				forced = 1;
				keyword_end--;
			}

			cursor++;
		}

		/* A keyword has a name. */
		keyword_length = (size_t)(keyword_end - keyword_start);
		if (keyword_length == 0) {
			fprintf(stderr, "pax: invalid -o option: %s\n", argument);
			return -1;
		}

		keyword = malloc(keyword_length + 1);
		if (keyword == NULL) {
			fprintf(stderr, "pax: out of memory\n");
			return -1;
		}

		memcpy(keyword, keyword_start, keyword_length);
		keyword[keyword_length] = '\0';

		/* listopt= is the last keyword: all the rest of the argument is its format. */
		is_listopt = has_value && !forced && strcmp(keyword, "listopt") == 0;
		if (is_listopt) {
			error = store_listopt(cursor, strlen(cursor));
			free(keyword);
			if (error != 0)
				return -1;

			break;
		}

		/* The value runs to a comma that is not written \, and loses the backslash of each \,. */
		value = malloc(strlen(cursor) + 1);
		if (value == NULL) {
			free(keyword);
			fprintf(stderr, "pax: out of memory\n");
			return -1;
		}

		value_length = 0;
		while (*cursor != '\0' && *cursor != ',') {
			if (cursor[0] == '\\' && cursor[1] == ',')
				cursor++;

			value[value_length++] = *cursor;
			cursor++;
		}

		value[value_length] = '\0';

		/* Keeps what the keyword asks for. */
		if (!has_value)
			value_length = 0;

		error = store_option(keyword, forced, has_value, value, value_length);
		if (error != 0) {
			if (error == -2)
				fprintf(stderr, "pax: unknown -o keyword: %s\n", keyword);
			else
				fprintf(stderr, "pax: invalid -o option: %s\n", argument);

			free(keyword);
			free(value);
			return -1;
		}

		free(keyword);
		free(value);

		/* The comma after the value goes with it. */
		if (*cursor == ',')
			cursor++;
	}

	/* Succeeded: every keyword was taken. */
	return 0;
}

/*
 * Tells whether -o delete= removes a keyword from the records pax writes
 * and the records it reads.
 */
int
keyword_is_deleted(
	const char *keyword)
{
	const struct delete_pattern *entry;
	int matched;

	/* Each pattern given removes the keywords it matches. */
	for (entry = delete_patterns; entry != NULL; entry = entry->next) {
		matched = fnmatch(entry->pattern, keyword, 0);
		if (matched == 0)
			return 1;
	}

	/* Succeeded: no pattern matches the keyword. */
	return 0;
}

/* Tells whether a keyword is uid, gid, uname or gname. */
int
is_owner_keyword(
	const char *keyword)
{
	enum keyword_kind kind;

	/* The owner fields are a kind of their own. */
	kind = classify_keyword(keyword);
	return kind == KEYWORD_OWNER;
}

/* Finds the record of a keyword in a list, or NULL when it has none. */
const struct keyword_record *
find_record(
	const struct keyword_record *list,
	const char *keyword)
{
	const struct keyword_record *entry;
	int different;

	/* Looks at each record in turn. */
	for (entry = list; entry != NULL; entry = entry->next) {
		different = strcmp(entry->keyword, keyword);
		if (different == 0)
			return entry;
	}

	/* Succeeded: the keyword has no record. */
	return NULL;
}

/*
 * Gives a keyword a value in a list, replacing the value it had so that
 * the later of two records of a keyword wins.  Returns 0, or -1 when memory
 * ran out.
 */
int
set_record(
	struct keyword_record **list,
	const char *keyword,
	const char *value,
	size_t value_length)
{
	struct keyword_record *entry;
	struct keyword_record *last;
	char *copy;
	int different;

	/* Copies the value with a terminator after it. */
	copy = malloc(value_length + 1);
	if (copy == NULL)
		return -1;

	memcpy(copy, value, value_length);
	copy[value_length] = '\0';

	/* A keyword that has a record gets the new value in it. */
	last = NULL;
	for (entry = *list; entry != NULL; entry = entry->next) {
		different = strcmp(entry->keyword, keyword);
		if (different == 0) {
			free(entry->value);
			entry->value = copy;
			entry->value_length = value_length;
			return 0;
		}

		last = entry;
	}

	/* Allocates the record of a keyword the list does not have. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL) {
		free(copy);
		return -1;
	}

	entry->keyword = strdup(keyword);
	if (entry->keyword == NULL) {
		free(copy);
		free(entry);
		return -1;
	}

	entry->value = copy;
	entry->value_length = value_length;
	entry->next = NULL;

	/* Puts the record at the end, where the order of the keywords is kept. */
	if (last == NULL)
		*list = entry;
	else
		last->next = entry;

	/* Succeeded: the keyword has its value. */
	return 0;
}

/* Frees a list of records and leaves it empty. */
void
free_records(
	struct keyword_record **list)
{
	struct keyword_record *entry;

	/* Releases each record. */
	while (*list != NULL) {
		entry = *list;
		*list = entry->next;
		free(entry->keyword);
		free(entry->value);
		free(entry);
	}
}

/*
 * Adds the record of a keyword to a buffer: "LENGTH keyword=value\n",
 * where LENGTH counts the whole record with its own digits.  A keyword
 * that -o delete= removes is not added.  Returns 0, or -1 when memory ran
 * out.
 */
int
append_record(
	struct record_buffer *buffer,
	const char *keyword,
	const char *value,
	size_t value_length)
{
	size_t body_length;
	size_t digits;
	size_t limit;
	size_t total;
	size_t keyword_length;
	size_t new_capacity;
	char *data;
	int removed;
	int count;

	/* A keyword that -o delete= matches is left out. */
	removed = keyword_is_deleted(keyword);
	if (removed)
		return 0;

	/* The record without its length: a space, the keyword, =, the value and a newline. */
	keyword_length = strlen(keyword);
	body_length = 1 + keyword_length + 1 + value_length + 1;

	/* The length counts its own digits: one more when they carry it over a power of ten. */
	digits = 1;
	limit = 10;
	while (body_length + digits >= limit) {
		digits++;
		limit *= 10;
	}

	total = body_length + digits;

	/* Makes room for the record in the buffer. */
	if (buffer->length + total + 1 > buffer->capacity) {
		new_capacity = (buffer->length + total + 1) * 2;
		data = realloc(buffer->data, new_capacity);
		if (data == NULL)
			return -1;

		buffer->data = data;
		buffer->capacity = new_capacity;
	}

	/* The length and the space after it. */
	count = snprintf(buffer->data + buffer->length, digits + 2, "%llu ", (unsigned long long)total);
	if (count < 0 || (size_t)count != digits + 1)
		return -1;

	buffer->length += digits + 1;

	/* The keyword, the equals sign, the value and the newline. */
	memcpy(buffer->data + buffer->length, keyword, keyword_length);
	buffer->length += keyword_length;
	buffer->data[buffer->length++] = '=';
	memcpy(buffer->data + buffer->length, value, value_length);
	buffer->length += value_length;
	buffer->data[buffer->length++] = '\n';

	/* Succeeded: the record is in the buffer. */
	return 0;
}

/* Frees a buffer of records and leaves it empty. */
void
free_record_buffer(
	struct record_buffer *buffer)
{
	/* Releases the data, and forgets it. */
	free(buffer->data);
	buffer->data = NULL;
	buffer->length = 0;
	buffer->capacity = 0;
}

/*
 * Makes the ustar name of an extended header from the format of -o
 * exthdr.name (global is 0) or -o globexthdr.name (global is 1).
 *
 * %d is the directory name of the path and %f its file name, %n the
 * sequence number of the global header, %p the process ID and %% a percent
 * sign.  Any other % is kept as it is.  Returns the name in memory the
 * caller frees, or NULL when memory ran out.
 */
char *
expand_header_name(
	const char *format,
	int global,
	unsigned sequence,
	const char *path)
{
	char *result;
	char *directory;
	const char *base;
	const char *slash;
	const char *end;
	size_t path_length;
	size_t directory_length;
	size_t bound;
	size_t used;
	const char *piece;
	size_t piece_length;
	char number[32];

	/* Trailing slashes are not part of the file's name. */
	path_length = strlen(path);
	end = path + path_length;
	while (end > path + 1 && end[-1] == '/')
		end--;

	/* The file name follows the last slash left; the directory name is what precedes it. */
	base = path;
	for (slash = path; slash < end; slash++) {
		if (*slash == '/')
			base = slash + 1;
	}

	directory = malloc(path_length + 2);
	if (directory == NULL)
		return NULL;

	if (base == path) {
		strcpy(directory, ".");
		if (*path == '/' && end - path == 1) {
			strcpy(directory, "/");
			base = path + 1;
		}
	} else {
		directory_length = (size_t)(base - path);
		while (directory_length > 1 && path[directory_length - 1] == '/')
			directory_length--;

		memcpy(directory, path, directory_length);
		directory[directory_length] = '\0';
	}

	/* Room for every piece a % can stand for. */
	bound = strlen(format) * (path_length + 32) + 1;
	result = malloc(bound);
	if (result == NULL) {
		free(directory);
		return NULL;
	}

	/* Copies the format, replacing each % sequence. */
	used = 0;
	while (*format != '\0') {
		piece = format;
		piece_length = 1;
		if (format[0] == '%' && format[1] == '%') {
			piece_length = 1;
			format++;
		} else if (format[0] == '%' && format[1] == 'd' && !global) {
			piece = directory;
			piece_length = strlen(directory);
			format++;
		} else if (format[0] == '%' && format[1] == 'f' && !global) {
			piece = base;
			piece_length = (size_t)(end - base);
			format++;
		} else if (format[0] == '%' && format[1] == 'n' && global) {
			(void)snprintf(number, sizeof(number), "%u", sequence);
			piece = number;
			piece_length = strlen(number);
			format++;
		} else if (format[0] == '%' && format[1] == 'p') {
			(void)snprintf(number, sizeof(number), "%ld", (long)getpid());
			piece = number;
			piece_length = strlen(number);
			format++;
		}

		memcpy(result + used, piece, piece_length);
		used += piece_length;
		format++;
	}

	result[used] = '\0';
	free(directory);

	/* Succeeded: the caller owns the name. */
	return result;
}

/*
 * Tells whether a name is well formed UTF-8, which is what an extended
 * header record holds: a name that is not cannot be translated to the
 * encoding of the records, nor from it.
 */
int
name_is_translatable(
	const char *name)
{
	const unsigned char *cursor;
	unsigned lead;
	unsigned count;
	unsigned index;
	unsigned second_low;
	unsigned second_high;

	/* Looks at each character of the name. */
	cursor = (const unsigned char *)name;
	while (*cursor != '\0') {
		lead = *cursor;
		if (lead < 0x80U) {
			cursor++;
			continue;
		}

		/* The first byte says how many follow it, and what the second may be. */
		second_low = 0x80U;
		second_high = 0xBFU;
		if (lead >= 0xC2U && lead <= 0xDFU) {
			count = 1;
		} else if (lead >= 0xE0U && lead <= 0xEFU) {
			count = 2;
			if (lead == 0xE0U)
				second_low = 0xA0U;

			if (lead == 0xEDU)
				second_high = 0x9FU;
		} else if (lead >= 0xF0U && lead <= 0xF4U) {
			count = 3;
			if (lead == 0xF0U)
				second_low = 0x90U;

			if (lead == 0xF4U)
				second_high = 0x8FU;
		} else {
			return 0;
		}

		/* The bytes after the first are continuation bytes. */
		for (index = 1; index <= count; index++) {
			if (index == 1) {
				if (cursor[index] < second_low || cursor[index] > second_high)
					return 0;
			} else if (cursor[index] < 0x80U || cursor[index] > 0xBFU) {
				return 0;
			}
		}

		cursor += count + 1;
	}

	/* Succeeded: the whole name is UTF-8. */
	return 1;
}

/* Tells what a keyword is. */
static enum keyword_kind
classify_keyword(
	const char *keyword)
{
	size_t index;
	int different;

	/* The keywords with a meaning of their own. */
	if (strcmp(keyword, "delete") == 0)
		return KEYWORD_DELETE;

	if (strcmp(keyword, "exthdr.name") == 0)
		return KEYWORD_EXTHDR_NAME;

	if (strcmp(keyword, "globexthdr.name") == 0)
		return KEYWORD_GLOBEXTHDR_NAME;

	if (strcmp(keyword, "invalid") == 0)
		return KEYWORD_INVALID;

	if (strcmp(keyword, "linkdata") == 0)
		return KEYWORD_LINKDATA;

	if (strcmp(keyword, "listopt") == 0)
		return KEYWORD_LISTOPT;

	if (strcmp(keyword, "times") == 0)
		return KEYWORD_TIMES;

	/* The owner fields. */
	if (strcmp(keyword, "uid") == 0 || strcmp(keyword, "gid") == 0)
		return KEYWORD_OWNER;

	if (strcmp(keyword, "uname") == 0 || strcmp(keyword, "gname") == 0)
		return KEYWORD_OWNER;

	/* The other keywords of the extended header. */
	for (index = 0; record_keywords[index] != NULL; index++) {
		different = strcmp(keyword, record_keywords[index]);
		if (different == 0)
			return KEYWORD_RECORD;
	}

	for (index = 0; record_prefixes[index] != NULL; index++) {
		different = strncmp(keyword, record_prefixes[index], strlen(record_prefixes[index]));
		if (different == 0)
			return KEYWORD_RECORD;
	}

	/* Succeeded: the keyword is not one pax knows. */
	return KEYWORD_UNKNOWN;
}

/*
 * Keeps what one keyword of -o asks for.  Returns 0, -1 for a keyword used
 * wrongly or a value that is refused, or -2 for a keyword pax does not know.
 */
static int
store_option(
	const char *keyword,
	int forced,
	int has_value,
	const char *value,
	size_t value_length)
{
	enum keyword_kind kind;
	int error;

	/* What the keyword is decides what it may be given. */
	kind = classify_keyword(keyword);
	if (kind == KEYWORD_UNKNOWN)
		return -2;

	/* linkdata and times are flags: they take no value. */
	if (kind == KEYWORD_LINKDATA || kind == KEYWORD_TIMES) {
		if (has_value)
			return -1;

		if (kind == KEYWORD_LINKDATA)
			pax_options.link_data = 1;
		else
			pax_options.record_times = 1;

		pax_options.pax_only_given = 1;
		return 0;
	}

	/* Every other keyword has a value. */
	if (!has_value)
		return -1;

	/* The owner fields are also kept as records, which a reader of an archive applies. */
	if (kind == KEYWORD_OWNER) {
		error = store_owner_option(keyword, forced, value, value_length);
		return error;
	}

	/* The keywords with a meaning of their own are given with =, not :=. */
	if (kind != KEYWORD_RECORD && forced)
		return -1;

	if (kind == KEYWORD_DELETE) {
		pax_options.pax_only_given = 1;
		return store_delete_pattern(value);
	}

	if (kind == KEYWORD_EXTHDR_NAME) {
		pax_options.pax_only_given = 1;
		return store_name_format(&pax_options.exthdr_name, value);
	}

	if (kind == KEYWORD_GLOBEXTHDR_NAME) {
		pax_options.pax_only_given = 1;
		return store_name_format(&pax_options.globexthdr_name, value);
	}

	if (kind == KEYWORD_INVALID) {
		pax_options.pax_only_given = 1;
		return store_invalid_action(value);
	}

	/* A keyword of the extended header: a record for the head of the archive, or for each file. */
	pax_options.pax_only_given = 1;
	if (forced)
		error = set_record(&pax_options.forced_records, keyword, value, value_length);
	else
		error = set_record(&pax_options.global_records, keyword, value, value_length);

	return error;
}

/*
 * Keeps an owner keyword: as the owner field every header written is given,
 * and as a record for a reader.  A uid or gid must fit its ustar field, and
 * a name its field with the terminator; an empty value is refused.
 */
static int
store_owner_option(
	const char *keyword,
	int forced,
	const char *value,
	size_t value_length)
{
	uint64_t id;
	int error;

	/* A keyword is name=value; an empty value is not one. */
	if (value_length == 0)
		return -1;

	/* Stores the value under the keyword it names. */
	if (strcmp(keyword, "uid") == 0) {
		error = parse_owner_id(value, &id);
		if (error != 0)
			return -1;

		owner_override.uid = id;
		owner_override.have_uid = 1;
	} else if (strcmp(keyword, "gid") == 0) {
		error = parse_owner_id(value, &id);
		if (error != 0)
			return -1;

		owner_override.gid = id;
		owner_override.have_gid = 1;
	} else if (strcmp(keyword, "uname") == 0) {
		error = parse_owner_name(value, value_length, owner_override.uname, sizeof(owner_override.uname));
		if (error != 0)
			return -1;

		owner_override.have_uname = 1;
	} else {
		error = parse_owner_name(value, value_length, owner_override.gname, sizeof(owner_override.gname));
		if (error != 0)
			return -1;

		owner_override.have_gname = 1;
	}

	owner_override.any = 1;

	/* The same keyword is a record for a reader of an archive. */
	if (forced)
		error = set_record(&pax_options.forced_records, keyword, value, value_length);
	else
		error = set_record(&pax_options.global_records, keyword, value, value_length);

	return error;
}

/* Adds a -o delete= pattern to those given. */
static int
store_delete_pattern(
	const char *value)
{
	struct delete_pattern *entry;

	/* Allocates the pattern's record. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL)
		return -1;

	entry->pattern = strdup(value);
	if (entry->pattern == NULL) {
		free(entry);
		return -1;
	}

	/* Puts it with the others, which it adds to. */
	entry->next = delete_patterns;
	delete_patterns = entry;

	/* Succeeded: the pattern is kept. */
	return 0;
}

/* Takes the action of -o invalid=. */
static int
store_invalid_action(
	const char *value)
{
	/* The five actions pax knows. */
	if (strcmp(value, "binary") == 0)
		pax_options.invalid_action = INVALID_BINARY;
	else if (strcmp(value, "bypass") == 0)
		pax_options.invalid_action = INVALID_BYPASS;
	else if (strcmp(value, "rename") == 0)
		pax_options.invalid_action = INVALID_RENAME;
	else if (strcmp(value, "UTF-8") == 0)
		pax_options.invalid_action = INVALID_UTF8;
	else if (strcmp(value, "write") == 0)
		pax_options.invalid_action = INVALID_WRITE;
	else
		return -1;

	/* Succeeded: the action is taken. */
	return 0;
}

/* Joins a -o listopt= format to those given before it. */
static int
store_listopt(
	const char *value,
	size_t value_length)
{
	size_t old_length;
	char *joined;

	/* The formats given are one string, joined in the order of the command line. */
	old_length = 0;
	if (pax_options.listopt != NULL)
		old_length = strlen(pax_options.listopt);

	joined = realloc(pax_options.listopt, old_length + value_length + 1);
	if (joined == NULL)
		return -1;

	memcpy(joined + old_length, value, value_length);
	joined[old_length + value_length] = '\0';
	pax_options.listopt = joined;

	/* Succeeded: the format is kept. */
	return 0;
}

/* Keeps the format of an extended header's name; the later of two wins. */
static int
store_name_format(
	char **target,
	const char *value)
{
	char *copy;

	/* Copies the format. */
	copy = strdup(value);
	if (copy == NULL)
		return -1;

	/* Replaces the one before it. */
	free(*target);
	*target = copy;

	/* Succeeded: the format is kept. */
	return 0;
}

/*
 * Reads a decimal owner ID.  It must be digits only and fit the seven octal
 * digits of a ustar uid or gid field (at most 2097151).  Returns 0 and the
 * ID, or -1.
 */
static int
parse_owner_id(
	const char *value,
	uint64_t *id)
{
	uint64_t result;
	int digit;

	/* Accumulates the digits, refusing a value that no longer fits. */
	result = 0;
	if (*value < '0' || *value > '9')
		return -1;

	while (*value >= '0' && *value <= '9') {
		digit = *value - '0';
		result = result * 10 + (uint64_t)digit;
		if (result > OWNER_ID_MAX)
			return -1;

		value++;
	}

	/* Anything left is not a number. */
	if (*value != '\0')
		return -1;

	*id = result;

	/* Succeeded: the ID fits its header field. */
	return 0;
}

/*
 * Copies an owner name into its field of the replacement.  It must fit the
 * ustar uname or gname field with its terminator (31 characters).  Returns 0,
 * or -1 for a name that is too long.
 */
static int
parse_owner_name(
	const char *value,
	size_t length,
	char *field,
	size_t field_size)
{
	/* A name as long as the field would lose its terminator. */
	if (length >= field_size)
		return -1;

	memset(field, 0, field_size);
	memcpy(field, value, length);

	/* Succeeded: the name fits its header field. */
	return 0;
}
