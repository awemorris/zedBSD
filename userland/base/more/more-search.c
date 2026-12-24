/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the lines typed after a command key, searches the file for a
 * pattern, and keeps the marks of the more command.
 */

#include "userland/base/more/more.h"
#include "userland/base/common/command.h"
#include "userland/base/common/pager.h"
#include <regex.h>
#include <stdio.h>
#include <string.h>

/* The key that cancels a line, and the keys that erase in it. */
#define MORE_KEY_ESCAPE 0x1b
#define MORE_KEY_BACKSPACE 0x08
#define MORE_KEY_DELETE 0x7f
#define MORE_KEY_KILL 0x15

static int more_pattern_set(struct more_state *state, const char *text, char *message, size_t message_size);
static int more_search_run(struct more_state *state, int reverse, unsigned long count);
static int more_line_matches(struct more_state *state, size_t line);
static void more_input_lead(struct more_state *state, const char *lead);
static void more_input_erase(struct more_state *state, const char *lead, char *buffer, size_t *used);
static void more_input_redraw(struct more_state *state, const char *lead, const char *buffer, size_t used);
static int more_input_rows(struct more_state *state, const char *text, size_t length, unsigned *column, size_t *row);

/*
 * Reads a line of text typed after a command key, writing the key and the
 * typed text on the last row.  Backspace and delete erase a character, a
 * backspace at the start of the line and escape cancel the line, and control
 * U erases it all.  When the line comes from a -p command it ends with the
 * text, and nothing is written.  Gives 1 for a line, 0 when it is cancelled,
 * and -1 when no key can be read.
 */
int
more_line_input(
	struct more_state *state,
	const char *lead,
	char *buffer,
	size_t size)
{
	size_t used;
	int key;

	/* Writes the key that began the line. */
	used = 0;
	buffer[0] = '\0';
	more_input_lead(state, lead);

	/* Reads keys until the line ends. */
	for (;;) {
		key = more_key_next(state);
		if (key == MORE_KEY_NONE)
			return -1;

		/* The end of the text of a -p command, and a newline, end the line. */
		if (key == MORE_KEY_END || key == '\n' || key == '\r')
			break;

		/* Escape drops the line. */
		if (key == MORE_KEY_ESCAPE)
			return 0;

		/* A backspace erases a character, and drops the line when none is left to erase. */
		if (key == MORE_KEY_BACKSPACE || key == MORE_KEY_DELETE) {
			if (used == 0)
				return 0;

			/* Erases the last character. */
			more_input_erase(state, lead, buffer, &used);
			continue;
		}

		/* Control U erases the whole line. */
		if (key == MORE_KEY_KILL) {
			used = 0;
			buffer[0] = '\0';
			more_input_lead(state, lead);
			continue;
		}

		/* Other control keys are not part of a line. */
		if (key < 32)
			continue;

		/* Adds the byte to the line, and writes it, while there is room. */
		if (used + 1U < size) {
			buffer[used] = (char)key;
			used++;
			buffer[used] = '\0';
			if (!state->queue_active)
				command_write_all(state->screen.input, &buffer[used - 1U], 1);
		}
	}

	/* Succeeded: the line is typed. */
	buffer[used] = '\0';
	return 1;
}

/*
 * Puts the prompt back after a line that was dropped, or notes that the -p
 * command that dropped it did not succeed.
 */
void
more_input_cancel(
	struct more_state *state)
{
	/* Run quietly, a dropped line is a command that failed. */
	if (state->quiet) {
		state->failed = 1;
		return;
	}

	/* Writes the prompt where the line was. */
	more_prompt(state);
}

/*
 * Runs the command that searches for a pattern that is typed: / forward and
 * ? backward, with an optional ! before the pattern for the lines that do
 * not contain it.
 */
int
more_search_command(
	struct more_state *state,
	int key,
	unsigned long count,
	int have_count)
{
	char text[MORE_INPUT_MAX];
	char message[MORE_INPUT_MAX + 80];
	char lead[2];
	const char *pattern;
	int status;
	int reverse;
	int invert;
	int error;

	/* Reads the line that follows the key. */
	lead[0] = (char)key;
	lead[1] = '\0';
	status = more_line_input(state, lead, text, sizeof(text));
	if (status < 0)
		return MORE_CMD_QUIT;

	/* A line that was dropped does nothing. */
	if (status == 0) {
		more_input_cancel(state);
		return MORE_CMD_DONE;
	}

	/* A ! before the pattern asks for the lines that do not contain it. */
	pattern = text;
	invert = 0;
	if (pattern[0] == '!') {
		invert = 1;
		pattern++;
	}

	/* An empty pattern is the one of the last search; any other is the new one. */
	if (pattern[0] == '\0') {
		if (!state->pattern_valid) {
			more_report(state, "No previous regular expression");
			return MORE_CMD_DONE;
		}
	} else {
		error = more_pattern_set(state, pattern, message, sizeof(message));
		if (error != 0) {
			more_report(state, message);
			return MORE_CMD_DONE;
		}
	}

	/* The direction and the ! are the ones of this search from now on. */
	reverse = (key == '?');
	state->search_reverse = reverse;
	state->search_invert = invert;

	/* Searches. */
	if (!have_count)
		count = 1;

	/* Finds the line. */
	status = more_search_run(state, reverse, count);

	/* Succeeded: the search is done. */
	return status;
}

/*
 * Runs the commands that repeat the last search: n the same way, N the other
 * way.
 */
int
more_search_repeat(
	struct more_state *state,
	int flip,
	unsigned long count,
	int have_count)
{
	int reverse;
	int status;

	/* There has to be a search to repeat. */
	if (!state->pattern_valid) {
		more_report(state, "No previous regular expression");
		return MORE_CMD_DONE;
	}

	/* N goes the other way from the last search. */
	reverse = state->search_reverse;
	if (flip)
		reverse = !reverse;

	/* Searches again. */
	if (!have_count)
		count = 1;

	/* Finds the line. */
	status = more_search_run(state, reverse, count);

	/* Succeeded: the search is done. */
	return status;
}

/*
 * Runs the command that marks the current position with a lowercase letter.
 */
int
more_mark_set(
	struct more_state *state)
{
	int key;
	size_t index;

	/* Reads the letter. */
	key = more_key_next(state);
	if (key == MORE_KEY_NONE)
		return MORE_CMD_QUIT;

	/* Only the lowercase letters name marks. */
	if (key < 'a' || key > 'z') {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* Remembers the line of the current position. */
	index = (size_t)(key - 'a');
	state->mark_line[index] = more_current_line(state);
	state->mark_set[index] = 1;

	/* Succeeded: the mark is set. */
	return MORE_CMD_DONE;
}

/*
 * Runs the commands that start with an apostrophe: 'letter goes to a mark,
 * and '' goes to where the last large move came from.
 */
int
more_mark_return(
	struct more_state *state)
{
	struct more_place place;
	struct more_place old_top;
	size_t index;
	int key;

	/* Reads the letter. */
	key = more_key_next(state);
	if (key == MORE_KEY_NONE)
		return MORE_CMD_QUIT;

	/* A second apostrophe goes back to the place before the last large move, or to the start. */
	if (key == '\'') {
		old_top = state->top;
		place.line = 0;
		place.row = 0;
		if (state->previous_valid)
			more_line_place(state, (unsigned long)state->previous.line, &place);

		/* Goes there; the place left is where the next '' comes back to. */
		more_move(state, place, MORE_SHOW_AUTO);
		state->previous = old_top;
		state->previous_valid = 1;
		return MORE_CMD_DONE;
	}

	/* Only the lowercase letters name marks. */
	if (key < 'a' || key > 'z') {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* A mark that was never set is told. */
	index = (size_t)(key - 'a');
	if (!state->mark_set[index]) {
		more_report(state, "Mark not set");
		return MORE_CMD_DONE;
	}

	/* Goes to the mark, which becomes the current position. */
	more_current_place(state, state->mark_line[index], &place);
	more_move(state, place, MORE_SHOW_AUTO);

	/* Succeeded: the screen is at the mark. */
	return MORE_CMD_DONE;
}

/*
 * Forgets every mark and the place a large move came from, as a new file
 * starts.
 */
void
more_marks_clear(
	struct more_state *state)
{
	size_t index;

	/* No letter names a line. */
	for (index = 0; index < MORE_MARK_COUNT; index++) {
		state->mark_line[index] = 0;
		state->mark_set[index] = 0;
	}

	/* No large move has been made in the file. */
	state->previous_valid = 0;
}

/*
 * Frees the regular expression of the last search.
 */
void
more_search_free(
	struct more_state *state)
{
	/* Nothing to free when no search was made. */
	if (!state->pattern_valid)
		return;

	/* Frees it. */
	regfree(&state->pattern);
	state->pattern_valid = 0;
}

/*
 * Makes a pattern the one of the last search.  The pattern is a basic
 * regular expression.  Gives 0, or nonzero with the reason in the message,
 * and then the pattern of the last search is kept.
 */
static int
more_pattern_set(
	struct more_state *state,
	const char *text,
	char *message,
	size_t message_size)
{
	regex_t compiled;
	char reason[160];
	int flags;
	int error;

	/* Compiles the pattern; -i makes it match without regard to case. */
	flags = REG_NOSUB;
	if (state->options->ignore_case)
		flags |= REG_ICASE;

	/* A pattern that does not compile is told, with the reason. */
	error = regcomp(&compiled, text, flags);
	if (error != 0) {
		regerror(error, &compiled, reason, sizeof(reason));
		snprintf(message, message_size, "Invalid regular expression: %s", reason);
		return error;
	}

	/* The new pattern replaces the old. */
	more_search_free(state);
	state->pattern = compiled;
	state->pattern_valid = 1;

	/* Succeeded: the pattern is set. */
	return 0;
}

/*
 * Searches from the first line of the screen for the count-th line that has
 * the pattern, or does not have it, and shows the screen that begins with
 * it.  The search forward starts at the line after the first line of the
 * screen, and backward at the line before it.
 */
static int
more_search_run(
	struct more_state *state,
	int reverse,
	unsigned long count)
{
	struct more_place place;
	unsigned long seen;
	size_t line;
	size_t found;
	int matched;
	int hit;
	int error;
	int stop;
	int has_line;

	/* Finds the line the search starts at. */
	has_line = 1;
	line = state->top.line;
	if (reverse) {
		if (line == 0)
			has_line = 0;
		else
			line--;
	} else {
		line++;
	}

	/* Looks at each line in turn until the count-th is found. */
	seen = 0;
	found = 0;
	while (has_line) {
		/* A signal that stops the command stops the search. */
		stop = more_stop_signal();
		if (stop != 0)
			return MORE_CMD_DONE;

		/* The file is read as far as the line, and a line past its end ends the search. */
		error = more_file_need(&state->file, line);
		if (error != 0)
			return MORE_CMD_DONE;

		/* A line past the end of the file ends the search. */
		if (line >= state->file.lines)
			break;

		/* A line is a hit when it has the pattern, or when it has not and the search is for that. */
		matched = more_line_matches(state, line);
		hit = (matched != state->search_invert);
		if (hit) {
			seen++;
			if (seen == count) {
				found = line;
				break;
			}
		}

		/* Goes on to the next line, or stops at the first line when going back. */
		if (reverse) {
			if (line == 0)
				break;

			/* Goes to the line before. */
			line--;
		} else {
			line++;
		}
	}

	/* Not enough lines are found. */
	if (seen < count) {
		more_report(state, "Pattern not found");
		return MORE_CMD_DONE;
	}

	/* Shows the screen that begins with the line. */
	place.line = found;
	place.row = 0;
	more_move(state, place, MORE_SHOW_AUTO);

	/* Succeeded: the screen is at the line. */
	return MORE_CMD_DONE;
}

/*
 * Tells whether the pattern of the last search is found in a line of the
 * file, as the line is shown: without the characters struck over each other.
 */
static int
more_line_matches(
	struct more_state *state,
	size_t line)
{
	unsigned char bytes[MORE_LINE_READ_MAX + 1U];
	ssize_t got;
	size_t length;
	int status;

	/* Reads the line. */
	got = more_file_line(&state->file, line, bytes, MORE_LINE_READ_MAX, state->options->raw_control);
	if (got < 0)
		return 0;

	/* The line is searched as it is shown, unless -u shows it as it is. */
	length = (size_t)got;
	if (!state->options->raw_control)
		length = pager_strip_overstrike(bytes, length);

	/* Ends the line as a string, for the match. */
	bytes[length] = '\0';

	/* Matches the pattern against the line. */
	status = regexec(&state->pattern, (const char *)bytes, 0, NULL, 0);
	if (status == 0)
		return 1;

	/* Succeeded: the pattern is not in the line. */
	return 0;
}

/*
 * Writes the key that begins a typed line, on the last row.
 */
static void
more_input_lead(
	struct more_state *state,
	const char *lead)
{
	/* A line that comes from a -p command is not shown. */
	if (state->queue_active)
		return;

	/* Clears the last row and writes the key. */
	command_write_all(state->screen.input, "\r\033[K", 4);
	command_write_all(state->screen.input, lead, strlen(lead));
	state->prompt_shown = 1;
}

/*
 * Erases the last character of a typed line, a whole character when it is
 * made of several bytes, and takes it off the last row.  A character that has
 * no column, such as a combining mark, is taken off by drawing the row again.
 */
static void
more_input_erase(
	struct more_state *state,
	const char *lead,
	char *buffer,
	size_t *used)
{
	size_t start;
	size_t taken;
	unsigned width;
	unsigned column;

	/* Finds where the last character starts. */
	start = *used - 1U;
	while (start > 0 && (((unsigned char)buffer[start]) & 0xc0U) == 0x80U)
		start--;

	/* Measures it, to erase as many columns as it took. */
	pager_measure_character((const unsigned char *)buffer, *used, start, &taken, &width);

	/* The character is gone from the line. */
	*used = start;
	buffer[start] = '\0';

	/* Takes it off the last row. */
	if (state->queue_active)
		return;

	/* A character with no column is drawn on another one: there is nothing to back over. */
	if (width == 0) {
		more_input_redraw(state, lead, buffer, *used);
		return;
	}

	/* Backs over each column the character took. */
	for (column = 0; column < width; column++)
		command_write_all(state->screen.input, "\b \b", 3);
}

/*
 * Draws the last row of a typed line again, from the character the row
 * begins with.  The rows above it stay as they are on the screen.
 */
static void
more_input_redraw(
	struct more_state *state,
	const char *lead,
	const char *buffer,
	size_t used)
{
	size_t lead_row;
	size_t buffer_row;
	unsigned column;
	int in_buffer;

	/* Finds where the last row begins, in the prompt or in what was typed. */
	column = 0;
	lead_row = 0;
	buffer_row = 0;
	more_input_rows(state, lead, strlen(lead), &column, &lead_row);
	in_buffer = more_input_rows(state, buffer, used, &column, &buffer_row);

	/* A last row that begins in what was typed has none of the prompt. */
	if (in_buffer)
		more_input_lead(state, "");
	else
		more_input_lead(state, lead + lead_row);
	command_write_all(state->screen.input, buffer + buffer_row, used - buffer_row);
}

/*
 * Follows a part of a typed line across the rows of the screen: *column is the
 * column the part begins at, and comes out as the column after it.  Gives 1,
 * with *row set to where the last row begins, when the part goes on to another
 * row, and 0 otherwise.
 */
static int
more_input_rows(
	struct more_state *state,
	const char *text,
	size_t length,
	unsigned *column,
	size_t *row)
{
	size_t at;
	size_t taken;
	unsigned width;
	int wrapped;

	/* Takes the part a character at a time. */
	wrapped = 0;
	for (at = 0; at < length; at += taken) {
		pager_measure_character((const unsigned char *)text, length, at, &taken, &width);

		/* A character that does not fit in what is left of a row begins the next one. */
		if (width != 0 && *column + width > state->screen.columns) {
			*column = 0;
			*row = at;
			wrapped = 1;
		}

		/* It takes its columns on the row it is on. */
		*column += width;
	}

	/* Succeeded: whether another row was begun. */
	return wrapped;
}
