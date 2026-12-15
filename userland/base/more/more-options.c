/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the options of the more command, from the MORE variable and from
 * the command line.
 */

#include "userland/base/more/more.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most lines or rows a number given to an option may name. */
#define MORE_NUMBER_MAX 1000000UL

static int more_parse_number(const char *text, unsigned long *value);
static int more_add_command(struct more_options *options, char *text);
static int more_parse_bundle(const char *letters, int takes_values, char **words, int count, int *index, struct more_options *options, char *message, size_t message_size);
static int more_parse_plus(char *word, char **words, int count, int *index, struct more_options *options, char *message, size_t message_size);
static int more_parse_variable(const char *text, struct more_options *options, char *message, size_t message_size);

/*
 * Reads the options of the command.
 *
 * The words of the MORE variable are read first, then the arguments, so an
 * option given on the command line wins over one in the variable.  The
 * options end at the first operand or at a "--".  Gives 0 and the index of
 * the first operand, or -1 and the reason in the message.
 */
int
more_options_parse(
	int argc,
	char **argv,
	const char *more_variable,
	struct more_options *options,
	int *first_operand,
	char *message,
	size_t message_size)
{
	int index;
	int status;
	int is_double_minus;
	char *word;

	/* Starts from options that ask for nothing. */
	memset(options, 0, sizeof(*options));
	message[0] = '\0';

	/* Reads the options the MORE variable holds, which come before the arguments. */
	if (more_variable != NULL) {
		status = more_parse_variable(more_variable, options, message, message_size);
		if (status != 0)
			return -1;
	}

	/* Reads the options of the command line up to the first operand. */
	index = 1;
	while (index < argc) {
		word = argv[index];

		/* A "--" ends the options and is not an operand. */
		is_double_minus = (strcmp(word, "--") == 0);
		if (is_double_minus) {
			index++;
			break;
		}

		/* A word that starts with a minus is a run of option letters. */
		if (word[0] == '-' && word[1] != '\0') {
			status = more_parse_bundle(word + 1, 1, argv, argc, &index, options, message, message_size);
			if (status != 0)
				return -1;

			/* Goes on to the next word. */
			index++;
			continue;
		}

		/* A word that starts with a plus is the old form of an option. */
		if (word[0] == '+') {
			status = more_parse_plus(word, argv, argc, &index, options, message, message_size);
			if (status != 0)
				return -1;

			/* Goes on to the next word. */
			index++;
			continue;
		}

		/* Any other word, and a lone "-", is the first operand. */
		break;
	}

	/* Tells the caller where the operands start. */
	*first_operand = index;

	/* Succeeded: the options are read. */
	return 0;
}

/*
 * Reads a positive decimal number.  Gives 0 and the number, or -1 when the
 * text is not made of digits only, is zero, or is too large.
 */
static int
more_parse_number(
	const char *text,
	unsigned long *value)
{
	unsigned long number;
	size_t at;

	/* Refuses a text that is empty or does not start with a digit. */
	if (text[0] < '0' || text[0] > '9')
		return -1;

	/* Collects the digits, refusing anything else and a number too large. */
	number = 0;
	for (at = 0; text[at] != '\0'; at++) {
		if (text[at] < '0' || text[at] > '9')
			return -1;

		/* Takes the digit into the number. */
		number = number * 10UL + (unsigned long)(text[at] - '0');
		if (number > MORE_NUMBER_MAX)
			return -1;
	}

	/* Refuses zero, which names no number of lines. */
	if (number == 0)
		return -1;

	/* Succeeded: the number is stored. */
	*value = number;
	return 0;
}

/*
 * Adds a command to the list the -p option and the +/ form build.
 */
static int
more_add_command(
	struct more_options *options,
	char *text)
{
	char **grown;

	/* Makes room for one more command. */
	grown = (char **)realloc(options->commands, (options->command_count + 1U) * sizeof(char *));
	if (grown == NULL)
		return -1;

	/* Keeps the command after the ones given before it. */
	options->commands = grown;
	options->commands[options->command_count] = text;
	options->command_count++;

	/* Succeeded: the command is in the list. */
	return 0;
}

/*
 * Reads a run of option letters.  An option that takes a value takes the
 * rest of the word, or else the next word, which is then used up.  A run
 * that follows a plus takes no values.
 */
static int
more_parse_bundle(
	const char *letters,
	int takes_values,
	char **words,
	int count,
	int *index,
	struct more_options *options,
	char *message,
	size_t message_size)
{
	size_t at;
	char letter;
	char *value;
	unsigned long number;
	int status;

	/* Reads each letter of the run in turn. */
	for (at = 0; letters[at] != '\0'; at++) {
		letter = letters[at];

		/* Sets the option a letter names. */
		switch (letter) {
		case 'c':
			options->clear = 1;
			continue;
		case 'e':
			options->exit_at_end = 1;
			continue;
		case 'i':
			options->ignore_case = 1;
			continue;
		case 's':
			options->squeeze = 1;
			continue;
		case 'u':
			options->raw_control = 1;
			continue;
		case 'n':
		case 'p':
		case 't':
			if (takes_values)
				break;

			/* A letter that takes a value has no place in this form. */
			snprintf(message, message_size, "illegal option -- %c", letter);
			return -1;
		default:
			snprintf(message, message_size, "illegal option -- %c", letter);
			return -1;
		}

		/* Takes the value from the rest of the word, or else from the next word. */
		if (letters[at + 1U] != '\0') {
			value = (char *)letters + at + 1U;
		} else if (*index + 1 < count) {
			*index = *index + 1;
			value = words[*index];
		} else {
			snprintf(message, message_size, "option requires an argument -- %c", letter);
			return -1;
		}

		/* Stores the value for the option that takes one. */
		if (letter == 'n') {
			status = more_parse_number(value, &number);
			if (status != 0) {
				snprintf(message, message_size, "invalid number of lines: %s", value);
				return -1;
			}

			/* Stores the number of lines. */
			options->lines = number;
		} else if (letter == 'p') {
			status = more_add_command(options, value);
			if (status != 0) {
				snprintf(message, message_size, "out of memory");
				return -1;
			}
		} else {
			options->tag = value;
		}

		/* The value used the rest of the word. */
		break;
	}

	/* Succeeded: the run is read. */
	return 0;
}

/*
 * Reads a word that starts with a plus: a line number, a search command, or
 * a run of option letters.
 */
static int
more_parse_plus(
	char *word,
	char **words,
	int count,
	int *index,
	struct more_options *options,
	char *message,
	size_t message_size)
{
	size_t at;
	unsigned long number;
	int status;

	/* A plus and digits name the line to start from. */
	at = 1;
	while (word[at] >= '0' && word[at] <= '9')
		at++;

	/* Takes the digits as the line to start from. */
	if (at > 1U && word[at] == '\0') {
		number = 0;
		for (at = 1; word[at] != '\0'; at++) {
			number = number * 10UL + (unsigned long)(word[at] - '0');
			if (number > MORE_NUMBER_MAX * 1000UL)
				number = MORE_NUMBER_MAX * 1000UL;
		}

		/* Stores the line to start from. */
		options->start_line = number;

		/* Succeeded: the start line is stored. */
		return 0;
	}

	/* A plus and a slash is a search command, as -p takes one. */
	if (word[1] == '/') {
		status = more_add_command(options, word + 1);
		if (status != 0) {
			snprintf(message, message_size, "out of memory");
			return -1;
		}

		/* Succeeded: the command is stored. */
		return 0;
	}

	/* Any other word is a run of option letters, with a plus for the minus. */
	status = more_parse_bundle(word + 1, 0, words, count, index, options, message, message_size);
	if (status != 0)
		return -1;

	/* Succeeded: the letters are read. */
	return 0;
}

/*
 * Reads the options the MORE variable holds, words divided by spaces and
 * tabs.  Each word has to start with a minus.
 */
static int
more_parse_variable(
	const char *text,
	struct more_options *options,
	char *message,
	size_t message_size)
{
	char *copy;
	char **words;
	size_t length;
	size_t at;
	int count;
	int index;
	int status;
	int is_double_minus;

	/*
	 * Copies the text, which the words are cut out of.  The copy is kept
	 * until the command ends, because the options point into it.
	 */
	length = strlen(text);
	copy = (char *)malloc(length + 1U);
	if (copy == NULL) {
		snprintf(message, message_size, "out of memory");
		return -1;
	}

	/* Copies the text. */
	memcpy(copy, text, length + 1U);

	/* Makes room for as many words as the text could hold. */
	words = (char **)malloc((length / 2U + 2U) * sizeof(char *));
	if (words == NULL) {
		snprintf(message, message_size, "out of memory");
		return -1;
	}

	/* Cuts the text into words at spaces and tabs. */
	count = 0;
	at = 0;
	while (copy[at] != '\0') {
		/* Skips the spaces between words. */
		if (copy[at] == ' ' || copy[at] == '\t') {
			copy[at] = '\0';
			at++;
			continue;
		}

		/* A word starts here and runs to the next space or tab. */
		words[count] = copy + at;
		count++;
		while (copy[at] != '\0' && copy[at] != ' ' && copy[at] != '\t')
			at++;
	}

	/* Reads each word as option letters; a word without a minus is an error. */
	index = 0;
	while (index < count) {
		is_double_minus = (strcmp(words[index], "--") == 0);
		if (words[index][0] != '-' || words[index][1] == '\0' || is_double_minus) {
			snprintf(message, message_size, "MORE: bad option");
			return -1;
		}

		/* Reads the letters of the word. */
		status = more_parse_bundle(words[index] + 1, 1, words, count, &index, options, message, message_size);
		if (status != 0)
			return -1;

		/* Goes on to the next word. */
		index++;
	}

	/* Succeeded: the variable is read. */
	return 0;
}
