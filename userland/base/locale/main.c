/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD locale userland command.
 */

#include "userland/base/common/command.h"

#include <dirent.h>
#include <errno.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/libc/locale-format.h"

/* The bytes the shell takes literally in a word. */
#define LITERAL_BYTES \
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789" \
	"%+,-./:=@_"

struct key_metadata {
	int category;
	const char *keyword;
	enum kern_locale_key key;
};

static const struct key_metadata metadata[] = {
#define LOCALE_METADATA(name, category, keyword, c_value, utf8_value)          \
	{category, keyword, KERN_LOCALE_KEY_##name},
    KERN_LOCALE_KEYS(LOCALE_METADATA)
#undef LOCALE_METADATA
};

static const char *const category_names[] = {
    "LC_CTYPE",	  "LC_NUMERIC",	 "LC_TIME",
    "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES",
};

static int locale_list(void);
static int is_builtin_locale(const char *name);
static int has_locale_data(const char *directory, const char *name, int plain_files);
static int is_readable_file(const char *path);
static void print_environment(void);
static const char *environment_value(const char *name);
static void print_word(const char *value);
static void print_implied(const char *value);
static int category_index(const char *name);
static int print_category(int category, int category_heading, int include_keyword);
static void print_value(const struct key_metadata *key, int include_keyword);
static int grouping_keyword(enum kern_locale_key key);
static int numeric_keyword(enum kern_locale_key key);
static void print_quoted(const char *value);
static const struct key_metadata *keyword_find(const char *name);
static int name_compare(const void *left, const void *right);

/*
 * Runs the locale command.
 */
int
main(
	int argc,
	char **argv)
{
	int status;
	const char *option;
	int category;
	const struct key_metadata *key;
	int include_category;
	int include_keyword;
	int index;

	include_category = 0;
	include_keyword = 0;
	index = 1;

	/* Handles the selected command-line operation. */
	if (index < argc && strcmp(argv[index], "-a") == 0) {
		/* Computes the function result. */
		status = index + 1 == argc ? locale_list() : 2;
		status = command_finish_output(status);

		/* Reports whether the names were written. */
		return status;
	}

	/* Handles the selected command-line operation. */
	if (index < argc && strcmp(argv[index], "-m") == 0) {
		/* Validates the command-line arguments. */
		if (index + 1 != argc)
			return 2;
		puts("US-ASCII");
		puts("UTF-8");
		status = command_finish_output(0);

		/* Reports whether the charmaps were written. */
		return status;
	}
	while (index < argc && argv[index][0] == '-' &&
	       argv[index][1] != '\0') {
		option = argv[index] + 1;

		/* Handles the selected command-line operation. */
		if (strcmp(argv[index], "--") == 0) {
			index++;
			break;
		}
		while (*option != '\0') {
			/* Handles the option condition. */
			if (*option == 'c')
				include_category = 1;
			else if (*option == 'k')
				include_keyword = 1;
			else
				goto usage;
			option++;
		}
		index++;
	}

	/* Handles a failed setlocale operation. */
	if (setlocale(LC_ALL, "") == NULL) {
		fprintf(stderr, "locale: cannot select locale: %s\n",
			strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* Validates the command-line arguments. */
	if (index == argc) {
		/* Handles the include category condition. */
		if (include_category || include_keyword)
			goto usage;
		print_environment();
		status = command_finish_output(0);

		/* Reports whether the environment was written. */
		return status;
	}

	/* Process each remaining command-line operand. */
	for (; index < argc; index++) {
		category = category_index(argv[index]);

		/* Handles the category condition. */
		if (category >= 0) {
			/* Handles a failed print category operation. */
			if (print_category(category, include_category,
					   include_keyword) != 0) {
				status = command_finish_output(1);

				/* Reports the output that could not be written. */
				return status;
			}
			continue;
		}
		key = keyword_find(argv[index]);

		/* Handles the key availability. */
		if (key == NULL) {
			fprintf(stderr,
				"locale: %s: unknown keyword or category\n",
				argv[index]);

			/* Reports operation failure. */
			return 1;
		}

		/* Handles the include category condition. */
		if (include_category)
			printf("%s\n", category_names[key->category]);
		print_value(key, include_keyword);
	}

	/* Writes the values out, reporting output that could not be written. */
	status = command_finish_output(0);

	/* Reports whether the values were written. */
	return status;

usage:
	fprintf(stderr, "usage: locale [-a|-m] | locale [-ck] [name ...]\n");

	/* Reports operation failure. */
	return 2;
}

/* Supports the locale list operation. */
static int
locale_list(
	void)
{
	int function_result;
	size_t wanted;
	void *replacement;
	char *copy;
	const char *path;
	const char *builtins[] = {"C", "C.UTF-8", "POSIX"};
	char **names;
	size_t count;
	size_t capacity;
	size_t index;
	DIR *directory;
	struct dirent *entry;
	int plain_files;
	int holds;
	int builtin;

	/*
	 * A locale shows as an entry of the directory that holds its data: a
	 * directory named for the locale with locale.zloc in it, or, in a
	 * directory LOCPATH names, a file named for it, as the library finds
	 * them.
	 */
	path = getenv("LOCPATH");
	names = NULL;
	count = 0;
	capacity = 0;

	/* Only a LOCPATH that names one directory is listed, plain files too. */
	plain_files = 1;
	if (path == NULL || strchr(path, ':') != NULL) {
		path = "/usr/share/locale";
		plain_files = 0;
	}
	directory = opendir(path);

	/* Handles the directory availability. */
	if (directory != NULL) {
		/* Process each directory entry. */
		while ((entry = readdir(directory)) != NULL) {
			/* Handles the entry condition. */
			if (entry->d_name[0] == '.')
				continue;

			/* Lists only an entry that holds the data of a locale. */
			holds = has_locale_data(path, entry->d_name, plain_files);
			if (!holds)
				continue;

			/* Checks the remaining item count. */
			if (count == capacity) {
				wanted = capacity == 0 ? 16U : capacity * 2U;
				replacement = realloc(names, wanted * sizeof(*names));

				/* Handles the replacement availability. */
				if (replacement == NULL) {
					(void)closedir(directory);
					goto failed;
				}
				names = replacement;
				capacity = wanted;
			}
			copy = strdup(entry->d_name);

			/* Handles the copy availability. */
			if (copy == NULL) {
				(void)closedir(directory);
				goto failed;
			}
			names[count++] = copy;
		}
		(void)closedir(directory);
	}

	/* Process each remaining element. */
	for (index = 0; index < sizeof(builtins) / sizeof(builtins[0]); index++)
		puts(builtins[index]);

	/* With no name there is no array to sort. */
	if (count > 0)
		qsort(names, count, sizeof(*names), name_compare);

	/* Writes every listed locale that is not already covered by a built-in name. */
	for (index = 0; index < count; index++) {
		builtin = is_builtin_locale(names[index]);
		if (!builtin)
			puts(names[index]);
		free(names[index]);
	}
	free(names);

	/* Computes the function result. */
	function_result = ferror(stdout) ? 1 : 0;

	/* Returns the computed result. */
	return function_result;

failed:

	/* Process each remaining element. */
	for (index = 0; index < count; index++)
		free(names[index]);
	free(names);
	fprintf(stderr, "locale: %s\n", strerror(errno));

	/* Reports operation failure. */
	return 1;
}

/*
 * Tells whether name spells one of the built-in locales: C, POSIX, or C.
 * followed by a UTF-8 codeset spelling (utf8 or utf-8 in any ASCII case).
 */
static int
is_builtin_locale(
	const char *name)
{
	const char *codeset;
	int differs;

	/* Accepts exact C. */
	differs = strcmp(name, "C");
	if (differs == 0)
		return 1;

	/* Accepts exact POSIX. */
	differs = strcmp(name, "POSIX");
	if (differs == 0)
		return 1;

	/* Requires the "C." prefix for C.UTF-8 spellings. */
	if (name[0] != 'C' || name[1] != '.')
		return 0;

	/* Requires the letters U, T, and F in either ASCII case. */
	codeset = name + 2;
	if (codeset[0] != 'U' && codeset[0] != 'u')
		return 0;
	if (codeset[1] != 'T' && codeset[1] != 't')
		return 0;
	if (codeset[2] != 'F' && codeset[2] != 'f')
		return 0;

	/* Accepts "8" or "-8" immediately followed by the end of the string. */
	if (codeset[3] == '8' && codeset[4] == '\0')
		return 1;
	if (codeset[3] == '-' && codeset[4] == '8' && codeset[5] == '\0')
		return 1;

	/* Not a built-in locale name. */
	return 0;
}

/*
 * Tells whether an entry of a locale directory holds the data of a locale:
 * the file directory/name/locale.zloc or, when plain files count, the file
 * directory/name itself.
 */
static int
has_locale_data(
	const char *directory,
	const char *name,
	int plain_files)
{
	char file[PATH_MAX + 1];
	int length;
	int readable;

	/* Looks for the record in the directory of the locale. */
	length = snprintf(file, sizeof(file), "%s/%s/locale.zloc", directory, name);
	if (length >= 0 && (size_t)length < sizeof(file)) {
		readable = is_readable_file(file);
		if (readable)
			return 1;
	}

	/* The standard place holds no plain files. */
	if (!plain_files)
		return 0;

	/* Looks for the older form, the compiled file itself. */
	length = snprintf(file, sizeof(file), "%s/%s", directory, name);
	if (length < 0 || (size_t)length >= sizeof(file))
		return 0;
	readable = is_readable_file(file);

	/* Succeeded: whether the file is there to be read. */
	return readable;
}

/*
 * Tells whether path names a regular file the caller may read.  A symbolic
 * link does not count, as the library does not open a record through one.
 */
static int
is_readable_file(
	const char *path)
{
	struct stat status;
	int result;

	/* Refuses anything but a regular file. */
	result = lstat(path, &status);
	if (result != 0)
		return 0;
	if (!S_ISREG(status.st_mode))
		return 0;

	/* Refuses a file without read permission. */
	result = access(path, R_OK);
	if (result != 0)
		return 0;

	/* Succeeded: the file can be read. */
	return 1;
}

/*
 * Returns the value of an environment variable, or NULL when it is unset or
 * null, which XBD 8.2 treats as unset.
 */
static const char *
environment_value(
	const char *name)
{
	const char *value;

	/* Reads the variable. */
	value = getenv(name);

	/* A null value selects nothing, as an unset one does. */
	if (value == NULL || value[0] == '\0')
		return NULL;

	/* The variable is set to something. */
	return value;
}

/*
 * Writes a value so that the shell reads it back as one word, without
 * double-quotes: as it is when every byte is one the shell takes literally,
 * otherwise in single-quotes, with each single-quote written as '\''.
 */
static void
print_word(
	const char *value)
{
	const char *cursor;
	unsigned char byte;

	/* Looks for a byte the shell would not take literally. */
	for (cursor = value; *cursor != '\0'; cursor++) {
		byte = (unsigned char)*cursor;

		/* A byte outside the literal set needs the quotes. */
		if (strchr(LITERAL_BYTES, byte) == NULL)
			break;
	}

	/* A value of literal bytes alone, an empty one included, is written as it is. */
	if (*cursor == '\0') {
		fputs(value, stdout);
		return;
	}

	/* Writes the value in single-quotes, which keep every byte but the quote itself. */
	putchar('\'');
	for (cursor = value; *cursor != '\0'; cursor++) {
		/* A single-quote ends the quotes, is escaped, and starts them again. */
		if (*cursor == '\'') {
			fputs("'\\''", stdout);
		} else {
			putchar(*cursor);
		}
	}
	putchar('\'');
}

/*
 * Writes a value in double-quotes, with a backslash before each byte that
 * keeps a special meaning there: $, `, " and \.
 */
static void
print_implied(
	const char *value)
{
	/* Opens the quotes. */
	putchar('"');

	/* Writes each byte, escaping the ones the shell would still expand. */
	for (; *value != '\0'; value++) {
		/* A byte special in double-quotes gets a backslash. */
		if (strchr("$`\"\\", *value) != NULL)
			putchar('\\');
		putchar(*value);
	}

	/* Closes the quotes. */
	putchar('"');
}

/*
 * Writes the locale environment (XCU locale, STDOUT): LANG first, then each
 * category's variable, then LC_ALL.  A category whose variable is set and is
 * not overridden by LC_ALL is written with that value unquoted; any other
 * with the name of the locale selected for it, in double-quotes.
 */
static void
print_environment(
	void)
{
	const char *value;
	const char *lang;
	const char *all;
	const char *selected;
	int category;

	/* Reads the two variables that rule the categories. */
	lang = environment_value("LANG");
	all = environment_value("LC_ALL");

	/* Writes LANG, empty when it is unset or null. */
	fputs("LANG=", stdout);
	print_word(lang != NULL ? lang : "");
	putchar('\n');

	/* Writes each category. */
	for (category = 0; category < 6; category++) {
		/* LC_ALL, when it is set, overrides the variable of the category. */
		value = NULL;
		if (all == NULL)
			value = environment_value(category_names[category]);
		printf("%s=", category_names[category]);

		/* A variable that rules is written as it is, the others as the locale selected. */
		if (value != NULL) {
			print_word(value);
		} else {
			selected = setlocale(category, NULL);
			print_implied(selected != NULL ? selected : "");
		}
		putchar('\n');
	}

	/* Writes LC_ALL last, empty when it is unset or null. */
	fputs("LC_ALL=", stdout);
	print_word(all != NULL ? all : "");
	putchar('\n');
}

/* Supports the category index operation. */
static int
category_index(
	const char *name)
{
	int category;

	/* Process each element required by the operation. */
	for (category = 0; category < 6; category++) {
		/* Selects the matching value. */
		if (strcmp(category_names[category], name) == 0)
			return category;
	}

	/* Reports operation failure. */
	return -1;
}

/* Supports the print category operation. */
static int
print_category(
	int category,
	int category_heading,
	int include_keyword)
{
	int function_result;
	size_t index;

	/* Handles the category heading condition. */
	if (category_heading)
		printf("%s\n", category_names[category]);

	/* Process each remaining element. */
	for (index = 0; index < sizeof(metadata) / sizeof(metadata[0]); index++) {
		/* Handles the metadata condition. */
		if (metadata[index].category == category)
			print_value(&metadata[index], include_keyword);
	}

	/* Computes the function result. */
	function_result = ferror(stdout) ? -1 : 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the print value operation. */
static void
print_value(
	const struct key_metadata *key,
	int include_keyword)
{
	const unsigned char *group;
	int first;
	const char *value;

	value = nl_langinfo((nl_item)key->key);

	/* Handles the include keyword condition. */
	if (include_keyword)
		printf("%s=", key->keyword);

	/* Handles a failed grouping keyword operation. */
	if (grouping_keyword(key->key)) {
		group = (const unsigned char *)value;
		first = 1;

		/* Continue while the operation condition remains true. */
		while (*group != '\0') {
			/* Handles the first condition. */
			if (!first)
				putchar(';');
			printf("%u", (unsigned)*group++);
			first = 0;
		}
		putchar('\n');
	} else if (numeric_keyword(key->key))
		printf("%s\n", value);
	else
		print_quoted(value);
}

/* Supports the grouping keyword operation. */
static int
grouping_keyword(
	enum kern_locale_key key)
{
	/* Returns the computed result. */
	return key == KERN_LOCALE_KEY_GROUPING ||
	       key == KERN_LOCALE_KEY_MON_GROUPING;
}

/* Supports the numeric keyword operation. */
static int
numeric_keyword(
	enum kern_locale_key key)
{
	/* Returns the computed result. */
	return key >= KERN_LOCALE_KEY_INT_FRAC_DIGITS &&
	       key <= KERN_LOCALE_KEY_N_SIGN_POSN;
}

/* Supports the print quoted operation. */
static void
print_quoted(
	const char *value)
{
	unsigned char byte;

	putchar('"');

	/* Continue while the operation condition remains true. */
	while (*value != '\0') {
		byte = (unsigned char)*value++;

		/* Classifies the current byte. */
		if (byte == '"' || byte == '\\')
			putchar('\\');

		/* Classifies the current byte. */
		if (byte == '\n')
			fputs("\\n", stdout);
		else if (byte == '\t')
			fputs("\\t", stdout);
		else
			putchar(byte);
	}
	puts("\"");
}

/* Supports the keyword find operation. */
static const struct key_metadata *
keyword_find(
	const char *name)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < sizeof(metadata) / sizeof(metadata[0]); index++) {
		/* Selects the matching value. */
		if (strcmp(metadata[index].keyword, name) == 0)
			return &metadata[index];
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the name compare operation. */
static int
name_compare(
	const void *left,
	const void *right)
{
	int function_result;
	const char *const *a = left;
	const char *const *b = right;

	/* Obtains the strcmp result. */
	function_result = strcmp(*a, *b);

	/* Returns the computed result. */
	return function_result;
}
