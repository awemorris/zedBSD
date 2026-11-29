/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the allow and deny lists of crontab and at.
 *
 * A list is a text file with one user name a line.  Blanks around a name
 * are not part of it, and a line too long to be a name names nobody.
 */

#include "userland/base/common/allow.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The longest line of a list that is read as a name. */
#define ALLOW_LINE_MAX 256

/* What one list says about one user. */
enum allow_listed {
	ALLOW_LIST_ABSENT,
	ALLOW_LIST_UNNAMED,
	ALLOW_LIST_NAMED,
	ALLOW_LIST_UNREADABLE
};

static enum allow_listed allow_list_find(const char *path, const char *name);
static int allow_line_names(char *line, const char *name);

/*
 * Tells whether a user may use the command the lists are for.
 *
 * The allow list decides when it exists, the deny list when only it
 * exists, and with neither only the superuser may.
 */
int
allow_check(
	const char *allow_path,
	const char *deny_path,
	uid_t uid,
	const char *name)
{
	enum allow_listed allowed;
	enum allow_listed denied;

	/* The superuser may use the command whatever the lists say. */
	if (uid == 0)
		return 1;

	/* A user without a name cannot be listed, and so may not. */
	if (name == NULL || name[0] == '\0')
		return 0;

	/* Looks the user up in the allow list, which decides when it exists. */
	allowed = allow_list_find(allow_path, name);
	if (allowed == ALLOW_LIST_NAMED)
		return 1;
	if (allowed != ALLOW_LIST_ABSENT)
		return 0;

	/*
	 * Looks the user up in the deny list, which refuses the users it names,
	 * and everyone when it is missing too or cannot be read.
	 */
	denied = allow_list_find(deny_path, name);
	if (denied != ALLOW_LIST_UNNAMED)
		return 0;

	/* Succeeded: the deny list exists and does not name the user. */
	return 1;
}

/* Reads one list and tells whether it names the user. */
static enum allow_listed
allow_list_find(
	const char *path,
	const char *name)
{
	char line[ALLOW_LINE_MAX];
	enum allow_listed listed;
	FILE *stream;
	char *fetched;
	char *newline;
	int character;
	int ended;
	int named;
	int failed;

	/* Opens the list, which may not be there at all. */
	stream = fopen(path, "r");
	if (stream == NULL) {
		/* A list that is not there says nothing. */
		if (errno == ENOENT)
			return ALLOW_LIST_ABSENT;

		/* A list that is there but cannot be opened refuses. */
		return ALLOW_LIST_UNREADABLE;
	}

	/* Compares each line of the list with the user's name. */
	listed = ALLOW_LIST_UNNAMED;
	for (;;) {
		fetched = fgets(line, sizeof(line), stream);
		if (fetched == NULL)
			break;

		/* Skips the rest of a line too long to be a name, which names nobody. */
		newline = strchr(line, '\n');
		ended = feof(stream);
		if (newline == NULL && !ended) {
			do {
				character = getc(stream);
			} while (character != EOF && character != '\n');
			continue;
		}

		/* Stops at the line that names the user. */
		named = allow_line_names(line, name);
		if (named) {
			listed = ALLOW_LIST_NAMED;
			break;
		}
	}

	/* Refuses a list that could not be read to its end. */
	failed = ferror(stream);
	(void)fclose(stream);
	if (failed && listed != ALLOW_LIST_NAMED)
		return ALLOW_LIST_UNREADABLE;

	/* Succeeded: reports whether a line named the user. */
	return listed;
}

/* Tells whether one line of a list, blanks aside, is the user's name. */
static int
allow_line_names(
	char *line,
	const char *name)
{
	char *start;
	size_t length;
	int different;

	/* Leaves out the blanks before the name. */
	start = line;
	while (*start == ' ' || *start == '\t')
		start++;

	/* Leaves out the end of the line and the blanks after the name. */
	length = strlen(start);
	while (length > 0 &&
	       (start[length - 1] == '\n' ||
		start[length - 1] == '\r' ||
		start[length - 1] == ' ' ||
		start[length - 1] == '\t'))
		length--;
	start[length] = '\0';

	/* Refuses an empty line, which names nobody. */
	if (length == 0)
		return 0;

	/* Refuses a line that names someone else. */
	different = strcmp(start, name);
	if (different != 0)
		return 0;

	/* Succeeded: the line is the user's name. */
	return 1;
}
