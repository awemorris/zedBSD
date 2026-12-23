/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Response files: @file arguments.
 *
 * Each argument of the command line is either copied to the result or, when
 * it names a file that opens, replaced by the arguments of the file, which
 * are treated in the same way before the next one is read.  A file is read
 * whole, and its arguments are decoded in place, because an argument is never
 * longer than the way it is written.
 *
 * Nothing limits the depth but the number of files: every level reads one, so
 * the recursion ends at ZC_ARGS_FILES_MAX.
 */

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zc_args.h"

/* The size of the first buffer of a file. */
#define READ_SIZE	4096U

/*
 * What the expansion of one command line keeps: the result, what was read so
 * far, and where a message goes.
 */
struct expansion {
	struct zc_args *args;
	unsigned files;			/* the response files opened */
	unsigned long bytes;		/* the bytes read from them */
	char *error;
	size_t error_size;
};

static int expand_argument(struct expansion *expansion, const char *argument);
static int expand_text(struct expansion *expansion, char *text);
static char *next_argument(char **position);
static int is_separator(int character);
static char *read_text(struct expansion *expansion, const char *name, FILE *file);
static int check_length(struct expansion *expansion, const char *name, unsigned long length);
static int add_argument(struct expansion *expansion, const char *argument);

/*
 * Reads the response files of a command line: 0, or -1 with a message in error.
 */
int
zc_args_expand(
	struct zc_args *args,
	int argc,
	char **argv,
	char *error,
	size_t error_size)
{
	struct expansion expansion;
	int index;
	int status;

	/* Starts with no argument and no file read. */
	args->count = 0;
	args->values = NULL;
	args->capacity = 0;
	expansion.args = args;
	expansion.files = 0;
	expansion.bytes = 0;
	expansion.error = error;
	expansion.error_size = error_size;

	/* The first argument is the name of the command, whatever it starts with. */
	for (index = 0; index < argc; index++) {
		if (index == 0)
			status = add_argument(&expansion, argv[index]);
		else
			status = expand_argument(&expansion, argv[index]);
		if (status != 0) {
			zc_args_free(args);
			return -1;
		}
	}

	/* A command line with nothing in it, not even a name, has the NULL alone. */
	if (args->values == NULL) {
		args->values = calloc(1, sizeof(*args->values));
		if (args->values == NULL) {
			snprintf(error, error_size, "out of memory");
			return -1;
		}
		args->capacity = 1;
	}

	/* Succeeded: the arguments. */
	return 0;
}

/*
 * Frees the arguments.
 */
void
zc_args_free(
	struct zc_args *args)
{
	int index;

	/* Frees each string and then the array of them. */
	for (index = 0; index < args->count; index++)
		free(args->values[index]);
	free(args->values);
	args->count = 0;
	args->values = NULL;
	args->capacity = 0;
}

/* Adds an argument, or the arguments of the file it names: 0, or -1 after a message. */
static int
expand_argument(
	struct expansion *expansion,
	const char *argument)
{
	const char *name;
	FILE *file;
	char *text;
	int status;

	/* An argument without the mark is itself. */
	if (argument[0] != '@') {
		status = add_argument(expansion, argument);
		return status;
	}

	/* So is one whose file does not open: it may be the name of an operand. */
	name = argument + 1;
	file = fopen(name, "rb");
	if (file == NULL) {
		status = add_argument(expansion, argument);
		return status;
	}

	/* A file that leads back to itself is stopped by the number of files. */
	if (expansion->files == ZC_ARGS_FILES_MAX) {
		snprintf(expansion->error, expansion->error_size, "more than %u response files, the last one `%s': does one name itself?", ZC_ARGS_FILES_MAX, name);
		fclose(file);
		return -1;
	}
	expansion->files++;

	/* Reads the whole file and closes it, so that the nested files do not hold it open. */
	text = read_text(expansion, name, file);
	fclose(file);
	if (text == NULL)
		return -1;

	/* Adds what the file holds. */
	status = expand_text(expansion, text);
	free(text);

	/* Reports whether every argument was added. */
	return status;
}

/* Adds the arguments written in the text of a response file, which it changes: 0, or -1 after a message. */
static int
expand_text(
	struct expansion *expansion,
	char *text)
{
	char *position;
	char *argument;
	int status;

	/* Takes one argument after the other; each may name another file. */
	position = text;
	for (;;) {
		argument = next_argument(&position);
		if (argument == NULL)
			break;

		status = expand_argument(expansion, argument);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the text is used up. */
	return 0;
}

/*
 * Decodes the next argument of a text in place and moves position behind it:
 * the argument, or NULL at the end of the text.
 *
 * A quote that is not closed runs to the end of the text, and a backslash
 * that ends the text stands for nothing, as in GCC.
 */
static char *
next_argument(
	char **position)
{
	char *from;
	char *to;
	char *argument;
	char quote;
	int separates;

	/* Skips what separates it from the one before. */
	from = *position;
	for (;;) {
		separates = is_separator(*from);
		if (separates == 0)
			break;
		from++;
	}

	/* Nothing but separators is the end. */
	if (*from == '\0')
		return NULL;

	/* Copies the characters that are left without the quotes and the backslashes. */
	argument = from;
	to = from;
	quote = '\0';
	while (*from != '\0') {
		/* Outside quotes a separator ends the argument. */
		separates = is_separator(*from);
		if (quote == '\0' && separates != 0)
			break;

		if (*from == '\\') {
			/* The character behind a backslash is taken as it is. */
			from++;
			if (*from == '\0')
				break;
			*to++ = *from++;
		} else if (quote != '\0' && *from == quote) {
			/* The quote ends, and the argument may go on. */
			quote = '\0';
			from++;
		} else if (quote == '\0' && (*from == '\'' || *from == '"')) {
			/* A quote starts. */
			quote = *from++;
		} else {
			*to++ = *from++;
		}
	}

	/* Steps over the separator before the end of the argument overwrites it. */
	if (*from != '\0')
		from++;
	*to = '\0';
	*position = from;

	/* Succeeded: the argument, which may be empty. */
	return argument;
}

/* Tells whether a character separates arguments: 1 or 0. */
static int
is_separator(
	int character)
{
	/* The white space of the C locale, whatever locale the command runs in. */
	if (character == ' ' ||
	    character == '\t' ||
	    character == '\n' ||
	    character == '\v' ||
	    character == '\f' ||
	    character == '\r')
		return 1;

	/* Anything else is a part of an argument. */
	return 0;
}

/* Reads a response file to its end: its text with a NUL, which the caller frees, or NULL after a message. */
static char *
read_text(
	struct expansion *expansion,
	const char *name,
	FILE *file)
{
	char *text;
	char *larger;
	const char *found;
	size_t capacity;
	size_t length;
	size_t taken;
	int status;

	/* Starts with a small buffer. */
	capacity = READ_SIZE;
	length = 0;
	text = malloc(capacity);
	if (text == NULL) {
		snprintf(expansion->error, expansion->error_size, "response file `%s': out of memory", name);
		return NULL;
	}

	/* Reads until nothing comes, keeping a byte for the NUL. */
	for (;;) {
		taken = fread(text + length, 1, capacity - length - 1, file);
		if (taken == 0)
			break;
		length += taken;

		/* A file without an end, such as a device, is stopped before it fills the memory. */
		status = check_length(expansion, name, length);
		if (status != 0)
			goto failed;

		/* Doubles a full buffer. */
		if (length == capacity - 1) {
			larger = realloc(text, capacity * 2);
			if (larger == NULL) {
				snprintf(expansion->error, expansion->error_size, "response file `%s': out of memory", name);
				goto failed;
			}

			text = larger;
			capacity *= 2;
		}
	}

	/* A directory opens on some systems and is found here. */
	status = ferror(file);
	if (status != 0) {
		snprintf(expansion->error, expansion->error_size, "response file `%s': %s", name, strerror(errno));
		goto failed;
	}

	/* A NUL would hide the arguments behind it. */
	found = memchr(text, '\0', length);
	if (found != NULL) {
		snprintf(expansion->error, expansion->error_size, "response file `%s' is not a text: it has a NUL character", name);
		goto failed;
	}

	/* Succeeded: the text. */
	text[length] = '\0';
	expansion->bytes += length;
	return text;

failed:
	free(text);
	return NULL;
}

/* Checks that a response file of length bytes so far keeps the files of the command line within the limit: 0, or -1 after a message. */
static int
check_length(
	struct expansion *expansion,
	const char *name,
	unsigned long length)
{
	/* The files read before are never above the limit, so the difference is a number of bytes. */
	if (length > ZC_ARGS_BYTES_MAX - expansion->bytes) {
		snprintf(expansion->error, expansion->error_size, "response file `%s': the response files hold more than %lu bytes", name, ZC_ARGS_BYTES_MAX);
		return -1;
	}

	/* Succeeded: there is room. */
	return 0;
}

/* Adds a copy of an argument to the result: 0, or -1 after a message. */
static int
add_argument(
	struct expansion *expansion,
	const char *argument)
{
	struct zc_args *args;
	char **values;
	char *copy;
	size_t capacity;
	size_t size;

	/* The number of the arguments is an int, as argc is. */
	args = expansion->args;
	if (args->count == INT_MAX - 1) {
		snprintf(expansion->error, expansion->error_size, "too many arguments");
		return -1;
	}

	/* Keeps room for the argument and for the NULL behind the last one. */
	if ((size_t)args->count + 2 > args->capacity) {
		capacity = args->capacity * 2;
		if (capacity == 0)
			capacity = 64;
		values = realloc(args->values, capacity * sizeof(*values));
		if (values == NULL) {
			snprintf(expansion->error, expansion->error_size, "out of memory");
			return -1;
		}
		args->values = values;
		args->capacity = capacity;
	}

	/* Copies the argument. */
	size = strlen(argument) + 1;
	copy = malloc(size);
	if (copy == NULL) {
		snprintf(expansion->error, expansion->error_size, "out of memory");
		return -1;
	}
	memcpy(copy, argument, size);
	args->values[args->count] = copy;
	args->count++;
	args->values[args->count] = NULL;

	/* Succeeded: the argument is the last one. */
	return 0;
}
