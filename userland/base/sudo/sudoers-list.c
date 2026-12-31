/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What -l shows of /etc/sudoers: one line for each spec whose user list names
 * the caller, in the order of the file, written as a rule writes it (a path as
 * it was written, not made canonical):
 *
 *     (ALL : ALL) ALL
 *     (root) NOPASSWD: /sbin/reboot
 *
 * A byte that means something in a rule has a backslash before it, and a
 * control character is written \ooo.
 */

#include "userland/base/sudo/sudoers.h"

#include <string.h>

/* The bytes a backslash stands before in a word of a command, and in a name. */
#define LIST_WORD_ESCAPES	",:=\\ #"
#define LIST_NAME_ESCAPES	"!=:,()\\ #"

static void list_spec(const struct sudoers *rules, const struct sudoers_spec *spec, FILE *stream);
static void list_names(const struct sudoers *rules, const struct sudoers_range *range, FILE *stream);
static void list_word(const char *word, const char *escapes, FILE *stream);

/*
 * Writes the specs that name the caller, one to a line.
 */
int
sudoers_list(
	const struct sudoers *rules,
	const struct sudoers_request *request,
	const struct sudoers_lookup *lookup,
	FILE *stream)
{
	const struct sudoers_spec *spec;
	size_t index;
	int applies;
	int error;

	/* Each spec, when its rule is the caller's. */
	for (index = 0; index < rules->spec_count; index++) {
		spec = &rules->specs[index];
		error = sudoers_applies(rules, spec, request, lookup, &applies);
		if (error != 0)
			return error;

		/* A rule of the caller's is written. */
		if (applies)
			list_spec(rules, spec, stream);
	}

	/* Succeeded: they are written. */
	return 0;
}

/* One spec: "    (runas) [NOPASSWD: ][!]command [arguments]". */
static void
list_spec(
	const struct sudoers *rules,
	const struct sudoers_spec *spec,
	FILE *stream)
{
	size_t index;

	/* Who it runs as; without a list, root alone. */
	(void)fputs("    (", stream);
	if (!spec->runas_written) {
		(void)fputs("root", stream);
	} else {
		list_names(rules, &spec->runas_users, stream);
		if (spec->runas_groups.count != 0U) {
			if (spec->runas_users.count != 0U)
				(void)fputs(" : ", stream);
			else
				(void)fputs(": ", stream);

			/* The groups after the users. */
			list_names(rules, &spec->runas_groups, stream);
		}
	}

	/* The list's end. */
	(void)fputs(") ", stream);

	/* The tag, the "!" and the command. */
	if (spec->no_password)
		(void)fputs("NOPASSWD: ", stream);

	/* The "!" that refuses. */
	if (spec->negated)
		(void)fputc('!', stream);

	/* ALL stands for every command. */
	if (spec->all) {
		(void)fputs("ALL\n", stream);
		return;
	}

	/* The path as the rule wrote it. */
	list_word(rules->text + spec->path, LIST_WORD_ESCAPES, stream);

	/* Its arguments. */
	if (spec->arguments == SUDOERS_ARGUMENTS_NONE)
		(void)fputs(" \"\"", stream);

	/* The arguments, one by one. */
	if (spec->arguments == SUDOERS_ARGUMENTS_LIST) {
		for (index = 0; index < spec->words.count; index++) {
			(void)fputc(' ', stream);
			list_word(rules->text + rules->words[spec->words.first + index], LIST_WORD_ESCAPES, stream);
		}
	}

	/* The spec ends its line. */
	(void)fputc('\n', stream);
}

/* The names of a list with ", " between them. */
static void
list_names(
	const struct sudoers *rules,
	const struct sudoers_range *range,
	FILE *stream)
{
	const struct sudoers_item *item;
	size_t index;

	/* Each name, with its "!" and "%". */
	for (index = 0; index < range->count; index++) {
		item = &rules->items[range->first + index];
		if (index != 0U)
			(void)fputs(", ", stream);

		/* A name after the first has a comma before it. */
		if (item->negated)
			(void)fputc('!', stream);

		/* ALL is written as it is. */
		if (item->kind == SUDOERS_ITEM_ALL) {
			(void)fputs("ALL", stream);
			continue;
		}

		/* A group has its "%". */
		if (item->kind == SUDOERS_ITEM_GROUP)
			(void)fputc('%', stream);

		/* The name itself. */
		list_word(rules->text + item->name, LIST_NAME_ESCAPES, stream);
	}
}

/* A word with a backslash before the bytes of escapes, and control characters as \ooo. */
static void
list_word(
	const char *word,
	const char *escapes,
	FILE *stream)
{
	const char *cursor;
	const char *found;
	unsigned char byte;

	/* Each byte. */
	for (cursor = word; *cursor != '\0'; cursor++) {
		byte = (unsigned char)*cursor;
		if (byte < 0x20U || byte == 0x7fU) {
			(void)fprintf(stream, "\\%03o", (unsigned)byte);
			continue;
		}

		/* A byte with a meaning is escaped. */
		found = strchr(escapes, *cursor);
		if (found != NULL)
			(void)fputc('\\', stream);

		/* The byte itself. */
		(void)fputc(*cursor, stream);
	}
}
