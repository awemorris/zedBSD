/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD fmt userland command.
 */

#include "userland/base/common/command.h"
#include "userland/base/common/multibyte.h"
#include <ctype.h>
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What has been read and not written, and where the output stands. */
struct fmt_state {
	/* The word being read: its bytes and its width in columns. */
	char *word;
	size_t length;
	size_t capacity;
	size_t word_width;

	/* The columns of the output line, 0 at its start. */
	size_t column;

	/* The most columns a line may have. */
	unsigned long long width;

	/* Whether the input line being read has held a word. */
	int line_has_word;
};

static int read_text(FILE *stream, struct fmt_state *state);
static int add_to_word(struct fmt_state *state, const struct multibyte_unit *unit);
static void write_word(struct fmt_state *state);
static void end_line(struct fmt_state *state);

/*
 * Runs the fmt command.
 */
int
main(
	int argc,
	char **argv)
{
	struct fmt_state state;
	FILE *stream;
	const char *name;
	int index;
	int differs;
	int status;
	int error;

	/* Enables the user's locale for character decoding and display width. */
	(void)setlocale(LC_ALL, "");

	/* Starts at the beginning of a line of the default width. */
	memset(&state, 0, sizeof(state));
	state.width = 75;
	index = 1;
	status = 0;

	/* Parses the optional -w width argument. */
	if (argc > 2) {
		differs = strcmp(argv[1], "-w");
		if (differs == 0) {
			error = command_parse_ull(argv[2], &state.width);
			if (error != 0 || state.width == 0)
				return 2;
			index = 3;
		}
	}

	/* Reformats each input file, or standard input when none is given. */
	do {
		name = "-";
		if (index < argc)
			name = argv[index];
		index++;

		/* Opens the input. */
		differs = strcmp(name, "-");
		stream = stdin;
		if (differs != 0)
			stream = fopen(name, "r");
		if (stream == NULL) {
			command_error("fmt", name);
			status = 1;
			continue;
		}
		if (stream == stdin)
			name = "standard input";

		/* Reformats its text; the end of a file ends a word too. */
		error = read_text(stream, &state);
		write_word(&state);
		state.line_has_word = 0;
		if (error != 0) {
			fprintf(stderr, "fmt: %s: %s\n", name, strerror(error));
			status = 1;
		}

		/* Closes a file this command opened. */
		if (stream != stdin)
			fclose(stream);
	} while (index < argc);

	/* Ends the last line. */
	end_line(&state);
	free(state.word);

	/* Writes the text out, reporting output that could not be written. */
	status = command_finish_output(status);

	/* Reports whether the text was read and written. */
	return status;
}

/* Reads a stream to its end and writes its words; 0, or the errno of what failed. */
static int
read_text(
	FILE *stream,
	struct fmt_state *state)
{
	struct multibyte_reader reader;
	struct multibyte_unit unit;
	unsigned char byte;
	int status;
	int space;

	/* Reads one locale character or invalid byte at a time. */
	memset(&reader, 0, sizeof(reader));
	reader.stream = stream;
	for (;;) {
		status = multibyte_read(&reader, &unit);
		if (status < 0)
			return errno;
		if (status == 0)
			break;

		/* ASCII white space ends a word; a non-ASCII space stays part of one. */
		space = 0;
		byte = (unsigned char)unit.bytes[0];
		if (unit.length == 1U && byte < 0x80U)
			space = isspace(byte);
		if (!space) {
			status = add_to_word(state, &unit);
			if (status != 0)
				return status;
			continue;
		}

		/* The word is complete. */
		write_word(state);
		if (byte != '\n')
			continue;

		/* A line without a word ends the paragraph and is kept. */
		if (!state->line_has_word) {
			end_line(state);
			putchar('\n');
		}
		state->line_has_word = 0;
	}

	/* Succeeded: the stream is at its end. */
	return 0;
}

/* Adds a character to the word being read; 0 or ENOMEM. */
static int
add_to_word(
	struct fmt_state *state,
	const struct multibyte_unit *unit)
{
	char *larger;
	size_t capacity;

	/* Makes room for the longest character. */
	if (state->capacity - state->length < sizeof(unit->bytes)) {
		capacity = state->capacity * 2U + 64U;
		larger = realloc(state->word, capacity);
		if (larger == NULL)
			return ENOMEM;
		state->word = larger;
		state->capacity = capacity;
	}

	/* Adds its bytes and its columns. */
	memcpy(state->word + state->length, unit->bytes, unit->length);
	state->length += unit->length;
	state->word_width = multibyte_advance(state->word_width, unit->character, unit->valid);
	state->line_has_word = 1;

	/* Succeeded: the word is longer. */
	return 0;
}

/* Writes the word that was read, if any, on this line or on a new one when it does not fit. */
static void
write_word(
	struct fmt_state *state)
{
	/* Nothing was read since the last one. */
	if (state->length == 0)
		return;

	/* A word that does not fit after a space starts a line; a longer one than a line stands alone. */
	if (state->column != 0) {
		if (state->column + 1U + state->word_width > state->width) {
			end_line(state);
		} else {
			putchar(' ');
			state->column++;
		}
	}

	/* Writes the word and forgets it. */
	fwrite(state->word, 1, state->length, stdout);
	state->column += state->word_width;
	state->length = 0;
	state->word_width = 0;
}

/* Ends the output line, if it holds anything. */
static void
end_line(
	struct fmt_state *state)
{
	/* An empty line is only written for one of the input. */
	if (state->column == 0)
		return;
	putchar('\n');
	state->column = 0;
}
