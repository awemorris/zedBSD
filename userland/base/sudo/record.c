/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line sudo writes to the system log for each run and refusal, and the
 * text of the command it tells the command of.
 *
 *   NAME : TTY=... ; PWD=... ; USER=... ; GROUP=... ; ENV=... ; METHOD=... ; COMMAND=...
 *   NAME : refused (REASON) ; TTY=... ; PWD=... ; USER=... ; COMMAND=...
 *
 * In the log every control character and backslash of a name, a path or an
 * argument is written \ooo, so that a word cannot start a line of its own or
 * pass for another.  Only the variables' names go in: a value may be a secret.
 *
 * A line too long is cut at its end, where the command stands.  The two fields
 * before it that the caller can make long, the directory and the variables'
 * names, are each cut on their own, so that they cannot push the fields after
 * them, the command among them, off the line.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <string.h>
#include <syslog.h>

/* The longest a byte grows when it is escaped: a backslash and three digits. */
#define RECORD_ESCAPE_MAX	4U

/*
 * The most bytes the directory, and the variables' names together, take in the
 * line, "..." included.  Two such fields and the short ones around them leave
 * the command more than 250 of the line's 767 bytes.
 */
#define RECORD_FIELD_MAX	200U

/*
 * A text being made with a mark at the last place where "..." still fits after
 * a whole token, so that a cut never splits an escape.
 */
struct record_line {
	char *text;
	size_t size;		/* at least 1 */
	size_t used;
	size_t mark;
	int overflow;		/* something did not fit */
};

static void record_start(struct record_line *line, char *text, size_t size);
static void record_add(struct record_line *line, const char *word, int escape);
static void record_add_capped(struct record_line *line, const char *word, size_t room);
static void record_token(struct record_line *line, const char *bytes, size_t length);
static void record_finish(struct record_line *line);
static void record_names(struct record_line *line, const char *const *variables, size_t count);
static void record_field(struct record_line *line, const char *label, const char *value, const char *missing);
static size_t record_escape_byte(unsigned char byte, char *bytes);

/*
 * Writes the line of the log of a record.
 */
void
record_text(
	const struct sudo_record *record,
	char *text,
	size_t size)
{
	struct record_line line;
	const char *directory;
	size_t index;

	/* No room for even the end. */
	if (size == 0U)
		return;
	record_start(&line, text, size);

	/* Who, and why not when refused. */
	record_add(&line, record->caller, 1);
	record_add(&line, " : ", 0);
	if (record->refused != NULL) {
		record_add(&line, "refused (", 0);
		record_add(&line, record->refused, 1);
		record_add(&line, ") ; ", 0);
	}

	/* Where from, and as whom. */
	record_field(&line, "TTY=", record->terminal, "?");
	record_add(&line, " ; PWD=", 0);
	directory = record->directory;
	if (directory == NULL)
		directory = "?";

	/* The directory can be long, so it takes only its share of the line. */
	record_add_capped(&line, directory, RECORD_FIELD_MAX);
	record_field(&line, " ; USER=", record->target, "?");
	record_field(&line, " ; GROUP=", record->group, NULL);

	/* The names of the variables, and how the caller was known. */
	record_names(&line, record->variables, record->variable_count);
	record_field(&line, " ; METHOD=", record->method, NULL);

	/* The command and its arguments. */
	record_field(&line, " ; COMMAND=", record->path, NULL);
	if (record->path != NULL) {
		for (index = 0; record->arguments != NULL && record->arguments[index] != NULL; index++) {
			record_add(&line, " ", 0);
			record_add(&line, record->arguments[index], 1);
		}
	}

	/* The end, with "..." where it was cut. */
	record_finish(&line);
}

/*
 * Writes a word with its control characters and backslashes as \ooo.
 */
int
text_escape(
	const char *word,
	char *text,
	size_t size)
{
	char bytes[RECORD_ESCAPE_MAX];
	const char *cursor;
	size_t length;
	size_t used;

	/* No room for even the end. */
	if (size == 0U)
		return E2BIG;

	/* Each byte of the word, escaped when it needs it. */
	used = 0;
	for (cursor = word; *cursor != '\0'; cursor++) {
		length = record_escape_byte((unsigned char)*cursor, bytes);
		if (length > size - 1U - used) {
			text[0] = '\0';
			return E2BIG;
		}

		/* The byte joins the text. */
		memcpy(text + used, bytes, length);
		used += length;
	}

	/* Succeeded: the whole word is in text. */
	text[used] = '\0';
	return 0;
}

/*
 * Writes the text of a command for SUDO_COMMAND: path and arguments, a space
 * between, cut with "..." when too long.
 */
void
command_text(
	const char *path,
	char *const *arguments,
	char *text,
	size_t size)
{
	struct record_line line;
	size_t index;

	/* No room for even the end. */
	if (size == 0U)
		return;
	record_start(&line, text, size);

	/* The path, then each argument. */
	record_add(&line, path, 0);
	for (index = 0; arguments != NULL && arguments[index] != NULL; index++) {
		record_add(&line, " ", 0);
		record_add(&line, arguments[index], 0);
	}

	/* The end, with "..." where it was cut. */
	record_finish(&line);
}

/*
 * Writes the line of a record to the system log, at the facility the program
 * opened the log with.
 */
void
record_write(
	const struct sudo_record *record)
{
	char text[SUDO_RECORD_MAX];

	/* The line, made whole, then given to the log as data and not as a format. */
	record_text(record, text, sizeof(text));
	syslog(LOG_NOTICE, "%s", text);
}

/* Starts an empty text in the room given. */
static void
record_start(
	struct record_line *line,
	char *text,
	size_t size)
{
	/* Nothing written and nothing cut. */
	line->text = text;
	line->size = size;
	line->used = 0;
	line->mark = 0;
	line->overflow = 0;
}

/* Adds a word byte by byte, escaped when asked; a NULL word adds nothing. */
static void
record_add(
	struct record_line *line,
	const char *word,
	int escape)
{
	char bytes[RECORD_ESCAPE_MAX];
	const char *cursor;
	size_t length;

	/* Nothing to add. */
	if (word == NULL)
		return;

	/* Each byte as one token. */
	for (cursor = word; *cursor != '\0'; cursor++) {
		if (escape) {
			length = record_escape_byte((unsigned char)*cursor, bytes);
		} else {
			bytes[0] = *cursor;
			length = 1U;
		}

		/* It joins the text if it fits. */
		record_token(line, bytes, length);
	}
}

/* Adds a word escaped in at most room bytes; a longer one ends in "...", no escape split. */
static void
record_add_capped(
	struct record_line *line,
	const char *word,
	size_t room)
{
	char bytes[RECORD_ESCAPE_MAX];
	const char *cursor;
	size_t length;
	size_t whole;
	size_t used;

	/* How long the whole word is, escaped. */
	whole = 0;
	for (cursor = word; *cursor != '\0'; cursor++)
		whole += record_escape_byte((unsigned char)*cursor, bytes);

	/* One that fits is added as any other. */
	if (whole <= room) {
		record_add(line, word, 1);
		return;
	}

	/* The bytes that leave room for the dots, and the dots. */
	used = 0;
	for (cursor = word; *cursor != '\0'; cursor++) {
		length = record_escape_byte((unsigned char)*cursor, bytes);
		if (used + length > room - 3U)
			break;
		record_token(line, bytes, length);
		used += length;
	}

	/* The dots say that the word was cut. */
	record_token(line, "...", 3U);
}

/* Adds one whole token, or marks the text as cut. */
static void
record_token(
	struct record_line *line,
	const char *bytes,
	size_t length)
{
	/* After a cut nothing more is taken, so that the text stays a prefix. */
	if (line->overflow)
		return;
	if (length > line->size - 1U - line->used) {
		line->overflow = 1;
		return;
	}

	/* The token. */
	memcpy(line->text + line->used, bytes, length);
	line->used += length;

	/* "..." still fits after it: a later cut may come here. */
	if (line->size >= 4U && line->used <= line->size - 4U)
		line->mark = line->used;
}

/* Ends the text, "..." in place of what did not fit. */
static void
record_finish(
	struct record_line *line)
{
	/* Goes back to the last place with room for the dots. */
	if (line->overflow && line->size >= 4U) {
		memcpy(line->text + line->mark, "...", 3U);
		line->used = line->mark + 3U;
	}

	/* The end. */
	line->text[line->used] = '\0';
}

/* Adds " ; ENV=" and the names of the variables, a space between; nothing without variables. */
static void
record_names(
	struct record_line *line,
	const char *const *variables,
	size_t count)
{
	char names[RECORD_FIELD_MAX + 2U];
	const char *cursor;
	size_t used;
	size_t index;

	/* No variable, no field. */
	if (count == 0U)
		return;

	/*
	 * The names up to their "=", one space between.  One byte more than the
	 * field takes is enough to know that they do not fit it.
	 */
	used = 0;
	for (index = 0; index < count; index++) {
		if (index != 0U && used < sizeof(names) - 1U) {
			names[used] = ' ';
			used++;
		}

		/* The name of this one, as far as there is room. */
		for (cursor = variables[index]; *cursor != '\0' && *cursor != '='; cursor++) {
			if (used < sizeof(names) - 1U) {
				names[used] = *cursor;
				used++;
			}
		}
	}

	/* The list ends here, whole or not. */
	names[used] = '\0';

	/* The field, escaped and cut to its room. */
	record_add(line, " ; ENV=", 0);
	record_add_capped(line, names, RECORD_FIELD_MAX);
}

/* Adds a label and its value, escaped; a NULL value writes missing, or with missing NULL nothing at all. */
static void
record_field(
	struct record_line *line,
	const char *label,
	const char *value,
	const char *missing)
{
	/* What stands for no value. */
	if (value == NULL)
		value = missing;

	/* A field with nothing to say is left out. */
	if (value == NULL)
		return;

	/* The label as it is, the value escaped. */
	record_add(line, label, 0);
	record_add(line, value, 1);
}

/* Writes one byte into bytes, as it is or as \ooo, and returns how many bytes that took. */
static size_t
record_escape_byte(
	unsigned char byte,
	char *bytes)
{
	/* A printing byte, and any byte of a longer character, stands for itself. */
	if (byte >= 0x20U && byte != 0x7fU && byte != '\\') {
		bytes[0] = (char)byte;
		return 1U;
	}

	/* A backslash and the three octal digits. */
	bytes[0] = '\\';
	bytes[1] = (char)('0' + ((byte >> 6) & 7U));
	bytes[2] = (char)('0' + ((byte >> 3) & 7U));
	bytes[3] = (char)('0' + (byte & 7U));

	/* The length of an escape. */
	return RECORD_ESCAPE_MAX;
}
