/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Merges corresponding or subsequent lines of files (POSIX XCU paste).
 *
 *	paste [-s] [-d list] file...
 *
 * Without -s the files are read side by side: the lines with the same
 * number are joined into one, separated by the delimiters of the list in
 * turn (a tab by default), until every file ends; a file that ended gives
 * empty lines.  With -s each file's lines are joined into one line.  The
 * list may hold \n, \t, \\ and \0 (no delimiter).  - is standard input and
 * may be given more than once; each takes the next line of it.
 */

#include "userland/base/common/command.h"
#include "userland/base/common/multibyte.h"

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One delimiter in the list; a length of 0 is \0, no delimiter. */
struct delimiter_unit {
	char bytes[MB_LEN_MAX];
	size_t length;
};

/* The delimiter list. */
struct delimiters {
	struct delimiter_unit items[256];
	size_t count;
};

/* A line being read. */
struct line {
	char *data;
	size_t length;
	size_t capacity;
};

static int read_options(int argc, char **argv, int *serial, struct delimiters *delimiters);
static void parse_delimiters(const char *list, struct delimiters *delimiters);
static void write_delimiter(const struct delimiters *delimiters, size_t index);
static int paste_parallel(FILE **streams, char **names, int count, const struct delimiters *delimiters);
static int paste_serial(FILE *stream, const char *name, const struct delimiters *delimiters);
static int read_line(FILE *stream, struct line *line);
static void usage(void);

/*
 * Runs paste.
 */
int
main(
	int argc,
	char **argv)
{
	struct delimiters delimiters;
	FILE **streams;
	char dash[] = "-";
	char *standard_input;
	char **names;
	int serial;
	int first;
	int count;
	int index;
	int compare;
	int status;

	/* The name that stands for the standard input. */
	standard_input = dash;

	/* Sets the locale so -d splits multibyte delimiters by character. */
	(void)setlocale(LC_ALL, "");

	/* The options; without a file the standard input is read. */
	first = read_options(argc, argv, &serial, &delimiters);
	names = argv + first;
	count = argc - first;
	if (count < 1) {
		names = &standard_input;
		count = 1;
	}

	/* The files; - is standard input. */
	streams = calloc((size_t)count, sizeof(*streams));
	if (streams == NULL) {
		fprintf(stderr, "paste: out of memory\n");
		return 1;
	}

	/* Each file; - is standard input. */
	for (index = 0; index < count; index++) {
		compare = strcmp(names[index], "-");
		streams[index] = stdin;
		if (compare != 0)
			streams[index] = fopen(names[index], "r");
		if (streams[index] == NULL) {
			fprintf(stderr, "paste: %s: %s\n", names[index], strerror(errno));
			return 1;
		}
	}

	/* Side by side. */
	if (!serial) {
		status = paste_parallel(streams, names, count, &delimiters);
		status = command_finish_output(status);
		return status;
	}

	/* One file after another. */
	status = 0;
	for (index = 0; index < count; index++) {
		compare = paste_serial(streams[index], names[index],
				       &delimiters);
		if (compare != 0)
			status = 1;
	}

	/* Writes the lines out, reporting output that could not be written. */
	status = command_finish_output(status);

	/* Reports whether every file was read and written. */
	return status;
}

/* Reads the options; returns the index of the first file. */
static int
read_options(
	int argc,
	char **argv,
	int *serial,
	struct delimiters *delimiters)
{
	const char *word;
	const char *letter;
	const char *argument;
	int index;

	/* No -s, and a tab between lines. */
	*serial = 0;
	parse_delimiters("\t", delimiters);
	for (index = 1; index < argc; index++) {
		/* A file, or - alone, ends the options; so does --. */
		word = argv[index];
		if (word[0] != '-' || word[1] == '\0')
			break;
		if (word[1] == '-' && word[2] == '\0')
			return index + 1;

		/* Each letter of the word. */
		for (letter = word + 1; *letter != '\0'; letter++) {
			/* -s. */
			if (*letter == 's') {
				*serial = 1;
				continue;
			}

			/* Any other letter but -d is not an option. */
			if (*letter != 'd')
				usage();

			/* -d list: the rest of the word, or the next word. */
			argument = letter + 1;
			if (*argument == '\0') {
				if (index + 1 >= argc)
					usage();
				index++;
				argument = argv[index];
			}

			/* The list. */
			parse_delimiters(argument, delimiters);
			break;
		}
	}

	/* Succeeded: the first file. */
	return index;
}

/* Parses a delimiter list with its escapes. */
static void
parse_delimiters(
	const char *list,
	struct delimiters *delimiters)
{
	struct delimiter_unit unit;
	size_t list_length;
	size_t position;
	size_t next;
	size_t cur_max;
	char value;

	/* Each character of the list. */
	memset(delimiters, 0, sizeof(*delimiters));
	list_length = strlen(list);
	cur_max = (size_t)MB_CUR_MAX;
	position = 0;
	while (position < list_length &&
	       delimiters->count < sizeof(delimiters->items) /
	       sizeof(delimiters->items[0])) {
		/* A character, or an escape. */
		memset(&unit, 0, sizeof(unit));
		if (list[position] == '\\' && position + 1U < list_length) {
			position++;
			value = list[position];
			if (value == 'n') {
				unit.bytes[0] = '\n';
				unit.length = 1U;
				position++;
			} else if (value == 't') {
				unit.bytes[0] = '\t';
				unit.length = 1U;
				position++;
			} else if (value == '0') {
				unit.length = 0;
				position++;
			} else if (cur_max == 1U ||
				   (unsigned char)value < 0x80U) {
				unit.bytes[0] = value;
				unit.length = 1U;
				position++;
			} else {
				next = multibyte_next(list, list_length,
						      position, NULL);
				unit.length = next - position;
				memcpy(unit.bytes, list + position, unit.length);
				position = next;
			}
		} else if (cur_max == 1U ||
			   (unsigned char)list[position] < 0x80U) {
			unit.bytes[0] = list[position];
			unit.length = 1U;
			position++;
		} else {
			next = multibyte_next(list, list_length, position, NULL);
			unit.length = next - position;
			memcpy(unit.bytes, list + position, unit.length);
			position = next;
		}

		/* The delimiter, added. */
		delimiters->items[delimiters->count] = unit;
		delimiters->count++;
	}

	/* An empty list is no delimiter at all. */
	if (delimiters->count == 0) {
		delimiters->items[0].length = 0;
		delimiters->count = 1U;
	}
}

/* Writes the delimiter at a place in the list, which it goes round. */
static void
write_delimiter(
	const struct delimiters *delimiters,
	size_t index)
{
	size_t at;

	/* The entry, unless it is \0. */
	at = index % delimiters->count;
	if (delimiters->items[at].length > 0) {
		fwrite(delimiters->items[at].bytes, 1,
		       delimiters->items[at].length, stdout);
	}
}

/*
 * Joins the lines with the same number from every file, until every file
 * has ended.
 */
static int
paste_parallel(
	FILE **streams,
	char **names,
	int count,
	const struct delimiters *delimiters)
{
	struct line *lines;
	unsigned char *have;
	const char *name;
	int remaining;
	int index;
	int read;
	int status;
	int failed;
	int saved_errno;
	int compare;

	/* A line buffer and a flag for each file. */
	lines = calloc((size_t)count, sizeof(*lines));
	have = calloc((size_t)count, 1);
	if (lines == NULL || have == NULL) {
		fprintf(stderr, "paste: out of memory\n");
		return 1;
	}

	/* Until every file has ended. */
	status = 0;
	for (;;) {
		/* A line from each file that has not ended. */
		remaining = 0;
		for (index = 0; index < count; index++) {
			read = 0;
			if (streams[index] != NULL) {
				read = read_line(streams[index], &lines[index]);
				if (!read) {
					saved_errno = errno;
					failed = ferror(streams[index]);
					if (failed) {
						name = names[index];
						compare = strcmp(name, "-");
						if (compare == 0)
							name = "standard input";
						fprintf(stderr, "paste: %s: %s\n",
							name,
							strerror(saved_errno));
						status = 1;
					}
					streams[index] = NULL;
				}
			}
			have[index] = (unsigned char)read;
			if (read)
				remaining = 1;
		}

		/* Every file has ended. */
		if (!remaining)
			break;

		/* The lines, with the delimiters between them. */
		for (index = 0; index < count; index++) {
			if (index > 0)
				write_delimiter(delimiters, (size_t)index - 1U);
			if (have[index] && lines[index].length > 0) {
				fwrite(lines[index].data, 1, lines[index].length,
				       stdout);
			}
		}

		/* The joined line ends. */
		putchar('\n');
	}

	/* The buffers go. */
	for (index = 0; index < count; index++)
		free(lines[index].data);
	free(lines);
	free(have);

	/* Reports whether any file failed to read. */
	if (status != 0)
		return status;

	/* Succeeded. */
	return 0;
}

/* Joins every line of one file into one line (-s). */
static int
paste_serial(
	FILE *stream,
	const char *name,
	const struct delimiters *delimiters)
{
	struct line line;
	size_t index;
	int read;
	int failed;
	int saved_errno;
	int compare;

	/* Each line of the file. */
	memset(&line, 0, sizeof(line));
	for (index = 0;; index++) {
		/* The next line, after the delimiter. */
		read = read_line(stream, &line);
		if (!read)
			break;
		if (index > 0)
			write_delimiter(delimiters, index - 1U);
		if (line.length > 0)
			fwrite(line.data, 1, line.length, stdout);
	}

	/* Reports a read failure on the stream. */
	saved_errno = errno;
	failed = ferror(stream);
	if (failed) {
		compare = strcmp(name, "-");
		if (compare == 0)
			name = "standard input";
		fprintf(stderr, "paste: %s: %s\n", name, strerror(saved_errno));
	}

	/* The line ends, whether the file was read whole or not. */
	putchar('\n');
	free(line.data);

	/* Reports a file that could not be read whole. */
	if (failed)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Reads one line, without its newline.  Returns 0 at the end. */
static int
read_line(
	FILE *stream,
	struct line *line)
{
	int value;
	int newline;

	/* Bytes up to the newline. */
	line->length = 0;
	newline = 0;
	for (;;) {
		/* The next byte. */
		value = getc(stream);
		if (value == EOF)
			break;
		if (value == '\n') {
			newline = 1;
			break;
		}

		/* Room for it. */
		if (line->length + 1U > line->capacity) {
			line->capacity = line->capacity * 2U + 128U;
			line->data = realloc(line->data, line->capacity);
			if (line->data == NULL) {
				fprintf(stderr, "paste: out of memory\n");
				exit(1);
			}
		}

		/* The byte. */
		line->data[line->length] = (char)value;
		line->length++;
	}

	/* The end of the input. */
	if (line->length == 0 && !newline)
		return 0;
	return 1;
}

/* Reports the usage and ends paste. */
static void
usage(
	void)
{
	/* The form. */
	fprintf(stderr, "usage: paste [-s] [-d list] [file...]\n");
	exit(1);
}
