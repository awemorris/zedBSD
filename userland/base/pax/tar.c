/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tar command: tar's command line on pax's archive engine.
 *
 * tar takes its function letter (c, x, t or r) and options bundled in the
 * first argument (tar xzf a.tar.gz), as dash options (tar -x -z -f
 * a.tar.gz), or as the common GNU long options, and the options may
 * follow the operands.  -T takes operands from a file or from standard
 * input, one a line.  It writes ustar archives and reads ustar and pax
 * archives.  A gzip archive is written and read through the gzip program,
 * which runs as a filter in a child process; on reading, compressed data
 * is recognized by its first bytes, with or without -z.
 */

#include "userland/base/pax/archive.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The exit status of every failure, that of one file or member included. */
#define TAR_FATAL	2

/* How many operands room is made for at first. */
#define TAR_ITEMS_INITIAL	16

/* How many bytes of the archive are looked at to recognize compressed data. */
#define TAR_MAGIC_LENGTH	2U

/* The first two bytes of gzip data, and the second byte of compress (.Z) data. */
#define TAR_GZIP_MAGIC0		0x1fU
#define TAR_GZIP_MAGIC1		0x8bU
#define TAR_LZW_MAGIC1		0x9dU

/* What the command does with the archive. */
enum tar_mode {
	TAR_MODE_NONE,
	TAR_MODE_CREATE,
	TAR_MODE_EXTRACT,
	TAR_MODE_LIST,
	TAR_MODE_APPEND
};

/* What one operand of the command line is: a file to archive or select, a -C directory, or a -T list of names. */
enum tar_item_kind {
	TAR_ITEM_PATH,
	TAR_ITEM_DIRECTORY,
	TAR_ITEM_LIST
};

/*
 * One operand of the command line, in the order it was given.
 *
 * The order matters for -C, which changes the directory for the operands
 * after it.  A -T list stands among them only until it is read; the names
 * in it then take its place.
 */
struct tar_item {
	enum tar_item_kind kind;
	char *value;
	int owned;		/* the value was read from a list and is freed with the item */
	int list_null;		/* the names of the list end with a NUL (--null) */
	int list_verbatim;	/* a line of the list that begins with a dash is a name too */
	int no_recursion;	/* a directory stands for itself, not for what is under it (--no-recursion) */
};

/*
 * The command as the command line describes it.
 *
 * It is filled in while the command line is read, and read by the
 * function that runs the command.
 */
struct tar_command {
	enum tar_mode mode;
	const char *archive;
	int gzip;
	int verbose_count;
	int to_stdout;
	int keep_times;
	unsigned strip;
	struct tar_item *items;
	int item_count;
	int item_capacity;
	int list_count;			/* how many -T were given */
	int list_null;			/* --null, for the -T after it */
	int list_verbatim;		/* --verbatim-files-from or --null, for the -T after it */
	const char *list_option;	/* the last of those two that no -T has followed yet */
	int no_recursion;		/* --no-recursion, for the operands after it */
	const char *recursion_option;	/* the last --recursion or --no-recursion that no operand has followed yet */
};

/*
 * The child processes an archive passes through: the gzip filter and the
 * process that writes back the bytes looked at to recognize the data.
 * A process that was not started is 0.
 */
struct tar_children {
	pid_t filter;
	pid_t feeder;
};

/*
 * A long option, and the letter it stands for.  The long options with no
 * letter of their own (--strip-components and those that say how the
 * operands after them are taken) are handled before the table is looked at.
 */
struct tar_long_option {
	const char *name;
	char letter;
};

/* The common GNU long options, each the same as one of tar's letters. */
static const struct tar_long_option tar_long_options[] = {
	{ "create", 'c' },
	{ "extract", 'x' },
	{ "get", 'x' },
	{ "list", 't' },
	{ "append", 'r' },
	{ "file", 'f' },
	{ "directory", 'C' },
	{ "files-from", 'T' },
	{ "gzip", 'z' },
	{ "gunzip", 'z' },
	{ "ungzip", 'z' },
	{ "to-stdout", 'O' },
	{ "verbose", 'v' },
	{ "touch", 'm' },
	{ "preserve-permissions", 'p' },
	{ "same-permissions", 'p' },
	{ "no-same-owner", 'o' },
	{ NULL, '\0' }
};

static void tar_usage(void);
static int tar_takes_argument(char letter);
static int tar_add_item(struct tar_command *command, enum tar_item_kind kind, char *value);
static void tar_free_items(struct tar_item *items, int item_count);
static int tar_apply_letter(struct tar_command *command, char letter, char *argument);
static int tar_parse_bundle(struct tar_command *command, const char *bundle, int argc, char **argv, int *index);
static int tar_parse_long(struct tar_command *command, const char *option, int argc, char **argv, int *index);
static int tar_apply_operand_option(struct tar_command *command, const char *option);
static int tar_parse_arguments(struct tar_command *command, int argc, char **argv, int index);
static int tar_read_lists(struct tar_command *command);
static int tar_read_list(struct tar_command *command, const struct tar_item *list, FILE *file);
static int tar_create(const struct tar_command *command);
static int tar_append(const struct tar_command *command);
static int tar_read(const struct tar_command *command);
static int tar_open_for_reading(const struct tar_command *command, struct tar_children *children);
static int tar_start_feeder(int descriptor, const unsigned char *data, size_t length, pid_t *feeder);
static int tar_start_filter(const char *option, int input, int output, pid_t *filter);
static int tar_wait_children(const struct tar_children *children);
static void tar_drain(FILE *file);
static int tar_change_directory(const char *directory);

/*
 * Runs the tar command.
 */
int
tar_main(
	int argc,
	char **argv)
{
	struct tar_command command;
	int archive_on_stdout;
	int index;
	int error;
	int status;

	/* The engine's messages and patterns speak tar. */
	program_name = "tar";
	pattern_is_name = 1;

	/* Starts with nothing asked and no operand. */
	memset(&command, 0, sizeof(command));
	command.mode = TAR_MODE_NONE;

	/* Reads a first argument without a dash as the bundled letters of the old form. */
	index = 1;
	if (argc > 1 && argv[1][0] != '-') {
		index = 2;
		error = tar_parse_bundle(&command, argv[1], argc, argv, &index);
		if (error != 0) {
			tar_free_items(command.items, command.item_count);
			return TAR_FATAL;
		}
	}

	/* Reads the options and operands after it. */
	error = tar_parse_arguments(&command, argc, argv, index);
	if (error != 0) {
		tar_free_items(command.items, command.item_count);
		return TAR_FATAL;
	}

	/* Refuses a command with no function letter. */
	if (command.mode == TAR_MODE_NONE) {
		fprintf(stderr, "tar: one of -c, -r, -t or -x is required\n");
		tar_usage();
		tar_free_items(command.items, command.item_count);
		return TAR_FATAL;
	}

	/* With no -f, the archive is standard input or output. */
	if (command.archive == NULL)
		command.archive = "-";

	/* Reads the -T lists, before -C moves away and before an archive is made or emptied. */
	error = tar_read_lists(&command);
	if (error != 0) {
		tar_free_items(command.items, command.item_count);
		return TAR_FATAL;
	}

	/* Passes the options on to the engine. */
	strip_components = command.strip;
	extract_to_stdout = command.to_stdout;
	list_long = 0;
	if (command.mode == TAR_MODE_LIST && command.verbose_count > 0)
		list_long = 1;
	verbose = 0;
	if (command.mode != TAR_MODE_LIST && command.verbose_count > 0)
		verbose = 1;
	preserve_mode = 1;
	keep_set_id = 1;
	preserve_owner = 0;
	preserve_time = !command.keep_times;
	preserve_access_time = !command.keep_times;

	/*
	 * Names the members on standard output, as tar does, unless standard
	 * output carries the archive or the extracted data.
	 */
	verbose_stream = stdout;
	archive_on_stdout = strcmp(command.archive, "-") == 0;
	if (command.mode == TAR_MODE_CREATE && archive_on_stdout)
		verbose_stream = stderr;
	if (command.to_stdout)
		verbose_stream = stderr;

	/* Runs the function the letter asks for. */
	switch (command.mode) {
	case TAR_MODE_CREATE:
		status = tar_create(&command);
		break;
	case TAR_MODE_APPEND:
		status = tar_append(&command);
		break;
	default:
		status = tar_read(&command);
		break;
	}

	/* The operands are no longer needed. */
	tar_free_items(command.items, command.item_count);

	/* The names, or the data of -O, must have reached standard output. */
	check_standard_output();
	if (exit_status != 0)
		status = TAR_FATAL;

	/* Reports the outcome: 0, or 2 for any failure. */
	return status;
}

/* Writes how the command is used. */
static void
tar_usage(
	void)
{
	fprintf(stderr,
		"usage: tar {c|r|t|x}[vzOmpo][f archive] [-C directory] [-T list] [file ...]\n"
		"       tar -c [-vz] [-f archive] [-C directory] [--no-recursion] [-T list] [file ...]\n"
		"       tar -t [-vz] [-f archive] [--no-recursion] [-T list] [pattern ...]\n"
		"       tar -x [-vzOmpo] [-f archive] [-C directory] [--no-recursion] [-T list] [--strip-components n] [pattern ...]\n");
}

/* Tells whether a letter takes an argument: the archive of f, the directory of C and the list of T. */
static int
tar_takes_argument(
	char letter)
{
	/* f, C and T take one; no other letter does. */
	if (letter == 'f')
		return 1;
	if (letter == 'C')
		return 1;
	if (letter == 'T')
		return 1;

	/* The letter stands alone. */
	return 0;
}

/*
 * Adds an operand after the others, making room for it.  Returns 0, or -1
 * after a message when memory ran out.
 */
static int
tar_add_item(
	struct tar_command *command,
	enum tar_item_kind kind,
	char *value)
{
	struct tar_item *grown;
	struct tar_item *item;
	int capacity;

	/* Makes room for twice as many operands when the room is used up. */
	if (command->item_count == command->item_capacity) {
		capacity = TAR_ITEMS_INITIAL;
		if (command->item_capacity > 0)
			capacity = command->item_capacity * 2;

		/* A number of operands that cannot be counted is no memory either. */
		grown = NULL;
		if (command->item_capacity <= INT_MAX / 2 / (int)sizeof(*grown))
			grown = realloc(command->items, (size_t)capacity * sizeof(*grown));
		if (grown == NULL) {
			fprintf(stderr, "tar: out of memory\n");
			return -1;
		}
		command->items = grown;
		command->item_capacity = capacity;
	}

	/* Fills in the operand. */
	item = &command->items[command->item_count];
	memset(item, 0, sizeof(*item));
	item->kind = kind;
	item->value = value;
	item->no_recursion = command->no_recursion;
	command->item_count++;

	/* The options before a file, a pattern or a list have something to say. */
	if (kind != TAR_ITEM_DIRECTORY)
		command->recursion_option = NULL;

	/* Succeeded: the operand is the last one. */
	return 0;
}

/* Frees the operands, and the names that were read from lists. */
static void
tar_free_items(
	struct tar_item *items,
	int item_count)
{
	int index;

	/* A value of the command line is not the item's to free. */
	for (index = 0; index < item_count; index++) {
		if (items[index].owned)
			free(items[index].value);
	}

	/* Frees the operands themselves. */
	free(items);
}

/*
 * Applies one letter, with its argument when it takes one.  Returns 0, or
 * -1 after a message for a letter tar does not know or a second function
 * letter.
 */
static int
tar_apply_letter(
	struct tar_command *command,
	char letter,
	char *argument)
{
	struct tar_item *list;
	enum tar_mode mode;
	int error;

	/* The function letters choose what the command does. */
	mode = TAR_MODE_NONE;
	switch (letter) {
	case 'c':
		mode = TAR_MODE_CREATE;
		break;
	case 'x':
		mode = TAR_MODE_EXTRACT;
		break;
	case 't':
		mode = TAR_MODE_LIST;
		break;
	case 'r':
		mode = TAR_MODE_APPEND;
		break;
	case 'f':
		command->archive = argument;
		return 0;
	case 'C':
		error = tar_add_item(command, TAR_ITEM_DIRECTORY, argument);
		if (error != 0)
			return -1;

		/* The operands after it are relative to the directory. */
		return 0;
	case 'T':
		error = tar_add_item(command, TAR_ITEM_LIST, argument);
		if (error != 0)
			return -1;

		/* The options given so far say how this list is read. */
		list = &command->items[command->item_count - 1];
		list->list_null = command->list_null;
		list->list_verbatim = command->list_verbatim;
		command->list_option = NULL;
		command->list_count++;
		return 0;
	case 'v':
		command->verbose_count++;
		return 0;
	case 'z':
		command->gzip = 1;
		return 0;
	case 'O':
		command->to_stdout = 1;
		return 0;
	case 'm':
		command->keep_times = 1;
		return 0;
	case 'p':
		/* Permissions are restored already; p only says so. */
		return 0;
	case 'o':
		/* Extracted files are owned by whoever runs tar already; o only says so. */
		return 0;
	default:
		fprintf(stderr, "tar: unknown option -%c\n", letter);
		tar_usage();
		return -1;
	}

	/* Refuses two different function letters. */
	if (command->mode != TAR_MODE_NONE && command->mode != mode) {
		fprintf(stderr, "tar: only one of -c, -r, -t and -x may be given\n");
		return -1;
	}

	/* Succeeded: the function is chosen. */
	command->mode = mode;
	return 0;
}

/*
 * Reads the bundled letters of the old form (tar xzf a.tar.gz).  The
 * letters that take an argument take the arguments after the bundle, in
 * order.
 */
static int
tar_parse_bundle(
	struct tar_command *command,
	const char *bundle,
	int argc,
	char **argv,
	int *index)
{
	const char *letter;
	char *argument;
	int takes;
	int error;

	/* Applies each letter of the bundle. */
	for (letter = bundle; *letter != '\0'; letter++) {
		/* Takes the next argument after the bundle for a letter that needs one. */
		argument = NULL;
		takes = tar_takes_argument(*letter);
		if (takes) {
			if (*index >= argc) {
				fprintf(stderr, "tar: option %c requires an argument\n", *letter);
				return -1;
			}
			argument = argv[*index];
			(*index)++;
		}

		/* Applies the letter. */
		error = tar_apply_letter(command, *letter, argument);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the bundle is read. */
	return 0;
}

/*
 * Reads one long option, --name or --name=value; an option that takes a
 * value and has no = takes the next argument.
 */
static int
tar_parse_long(
	struct tar_command *command,
	const char *option,
	int argc,
	char **argv,
	int *index)
{
	const struct tar_long_option *entry;
	const char *equals;
	char *value;
	char *end;
	unsigned long number;
	size_t name_length;
	size_t entry_length;
	int takes;
	int error;
	int different;
	int applied;

	/* Splits the name from a value given after =. */
	equals = strchr(option, '=');
	name_length = strlen(option);
	value = NULL;
	if (equals != NULL) {
		name_length = (size_t)(equals - option);
		value = (char *)equals + 1;
	}

	/* --help and --version answer and end the command. */
	different = strcmp(option, "help");
	if (different == 0) {
		tar_usage();
		exit(0);
	}
	different = strcmp(option, "version");
	if (different == 0) {
		printf("tar (zedBSD)\n");
		exit(0);
	}

	/* The options that say how the operands after them are taken have no value. */
	applied = tar_apply_operand_option(command, option);
	if (applied)
		return 0;

	/* --strip-components takes the number of leading components to drop. */
	different = strncmp(option, "strip-components", name_length);
	if (different == 0 && name_length == sizeof("strip-components") - 1U) {
		/* Takes the value from the next argument when there is no =. */
		if (value == NULL) {
			if (*index >= argc) {
				fprintf(stderr, "tar: --strip-components requires a number\n");
				return -1;
			}
			value = argv[*index];
			(*index)++;
		}

		/* The value must be a whole number. */
		errno = 0;
		number = strtoul(value, &end, 10);
		if (*value == '\0' || *end != '\0' || errno != 0 || number > UINT_MAX) {
			fprintf(stderr, "tar: invalid --strip-components: %s\n", value);
			return -1;
		}
		command->strip = (unsigned)number;
		return 0;
	}

	/* Looks the name up among the options that stand for a letter. */
	for (entry = tar_long_options; entry->name != NULL; entry++) {
		different = strncmp(option, entry->name, name_length);
		entry_length = strlen(entry->name);
		if (different == 0 && entry_length == name_length)
			break;
	}

	/* Refuses a long option tar does not know. */
	if (entry->name == NULL) {
		fprintf(stderr, "tar: unknown option --%s\n", option);
		tar_usage();
		return -1;
	}

	/* Takes the value from the next argument when the letter needs one and there is no =. */
	takes = tar_takes_argument(entry->letter);
	if (takes && value == NULL) {
		if (*index >= argc) {
			fprintf(stderr, "tar: option --%s requires an argument\n", entry->name);
			return -1;
		}
		value = argv[*index];
		(*index)++;
	}

	/* Refuses a value for an option that takes none. */
	if (!takes && value != NULL) {
		fprintf(stderr, "tar: option --%s takes no argument\n", entry->name);
		return -1;
	}

	/* Applies the letter the option stands for. */
	error = tar_apply_letter(command, entry->letter, value);
	if (error != 0)
		return -1;

	/* Succeeded: the option is applied. */
	return 0;
}

/*
 * Applies a long option that says how the operands after it are taken: --null
 * or --verbatim-files-from for the -T lists, --recursion or --no-recursion
 * for the directories.  Returns 1, or 0 when the option is another one.
 */
static int
tar_apply_operand_option(
	struct tar_command *command,
	const char *option)
{
	int null_given;
	int verbatim_given;
	int recursion_given;
	int no_recursion_given;

	/* The later of --recursion and --no-recursion holds for the operands that follow. */
	recursion_given = strcmp(option, "recursion") == 0;
	no_recursion_given = strcmp(option, "no-recursion") == 0;
	if (recursion_given || no_recursion_given) {
		command->no_recursion = no_recursion_given;
		command->recursion_option = option;
		return 1;
	}

	/* The option is another one. */
	null_given = strcmp(option, "null") == 0;
	verbatim_given = strcmp(option, "verbatim-files-from") == 0;
	if (!null_given && !verbatim_given)
		return 0;

	/* --null takes every name as it stands as well. */
	if (null_given)
		command->list_null = 1;
	command->list_verbatim = 1;
	command->list_option = option;

	/* Succeeded: the option waits for its -T. */
	return 1;
}

/*
 * Reads the options and the operands, in any order.  A lone -- ends the
 * options; everything after it is an operand.
 */
static int
tar_parse_arguments(
	struct tar_command *command,
	int argc,
	char **argv,
	int index)
{
	const char *letter;
	char *argument;
	char *word;
	int options_ended;
	int takes;
	int error;
	int different;

	/* Reads each argument after the ones already read. */
	options_ended = 0;
	while (index < argc) {
		word = argv[index];
		index++;

		/* An operand: a file to archive, or a member to select. */
		if (options_ended || word[0] != '-' || word[1] == '\0') {
			error = tar_add_item(command, TAR_ITEM_PATH, word);
			if (error != 0)
				return -1;
			continue;
		}

		/* A lone -- ends the options. */
		different = strcmp(word, "--");
		if (different == 0) {
			options_ended = 1;
			continue;
		}

		/* A long option. */
		if (word[1] == '-') {
			error = tar_parse_long(command, word + 2, argc, argv, &index);
			if (error != 0)
				return -1;
			continue;
		}

		/* A group of letters after one dash; a letter with an argument takes the rest of the group or the next argument. */
		for (letter = word + 1; *letter != '\0'; letter++) {
			argument = NULL;
			takes = tar_takes_argument(*letter);
			if (takes && letter[1] != '\0') {
				argument = (char *)letter + 1;
			} else if (takes && index < argc) {
				argument = argv[index];
				index++;
			} else if (takes) {
				fprintf(stderr, "tar: option -%c requires an argument\n", *letter);
				return -1;
			}

			/* Applies the letter. */
			error = tar_apply_letter(command, *letter, argument);
			if (error != 0)
				return -1;

			/* The argument was the rest of the group. */
			if (argument != NULL)
				break;
		}
	}

	/* Succeeded: the command line is read. */
	return 0;
}

/*
 * Reads the -T lists, and puts the names in each where the list was given
 * among the operands.  Returns 0, or -1 after a message.
 */
static int
tar_read_lists(
	struct tar_command *command)
{
	struct tar_item *given;
	FILE *file;
	int given_count;
	int index;
	int input_taken;
	int writing;
	int different;
	int error;

	/* An option after every -T would silently change nothing. */
	if (command->list_count > 0 && command->list_option != NULL) {
		fprintf(stderr, "tar: --%s must come before the -T it is for\n", command->list_option);
		return -1;
	}

	/* Neither may an option about directories that no file to archive follows. */
	writing = command->mode == TAR_MODE_CREATE || command->mode == TAR_MODE_APPEND;
	if (writing && command->recursion_option != NULL) {
		fprintf(stderr, "tar: --%s must come before the files it is for\n", command->recursion_option);
		return -1;
	}

	/* The members are read once, and every pattern takes the directories alike. */
	for (index = 0; index < command->item_count && !writing; index++) {
		if (command->items[index].kind != TAR_ITEM_DIRECTORY && command->items[index].no_recursion != command->no_recursion) {
			fprintf(stderr, "tar: --%srecursion must come before every pattern\n", command->no_recursion ? "no-" : "");
			return -1;
		}
	}

	/* An archive that is read may take standard input before the lists do. */
	input_taken = strcmp(command->archive, "-") == 0;
	if (writing)
		input_taken = 0;

	/* Builds the operands anew from the ones given. */
	given = command->items;
	given_count = command->item_count;
	command->items = NULL;
	command->item_count = 0;
	command->item_capacity = 0;
	error = 0;
	for (index = 0; index < given_count && error == 0; index++) {
		/* The operand, and each name of a list, keeps what --no-recursion said of it. */
		command->no_recursion = given[index].no_recursion;

		/* An operand that is no list stays as it is. */
		if (given[index].kind != TAR_ITEM_LIST) {
			error = tar_add_item(command, given[index].kind, given[index].value);
			continue;
		}

		/* The list - is standard input, which can be read once. */
		different = strcmp(given[index].value, "-");
		if (different == 0) {
			if (input_taken) {
				fprintf(stderr, "tar: standard input is asked for twice\n");
				error = -1;
				continue;
			}
			input_taken = 1;
			error = tar_read_list(command, &given[index], stdin);
			continue;
		}

		/* Any other list is a file. */
		file = fopen(given[index].value, "rb");
		if (file == NULL) {
			warn_path("open the list of names", given[index].value);
			error = -1;
			continue;
		}
		error = tar_read_list(command, &given[index], file);
		fclose(file);
	}

	/* The operands as they were given own nothing. */
	free(given);

	/* Reports a list that could not be read. */
	if (error != 0)
		return -1;

	/* Succeeded: every operand is a path or a directory. */
	return 0;
}

/*
 * Adds each name in an open -T list to the operands.  A line that names
 * nothing is passed over, and the last line needs no newline.  Returns 0,
 * or -1 after a message.
 */
static int
tar_read_list(
	struct tar_command *command,
	const struct tar_item *list,
	FILE *file)
{
	char *line;
	size_t capacity;
	size_t text_length;
	size_t blanks;
	ssize_t length;
	unsigned long line_number;
	int separator;
	int failed;
	int ended;
	int error;

	/* The names end with a newline, or with a NUL after --null. */
	separator = '\n';
	if (list->list_null)
		separator = '\0';

	/* Takes each line into memory of its own, which its operand keeps. */
	line_number = 0;
	for (;;) {
		line = NULL;
		capacity = 0;
		errno = 0;
		length = getdelim(&line, &capacity, separator, file);
		if (length < 0)
			break;

		/* What came before a read error is only a piece of a name. */
		failed = ferror(file);
		if (failed)
			break;
		line_number++;

		/* Drops the character the name ends with, which the last line may lack. */
		if (length > 0 && line[length - 1] == separator) {
			length--;
			line[length] = '\0';
		}

		/* Passes over a line that names nothing. */
		if (length == 0) {
			free(line);
			continue;
		}

		/* A NUL cannot be in a name; the list was made for --null. */
		text_length = strlen(line);
		if (text_length != (size_t)length) {
			fprintf(stderr,
				"tar: %s:%lu: the line holds a NUL; use --null before -T\n",
				list->value,
				line_number);
			free(line);
			return -1;
		}

		/* A dash, after any blanks, begins an option, and no option can be given in a list. */
		blanks = strspn(line, " \t");
		if (!list->list_verbatim && line[blanks] == '-') {
			fprintf(stderr,
				"tar: %s:%lu: %s: an option cannot be given in a list; use --verbatim-files-from before -T for a name\n",
				list->value,
				line_number,
				line);
			free(line);
			return -1;
		}

		/* Adds the name, which is the operand's from now on. */
		error = tar_add_item(command, TAR_ITEM_PATH, line);
		if (error != 0) {
			free(line);
			return -1;
		}
		command->items[command->item_count - 1].owned = 1;
	}

	/* The names stop at the end of the list, or where it could not be read. */
	free(line);
	ended = feof(file);
	if (!ended) {
		warn_path("read the list of names", list->value);
		return -1;
	}

	/* Succeeded: the names of the list are operands. */
	return 0;
}

/*
 * Creates an archive of the operands, compressed through gzip with -z.
 * Each -C changes the directory for the operands after it.
 */
static int
tar_create(
	const struct tar_command *command)
{
	struct tar_children children;
	int descriptor;
	int paths;
	int index;
	int error;
	int waited;
	int to_terminal;
	int to_standard_output;

	/* Refuses to make an archive of nothing, unless a -T list named nothing. */
	paths = 0;
	for (index = 0; index < command->item_count; index++) {
		if (command->items[index].kind == TAR_ITEM_PATH)
			paths++;
	}
	if (paths == 0 && command->list_count == 0) {
		fprintf(stderr, "tar: refusing to create an empty archive\n");
		return TAR_FATAL;
	}

	/* Opens the archive: standard output, or a file made or emptied. */
	to_standard_output = strcmp(command->archive, "-") == 0;
	if (to_standard_output) {
		/* Refuses to write an archive to a terminal, which cannot show it. */
		to_terminal = isatty(STDOUT_FILENO);
		if (to_terminal) {
			fprintf(stderr, "tar: refusing to write an archive to a terminal\n");
			return TAR_FATAL;
		}
		descriptor = STDOUT_FILENO;
	} else {
		descriptor = open(command->archive, O_WRONLY | O_CREAT | O_TRUNC, 0666);
		if (descriptor < 0) {
			warn_path("open archive", command->archive);
			return TAR_FATAL;
		}
	}

	/* With -z the archive goes through gzip, which writes the archive's descriptor. */
	memset(&children, 0, sizeof(children));
	if (command->gzip) {
		error = tar_start_filter("-c", -1, descriptor, &children.filter);
		if (error < 0)
			return TAR_FATAL;
		descriptor = error;
	}

	/* Wraps the descriptor the archive is written to in a stream. */
	archive_file = fdopen(descriptor, "wb");
	if (archive_file == NULL) {
		warn_path("open archive", command->archive);
		close(descriptor);
		(void)tar_wait_children(&children);
		return TAR_FATAL;
	}

	/* Archives each operand, changing the directory where -C asks. */
	for (index = 0; index < command->item_count; index++) {
		/* A -C operand changes the directory for the operands after it. */
		if (command->items[index].kind == TAR_ITEM_DIRECTORY) {
			error = tar_change_directory(command->items[index].value);
			if (error != 0) {
				fclose(archive_file);
				(void)tar_wait_children(&children);
				return TAR_FATAL;
			}
			continue;
		}

		/* Archives the file, and what lies under it when it is a directory and --no-recursion is not given. */
		write_no_descent = command->items[index].no_recursion;
		error = write_tree(command->items[index].value, portable_name(command->items[index].value));
		if (error != 0)
			exit_status = 1;
	}

	/* Ends the archive with its zero blocks. */
	error = finish_archive();
	if (error != 0)
		exit_status = 1;

	/* Closes the archive, which lets gzip see its end. */
	error = fclose(archive_file);
	archive_file = NULL;
	if (error != 0) {
		warn_path("close archive", command->archive);
		exit_status = 1;
	}

	/* Waits for gzip, whose failure is the archive's. */
	waited = tar_wait_children(&children);
	if (waited != 0)
		return TAR_FATAL;

	/* Reports a file that could not be archived; the others are in the archive. */
	if (exit_status != 0)
		return TAR_FATAL;

	/* Succeeded: every file is in the archive. */
	return 0;
}

/* Adds the operands to the end of an existing archive, or to a new one. */
static int
tar_append(
	const struct tar_command *command)
{
	struct stat status;
	int descriptor;
	int index;
	int error;
	int to_standard_output;

	/* Refuses what cannot be appended to: a stream, or a compressed archive. */
	to_standard_output = strcmp(command->archive, "-") == 0;
	if (to_standard_output || command->gzip) {
		fprintf(stderr, "tar: -r needs an uncompressed archive file\n");
		return TAR_FATAL;
	}

	/* Opens the archive for update, making it when it does not exist yet. */
	descriptor = open(command->archive, O_RDWR | O_CREAT, 0666);
	if (descriptor < 0) {
		warn_path("open archive", command->archive);
		return TAR_FATAL;
	}
	archive_file = fdopen(descriptor, "r+b");
	if (archive_file == NULL) {
		warn_path("open archive", command->archive);
		close(descriptor);
		return TAR_FATAL;
	}

	/* Places the stream before the end blocks of an archive that has members already. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		warn_path("stat archive", command->archive);
		fclose(archive_file);
		return TAR_FATAL;
	}
	if (status.st_size > 0) {
		error = position_for_append(archive_file);
		if (error != 0) {
			fprintf(stderr, "tar: %s: not an archive that can be appended to\n", command->archive);
			fclose(archive_file);
			return TAR_FATAL;
		}
	}

	/* Archives each operand, changing the directory where -C asks. */
	for (index = 0; index < command->item_count; index++) {
		/* A -C operand changes the directory for the operands after it. */
		if (command->items[index].kind == TAR_ITEM_DIRECTORY) {
			error = tar_change_directory(command->items[index].value);
			if (error != 0) {
				fclose(archive_file);
				return TAR_FATAL;
			}
			continue;
		}

		/* Archives the file, and what lies under it when it is a directory and --no-recursion is not given. */
		write_no_descent = command->items[index].no_recursion;
		error = write_tree(command->items[index].value, portable_name(command->items[index].value));
		if (error != 0)
			exit_status = 1;
	}

	/* Ends the archive again with its zero blocks. */
	error = finish_archive();
	if (error != 0)
		exit_status = 1;

	/* Closes the archive. */
	error = fclose(archive_file);
	archive_file = NULL;
	if (error != 0) {
		warn_path("close archive", command->archive);
		exit_status = 1;
	}

	/* Reports a file that could not be archived; the others are in the archive. */
	if (exit_status != 0)
		return TAR_FATAL;

	/* Succeeded: every file is in the archive. */
	return 0;
}

/*
 * Lists or extracts an archive.  The operands are patterns that select
 * members; -C changes the directory before anything is extracted.
 */
static int
tar_read(
	const struct tar_command *command)
{
	struct tar_children children;
	char **patterns;
	int pattern_count;
	int descriptor;
	int index;
	int error;
	int waited;
	int extract;

	/* Opens the archive, through gzip when it is compressed. */
	memset(&children, 0, sizeof(children));
	descriptor = tar_open_for_reading(command, &children);
	if (descriptor < 0)
		return TAR_FATAL;

	/* Wraps the descriptor the archive is read from in a stream. */
	archive_file = fdopen(descriptor, "rb");
	if (archive_file == NULL) {
		warn_path("open archive", command->archive);
		close(descriptor);
		(void)tar_wait_children(&children);
		return TAR_FATAL;
	}

	/* Collects the patterns, and goes to the directories -C names. */
	patterns = calloc((size_t)command->item_count + 1U, sizeof(*patterns));
	if (patterns == NULL) {
		fprintf(stderr, "tar: out of memory\n");
		fclose(archive_file);
		(void)tar_wait_children(&children);
		return TAR_FATAL;
	}
	pattern_count = 0;
	for (index = 0; index < command->item_count; index++) {
		/* A -C operand changes the directory the members are extracted in. */
		if (command->items[index].kind == TAR_ITEM_DIRECTORY) {
			error = tar_change_directory(command->items[index].value);
			if (error != 0) {
				free(patterns);
				fclose(archive_file);
				(void)tar_wait_children(&children);
				return TAR_FATAL;
			}
			continue;
		}

		/* A name selects that member, and the members under it without --no-recursion, which holds for all names or none. */
		write_no_descent = command->items[index].no_recursion;
		patterns[pattern_count] = command->items[index].value;
		pattern_count++;
	}

	/* Lists or extracts the members. */
	extract = command->mode == TAR_MODE_EXTRACT;
	error = read_archive(extract, patterns, pattern_count);
	free(patterns);
	if (error < 0)
		fprintf(stderr, "tar: %s: the archive is damaged or cut short\n", command->archive);
	if (error != 0)
		exit_status = 1;

	/* Reads what follows the archive's end, so the processes that feed it finish their writing. */
	tar_drain(archive_file);
	fclose(archive_file);
	archive_file = NULL;

	/* Waits for gzip, whose failure is the archive's. */
	waited = tar_wait_children(&children);
	if (waited != 0)
		return TAR_FATAL;

	/* Reports a bad archive, a name that was not in it, or a member that failed. */
	if (exit_status != 0)
		return TAR_FATAL;

	/* Succeeded: every member was handled. */
	return 0;
}

/*
 * Opens the archive for reading and recognizes compressed data by its
 * first bytes; gzip and compress data, and anything with -z, is read
 * through gzip -dc.  Returns the descriptor the archive is read from, or
 * -1 after a message.
 */
static int
tar_open_for_reading(
	const struct tar_command *command,
	struct tar_children *children)
{
	unsigned char magic[TAR_MAGIC_LENGTH];
	size_t have;
	ssize_t count;
	off_t rewound;
	int descriptor;
	int compressed;
	int from_standard_input;
	int from_terminal;

	/* Opens the archive: standard input, or a file. */
	from_standard_input = strcmp(command->archive, "-") == 0;
	if (from_standard_input) {
		/* Refuses to read an archive from a terminal, which a person types into. */
		from_terminal = isatty(STDIN_FILENO);
		if (from_terminal) {
			fprintf(stderr, "tar: refusing to read an archive from a terminal\n");
			return -1;
		}
		descriptor = STDIN_FILENO;
	} else {
		descriptor = open(command->archive, O_RDONLY);
		if (descriptor < 0) {
			warn_path("open archive", command->archive);
			return -1;
		}
	}

	/* Reads the first bytes, which tell compressed data. */
	have = 0;
	while (have < sizeof(magic)) {
		count = read(descriptor, magic + have, sizeof(magic) - have);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			warn_path("read archive", command->archive);
			close(descriptor);
			return -1;
		}
		if (count == 0)
			break;
		have += (size_t)count;
	}

	/* gzip data, compress data, or anything with -z goes through gzip. */
	compressed = command->gzip;
	if (have == sizeof(magic) && magic[0] == TAR_GZIP_MAGIC0) {
		if (magic[1] == TAR_GZIP_MAGIC1 || magic[1] == TAR_LZW_MAGIC1)
			compressed = 1;
	}

	/*
	 * Gives the bytes back: a file is wound back, and a pipe is replaced
	 * by one a child process fills with those bytes and the rest.
	 */
	rewound = lseek(descriptor, -(off_t)have, SEEK_CUR);
	if (rewound < 0) {
		descriptor = tar_start_feeder(descriptor, magic, have, &children->feeder);
		if (descriptor < 0)
			return -1;
	}

	/* Reads compressed data through gzip -dc. */
	if (compressed) {
		descriptor = tar_start_filter("-dc", descriptor, -1, &children->filter);
		if (descriptor < 0)
			return -1;
	}

	/* Succeeded: the archive's data comes from the descriptor. */
	return descriptor;
}

/*
 * Starts a child that writes some bytes and then the rest of a descriptor
 * into a pipe.  Returns the pipe's reading end, which takes the
 * descriptor's place, or -1 after a message.
 */
static int
tar_start_feeder(
	int descriptor,
	const unsigned char *data,
	size_t length,
	pid_t *feeder)
{
	unsigned char buffer[16384];
	int pipe_descriptors[2];
	ssize_t count;
	ssize_t written;
	size_t done;
	pid_t child;
	int error;

	/* Makes the pipe. */
	error = pipe(pipe_descriptors);
	if (error != 0) {
		warn_path("pipe", "archive");
		close(descriptor);
		return -1;
	}

	/* Starts the child. */
	child = fork();
	if (child < 0) {
		warn_path("fork", "archive");
		close(pipe_descriptors[0]);
		close(pipe_descriptors[1]);
		close(descriptor);
		return -1;
	}

	/* The child writes the bytes given, then copies the descriptor to its end. */
	if (child == 0) {
		close(pipe_descriptors[0]);
		done = 0;
		while (done < length) {
			written = write(pipe_descriptors[1], data + done, length - done);
			if (written < 0)
				_exit(1);
			done += (size_t)written;
		}

		/* Copies the rest of the input. */
		for (;;) {
			count = read(descriptor, buffer, sizeof(buffer));
			if (count < 0 && errno == EINTR)
				continue;
			if (count < 0)
				_exit(1);
			if (count == 0)
				_exit(0);

			/* Writes the piece read. */
			done = 0;
			while (done < (size_t)count) {
				written = write(pipe_descriptors[1], buffer + done, (size_t)count - done);
				if (written < 0)
					_exit(1);
				done += (size_t)written;
			}
		}
	}

	/* The parent reads the pipe in the descriptor's place. */
	close(pipe_descriptors[1]);
	close(descriptor);
	*feeder = child;

	/* Succeeded: the pipe's reading end. */
	return pipe_descriptors[0];
}

/*
 * Starts gzip as a filter: gzip -c compresses what is written to the pipe
 * returned into the output descriptor, and gzip -dc expands the input
 * descriptor into the pipe returned.  The descriptor given is the
 * child's from then on.  Returns the parent's end of the pipe, or -1
 * after a message.
 */
static int
tar_start_filter(
	const char *option,
	int input,
	int output,
	pid_t *filter)
{
	char *arguments[3];
	int pipe_descriptors[2];
	int child_input;
	int child_output;
	int parent_end;
	int child_end;
	pid_t child;
	int error;

	/* Makes the pipe between tar and gzip. */
	error = pipe(pipe_descriptors);
	if (error != 0) {
		warn_path("pipe", "gzip");
		return -1;
	}

	/* Compressing, tar writes into the pipe and gzip reads it; expanding, the other way. */
	if (input < 0) {
		child_input = pipe_descriptors[0];
		child_end = pipe_descriptors[0];
		parent_end = pipe_descriptors[1];
		child_output = output;
	} else {
		child_input = input;
		child_output = pipe_descriptors[1];
		child_end = pipe_descriptors[1];
		parent_end = pipe_descriptors[0];
	}

	/* Starts the child. */
	child = fork();
	if (child < 0) {
		warn_path("fork", "gzip");
		close(pipe_descriptors[0]);
		close(pipe_descriptors[1]);
		return -1;
	}

	/* The child runs gzip between its descriptors. */
	if (child == 0) {
		close(parent_end);
		if (child_input != STDIN_FILENO) {
			(void)dup2(child_input, STDIN_FILENO);
			close(child_input);
		}
		if (child_output != STDOUT_FILENO) {
			(void)dup2(child_output, STDOUT_FILENO);
			close(child_output);
		}

		/* Runs gzip from the search path. */
		arguments[0] = "gzip";
		arguments[1] = (char *)option;
		arguments[2] = NULL;
		execvp("gzip", arguments);
		fprintf(stderr, "tar: cannot run gzip: %s\n", strerror(errno));
		_exit(127);
	}

	/* The descriptors the child took are the child's alone now. */
	close(child_end);
	if (input >= 0)
		close(input);
	if (output >= 0 && output != STDOUT_FILENO)
		close(output);
	*filter = child;

	/* Succeeded: the parent's end of the pipe. */
	return parent_end;
}

/*
 * Waits for the child processes.  Returns 0, or -1 after a message when
 * gzip failed.  gzip's warning status (2) is not a failure, and the child
 * that feeds a pipe may end by SIGPIPE when what reads it is done.
 */
static int
tar_wait_children(
	const struct tar_children *children)
{
	pid_t waited;
	int status;
	int failed;

	/* Waits for the feeder, whose end is only the end of its input. */
	failed = 0;
	if (children->feeder > 0) {
		do {
			waited = waitpid(children->feeder, &status, 0);
		} while (waited < 0 && errno == EINTR);

		/* A feeder that could not read the archive is a failure. */
		if (waited > 0 && WIFEXITED(status) && WEXITSTATUS(status) != 0) {
			fprintf(stderr, "tar: the archive could not be read\n");
			failed = 1;
		}
	}

	/* Waits for gzip. */
	if (children->filter > 0) {
		do {
			waited = waitpid(children->filter, &status, 0);
		} while (waited < 0 && errno == EINTR);

		/* gzip ended with an error, or was stopped by a signal. */
		if (waited > 0 && WIFEXITED(status) && WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 2) {
			fprintf(stderr, "tar: gzip exited with status %d\n", WEXITSTATUS(status));
			failed = 1;
		} else if (waited > 0 && WIFSIGNALED(status)) {
			fprintf(stderr, "tar: gzip was stopped by signal %d\n", WTERMSIG(status));
			failed = 1;
		}
	}

	/* Reports a failure of either. */
	if (failed)
		return -1;

	/* Succeeded: both ended well. */
	return 0;
}

/* Reads a stream to its end, throwing the data away. */
static void
tar_drain(
	FILE *file)
{
	unsigned char buffer[16384];
	size_t count;

	/* Reads until nothing is left. */
	do {
		count = fread(buffer, 1, sizeof(buffer), file);
	} while (count > 0U);
}

/* Changes the directory for -C.  Returns 0, or -1 after a message. */
static int
tar_change_directory(
	const char *directory)
{
	int error;

	/* Goes to the directory. */
	error = chdir(directory);
	if (error != 0) {
		warn_path("change directory to", directory);
		return -1;
	}

	/* Succeeded: the operands after it are relative to it. */
	return 0;
}
