/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of map and abbreviate: the commands that make and remove
 * them, and the lookups the key input of the editor makes.
 */

#include "userland/base/vi/vi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The key CONTROL-V, which makes the next byte of a map part of the text. */
#define EX_QUOTE_BYTE 0x16

static int add_entry(struct vi_editor *editor, struct ex_map *table, size_t *count, int input, const char *lhs, size_t lhs_length, const char *rhs, size_t rhs_length);
static int remove_entry(struct ex_map *table, size_t *count, int input, const char *lhs, size_t lhs_length);
static int parse_pair(const char *text, struct ex_string *lhs, struct ex_string *rhs, int *has_rhs);
static int copy_quoted(struct ex_string *out, const char *text, size_t length);
static void list_entries(struct vi_editor *editor, const struct ex_map *table, size_t count, int input);
static void free_table(struct ex_map *table, size_t *count);
static int is_word_byte(int byte);

/*
 * Makes a mapping of keys in the command mode (map) or in the input mode
 * (map!), or lists the mappings when no argument is given.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_cmd_map(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string lhs;
	struct ex_string rhs;
	int has_rhs;
	int error;

	/* No argument lists the mappings of the mode. */
	ex_string_init(&lhs);
	ex_string_init(&rhs);
	error = parse_pair(command->argument, &lhs, &rhs, &has_rhs);
	if (error != 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Out of memory");
		return -1;
	}

	if (lhs.length == 0) {
		list_entries(editor, editor->maps, editor->map_count, command->bang);
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		return 0;
	}

	/* A key that is mapped needs the keys it stands for. */
	if (!has_rhs || rhs.length == 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Usage: map[!] lhs rhs");
		return -1;
	}

	/* Adds the mapping, or changes the one that has the same keys. */
	error = add_entry(editor, editor->maps, &editor->map_count, command->bang, lhs.data, lhs.length, rhs.data, rhs.length);
	ex_string_free(&lhs);
	ex_string_free(&rhs);
	if (error != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Removes a mapping: unmap, unmap!.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_cmd_unmap(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string lhs;
	struct ex_string rhs;
	int has_rhs;
	int error;
	int removed;

	/* The keys to forget are the argument. */
	ex_string_init(&lhs);
	ex_string_init(&rhs);
	error = parse_pair(command->argument, &lhs, &rhs, &has_rhs);
	if (error != 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Out of memory");
		return -1;
	}

	if (lhs.length == 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Usage: unmap[!] lhs");
		return -1;
	}

	/* Removes it. */
	removed = remove_entry(editor->maps, &editor->map_count, command->bang, lhs.data, lhs.length);
	ex_string_free(&lhs);
	ex_string_free(&rhs);
	if (!removed) {
		ex_error(editor, "The key is not mapped");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Makes an abbreviation of the input mode, or lists them: abbreviate.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_cmd_abbreviate(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string lhs;
	struct ex_string rhs;
	size_t index;
	int has_rhs;
	int error;

	/* No argument lists the abbreviations. */
	ex_string_init(&lhs);
	ex_string_init(&rhs);
	error = parse_pair(command->argument, &lhs, &rhs, &has_rhs);
	if (error != 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Out of memory");
		return -1;
	}

	if (lhs.length == 0) {
		list_entries(editor, editor->abbreviations, editor->abbreviation_count, 1);
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		return 0;
	}

	/* An abbreviation needs the text it stands for. */
	if (!has_rhs || rhs.length == 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Usage: abbreviate lhs rhs");
		return -1;
	}

	/* A word is what an abbreviation replaces, so it is made of the characters of a word. */
	for (index = 0; index < lhs.length; index++) {
		if (!is_word_byte((unsigned char)lhs.data[index])) {
			ex_string_free(&lhs);
			ex_string_free(&rhs);
			ex_error(editor, "An abbreviation must be made of letters, digits and underscores");
			return -1;
		}
	}

	/* Adds it, or changes the one with the same word. */
	error = add_entry(editor, editor->abbreviations, &editor->abbreviation_count, 1, lhs.data, lhs.length, rhs.data, rhs.length);
	ex_string_free(&lhs);
	ex_string_free(&rhs);
	if (error != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Removes an abbreviation: unabbreviate.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_cmd_unabbreviate(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string lhs;
	struct ex_string rhs;
	int has_rhs;
	int error;
	int removed;

	/* The word to forget is the argument. */
	ex_string_init(&lhs);
	ex_string_init(&rhs);
	error = parse_pair(command->argument, &lhs, &rhs, &has_rhs);
	if (error != 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Out of memory");
		return -1;
	}

	if (lhs.length == 0) {
		ex_string_free(&lhs);
		ex_string_free(&rhs);
		ex_error(editor, "Usage: unabbreviate lhs");
		return -1;
	}

	/* Removes it. */
	removed = remove_entry(editor->abbreviations, &editor->abbreviation_count, 1, lhs.data, lhs.length);
	ex_string_free(&lhs);
	ex_string_free(&rhs);
	if (!removed) {
		ex_error(editor, "The word is not an abbreviation");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Forgets every mapping and every abbreviation.
 */
void
ex_maps_free(
	struct vi_editor *editor)
{
	/* Both tables are emptied. */
	free_table(editor->maps, &editor->map_count);
	free_table(editor->abbreviations, &editor->abbreviation_count);
}

/*
 * Looks for the mappings of a mode that the keys read so far can lead to.
 *
 * Returns 1 when a mapping has exactly these keys, and gives its number
 * (counted from 1) in match; longer is set when a mapping with more keys
 * starts with these, so that more keys are worth waiting for.  A key
 * without a byte of its own never matches.
 */
int
ex_map_lookup(
	const struct vi_editor *editor,
	const int *keys,
	size_t length,
	int input,
	size_t *match,
	int *longer)
{
	const struct ex_map *entry;
	size_t index;
	size_t position;
	int same;
	int found;

	/* Looks at each mapping of the mode. */
	found = 0;
	*match = 0;
	*longer = 0;
	for (index = 0; index < editor->map_count; index++) {
		entry = &editor->maps[index];
		if ((entry->input != 0) != (input != 0)) {
			continue;
		}

		/* The mapping must be at least as long as the keys read. */
		if (entry->lhs_length < length) {
			continue;
		}

		/* The keys must be its first keys. */
		same = 1;
		for (position = 0; position < length; position++) {
			if (keys[position] != (int)(unsigned char)entry->lhs[position]) {
				same = 0;
				break;
			}
		}

		if (!same) {
			continue;
		}

		/* The mapping of exactly these keys, or a longer one that starts with them. */
		if (entry->lhs_length == length) {
			*match = index + 1;
			found = 1;
		} else {
			*longer = 1;
		}
	}

	/* Whether a mapping has exactly these keys. */
	return found;
}

/*
 * Finds what an abbreviation stands for.
 *
 * Returns the text and its length, or NULL when the word is not an
 * abbreviation.
 */
const char *
ex_abbreviation_lookup(
	const struct vi_editor *editor,
	const char *word,
	size_t length,
	size_t *rhs_length)
{
	const struct ex_map *entry;
	size_t index;

	/* Looks at each abbreviation. */
	for (index = 0; index < editor->abbreviation_count; index++) {
		entry = &editor->abbreviations[index];
		if (entry->lhs_length == length && memcmp(entry->lhs, word, length) == 0) {
			*rhs_length = entry->rhs_length;
			return entry->rhs;
		}
	}

	/* The word stands for nothing. */
	return NULL;
}

/*
 * Adds an entry to a table, or changes the one that has the same keys
 * and the same mode.
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
add_entry(
	struct vi_editor *editor,
	struct ex_map *table,
	size_t *count,
	int input,
	const char *lhs,
	size_t lhs_length,
	const char *rhs,
	size_t rhs_length)
{
	struct ex_map *entry;
	char *new_lhs;
	char *new_rhs;
	size_t index;

	/* Copies the texts. */
	new_lhs = malloc(lhs_length + 1);
	new_rhs = malloc(rhs_length + 1);
	if (new_lhs == NULL || new_rhs == NULL) {
		free(new_lhs);
		free(new_rhs);
		ex_error(editor, "Out of memory");
		return -1;
	}

	memcpy(new_lhs, lhs, lhs_length);
	new_lhs[lhs_length] = '\0';
	memcpy(new_rhs, rhs, rhs_length);
	new_rhs[rhs_length] = '\0';

	/* The same keys of the same mode are given the new meaning. */
	for (index = 0; index < *count; index++) {
		entry = &table[index];
		if ((entry->input != 0) == (input != 0) && entry->lhs_length == lhs_length && memcmp(entry->lhs, lhs, lhs_length) == 0) {
			free(entry->lhs);
			free(entry->rhs);
			entry->lhs = new_lhs;
			entry->rhs = new_rhs;
			entry->lhs_length = lhs_length;
			entry->rhs_length = rhs_length;
			return 0;
		}
	}

	/* A new entry needs room. */
	if (*count >= EX_MAP_LIMIT) {
		free(new_lhs);
		free(new_rhs);
		if (table == editor->maps) {
			ex_error(editor, "Too many mappings");
		} else {
			ex_error(editor, "Too many abbreviations");
		}

		return -1;
	}

	/* Adds it at the end. */
	entry = &table[*count];
	entry->lhs = new_lhs;
	entry->rhs = new_rhs;
	entry->lhs_length = lhs_length;
	entry->rhs_length = rhs_length;
	entry->input = input != 0;
	(*count)++;

	/* Succeeded. */
	return 0;
}

/*
 * Takes an entry out of a table, keeping the order of the others.
 *
 * Returns 1 when there was one, 0 when not.
 */
static int
remove_entry(
	struct ex_map *table,
	size_t *count,
	int input,
	const char *lhs,
	size_t lhs_length)
{
	struct ex_map *entry;
	size_t index;

	/* Looks for the entry of the mode with the keys. */
	for (index = 0; index < *count; index++) {
		entry = &table[index];
		if ((entry->input != 0) != (input != 0) || entry->lhs_length != lhs_length || memcmp(entry->lhs, lhs, lhs_length) != 0) {
			continue;
		}

		/* Frees it and closes the gap. */
		free(entry->lhs);
		free(entry->rhs);
		while (index + 1 < *count) {
			table[index] = table[index + 1];
			index++;
		}

		(*count)--;
		return 1;
	}

	/* None. */
	return 0;
}

/*
 * Splits the argument of map and abbreviate into the keys and what they
 * stand for.  A CONTROL-V gives the next byte as it is, even a blank.
 *
 * has_rhs is set when a second part was given.  Returns 0, or ENOMEM.
 */
static int
parse_pair(
	const char *text,
	struct ex_string *lhs,
	struct ex_string *rhs,
	int *has_rhs)
{
	const char *position;
	const char *start;
	int error;

	/* Skips the blanks before the keys. */
	*has_rhs = 0;
	position = text;
	while (*position == ' ' || *position == '\t') {
		position++;
	}

	/* The keys run to the first blank that is not quoted. */
	start = position;
	while (*position != '\0' && *position != ' ' && *position != '\t') {
		if ((unsigned char)*position == EX_QUOTE_BYTE && position[1] != '\0') {
			position++;
		}

		position++;
	}

	error = copy_quoted(lhs, start, (size_t)(position - start));
	if (error != 0) {
		return error;
	}

	/* What they stand for is the rest, without the blanks before it. */
	while (*position == ' ' || *position == '\t') {
		position++;
	}

	if (*position != '\0') {
		*has_rhs = 1;
		error = copy_quoted(rhs, position, strlen(position));
		if (error != 0) {
			return error;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Copies text with each CONTROL-V taken out and its next byte kept. */
static int
copy_quoted(
	struct ex_string *out,
	const char *text,
	size_t length)
{
	size_t index;
	int error;

	/* Makes an empty string even for no bytes. */
	error = ex_string_append(out, "", 0);
	if (error != 0) {
		return error;
	}

	/* Goes byte by byte. */
	index = 0;
	while (index < length) {
		if ((unsigned char)text[index] == EX_QUOTE_BYTE && index + 1 < length) {
			index++;
		}

		error = ex_string_append(out, text + index, 1);
		if (error != 0) {
			return error;
		}

		index++;
	}

	/* Succeeded. */
	return 0;
}

/* Writes the entries of one mode: the keys, a tab and what they stand for. */
static void
list_entries(
	struct vi_editor *editor,
	const struct ex_map *table,
	size_t count,
	int input)
{
	struct ex_string line;
	const struct ex_map *entry;
	size_t index;
	size_t position;
	unsigned char byte;
	char shown[3];
	int error;

	/* Each entry of the mode is a line. */
	for (index = 0; index < count; index++) {
		entry = &table[index];
		if ((entry->input != 0) != (input != 0)) {
			continue;
		}

		ex_string_init(&line);
		error = ex_string_append(&line, "", 0);
		for (position = 0; error == 0 && position < entry->lhs_length; position++) {
			byte = (unsigned char)entry->lhs[position];
			if (byte < 0x20 || byte == 0x7f) {
				shown[0] = '^';
				shown[1] = (char)(byte ^ 0x40);
				error = ex_string_append(&line, shown, 2);
			} else {
				error = ex_string_append(&line, entry->lhs + position, 1);
			}
		}

		if (error == 0) {
			error = ex_string_append(&line, "\t", 1);
		}

		for (position = 0; error == 0 && position < entry->rhs_length; position++) {
			byte = (unsigned char)entry->rhs[position];
			if (byte < 0x20 || byte == 0x7f) {
				shown[0] = '^';
				shown[1] = (char)(byte ^ 0x40);
				error = ex_string_append(&line, shown, 2);
			} else {
				error = ex_string_append(&line, entry->rhs + position, 1);
			}
		}

		if (error == 0) {
			ex_write_line(editor, line.data, line.length);
		}

		ex_string_free(&line);
	}
}

/* Frees every entry of a table. */
static void
free_table(
	struct ex_map *table,
	size_t *count)
{
	size_t index;

	/* Each entry owns its two texts. */
	for (index = 0; index < *count; index++) {
		free(table[index].lhs);
		free(table[index].rhs);
		table[index].lhs = NULL;
		table[index].rhs = NULL;
	}

	*count = 0;
}

/* Tells whether a byte belongs to a word: a letter, a digit or an underscore. */
static int
is_word_byte(
	int byte)
{
	/* Letters and digits. */
	if (byte >= 'a' && byte <= 'z') {
		return 1;
	}

	if (byte >= 'A' && byte <= 'Z') {
		return 1;
	}

	if (byte >= '0' && byte <= '9') {
		return 1;
	}

	/* The underscore, and any byte of a UTF-8 character. */
	if (byte == '_' || byte >= 0x80) {
		return 1;
	}

	/* Anything else separates words. */
	return 0;
}
