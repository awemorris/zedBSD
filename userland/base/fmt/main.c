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
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Runs the fmt command.
 */
int
main(
	int argc,
	char **argv)
{
	int status;
	FILE *f;
	const char *name;
	int d;
	unsigned long long width, col;
	int i, c, inword;
	int failed;
	int saved_errno;

	width = 75;
	col = 0;
	i = 1;
	inword = 0;
	status = 0;

	/* Handles the selected command-line operation. */
	if (i < argc && !strcmp(argv[i], "-w") && ++i < argc) {
		/* Validates the command-line arguments. */
		if (command_parse_ull(argv[i++], &width) || !width)
			return 2;
	}
	do {
		if (i == argc || !strcmp(argv[i], "-")) {
			name = "standard input";
			f = stdin;
		} else {
			name = argv[i];
			f = fopen(argv[i], "r");
		}

		/* Checks the current file state. */
		if (!f) {
			command_error("fmt", argv[i]);
			status = 1;
			++i;
			continue;
		}
		while ((c = fgetc(f)) != EOF) {
			/* Classifies the current input character. */
			if (c == '\n') {
				d = fgetc(f);

				/* Checks the current descriptor. */
				if (d == '\n') {
					putchar('\n');
					putchar('\n');
					col = 0;
					inword = 0;
				} else {
					/* Handles the end-of-file condition. */
					if (d != EOF)
						ungetc(d, f);

					/* Handles the inword condition. */
					if (inword) {
						putchar(' ');
						col++;
						inword = 0;
					}
				}
				continue;
			}

			/* Handles the isspace condition. */
			if (isspace((unsigned char)c)) {
				/* Handles the inword condition. */
				if (inword) {
					putchar(' ');
					col++;
					inword = 0;
				}
				continue;
			}

			/* Handles the col condition. */
			if (col >= width && inword == 0) {
				putchar('\n');
				col = 0;
			}
			putchar(c);
			col++;
			inword = 1;
		}

		/* Reports a read failure before closing the stream. */
		saved_errno = errno;
		failed = ferror(f);
		if (failed) {
			fprintf(stderr, "fmt: %s: %s\n", name,
				strerror(saved_errno));
			status = 1;
		}

		/* Checks the current file state. */
		if (f != stdin)
			fclose(f);
		++i;
	} while (i < argc);

	/* Handles the col condition. */
	if (col)
		putchar('\n');

	/* Writes the text out, reporting output that could not be written. */
	status = command_finish_output(status);

	/* Reports whether the text was read and written. */
	return status;
}
