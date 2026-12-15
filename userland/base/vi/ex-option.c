/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The edit options of ex and the set command that shows and changes them.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The kinds of value an option holds: an on or off flag, a number or a
 * string.
 */
enum option_type {
	OPTION_BOOL,
	OPTION_NUMBER,
	OPTION_STRING
};

/*
 * One edit option: its name, the short name the standard gives it (or
 * NULL), the kind of value, and where the value lives in the options of
 * an editor.  size is the room of a string.
 */
struct option_entry {
	const char *name;
	const char *abbreviation;
	enum option_type type;
	size_t offset;
	size_t size;
};

/*
 * Every edit option of the standard, in the order of its list.  The
 * options that only keep a value say so in the manual page.
 */
static const struct option_entry option_table[] = {
	{ "autoindent", "ai", OPTION_BOOL, offsetof(struct ex_options, autoindent), 0 },
	{ "autoprint", "ap", OPTION_BOOL, offsetof(struct ex_options, autoprint), 0 },
	{ "autowrite", "aw", OPTION_BOOL, offsetof(struct ex_options, autowrite), 0 },
	{ "beautify", "bf", OPTION_BOOL, offsetof(struct ex_options, beautify), 0 },
	{ "directory", "dir", OPTION_STRING, offsetof(struct ex_options, directory), sizeof(((struct ex_options *)0)->directory) },
	{ "edcompatible", "ed", OPTION_BOOL, offsetof(struct ex_options, edcompatible), 0 },
	{ "errorbells", "eb", OPTION_BOOL, offsetof(struct ex_options, errorbells), 0 },
	{ "exrc", "ex", OPTION_BOOL, offsetof(struct ex_options, exrc), 0 },
	{ "ignorecase", "ic", OPTION_BOOL, offsetof(struct ex_options, ignorecase), 0 },
	{ "list", NULL, OPTION_BOOL, offsetof(struct ex_options, list), 0 },
	{ "magic", NULL, OPTION_BOOL, offsetof(struct ex_options, magic), 0 },
	{ "mesg", NULL, OPTION_BOOL, offsetof(struct ex_options, mesg), 0 },
	{ "multiundo", "mu", OPTION_BOOL, offsetof(struct ex_options, multiundo), 0 },
	{ "number", "nu", OPTION_BOOL, offsetof(struct ex_options, number), 0 },
	{ "paragraphs", "para", OPTION_STRING, offsetof(struct ex_options, paragraphs), sizeof(((struct ex_options *)0)->paragraphs) },
	{ "prompt", NULL, OPTION_BOOL, offsetof(struct ex_options, prompt), 0 },
	{ "readonly", "ro", OPTION_BOOL, offsetof(struct ex_options, readonly), 0 },
	{ "redraw", NULL, OPTION_BOOL, offsetof(struct ex_options, redraw), 0 },
	{ "remap", NULL, OPTION_BOOL, offsetof(struct ex_options, remap), 0 },
	{ "report", NULL, OPTION_NUMBER, offsetof(struct ex_options, report), 0 },
	{ "scroll", "scr", OPTION_NUMBER, offsetof(struct ex_options, scroll), 0 },
	{ "sections", "sect", OPTION_STRING, offsetof(struct ex_options, sections), sizeof(((struct ex_options *)0)->sections) },
	{ "shell", "sh", OPTION_STRING, offsetof(struct ex_options, shell), sizeof(((struct ex_options *)0)->shell) },
	{ "shiftwidth", "sw", OPTION_NUMBER, offsetof(struct ex_options, shiftwidth), 0 },
	{ "showmatch", "sm", OPTION_BOOL, offsetof(struct ex_options, showmatch), 0 },
	{ "showmode", NULL, OPTION_BOOL, offsetof(struct ex_options, showmode), 0 },
	{ "slowopen", "slow", OPTION_BOOL, offsetof(struct ex_options, slowopen), 0 },
	{ "tabstop", "ts", OPTION_NUMBER, offsetof(struct ex_options, tabstop), 0 },
	{ "taglength", "tl", OPTION_NUMBER, offsetof(struct ex_options, taglength), 0 },
	{ "tags", NULL, OPTION_STRING, offsetof(struct ex_options, tags), sizeof(((struct ex_options *)0)->tags) },
	{ "term", NULL, OPTION_STRING, offsetof(struct ex_options, term), sizeof(((struct ex_options *)0)->term) },
	{ "terse", NULL, OPTION_BOOL, offsetof(struct ex_options, terse), 0 },
	{ "warn", NULL, OPTION_BOOL, offsetof(struct ex_options, warn), 0 },
	{ "window", "w", OPTION_NUMBER, offsetof(struct ex_options, window), 0 },
	{ "wrapmargin", "wm", OPTION_NUMBER, offsetof(struct ex_options, wrapmargin), 0 },
	{ "wrapscan", "ws", OPTION_BOOL, offsetof(struct ex_options, wrapscan), 0 },
	{ "writeany", "wa", OPTION_BOOL, offsetof(struct ex_options, writeany), 0 }
};

static const struct option_entry *find_option(const char *name, size_t length);
static int apply_word(struct vi_editor *editor, const char *word, size_t length, const char *value);
static int apply_assignment(struct vi_editor *editor, const struct option_entry *entry, const char *value, size_t value_length);
static void show_option(struct vi_editor *editor, const struct option_entry *entry);
static int differs_from_default(const struct vi_editor *editor, const struct option_entry *entry);
static int *flag_of(struct ex_options *options, const struct option_entry *entry);
static long *number_of(struct ex_options *options, const struct option_entry *entry);
static char *string_of(struct ex_options *options, const struct option_entry *entry);
static const char *skip_blanks(const char *text);
static size_t read_word(const char *text, char *word, size_t size, const char **end);

/*
 * Tells how many edit options there are.
 */
size_t
ex_option_count(void)
{
	/* The table holds one entry for each. */
	return sizeof(option_table) / sizeof(option_table[0]);
}

/*
 * Shows or changes the edit options: set.
 *
 * Without an argument the options that differ from their starting values
 * are written; all writes every option; name? writes one; noname, name
 * and name=value change them.  One command may carry several of these.
 * Returns 0, or -1 after an error was reported (the arguments before the
 * wrong one have taken effect).
 */
int
ex_cmd_set(
	struct vi_editor *editor,
	struct ex_command *command)
{
	const struct option_entry *entry;
	size_t index;
	size_t count;
	int different;
	int result;

	/* An empty argument lists what was changed. */
	if (skip_blanks(command->argument)[0] == '\0') {
		count = sizeof(option_table) / sizeof(option_table[0]);
		for (index = 0; index < count; index++) {
			entry = &option_table[index];
			different = differs_from_default(editor, entry);
			if (different) {
				show_option(editor, entry);
			}
		}

		/* Succeeded. */
		return 0;
	}

	/* Takes the arguments one after another. */
	result = ex_option_apply(editor, command->argument);
	if (result != 0) {
		return -1;
	}

	/* The screen shows the changed options at its next update. */
	vi_screen_configure(editor);
	vi_screen_invalidate(editor);

	/* Succeeded. */
	return 0;
}

/*
 * Applies the words of a set command, which are separated by blanks.
 *
 * A backslash makes the next byte part of a word.  Returns 0, or -1 after
 * an error was reported.
 */
int
ex_option_apply(
	struct vi_editor *editor,
	const char *text)
{
	char word[512];
	const char *position;
	const char *end;
	const char *equals;
	size_t length;
	size_t name_length;
	int result;

	/* Reads each word and applies it. */
	position = skip_blanks(text);
	while (*position != '\0') {
		length = read_word(position, word, sizeof(word), &end);
		position = skip_blanks(end);

		/* A word with an equals sign gives a value. */
		equals = strchr(word, '=');
		name_length = length;
		if (equals != NULL) {
			name_length = (size_t)(equals - word);
		}

		result = apply_word(editor, word, name_length, equals == NULL ? NULL : equals + 1);
		if (result != 0) {
			return -1;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Applies one word of a set command: all, name, noname, name? or
 * name=value (the part before the equals sign is the word, the part after
 * is the value).
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
apply_word(
	struct vi_editor *editor,
	const char *word,
	size_t length,
	const char *value)
{
	const struct option_entry *entry;
	size_t index;
	size_t count;
	int *flag;
	int on;
	int query;

	/* A question mark asks for the value of the option before it. */
	query = 0;
	if (value == NULL && length > 0 && word[length - 1] == '?') {
		query = 1;
		length--;
	}

	/* All writes every option. */
	if (length == 3 && strncmp(word, "all", 3) == 0 && value == NULL && !query) {
		count = sizeof(option_table) / sizeof(option_table[0]);
		for (index = 0; index < count; index++) {
			show_option(editor, &option_table[index]);
		}

		/* Succeeded. */
		return 0;
	}

	/* The name of an option, or no and the name of a flag. */
	on = 1;
	entry = find_option(word, length);
	if (entry == NULL && length > 2 && word[0] == 'n' && word[1] == 'o') {
		entry = find_option(word + 2, length - 2);
		on = 0;
	}

	if (entry == NULL) {
		ex_error(editor, "No such option: %.*s", (int)length, word);
		return -1;
	}

	/* A question asks for the value. */
	if (query) {
		show_option(editor, entry);
		return 0;
	}

	/* A value is given by an equals sign. */
	if (value != NULL) {
		if (!on) {
			ex_error(editor, "Option %s: no and a value together", entry->name);
			return -1;
		}

		return apply_assignment(editor, entry, value, strlen(value));
	}

	/* A flag is turned on, or off by the no before it. */
	if (entry->type == OPTION_BOOL) {
		flag = flag_of(&editor->options, entry);
		*flag = on;
		return 0;
	}

	/* A number or a string given without a value is written. */
	if (!on) {
		ex_error(editor, "Option %s is not a flag", entry->name);
		return -1;
	}

	show_option(editor, entry);

	/* Succeeded. */
	return 0;
}

/*
 * Gives a number or a string option the value that was typed.
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
apply_assignment(
	struct vi_editor *editor,
	const struct option_entry *entry,
	const char *value,
	size_t value_length)
{
	char *end;
	char *text;
	long number;
	long *target;

	/* A flag takes no value. */
	if (entry->type == OPTION_BOOL) {
		ex_error(editor, "Option %s is a flag and takes no value", entry->name);
		return -1;
	}

	/* A string is copied if it fits. */
	if (entry->type == OPTION_STRING) {
		if (value_length >= entry->size) {
			ex_error(editor, "The value of %s is too long", entry->name);
			return -1;
		}

		text = string_of(&editor->options, entry);
		memcpy(text, value, value_length);
		text[value_length] = '\0';
		return 0;
	}

	/* A number is digits only. */
	errno = 0;
	number = strtol(value, &end, 10);
	if (value_length == 0 || *end != '\0' || errno != 0 || number < 0 || value[0] == '+' || value[0] == '-') {
		ex_error(editor, "The value of %s must be a number", entry->name);
		return -1;
	}

	/* The sizes of the screen and of a tab stop must not be zero. */
	if (number == 0 && (strcmp(entry->name, "tabstop") == 0 || strcmp(entry->name, "window") == 0 || strcmp(entry->name, "scroll") == 0)) {
		ex_error(editor, "The value of %s must be positive", entry->name);
		return -1;
	}

	/* Keeps a number within what the editor can count. */
	if (number > 100000L) {
		ex_error(editor, "The value of %s is too large", entry->name);
		return -1;
	}

	target = number_of(&editor->options, entry);
	*target = number;

	/* Succeeded. */
	return 0;
}

/* Writes the value of an option the way set takes it: name, noname, name=value. */
static void
show_option(
	struct vi_editor *editor,
	const struct option_entry *entry)
{
	char line[512];
	int *flag;
	long *number;
	char *text;

	/* A flag is its name, with no before it when it is off. */
	if (entry->type == OPTION_BOOL) {
		flag = flag_of(&editor->options, entry);
		(void)snprintf(line, sizeof(line), "%s%s", *flag ? "" : "no", entry->name);
	} else if (entry->type == OPTION_NUMBER) {
		number = number_of(&editor->options, entry);
		(void)snprintf(line, sizeof(line), "%s=%ld", entry->name, *number);
	} else {
		text = string_of(&editor->options, entry);
		(void)snprintf(line, sizeof(line), "%s=%s", entry->name, text);
	}

	/* Writes it as a line of output. */
	ex_write_line(editor, line, strlen(line));
}

/* Tells whether an option has a value other than the one the editor started with. */
static int
differs_from_default(
	const struct vi_editor *editor,
	const struct option_entry *entry)
{
	const char *now;
	const char *then;
	size_t index;

	/* Compares the stored bytes of the value. */
	now = (const char *)&editor->options + entry->offset;
	then = (const char *)&editor->option_defaults + entry->offset;
	if (entry->type == OPTION_BOOL) {
		return *(const int *)now != *(const int *)then;
	}
	if (entry->type == OPTION_NUMBER) {
		return *(const long *)now != *(const long *)then;
	}

	/* A string is compared up to its NUL. */
	index = 0;
	while (index < entry->size) {
		if (now[index] != then[index]) {
			return 1;
		}

		if (now[index] == '\0') {
			break;
		}

		index++;
	}

	/* The same. */
	return 0;
}

/* Finds an option by its name or its short name. */
static const struct option_entry *
find_option(
	const char *name,
	size_t length)
{
	const struct option_entry *entry;
	size_t index;
	size_t count;

	/* An empty or an overlong name is none. */
	if (length == 0) {
		return NULL;
	}

	/* The whole name, or the short name, must match. */
	count = sizeof(option_table) / sizeof(option_table[0]);
	for (index = 0; index < count; index++) {
		entry = &option_table[index];
		if (strlen(entry->name) == length && strncmp(entry->name, name, length) == 0) {
			return entry;
		}

		if (entry->abbreviation != NULL && strlen(entry->abbreviation) == length && strncmp(entry->abbreviation, name, length) == 0) {
			return entry;
		}
	}

	/* No option has the name. */
	return NULL;
}

/* Gives the place of a flag option's value. */
static int *
flag_of(
	struct ex_options *options,
	const struct option_entry *entry)
{
	/* The offset is inside the options. */
	return (int *)((char *)options + entry->offset);
}

/* Gives the place of a number option's value. */
static long *
number_of(
	struct ex_options *options,
	const struct option_entry *entry)
{
	/* The offset is inside the options. */
	return (long *)((char *)options + entry->offset);
}

/* Gives the place of a string option's value. */
static char *
string_of(
	struct ex_options *options,
	const struct option_entry *entry)
{
	/* The offset is inside the options. */
	return (char *)options + entry->offset;
}

/* Moves past blanks and tabs. */
static const char *
skip_blanks(
	const char *text)
{
	/* Skips them. */
	while (*text == ' ' || *text == '\t') {
		text++;
	}

	/* The first other byte. */
	return text;
}

/*
 * Copies one word of a set command: up to a blank that no backslash
 * guards.  A backslash gives its next byte as it is.  Returns the length
 * copied, and where the word ended in the text.
 */
static size_t
read_word(
	const char *text,
	char *word,
	size_t size,
	const char **end)
{
	size_t length;

	/* Copies what fits. */
	length = 0;
	while (*text != '\0' && *text != ' ' && *text != '\t') {
		if (*text == '\\' && text[1] != '\0') {
			text++;
		}

		if (length + 1 < size) {
			word[length] = *text;
			length++;
		}

		text++;
	}

	/* Ends the word. */
	word[length] = '\0';
	*end = text;
	return length;
}
