/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Finding the command sudo runs.
 *
 * A word with a slash is taken as it is; any other is looked for in each
 * absolute directory of the search path, never in the current one.  The first
 * regular file someone may execute is the command.  Its directory is made
 * canonical and its own name kept, and the path so made is the one that is
 * logged and run.  A command of /etc/sudoers is made the same way, so that the
 * two compare byte for byte.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int command_try(const char *path, struct sudo_command *command);
static int command_missing(int error);

/*
 * Finds a command: a word with a slash as it is, any other in the search path.
 */
int
command_find(
	const char *word,
	const char *search,
	struct sudo_command *command)
{
	char candidate[PATH_MAX];
	const char *directory;
	const char *end;
	const char *slash;
	size_t length;
	int written;
	int error;

	/* The word is the command's own name, whatever is found. */
	command->word = word;
	command->path[0] = '\0';

	/* An empty word names nothing. */
	if (word[0] == '\0')
		return ENOENT;

	/* A path is taken as it is. */
	slash = strchr(word, '/');
	if (slash != NULL) {
		error = command_try(word, command);
		if (error != 0)
			return error;

		/* Succeeded: the path is the command. */
		return 0;
	}

	/* Each directory of the search path; an empty or relative one is passed over. */
	directory = search;
	while (*directory != '\0') {
		end = strchr(directory, ':');
		if (end == NULL)
			end = directory + strlen(directory);

		/* The length of this directory of the path. */
		length = (size_t)(end - directory);

		/* The word in that directory, when the whole path fits. */
		if (length != 0U && directory[0] == '/') {
			written = snprintf(candidate, sizeof(candidate), "%.*s/%s", (int)length, directory, word);
			if (written > 0 && (size_t)written < sizeof(candidate)) {
				error = command_try(candidate, command);
				if (error != ENOENT)
					return error;
			}
		}

		/* The next one. */
		directory = end;
		if (*directory == ':')
			directory++;
	}

	/* Not found. */
	return ENOENT;
}

/*
 * Makes a path canonical as a command's is: its directory resolved, its own
 * name kept.  Returns 0, ENOENT when the directory part cannot be resolved or
 * the result does not fit, or the errno value of a failed look; path must hold
 * a slash.
 */
int
command_canonical(
	const char *path,
	char *result,
	size_t size)
{
	char directory[PATH_MAX];
	char resolved[PATH_MAX];
	const char *name;
	const char *separator;
	char *canonical;
	size_t length;
	int missing;
	int written;

	/* The directory part, up to the last slash; "/" for a file of the root. */
	result[0] = '\0';
	name = strrchr(path, '/');
	if (name == NULL)
		return ENOENT;

	/* The slash of the root is its whole directory. */
	length = (size_t)(name - path);
	if (length == 0U)
		length = 1U;

	/* A directory too long to hold names nothing. */
	if (length >= sizeof(directory))
		return ENOENT;

	/* The directory alone. */
	memcpy(directory, path, length);
	directory[length] = '\0';

	/* The directory made canonical. */
	canonical = realpath(directory, resolved);
	if (canonical == NULL) {
		missing = command_missing(errno);
		if (missing)
			return ENOENT;

		/* A failed look is said with its own reason. */
		return errno;
	}

	/* The file's own name after it, one slash between; "/" already ends in one. */
	separator = "/";
	if (resolved[1] == '\0')
		separator = "";

	/* The directory, the slash and the name. */
	written = snprintf(result, size, "%s%s%s", resolved, separator, name + 1);
	if (written < 0 || (size_t)written >= size) {
		result[0] = '\0';
		return ENOENT;
	}

	/* Succeeded: the canonical path. */
	return 0;
}

/* Takes a path as the command when it is one.  Returns 0, ENOENT when not, or the errno of a failed look. */
static int
command_try(
	const char *path,
	struct sudo_command *command)
{
	struct stat status;
	int missing;
	int error;
	int regular;

	/* The file must be there. */
	error = stat(path, &status);
	if (error != 0) {
		missing = command_missing(errno);
		if (missing)
			return ENOENT;

		/* Any other failure of the look is said. */
		return errno;
	}

	/* A regular file with an execute bit. */
	regular = S_ISREG(status.st_mode);
	if (!regular || (status.st_mode & 0111) == 0)
		return ENOENT;

	/* Its directory made canonical. */
	error = command_canonical(path, command->path, sizeof(command->path));
	if (error != 0)
		return error;

	/* Succeeded: the command is found. */
	return 0;
}

/* Tells whether an errno value of a look says that there is no such file. */
static int
command_missing(
	int error)
{
	/* A name the owner of a directory can make at will is no failure of the look. */
	if (error == ENOENT ||
	    error == ENOTDIR ||
	    error == ELOOP ||
	    error == ENAMETOOLONG)
		return 1;

	/* Anything else is a failure. */
	return 0;
}
