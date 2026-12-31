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
 * argument is written \ooo, so that a word cannot start a line of its own.  In
 * the terminal, the directory, the command and its arguments a space is written
 * \040 too, and an empty one '', so that none of them can pass for a field of
 * the line or for two words.  Only the variables' names go in: a value may be a
 * secret.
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
 * the command some 190 of the line's 767 bytes even when the names are long.
 */
#define RECORD_FIELD_MAX	200U

/* How the bytes of a word are written into a line. */
enum record_escape {
	RECORD_PLAIN,		/* as they are */
	RECORD_ESCAPED,		/* control characters and backslashes as \ooo */
	RECORD_ONE_WORD		/* spaces as \040 too, and an empty word as '' */
};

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
static void record_add(struct record_line *line, const char *word, enum record_escape escape);
static void record_add_capped(struct record_line *line, const char *word, enum record_escape escape, size_t room);
static void record_token(struct record_line *line, const char *bytes, size_t length);
static void record_finish(struct record_line *line);
static void record_names(struct record_line *line, const char *const *variables, size_t count);
static void record_field(struct record_line *line, const char *label, const char *value, const char *missing, enum record_escape escape);
static size_t record_escape_byte(unsigned char byte, enum record_escape escape, char *bytes);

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

	/* An empty line in the room given. */
	record_start(&line, text, size);

	/* Who, and why not when refused. */
	record_add(&line, record->caller, RECORD_ESCAPED);
	record_add(&line, " : ", RECORD_PLAIN);
	if (record->refused != NULL) {
		record_add(&line, "refused (", RECORD_PLAIN);
		record_add(&line, record->refused, RECORD_ESCAPED);
		record_add(&line, ") ; ", RECORD_PLAIN);
	}

	/* Where from, and as whom. */
	record_field(&line, "TTY=", record->terminal, "?", RECORD_ONE_WORD);
	record_add(&line, " ; PWD=", RECORD_PLAIN);
	directory = record->directory;
	if (directory == NULL)
		directory = "?";

	/* The directory can be long, so it takes only its share of the line. */
	record_add_capped(&line, directory, RECORD_ONE_WORD, RECORD_FIELD_MAX);
	record_field(&line, " ; USER=", record->target, "?", RECORD_ESCAPED);
	record_field(&line, " ; GROUP=", record->group, NULL, RECORD_ESCAPED);

	/* The names of the variables, and how the caller was known. */
	record_names(&line, record->variables, record->variable_count);
	record_field(&line, " ; METHOD=", record->method, NULL, RECORD_ESCAPED);

	/* The command and its arguments. */
	record_field(&line, " ; COMMAND=", record->path, NULL, RECORD_ONE_WORD);
	if (record->path != NULL) {
		for (index = 0; record->arguments != NULL && record->arguments[index] != NULL; index++) {
			record_add(&line, " ", RECORD_PLAIN);
			record_add(&line, record->arguments[index], RECORD_ONE_WORD);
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
		length = record_escape_byte((unsigned char)*cursor, RECORD_ESCAPED, bytes);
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

	/* An empty text in the room given. */
	record_start(&line, text, size);

	/* The path, then each argument. */
	record_add(&line, path, RECORD_PLAIN);
	for (index = 0; arguments != NULL && arguments[index] != NULL; index++) {
		record_add(&line, " ", RECORD_PLAIN);
		record_add(&line, arguments[index], RECORD_PLAIN);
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

/* Adds a word byte by byte, written as escape says; a NULL word adds nothing. */
static void
record_add(
	struct record_line *line,
	const char *word,
	enum record_escape escape)
{
	char bytes[RECORD_ESCAPE_MAX];
	const char *cursor;
	size_t length;

	/* Nothing to add. */
	if (word == NULL)
		return;

	/* An empty word that stands for itself would leave no trace. */
	if (escape == RECORD_ONE_WORD && word[0] == '\0') {
		record_token(line, "''", 2U);
		return;
	}

	/* Each byte as one token. */
	for (cursor = word; *cursor != '\0'; cursor++) {
		length = record_escape_byte((unsigned char)*cursor, escape, bytes);

		/* It joins the text if it fits. */
		record_token(line, bytes, length);
	}
}

/* Adds a word escaped in at most room bytes; a longer one ends in "...", no escape split. */
static void
record_add_capped(
	struct record_line *line,
	const char *word,
	enum record_escape escape,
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
		whole += record_escape_byte((unsigned char)*cursor, escape, bytes);

	/* One that fits is added as any other. */
	if (whole <= room) {
		record_add(line, word, escape);
		return;
	}

	/* The bytes that leave room for the dots, and the dots. */
	used = 0;
	for (cursor = word; *cursor != '\0'; cursor++) {
		length = record_escape_byte((unsigned char)*cursor, escape, bytes);
		if (used + length > room - 3U)
			break;

		/* The token that still fits. */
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

	/* A token that does not fit cuts the line. */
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
	record_add(line, " ; ENV=", RECORD_PLAIN);
	record_add_capped(line, names, RECORD_ESCAPED, RECORD_FIELD_MAX);
}

/* Adds a label and its value, escaped; a NULL value writes missing, or with missing NULL nothing at all. */
static void
record_field(
	struct record_line *line,
	const char *label,
	const char *value,
	const char *missing,
	enum record_escape escape)
{
	/* What stands for no value. */
	if (value == NULL)
		value = missing;

	/* A field with nothing to say is left out. */
	if (value == NULL)
		return;

	/* The label as it is, the value escaped. */
	record_add(line, label, RECORD_PLAIN);
	record_add(line, value, escape);
}

/* Writes one byte into bytes, as it is or as \ooo, and returns how many bytes that took. */
static size_t
record_escape_byte(
	unsigned char byte,
	enum record_escape escape,
	char *bytes)
{
	int itself;

	/* A printing byte, and any byte of a longer character, stands for itself. */
	itself = 0;
	if (byte >= 0x20U &&
	    byte != 0x7fU &&
	    byte != '\\')
		itself = 1;

	/* A space splits words where one is wanted. */
	if (byte == ' ' && escape == RECORD_ONE_WORD)
		itself = 0;

	/* Plain text keeps every byte. */
	if (escape == RECORD_PLAIN)
		itself = 1;

	/* It is written as it is. */
	if (itself) {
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
