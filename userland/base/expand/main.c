/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Converts tabs to spaces (POSIX XCU expand).
 *
 *	expand [-t tablist] [file...]
 *
 * Each tab becomes the spaces up to the next tab stop: every eight columns,
 * every n columns for -t n, or the listed columns for -t with a list,
 * after whose last stop a tab becomes one space.  A backspace moves the
 * column back by one and a newline starts again at column 0; every other
 * byte takes one column (the POSIX locale).  - or no file reads standard
 * input.
 */

#include "userland/base/common/multibyte.h"
#include "userland/base/expand/tabs.h"
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int expand_stream(FILE *input, const struct tab_stops *tabs);
static int expand_operand(const char *path, const struct tab_stops *tabs);
static void usage(void);

/*
 * Runs expand.
 */
int
main(
	int argc,
	char **argv)
{
	struct tab_stops tabs;
	int option;
	int index;
	int failed;
	int status;

	/* Enables the user's locale for character decoding and display width. */
	(void)setlocale(LC_ALL, "");

	/* Reads -t; without it the stops are every eight columns. */
	tab_stops_default(&tabs);
	for (;;) {
		option = getopt(argc, argv, "t:");
		if (option == -1)
			break;

		/* -t is the only option. */
		if (option != 't')
			usage();
		status = tab_stops_parse("expand", optarg, &tabs);
		if (status != 0)
			return 1;
	}

	/* Expands each file, or standard input. */
	failed = 0;
	if (optind >= argc) {
		status = expand_operand("-", &tabs);
		if (status != 0)
			failed = 1;
	}

	/* Each file named, in turn. */
	for (index = optind; index < argc; index++) {
		status = expand_operand(argv[index], &tabs);
		if (status != 0)
			failed = 1;
	}

	/* A failed write is an error too. */
	status = fflush(stdout);
	if (status != 0) {
		fprintf(stderr, "expand: write error: %s\n", strerror(errno));
		return 1;
	}

	/* Reports whether any file could not be read. */
	if (failed)
		return 1;

	/* Succeeded: every file was expanded. */
	return 0;
}

/* Opens one operand, - being standard input, and expands it. */
static int
expand_operand(
	const char *path,
	const struct tab_stops *tabs)
{
	FILE *input;
	int status;
	int compare;

	/* - is standard input. */
	compare = strcmp(path, "-");
	if (compare == 0) {
		status = expand_stream(stdin, tabs);
		if (status != 0) {
			fprintf(stderr, "expand: standard input: %s\n", strerror(errno));
			return -1;
		}

		/* Succeeded: standard input was expanded. */
		return 0;
	}

	/* Opens the file. */
	input = fopen(path, "r");
	if (input == NULL) {
		fprintf(stderr, "expand: %s: %s\n", path, strerror(errno));
		return -1;
	}

	/* Expands it and closes it. */
	status = expand_stream(input, tabs);
	if (status != 0)
		fprintf(stderr, "expand: %s: %s\n", path, strerror(errno));
	fclose(input);

	/* Reports a read error. */
	if (status != 0)
		return -1;

	/* Succeeded: the file was expanded. */
	return 0;
}

/*
 * Copies a stream to standard output with its tabs expanded.  Returns -1
 * after a read error.
 */
static int
expand_stream(
	FILE *input,
	const struct tab_stops *tabs)
{
	struct multibyte_reader reader;
	struct multibyte_unit unit;
	size_t column;
	size_t next;
	unsigned char byte;
	int raw;
	int failed;
	int saved_errno;
	int read_status;
	int status;

	/* Reads character by character, keeping the column of the next one. */
	memset(&reader, 0, sizeof(reader));
	reader.stream = input;
	column = 0;
	for (;;) {
		/* Handles ASCII directly when no multibyte bytes are pending. */
		if (reader.count == 0 && !reader.ended) {
			raw = getc(input);
			if (raw == EOF) {
				saved_errno = errno;
				failed = ferror(input);
				if (failed) {
					errno = saved_errno;
					return -1;
				}

				/* End of stream reached cleanly. */
				reader.ended = 1;
				break;
			}

			/* Expands or copies ASCII bytes without entering the multibyte decoder. */
			if (raw < 0x80) {
				if (raw == '\t') {
					status = tab_stops_next(tabs, column, &next);
					if (status != 0)
						next = column + 1U;
					while (column < next) {
						putchar(' ');
						column++;
					}
					continue;
				}
				putchar(raw);
				if (raw == '\n') {
					column = 0;
				} else if (raw == '\b') {
					if (column > 0)
						column--;
				} else {
					column++;
				}
				continue;
			}

			/* Buffers the non-ASCII lead byte for multibyte_read. */
			reader.pending[0] = (unsigned char)raw;
			reader.count = 1U;
		}

		/* Decodes one multibyte character or invalid byte. */
		read_status = multibyte_read(&reader, &unit);
		if (read_status < 0)
			return -1;
		if (read_status == 0)
			break;

		/* Handles single-byte characters, including tab, newline and backspace. */
		if (unit.length == 1U) {
			byte = (unsigned char)unit.bytes[0];
			if (byte == '\t') {
				status = tab_stops_next(tabs, column, &next);
				if (status != 0)
					next = column + 1U;
				while (column < next) {
					putchar(' ');
					column++;
				}

				/* The tab has been replaced. */
				continue;
			}

			/* Copies the byte and updates the column. */
			putchar((int)byte);
			if (byte == '\n') {
				column = 0;
			} else if (byte == '\b') {
				if (column > 0)
					column--;
			} else if (byte < 0x80U) {
				column++;
			} else {
				column = multibyte_advance(column, unit.character, unit.valid);
			}
			continue;
		}

		/* Copies a multibyte character and advances by its display width. */
		fwrite(unit.bytes, 1, unit.length, stdout);
		column = multibyte_advance(column, unit.character, unit.valid);
	}

	/* Succeeded: the whole stream was copied. */
	return 0;
}

/* Writes the usage message and exits with an error status. */
static void
usage(void)
{
	/* Names the POSIX form. */
	fprintf(stderr, "usage: expand [-t tablist] [file...]\n");
	exit(1);
}
