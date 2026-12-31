/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sudo's command line: the options, the VAR=value words and the command.
 *
 * sudo reads it itself, since getopt_long also takes a long name cut short.
 * The options, the variables and "--" come first; the first other word begins
 * the command, and nothing after it is read as sudo's.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int options_long(const char *word, struct sudo_options *options, struct sudo_error *error);
static int options_short(int argc, char **argv, int *index, struct sudo_options *options, struct sudo_error *error);
static int options_variable(const char *word);
static int options_check(const struct sudo_options *options, struct sudo_error *error);
static int options_check_alone(const struct sudo_options *options, struct sudo_error *error);
static int options_check_validate(const struct sudo_options *options, struct sudo_error *error);
static void options_unknown_name(const char *word, struct sudo_error *error);
static void options_conflict(const char *first, const char *second, struct sudo_error *error);

/*
 * Reads a command line into options.
 */
int
options_parse(
	int argc,
	char **argv,
	struct sudo_options *options,
	struct sudo_error *error)
{
	const char *word;
	int index;
	int variable;
	int result;
	int same;

	/* Nothing is asked for yet, and there is no reason yet. */
	memset(options, 0, sizeof(*options));
	memset(error, 0, sizeof(*error));

	/* A program started without even its own name. */
	if (argc <= 0)
		return EINVAL;

	/* Reads the options and the variables, up to "--" or the command. */
	index = 1;
	while (index < argc) {
		word = argv[index];

		/* "--" ends them: whatever follows is the command. */
		same = strcmp(word, "--");
		if (same == 0) {
			index++;
			break;
		}

		/* A long name, a group of letters, a variable, or else the command's first word. */
		variable = options_variable(word);
		if (word[0] == '-' && word[1] == '-') {
			result = options_long(word, options, error);
			if (result != 0)
				return result;
		} else if (word[0] == '-' && word[1] != '\0') {
			result = options_short(argc, argv, &index, options, error);
			if (result != 0)
				return result;
		} else if (variable) {
			/* One variable more than there is room for is wrong. */
			if (options->variable_count >= SUDO_VARIABLES_MAX) {
				(void)snprintf(error->text, sizeof(error->text), "too many variables");
				return EINVAL;
			}

			/* Kept in the order given. */
			options->variables[options->variable_count] = word;
			options->variable_count++;
		} else {
			break;
		}

		/* -h and -V end the reading where they stand, and nothing after them is looked at. */
		if (options->help || options->version)
			return 0;

		/* The next word. */
		index++;
	}

	/* The rest is the command. */
	if (index < argc)
		options->command = argv + index;

	/* Refuses the options that cannot go together. */
	result = options_check(options, error);
	if (result != 0)
		return result;

	/* Succeeded: the command line says what to do. */
	return 0;
}

/* Reads one long name; only the whole names of the list are taken. */
static int
options_long(
	const char *word,
	struct sudo_options *options,
	struct sudo_error *error)
{
	int help_differs;
	int version_differs;
	int passkey_differs;

	/* Compares the word with the three names whole. */
	help_differs = strcmp(word, "--help");
	version_differs = strcmp(word, "--version");
	passkey_differs = strcmp(word, "--passkey");

	/* Any other name, "=value" and cut names included, is unknown. */
	if (help_differs != 0 && version_differs != 0 && passkey_differs != 0) {
		options_unknown_name(word, error);
		return EINVAL;
	}

	/* The one that matched. */
	if (help_differs == 0) {
		options->help = 1;
	} else if (version_differs == 0) {
		options->version = 1;
	} else {
		options->passkey = 1;
	}

	/* Succeeded: the name is taken. */
	return 0;
}

/*
 * Reads the letters of one word of options.  An option with a value takes the
 * rest of the word, or else the next word, and *index moves to it.
 */
static int
options_short(
	int argc,
	char **argv,
	int *index,
	struct sudo_options *options,
	struct sudo_error *error)
{
	const char *word;
	const char *value;
	char character[2];
	char escaped[8];
	size_t position;
	char letter;
	int takes_value;

	/* Each letter after the dash. */
	word = argv[*index];
	takes_value = 0;
	letter = '\0';
	for (position = 1U; word[position] != '\0' && !takes_value; position++) {
		letter = word[position];

		/* What the letter asks for. */
		switch (letter) {
		case 'b':
			options->background = 1;
			break;
		case 'E':
			options->preserve = 1;
			break;
		case 'H':
			options->set_home = 1;
			break;
		case 'h':
			options->help = 1;
			return 0;
		case 'i':
			options->login = 1;
			break;
		case 'K':
			options->remove_all = 1;
			break;
		case 'k':
			options->forget = 1;
			break;
		case 'l':
			options->list = 1;
			break;
		case 'n':
			options->noninteractive = 1;
			break;
		case 'S':
			options->from_stdin = 1;
			break;
		case 's':
			options->shell = 1;
			break;
		case 'v':
			options->validate = 1;
			break;
		case 'V':
			options->version = 1;
			return 0;
		case 'g':
		case 'p':
		case 'u':
			takes_value = 1;
			break;
		default:
			/* The letter, made safe for the terminal. */
			character[0] = letter;
			character[1] = '\0';
			(void)text_escape(character, escaped, sizeof(escaped));
			(void)snprintf(error->text, sizeof(error->text), "unknown option -- %s", escaped);
			return EINVAL;
		}
	}

	/* A word of flags alone is done. */
	if (!takes_value)
		return 0;

	/* The value: what is left of the word, or else the next word, which must be there. */
	value = word + position;
	if (value[0] == '\0') {
		(*index)++;
		if (*index >= argc) {
			(void)snprintf(error->text, sizeof(error->text), "option requires an argument -- %c", letter);
			return EINVAL;
		}

		/* The next word is the value. */
		value = argv[*index];
	}

	/* The later of two gives the value. */
	if (letter == 'g') {
		options->group = value;
	} else if (letter == 'p') {
		options->prompt = value;
	} else {
		options->user = value;
	}

	/* Succeeded: the option has its value. */
	return 0;
}

/* Tells whether a word is "NAME=value", NAME a letter or _ and then letters, digits and _. */
static int
options_variable(
	const char *word)
{
	size_t index;
	char byte;
	int letter;
	int digit;

	/* Each byte of the name, up to the sign. */
	for (index = 0; word[index] != '\0'; index++) {
		byte = word[index];
		if (byte == '=')
			break;

		/* A letter or _ anywhere, a digit after the first byte. */
		letter = 0;
		if (byte >= 'a' && byte <= 'z')
			letter = 1;
		else if (byte >= 'A' && byte <= 'Z')
			letter = 1;
		else if (byte == '_')
			letter = 1;

		/* A digit, anywhere but first. */
		digit = 0;
		if (byte >= '0' && byte <= '9' && index > 0U)
			digit = 1;

		/* Any other byte makes the word something else. */
		if (!letter && !digit)
			return 0;
	}

	/* A name must be there, and the sign after it. */
	if (index == 0U || word[index] != '=')
		return 0;

	/* Succeeded: it is a variable. */
	return 1;
}

/* Refuses the combinations of options that cannot be, and the options that need a command without one. */
static int
options_check(
	const struct sudo_options *options,
	struct sudo_error *error)
{
	int result;

	/* -K removes every memory and does nothing else; -v only asks. */
	if (options->remove_all) {
		result = options_check_alone(options, error);
		if (result != 0)
			return result;

		/* Succeeded: -K stands alone. */
		return 0;
	}

	/* The line -S reads is a password, never a key's PIN, which only the terminal gives. */
	if (options->passkey && options->from_stdin) {
		options_conflict("--passkey", "-S", error);
		return EINVAL;
	}

	/* -v asks and runs nothing. */
	if (options->validate) {
		result = options_check_validate(options, error);
		if (result != 0)
			return result;

		/* Succeeded: -v only asks. */
		return 0;
	}

	/* One command cannot be given to a shell and to a login shell. */
	if (options->shell && options->login) {
		options_conflict("-s", "-i", error);
		return EINVAL;
	}

	/* A listing runs nothing, so what changes a run cannot go with it. */
	if (options->list && options->background) {
		options_conflict("-l", "-b", error);
		return EINVAL;
	} else if (options->list && options->preserve) {
		options_conflict("-l", "-E", error);
		return EINVAL;
	} else if (options->list && options->shell) {
		options_conflict("-l", "-s", error);
		return EINVAL;
	} else if (options->list && options->login) {
		options_conflict("-l", "-i", error);
		return EINVAL;
	} else if (options->list && options->variable_count != 0U) {
		options_conflict("-l", "VAR=value", error);
		return EINVAL;
	}

	/* A command of its own satisfies everything below. */
	if (options->command != NULL)
		return 0;

	/* -b sends a command to the background, so it needs one. */
	if (options->background)
		return EINVAL;

	/* A shell or a listing takes no command. */
	if (options->shell || options->login || options->list)
		return 0;

	/* -E and variables need a command or a shell; -k alone only forgets; anything else is nothing to do. */
	if (options->preserve || options->variable_count != 0U || !options->forget)
		return EINVAL;

	/* -k alone asks nothing, so there is nothing for a key to do. */
	if (options->passkey) {
		options_conflict("-k", "--passkey", error);
		return EINVAL;
	}

	/* Succeeded: the options go together. */
	return 0;
}

/* Refuses anything beside -K, which only removes every memory. */
static int
options_check_alone(
	const struct sudo_options *options,
	struct sudo_error *error)
{
	const char *other;

	/* The first of the others given, as the reason names it. */
	other = NULL;
	if (options->background)
		other = "-b";
	else if (options->preserve)
		other = "-E";
	else if (options->forget)
		other = "-k";
	else if (options->list)
		other = "-l";
	else if (options->noninteractive)
		other = "-n";
	else if (options->from_stdin)
		other = "-S";
	else if (options->shell)
		other = "-s";
	else if (options->login)
		other = "-i";
	else if (options->validate)
		other = "-v";
	else if (options->group != NULL)
		other = "-g";
	else if (options->prompt != NULL)
		other = "-p";
	else if (options->user != NULL)
		other = "-u";
	else if (options->passkey)
		other = "--passkey";
	else if (options->variable_count != 0U)
		other = "VAR=value";
	else if (options->command != NULL)
		other = "a command";

	/* -K alone. */
	if (other != NULL) {
		options_conflict("-K", other, error);
		return EINVAL;
	}

	/* Succeeded: -K stands alone. */
	return 0;
}

/* Refuses what cannot go with -v, which asks and runs nothing. */
static int
options_check_validate(
	const struct sudo_options *options,
	struct sudo_error *error)
{
	const char *other;

	/* The first that names a run, a user or a list. */
	other = NULL;
	if (options->user != NULL)
		other = "-u";
	else if (options->group != NULL)
		other = "-g";
	else if (options->background)
		other = "-b";
	else if (options->shell)
		other = "-s";
	else if (options->login)
		other = "-i";
	else if (options->list)
		other = "-l";
	else if (options->preserve)
		other = "-E";
	else if (options->variable_count != 0U)
		other = "VAR=value";
	else if (options->command != NULL)
		other = "a command";

	/* -v with what only asks: -k, -n, -S, -p. */
	if (other != NULL) {
		options_conflict("-v", other, error);
		return EINVAL;
	}

	/* Succeeded: -v only asks. */
	return 0;
}

/* Says that a long name is unknown; a name too long to show is left out. */
static void
options_unknown_name(
	const char *word,
	struct sudo_error *error)
{
	char escaped[sizeof(error->text) - sizeof("unknown option ") + 1U];
	int result;

	/* The name, made safe for the terminal, if the whole of it fits the text. */
	result = text_escape(word, escaped, sizeof(escaped));
	if (result != 0) {
		(void)snprintf(error->text, sizeof(error->text), "unknown option");
		return;
	}

	/* The reason names it. */
	(void)snprintf(error->text, sizeof(error->text), "unknown option %s", escaped);
}

/* Says which two options cannot be used together. */
static void
options_conflict(
	const char *first,
	const char *second,
	struct sudo_error *error)
{
	/* The reason names both. */
	(void)snprintf(error->text, sizeof(error->text), "%s and %s cannot be used together", first, second);
}
