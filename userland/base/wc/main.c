/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Counts the lines, words and bytes of files (POSIX XCU wc).
 *
 *	wc [-c|-m] [-lw] [file...]
 *
 * With no option, -l, -w and -c.  The counts are written in the order lines,
 * words, characters (-m), bytes (-c), then the name, and a total when there
 * are several files.  A word is a run of characters that are not white space.
 * Characters are those of the locale (LC_CTYPE), bytes in the C locale; a byte
 * that is part of no character counts as one character of its own.
 *
 * The counts are padded to one width, as GNU wc does: the digits of the
 * total size of the regular files counted, and at least 7 when one of the
 * inputs is not a regular file (a pipe); one count of one input is not
 * padded.
 *
 * GNU's extensions: -L (--max-line-length) writes the width of the longest
 * line (a tab moves to the next multiple of 8, a printable character takes
 * the columns it is shown in), after the other counts; the long options; and
 * options after operands (unless POSIXLY_CORRECT is set).
 */

#include "userland/base/common/command.h"

#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <wchar.h>
#include <wctype.h>
#include "include/kern/os-name.h"

/* The codes of the long options that have no letter. */
#define OPTION_HELP	256
#define OPTION_VERSION	257

/* The bytes read at once; more than a character has. */
#define INPUT_SIZE	32768U

/*
 * The options written in full.
 *
 * The table is read by the scan of the command line only; the letter a
 * long option shares its code with makes the two forms one case.
 */
static const struct command_long_option wc_long_options[] = {
	{"bytes", COMMAND_VALUE_NONE, 'c'},
	{"chars", COMMAND_VALUE_NONE, 'm'},
	{"help", COMMAND_VALUE_NONE, OPTION_HELP},
	{"lines", COMMAND_VALUE_NONE, 'l'},
	{"max-line-length", COMMAND_VALUE_NONE, 'L'},
	{"version", COMMAND_VALUE_NONE, OPTION_VERSION},
	{"words", COMMAND_VALUE_NONE, 'w'},
	{NULL, 0, 0}
};

/* The counts of one input, and its longest line (-L). */
struct counts {
	unsigned long long lines;
	unsigned long long words;
	unsigned long long characters;
	unsigned long long bytes;
	unsigned long long longest;
};

/*
 * An input being counted, and what was read of it but not yet counted.
 *
 * It stands for one input while that input is counted.  A character cut
 * short at the end of the bytes is moved to their start when more are read.
 * error is the errno of the last read that failed.  It is kept from one input
 * to the next, so that standard input named twice is reported with the same
 * reason both times.
 */
struct input {
	FILE *stream;
	size_t position;
	size_t end;
	int error;
	unsigned char bytes[INPUT_SIZE];
};

/* What to write. */
struct options {
	int lines;
	int words;
	int characters;
	int bytes;
	int longest;
	int width;
};

/*
 * The buffer of the input being counted.
 *
 * It is here, not on the stack, for its size.  count_stream empties it before
 * each input, so nothing of one input is counted with the next.
 */
static struct input current_input;

/*
 * Nonzero when the bytes above 0x7f are put together to characters: the
 * locale has characters of several bytes and a count asked for depends on
 * them.  A value above 0x7f that is_space and advance_column get is then a
 * character of the locale.  Set once by main before anything is counted.
 */
static int multibyte_input;

static int read_options(int argc, char **argv, struct options *options);
static int count_stream(FILE *stream, const struct options *options, struct counts *counts);
static int read_more(struct input *input);
static size_t read_character(struct input *input, wint_t *character);
static int compute_width(int argc, char **argv, int first, const struct options *options);
static int is_space(wint_t value);
static unsigned long long advance_column(unsigned long long column, wint_t value, unsigned long long *longest);
static void print_counts(const struct options *options, const struct counts *counts, const char *name);
static void print_number(int *first, int width, unsigned long long value);

/*
 * Runs wc.
 */
int
main(
	int argc,
	char **argv)
{
	struct options options;
	struct counts counts;
	struct counts total;
	FILE *stream;
	const char *name;
	size_t character_size;
	int count;
	int first;
	int index;
	int status;
	int compare;
	int ok;
	int failed;

	/* The characters are those of the locale the environment names. */
	(void)setlocale(LC_CTYPE, "");

	/* The options; none means -l -w -c.  The operands follow argv[0]. */
	memset(&options, 0, sizeof(options));
	count = read_options(argc, argv, &options);
	first = 1;
	argc = first + count;
	if (!options.lines && !options.words && !options.characters &&
	    !options.bytes && !options.longest) {
		options.lines = 1;
		options.words = 1;
		options.bytes = 1;
	}

	/* Lines and bytes are counted without a look at the characters. */
	character_size = MB_CUR_MAX;
	multibyte_input = 0;
	if (character_size > 1 && (options.words || options.characters || options.longest))
		multibyte_input = 1;

	/* The width of the columns, from the sizes of the files. */
	options.width = compute_width(argc, argv, first, &options);

	/* Standard input when there is no file. */
	status = 0;
	if (first >= argc) {
		ok = count_stream(stdin, &options, &counts);
		if (!ok) {
			fprintf(stderr, "wc: standard input: %s\n", strerror(current_input.error));
			status = 1;
		}

		/* What was counted, without a name. */
		print_counts(&options, &counts, NULL);
	}

	/* Each file, and the totals. */
	memset(&total, 0, sizeof(total));
	for (index = first; index < argc; index++) {
		/* - is standard input; a file that cannot be opened is an error. */
		name = argv[index];
		compare = strcmp(name, "-");
		stream = stdin;
		if (compare != 0)
			stream = fopen(name, "r");
		if (stream == NULL) {
			fprintf(stderr, "wc: %s: %s\n", name, strerror(errno));
			status = 1;
			continue;
		}

		/* The counts of the file, and the total. */
		ok = count_stream(stream, &options, &counts);
		if (!ok) {
			fprintf(stderr, "wc: %s: %s\n", name, strerror(current_input.error));
			status = 1;
		}

		/* The file is done with; its counts are written and added to the totals. */
		if (stream != stdin)
			fclose(stream);
		print_counts(&options, &counts, name);
		total.lines += counts.lines;
		total.words += counts.words;
		total.characters += counts.characters;
		total.bytes += counts.bytes;
		if (counts.longest > total.longest)
			total.longest = counts.longest;
	}

	/* The total of several files. */
	if (argc - first > 1)
		print_counts(&options, &total, "total");

	/* Counts that could not be written are an error too. */
	(void)fflush(stdout);
	failed = ferror(stdout);
	if (failed) {
		fprintf(stderr, "wc: write error: %s\n", strerror(errno));
		return 1;
	}

	/* Reports whether every input could be read. */
	return status;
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

	/* The scan of the command line. */
	memset(&scan, 0, sizeof(scan));
	scan.argc = argc;
	scan.argv = argv;
	scan.program = "wc";
	scan.letters = "lwmcL";
	scan.names = wc_long_options;
	command_options_start(&scan);

	/* Each option in turn. */
	for (;;) {
		code = command_options_next(&scan);
		if (code == COMMAND_OPTION_END)
			break;
		switch (code) {
		case 'l':
			options->lines = 1;
			break;
		case 'w':
			options->words = 1;
			break;
		case 'm':
			options->characters = 1;
			break;
		case 'c':
			options->bytes = 1;
			break;
		case 'L':
			options->longest = 1;
			break;
		case OPTION_VERSION:
			printf("wc (" ZEDBSD_OS_NAME ") 1.0\n");
			exit(0);
		default:
			fprintf(stderr, "usage: wc [-c|-m] [-lwL] [file...]\n");
			exit(1);
		}
	}

	/* Succeeded: the operands follow argv[0]. */
	return scan.operand_count;
}

/*
 * Counts one input.  The words and the widest line are counted only when
 * the options ask for them.  Returns 0 when reading failed.
 */
static int
count_stream(
	FILE *stream,
	const struct options *options,
	struct counts *counts)
{
	unsigned long long column;
	wint_t character;
	size_t size;
	int in_word;
	int space;
	int more;
	int failed;

	/* No counts yet, and nothing read. */
	memset(counts, 0, sizeof(*counts));
	current_input.stream = stream;
	current_input.position = 0;
	current_input.end = 0;
	in_word = 0;
	column = 0;

	/* Counts the characters one by one. */
	for (;;) {
		/* The next bytes, until the input ends. */
		if (current_input.position == current_input.end) {
			more = read_more(&current_input);
			if (!more)
				break;
		}

		/* The next character: a byte, unless it begins one of several. */
		character = current_input.bytes[current_input.position];
		size = 1;
		if (multibyte_input && character >= 0x80)
			size = read_character(&current_input, &character);

		/* Counts it. */
		current_input.position += size;
		counts->bytes += size;
		counts->characters++;

		/* A newline ends a line. */
		if (character == '\n')
			counts->lines++;

		/* The column the character leaves the line at, for -L. */
		if (options->longest)
			column = advance_column(column, character, &counts->longest);

		/* For -w, a word starts at a non-space after a space. */
		if (options->words) {
			space = is_space(character);
			if (space) {
				in_word = 0;
			} else if (!in_word) {
				in_word = 1;
				counts->words++;
			}
		}
	}

	/* A last line without a newline counts for -L too. */
	if (column > counts->longest)
		counts->longest = column;

	/* Succeeded unless the stream failed. */
	failed = ferror(stream);
	if (failed)
		return 0;
	return 1;
}

/* Reads more bytes after the ones not yet counted.  Returns 0 when there are none. */
static int
read_more(
	struct input *input)
{
	size_t count;
	int ended;
	int failed;

	/* The bytes left go to the start. */
	input->end -= input->position;
	memmove(input->bytes, input->bytes + input->position, input->end);
	input->position = 0;

	/*
	 * An input that has ended or failed is not read again: a terminal would
	 * wait for more, and not every C library keeps to the end by itself.
	 */
	ended = feof(input->stream);
	failed = ferror(input->stream);
	if (ended || failed)
		return 0;

	/* The next ones after them. */
	count = fread(input->bytes + input->end, 1, sizeof(input->bytes) - input->end, input->stream);
	input->end += count;

	/* Why a read failed is kept now: decoding what it brought changes errno. */
	failed = ferror(input->stream);
	if (failed)
		input->error = errno;

	/* Nothing came: the input is over. */
	if (count == 0)
		return 0;

	/* Succeeded: more bytes. */
	return 1;
}

/*
 * Decodes the character at the position of the input, reading more when the
 * bytes there are only a part of one.  Returns its length and stores it, or
 * WEOF for a byte that is part of no character.
 */
static size_t
read_character(
	struct input *input,
	wint_t *character)
{
	mbstate_t state;
	wchar_t wide;
	size_t size;
	int more;

	/* Decodes, again after each read that brought more of the character. */
	for (;;) {
		memset(&state, 0, sizeof(state));
		size = mbrtowc(&wide, (const char *)input->bytes + input->position, input->end - input->position, &state);
		if (size != (size_t)-2)
			break;

		/* The input ends within the character. */
		more = read_more(input);
		if (!more)
			break;
	}

	/* A byte that is part of no character goes alone. */
	if (size == (size_t)-1 || size == (size_t)-2) {
		*character = WEOF;
		return 1;
	}

	/* Succeeded: the character (never a NUL, which is below 0x80). */
	*character = (wint_t)wide;
	return size;
}

/*
 * Returns the column after a character, as GNU's -L counts it: a line end (a
 * newline, a return or a form feed) goes back to 0, remembering the widest
 * line; a tab goes to the next multiple of 8; a printable character is as
 * many columns as it is shown in, and any other none.
 */
static unsigned long long
advance_column(
	unsigned long long column,
	wint_t value,
	unsigned long long *longest)
{
	int width;

	/* The end of a line. */
	if (value == '\n' || value == '\r' || value == '\f') {
		if (column > *longest)
			*longest = column;
		return 0;
	}

	/* A tab. */
	if (value == '\t')
		return column + 8U - column % 8U;

	/* A printable ASCII character. */
	if (value >= 0x20 && value < 0x7f)
		return column + 1U;

	/* Another character of a locale that has more than ASCII. */
	if (value > 0x7f && value != WEOF && multibyte_input) {
		width = wcwidth((wchar_t)value);
		if (width > 0)
			return column + (unsigned long long)width;
	}

	/* Succeeded: anything else takes no room. */
	return column;
}

/*
 * Computes the width of the counts: the digits of the total size of the
 * regular files, at least 7 when an input is not one, and 1 for a single
 * count of a single input.
 */
static int
compute_width(
	int argc,
	char **argv,
	int first,
	const struct options *options)
{
	struct stat status;
	unsigned long long total;
	int counts;
	int inputs;
	int minimum;
	int width;
	int index;
	int error;
	int compare;
	int regular;

	/* One count of one input is written as it is. */
	counts = options->lines + options->words + options->characters +
	    options->bytes + options->longest;
	inputs = argc - first;
	if (counts == 1 && inputs <= 1)
		return 1;

	/* Standard input is not a regular file (as a pipe, at least). */
	minimum = 1;
	total = 0;
	if (inputs == 0)
		minimum = 7;
	for (index = first; index < argc; index++) {
		compare = strcmp(argv[index], "-");
		if (compare == 0) {
			minimum = 7;
			continue;
		}

		/* The size of a regular file; anything else may be of any size. */
		error = stat(argv[index], &status);
		if (error != 0)
			continue;
		regular = S_ISREG(status.st_mode);
		if (regular)
			total += (unsigned long long)status.st_size;
		else
			minimum = 7;
	}

	/* The digits of the total. */
	for (width = 1; total >= 10U; total /= 10U)
		width++;
	if (width < minimum)
		width = minimum;

	/* Succeeded. */
	return width;
}

/* Reports whether a character is white space; a byte of no character (WEOF) is not. */
static int
is_space(
	wint_t value)
{
	int space;

	/* Space, tab, newline, vertical tab, form feed, carriage return. */
	if (value == ' ' || (value >= '\t' && value <= '\r'))
		return 1;

	/* Only a character of the locale can be white space beyond these. */
	if (value <= 0x7f || value == WEOF || !multibyte_input)
		return 0;

	/* Asks the locale about the character. */
	space = iswspace(value);

	/* Succeeded: what the locale says. */
	return space;
}

/* Writes the counts asked for, and the name when there is one. */
static void
print_counts(
	const struct options *options,
	const struct counts *counts,
	const char *name)
{
	int first;

	/* The counts, in the POSIX order. */
	first = 1;
	if (options->lines)
		print_number(&first, options->width, counts->lines);
	if (options->words)
		print_number(&first, options->width, counts->words);
	if (options->characters)
		print_number(&first, options->width, counts->characters);
	if (options->bytes)
		print_number(&first, options->width, counts->bytes);
	if (options->longest)
		print_number(&first, options->width, counts->longest);

	/* The name. */
	if (name != NULL)
		printf(" %s", name);
	putchar('\n');
}

/* Writes one count, after a space when it is not the first. */
static void
print_number(
	int *first,
	int width,
	unsigned long long value)
{
	/* The separator. */
	if (!*first)
		putchar(' ');
	*first = 0;

	/* The count, padded. */
	printf("%*llu", width, value);
}
