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

static int read_next_unit(struct multibyte_reader *reader, struct multibyte_unit *lookahead, int *has_lookahead, struct multibyte_unit *unit);

/*
 * Runs the fmt command.
 */
int
main(
	int argc,
	char **argv)
{
	struct multibyte_reader reader;
	struct multibyte_unit unit;
	struct multibyte_unit lookahead;
	int has_lookahead;
	int read_status;
	int read_failed;
	int status;
	FILE *f;
	const char *name;
	unsigned long long width;
	unsigned long long col;
	int i;
	int inword;
	int saved_errno;
	unsigned char byte;

	/* Enables the user's locale for character decoding and display width. */
	(void)setlocale(LC_ALL, "");

	/* Sets the default width and loop state. */
	width = 75;
	col = 0;
	i = 1;
	inword = 0;
	status = 0;

	/* Parses the optional -w width argument. */
	if (i < argc && !strcmp(argv[i], "-w") && ++i < argc) {
		if (command_parse_ull(argv[i++], &width) || !width)
			return 2;
	}

	/* Reformats each input file, or standard input when none is given. */
	do {
		if (i == argc || !strcmp(argv[i], "-")) {
			name = "standard input";
			f = stdin;
		} else {
			name = argv[i];
			f = fopen(argv[i], "r");
		}

		/* Reports an input that could not be opened and moves on. */
		if (!f) {
			command_error("fmt", argv[i]);
			status = 1;
			++i;
			continue;
		}

		/* Initializes the multibyte stream reader and one-unit lookahead. */
		memset(&reader, 0, sizeof(reader));
		reader.stream = f;
		has_lookahead = 0;
		read_failed = 0;
		saved_errno = 0;

		/* Reads one locale character or invalid byte at a time. */
		for (;;) {
			read_status = read_next_unit(&reader, &lookahead, &has_lookahead, &unit);
			if (read_status < 0) {
				saved_errno = errno;
				read_failed = 1;
				break;
			}
			if (read_status == 0)
				break;

			/* A newline inspects the next unit to detect a blank-line paragraph break. */
			if (unit.length == 1U && unit.bytes[0] == '\n') {
				read_status = multibyte_read(&reader, &lookahead);
				if (read_status < 0) {
					saved_errno = errno;
					read_failed = 1;
					break;
				}
				if (read_status == 1 && lookahead.length == 1U && lookahead.bytes[0] == '\n') {
					putchar('\n');
					putchar('\n');
					col = 0;
					inword = 0;
				} else {
					if (read_status == 1)
						has_lookahead = 1;
					if (inword) {
						putchar(' ');
						col++;
						inword = 0;
					}
				}
				continue;
			}

			/* ASCII white space ends a word; non-ASCII spaces stay part of a word. */
			if (unit.length == 1U) {
				byte = (unsigned char)unit.bytes[0];
				if (byte < 0x80U && isspace(byte)) {
					if (inword) {
						putchar(' ');
						col++;
						inword = 0;
					}
					continue;
				}
			}

			/* Breaks the line before a new word when the width has been reached. */
			if (col >= width && inword == 0) {
				putchar('\n');
				col = 0;
			}

			/* Writes the character and advances the column by its display width. */
			if (unit.length == 1U) {
				putchar((unsigned char)unit.bytes[0]);
			} else {
				fwrite(unit.bytes, 1, unit.length, stdout);
			}
			col = (unsigned long long)multibyte_advance((size_t)col, unit.character, unit.valid);
			inword = 1;
		}

		/* Reports a read failure before closing the stream. */
		if (read_failed) {
			fprintf(stderr, "fmt: %s: %s\n", name,
				strerror(saved_errno));
			status = 1;
		}

		/* Closes regular input files after reading. */
		if (f != stdin)
			fclose(f);
		++i;
	} while (i < argc);

	/* Ends the final non-empty line with a newline. */
	if (col)
		putchar('\n');

	/* Writes the text out, reporting output that could not be written. */
	status = command_finish_output(status);

	/* Reports whether the text was read and written. */
	return status;
}

/* Returns a buffered lookahead unit if present, otherwise reads the next unit. */
static int
read_next_unit(
	struct multibyte_reader *reader,
	struct multibyte_unit *lookahead,
	int *has_lookahead,
	struct multibyte_unit *unit)
{
	int read_status;

	/* Consumes the saved lookahead unit first. */
	if (*has_lookahead) {
		*unit = *lookahead;
		*has_lookahead = 0;
		return 1;
	}

	/* Reads the next unit from the stream. */
	read_status = multibyte_read(reader, unit);
	if (read_status < 0)
		return -1;
	if (read_status == 0)
		return 0;

	/* Succeeded: one unit was read. */
	return 1;
}
