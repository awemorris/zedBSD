/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reports or filters out repeated lines (POSIX XCU uniq).
 *
 *	uniq [-c|-d|-u] [-f fields] [-s chars] [input [output]]
 *
 * Adjacent lines that compare equal are one group.  -f skips that many
 * fields (a field is blanks then non-blanks) and -s that many characters
 * before comparing.  Each group is written once; -d writes only groups of
 * more than one line, -u only groups of one, and -c puts the size of the
 * group before the line (padded to 7, as GNU uniq does).
 *
 * GNU's extensions: -i compares ignoring case, -w N compares at most N
 * characters, -z reads and writes lines that end with a NUL byte, the long
 * options, and options after operands (unless POSIXLY_CORRECT is set).
 */

#include "userland/base/common/command.h"
#include "userland/base/common/multibyte.h"

#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>
#include "include/kern/os-name.h"

/* The codes of the long options that have no letter. */
#define OPTION_HELP	256
#define OPTION_VERSION	257

/*
 * The options written in full.
 *
 * The table is read by the scan of the command line only; the letter a
 * long option shares its code with makes the two forms one case.
 */
static const struct command_long_option uniq_long_options[] = {
	{"check-chars", COMMAND_VALUE_REQUIRED, 'w'},
	{"count", COMMAND_VALUE_NONE, 'c'},
	{"help", COMMAND_VALUE_NONE, OPTION_HELP},
	{"ignore-case", COMMAND_VALUE_NONE, 'i'},
	{"repeated", COMMAND_VALUE_NONE, 'd'},
	{"skip-chars", COMMAND_VALUE_REQUIRED, 's'},
	{"skip-fields", COMMAND_VALUE_REQUIRED, 'f'},
	{"unique", COMMAND_VALUE_NONE, 'u'},
	{"version", COMMAND_VALUE_NONE, OPTION_VERSION},
	{"zero-terminated", COMMAND_VALUE_NONE, 'z'},
	{NULL, 0, 0}
};

/* The options. */
struct options {
	int count;
	int repeated;
	int unique;
	unsigned long fields;
	unsigned long characters;

	/* GNU's: case ignored, the characters compared (-w), the end of a line. */
	int ignore_case;
	int limited;
	unsigned long check;
	int end;
};

/* A line being read. */
struct line {
	char *data;
	size_t length;
	size_t capacity;
};

static int read_options(int argc, char **argv, struct options *options);
static unsigned long parse_number(const char *text);
static int read_line(FILE *stream, struct line *line, int end);
static int same_bytes(const char *left, const char *right, size_t length, int ignore_case);
static size_t advance_chars(const char *text, size_t length, size_t position, unsigned long count);
static int same_chars_folded(const char *left, size_t left_length, const char *right, size_t right_length, int limited, unsigned long limit);
static size_t compared_part(const struct options *options, const struct line *line);
static int same_lines(const struct options *options, const struct line *left, const struct line *right);
static void write_group(const struct options *options, FILE *output, const struct line *line, unsigned long size);
static void swap_lines(struct line *left, struct line *right);
static int is_blank(char value);
static void usage(void);

/*
 * Runs uniq.
 */
int
main(
	int argc,
	char **argv)
{
	struct options options;
	struct line previous;
	struct line current;
	unsigned long size;
	FILE *input;
	FILE *output;
	const char *input_name;
	const char *output_name;
	int count;
	int first;
	int read;
	int same;
	int compare;
	int status;
	int failed;
	int saved_errno;

	/* Sets the locale so character counts and case folding follow LC_CTYPE. */
	(void)setlocale(LC_ALL, "");

	/* The options and at most two operands, which follow argv[0]. */
	memset(&options, 0, sizeof(options));
	options.end = '\n';
	count = read_options(argc, argv, &options);
	first = 1;
	argc = first + count;
	if (count > 2)
		usage();

	/* The input: standard input, - or a file. */
	input = stdin;
	input_name = "standard input";
	if (first < argc) {
		compare = strcmp(argv[first], "-");
		if (compare != 0) {
			input_name = argv[first];
			input = fopen(argv[first], "r");
		}
		if (input == NULL) {
			fprintf(stderr, "uniq: %s: %s\n", argv[first],
				strerror(errno));
			return 1;
		}
	}

	/* The output: standard output, or a file. */
	output = stdout;
	output_name = NULL;
	if (first + 1 < argc) {
		output_name = argv[first + 1];
		output = fopen(output_name, "w");
		if (output == NULL) {
			fprintf(stderr, "uniq: %s: %s\n", output_name,
				strerror(errno));
			return 1;
		}
	}

	/* The first line starts the first group. */
	memset(&previous, 0, sizeof(previous));
	memset(&current, 0, sizeof(current));
	read = read_line(input, &previous, options.end);
	size = 1;
	while (read) {
		/* The next line joins the group, or ends it. */
		read = read_line(input, &current, options.end);
		if (read) {
			same = same_lines(&options, &previous, &current);
			if (same) {
				size++;
				continue;
			}
		}

		/* The group ended: it is written, and the line starts the next. */
		write_group(&options, output, &previous, size);
		swap_lines(&previous, &current);
		size = 1;
	}

	/* Reports a read failure on the input stream. */
	saved_errno = errno;
	status = 0;
	failed = ferror(input);
	if (failed) {
		fprintf(stderr, "uniq: %s: %s\n", input_name,
			strerror(saved_errno));
		status = 1;
	}

	/* The buffers and the files are done with. */
	free(previous.data);
	free(current.data);
	if (input != stdin)
		fclose(input);
	if (output != stdout)
		status = command_finish_stream(output, output_name, status);

	/* Writes standard output out, reporting output that could not be written. */
	status = command_finish_output(status);

	/* Reports a read or write failure. */
	if (status != 0)
		return status;

	/* Succeeded: the input was read and the output was written. */
	return 0;
}

/*
 * Reads the options; returns the number of operands, which are left in
 * argv from argv[1] on.
 */
static int
read_options(
	int argc,
	char **argv,
	struct options *options)
{
	struct command_options scan;
	int code;
	int status;

	/* The scan of the command line. */
	memset(&scan, 0, sizeof(scan));
	scan.argc = argc;
	scan.argv = argv;
	scan.program = "uniq";
	scan.letters = "cdiuzf:s:w:";
	scan.names = uniq_long_options;
	command_options_start(&scan);

	/* Each option in turn. */
	for (;;) {
		code = command_options_next(&scan);
		if (code == COMMAND_OPTION_END)
			break;
		switch (code) {
		case 'c':
			options->count = 1;
			break;
		case 'd':
			options->repeated = 1;
			break;
		case 'u':
			options->unique = 1;
			break;
		case 'i':
			options->ignore_case = 1;
			break;
		case 'z':
			options->end = '\0';
			break;
		case 'f':
			options->fields = parse_number(scan.value);
			break;
		case 's':
			options->characters = parse_number(scan.value);
			break;
		case 'w':
			options->check = parse_number(scan.value);
			options->limited = 1;
			break;
		case OPTION_VERSION:
			printf("uniq (" ZEDBSD_OS_NAME ") 1.0\n");
			status = command_finish_output(0);
			exit(status);
		default:
			usage();
		}
	}

	/* Succeeded: the operands follow argv[0]. */
	return scan.operand_count;
}

/* Reads a non-negative decimal number. */
static unsigned long
parse_number(
	const char *text)
{
	const char *cursor;
	unsigned long value;

	/* Digits only. */
	if (*text == '\0')
		usage();
	value = 0;
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			usage();
		value = value * 10UL + (unsigned long)(*cursor - '0');
	}

	/* Succeeded. */
	return value;
}

/* Reads one line, without its newline.  Returns 0 at the end. */
static int
read_line(
	FILE *stream,
	struct line *line,
	int end)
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
		if (value == end) {
			newline = 1;
			break;
		}

		/* Room for it. */
		if (line->length + 1U > line->capacity) {
			line->capacity = line->capacity * 2U + 128U;
			line->data = realloc(line->data, line->capacity);
			if (line->data == NULL) {
				fprintf(stderr, "uniq: out of memory\n");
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

/* Returns where the compared part of a line starts, after -f and -s. */
static size_t
compared_part(
	const struct options *options,
	const struct line *line)
{
	unsigned long field;
	size_t position;
	int blank;

	/* Each skipped field: blanks, then non-blanks. */
	position = 0;
	for (field = 0; field < options->fields; field++) {
		for (; position < line->length; position++) {
			blank = is_blank(line->data[position]);
			if (!blank)
				break;
		}

		/* The non-blanks after them. */
		for (; position < line->length; position++) {
			blank = is_blank(line->data[position]);
			if (blank)
				break;
		}
	}

	/* The skipped characters. */
	if ((size_t)MB_CUR_MAX == 1U) {
		if (options->characters > line->length - position)
			return line->length;

		/* Succeeded in a single-byte locale. */
		return position + (size_t)options->characters;
	}

	/* Advances by characters of the locale. */
	position = advance_chars(line->data, line->length, position,
				 options->characters);

	/* Succeeded. */
	return position;
}

/* Advances position by at most count characters of the locale. */
static size_t
advance_chars(
	const char *text,
	size_t length,
	size_t position,
	unsigned long count)
{
	unsigned long skipped;

	/* Steps one locale character or invalid byte at a time. */
	skipped = 0;
	while (skipped < count && position < length) {
		position = multibyte_next(text, length, position, NULL);
		skipped++;
	}

	/* Reports the resulting byte offset. */
	return position;
}

/* Reports whether two lines compare equal after -f and -s. */
static int
same_lines(
	const struct options *options,
	const struct line *left,
	const struct line *right)
{
	size_t a;
	size_t b;
	size_t left_length;
	size_t right_length;
	size_t left_end;
	size_t right_end;
	size_t cur_max;
	int result;

	/* Locates the compared part of each line after -f and -s. */
	a = compared_part(options, left);
	b = compared_part(options, right);
	left_length = left->length - a;
	right_length = right->length - b;

	/* In a single-byte locale, compares bytes directly as before. */
	cur_max = (size_t)MB_CUR_MAX;
	if (cur_max == 1U) {
		if (options->limited && left_length > options->check)
			left_length = (size_t)options->check;
		if (options->limited && right_length > options->check)
			right_length = (size_t)options->check;
		if (left_length != right_length)
			return 0;
		result = same_bytes(left->data + a, right->data + b,
				    left_length, options->ignore_case);
		if (!result)
			return 0;

		/* Succeeded: the compared byte slices match. */
		return 1;
	}

	/* Case-folded multibyte comparison compares decoded characters directly. */
	if (options->ignore_case) {
		result = same_chars_folded(left->data + a, left_length,
					   right->data + b, right_length,
					   options->limited, options->check);
		if (!result)
			return 0;

		/* Succeeded: the folded characters match. */
		return 1;
	}

	/* Limits each side to -w characters of the locale when requested. */
	if (options->limited) {
		left_end = advance_chars(left->data + a, left_length, 0,
					 options->check);
		right_end = advance_chars(right->data + b, right_length, 0,
					  options->check);
		left_length = left_end;
		right_length = right_end;
	}

	/* Without -i, two locale sequences match iff their bytes match. */
	if (left_length != right_length)
		return 0;
	if (left_length > 0) {
		result = memcmp(left->data + a, right->data + b, left_length);
		if (result != 0)
			return 0;
	}

	/* Succeeded: the same. */
	return 1;
}

/* Compares two multibyte runs ignoring case, up to limit characters when limited. */
static int
same_chars_folded(
	const char *left,
	size_t left_length,
	const char *right,
	size_t right_length,
	int limited,
	unsigned long limit)
{
	size_t pos_a;
	size_t pos_b;
	size_t next_a;
	size_t next_b;
	unsigned long compared;
	unsigned char byte_a;
	unsigned char byte_b;
	wchar_t wide_a;
	wchar_t wide_b;
	wint_t lower_a;
	wint_t lower_b;
	int valid_a;
	int valid_b;

	/* Walks both strings one character or invalid byte at a time. */
	pos_a = 0;
	pos_b = 0;
	compared = 0;
	for (;;) {
		if (limited && compared >= limit)
			return 1;
		if (pos_a >= left_length && pos_b >= right_length)
			return 1;
		if (pos_a >= left_length || pos_b >= right_length)
			return 0;

		/* Decodes the next unit on the left side. */
		byte_a = (unsigned char)left[pos_a];
		if (byte_a < 0x80U) {
			next_a = pos_a + 1U;
			wide_a = (wchar_t)byte_a;
			valid_a = 1;
		} else {
			next_a = multibyte_next(left, left_length, pos_a, &wide_a);
			valid_a = 0;
			if (wide_a != 0)
				valid_a = 1;
		}

		/* Decodes the next unit on the right side. */
		byte_b = (unsigned char)right[pos_b];
		if (byte_b < 0x80U) {
			next_b = pos_b + 1U;
			wide_b = (wchar_t)byte_b;
			valid_b = 1;
		} else {
			next_b = multibyte_next(right, right_length, pos_b, &wide_b);
			valid_b = 0;
			if (wide_b != 0)
				valid_b = 1;
		}

		/* Invalid bytes compare only against identical invalid bytes. */
		if (valid_a != valid_b)
			return 0;
		if (!valid_a) {
			if (byte_a != byte_b)
				return 0;
		} else {
			lower_a = towlower((wint_t)wide_a);
			lower_b = towlower((wint_t)wide_b);
			if (lower_a != lower_b)
				return 0;
		}

		/* Advances both cursors to the next character. */
		pos_a = next_a;
		pos_b = next_b;
		compared++;
	}
}

/* Reports whether two runs of bytes are the same, ignoring case when asked. */
static int
same_bytes(
	const char *left,
	const char *right,
	size_t length,
	int ignore_case)
{
	size_t index;
	int a;
	int b;

	/* Each byte, folded to lower case with -i. */
	for (index = 0; index < length; index++) {
		a = (unsigned char)left[index];
		b = (unsigned char)right[index];
		if (ignore_case && a >= 'A' && a <= 'Z')
			a = a - 'A' + 'a';
		if (ignore_case && b >= 'A' && b <= 'Z')
			b = b - 'A' + 'a';
		if (a != b)
			return 0;
	}

	/* Succeeded: the same. */
	return 1;
}

/* Writes a group, if -d or -u lets it through. */
static void
write_group(
	const struct options *options,
	FILE *output,
	const struct line *line,
	unsigned long size)
{
	/* -d wants repeats only, -u single lines only. */
	if (options->repeated && size < 2U)
		return;
	if (options->unique && size > 1U)
		return;

	/* The count, then the line. */
	if (options->count)
		fprintf(output, "%7lu ", size);
	if (line->length > 0)
		fwrite(line->data, 1, line->length, output);
	putc(options->end, output);
}

/* Swaps two line buffers. */
static void
swap_lines(
	struct line *left,
	struct line *right)
{
	struct line swap;

	/* The whole structures. */
	swap = *left;
	*left = *right;
	*right = swap;
}

/* Reports whether a character is a blank. */
static int
is_blank(
	char value)
{
	/* Space and tab. */
	if (value == ' ' || value == '\t')
		return 1;
	return 0;
}

/* Reports the usage and ends uniq. */
static void
usage(
	void)
{
	/* The form. */
	fprintf(stderr, "usage: uniq [-c|-d|-u] [-iz] [-f fields] [-s chars] "
		"[-w chars] [input [output]]\n");
	exit(1);
}
