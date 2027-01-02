/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user's desktop folder, as the user's directories' file names it.
 *
 * The file is user-dirs.dirs of the configuration directory
 * (XDG_CONFIG_HOME when it is an absolute path, else .config in the home).
 * The line of the desktop folder reads XDG_DESKTOP_DIR="$HOME/Desktop", or
 * names an absolute path; a backslash takes the next character as it is.
 * Without the file, the line or a value it takes, the folder is Desktop in
 * the home.  Whether the folder is there is not asked, since a folder a
 * server holds could hold up a window.
 *
 * The functions are defined here, and not in a source of their own, because
 * the programs that use them share no library for what is not an interface.
 */

#ifndef KEILAND_USER_DIRS_H
#define KEILAND_USER_DIRS_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a path of these functions, and of a line of the file. */
#define USER_DIRS_ROOM	1024U

/*
 * Gives Desktop in the home, the folder the desktop's is when the file names
 * none; 0, or ENAMETOOLONG when it does not fit into size bytes.
 */
static __inline int
user_dirs_desktop_home(
	const char *home,
	char *folder,
	size_t size)
{
	const char *slash;
	size_t length;
	int written;

	/* A home that ends with its slash takes no second one. */
	slash = "/";
	length = strlen(home);
	if (length > 0U && home[length - 1U] == '/')
		slash = "";

	/* The folder, whole or not at all. */
	written = snprintf(folder, size, "%s%sDesktop", home, slash);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the usual folder is written. */
	return 0;
}

/*
 * Reads one line of the file; 1 with the folder written when it is the
 * desktop folder's and names one that fits into size bytes, else 0 with the
 * folder as it was.
 */
static __inline int
user_dirs_line(
	const char *line,
	const char *home,
	char *folder,
	size_t size)
{
	char value[USER_DIRS_ROOM];
	const char *at;
	size_t key_length;
	size_t variable_length;
	size_t home_length;
	size_t length;
	int differs;

	/* The blanks before the name. */
	at = line;
	while (*at == ' ' || *at == '\t')
		at++;

	/* Only the desktop folder's line, whose value is quoted (a comment starts with another character). */
	key_length = strlen("XDG_DESKTOP_DIR=\"");
	differs = strncmp(at, "XDG_DESKTOP_DIR=\"", key_length);
	if (differs != 0)
		return 0;
	at += key_length;

	/* A folder is under the home, written $HOME, or an absolute path; no other form counts. */
	length = 0;
	variable_length = strlen("$HOME");
	differs = strncmp(at, "$HOME", variable_length);
	if (differs == 0 && (at[variable_length] == '/' || at[variable_length] == '"')) {
		/* The home without the slashes at its end, so that one slash joins the rest (the root leaves nothing). */
		length = strlen(home);
		while (length > 0U && home[length - 1U] == '/')
			length--;
		if (length >= sizeof(value))
			return 0;
		memcpy(value, home, length);
		at += variable_length;
	} else if (*at != '/') {
		return 0;
	}

	/* The rest up to the closing quote; a backslash takes the next character as it is. */
	while (*at != '"') {
		if (*at == '\\')
			at++;
		if (*at == '\0')
			return 0;
		if (length + 1U >= sizeof(value))
			return 0;
		value[length] = *at;
		length++;
		at++;
	}

	/* The slashes at the end say nothing; a folder of slashes alone is none. */
	while (length > 1U && value[length - 1U] == '/')
		length--;
	value[length] = '\0';
	if (length == 0U)
		return 0;
	if (length == 1U && value[0] == '/')
		return 0;

	/* The home itself is how the user turns the folder off. */
	home_length = strlen(home);
	while (home_length > 1U && home[home_length - 1U] == '/')
		home_length--;
	differs = strncmp(value, home, home_length);
	if (differs == 0 && length == home_length)
		return 0;

	/* Copied whole or not at all, so that a folder found before stays. */
	if (length >= size)
		return 0;
	memcpy(folder, value, length + 1U);

	/* Succeeded: the folder is written. */
	return 1;
}

/*
 * Gives the user's desktop folder: the one the user's directories' file
 * names, else Desktop in the home; 0, or ENAMETOOLONG when neither fits into
 * size bytes.  The file is read at each call, and whether the folder is
 * there is not asked.
 */
static __inline int
user_dirs_desktop(
	const char *home,
	char *folder,
	size_t size)
{
	char path[USER_DIRS_ROOM];
	char line[USER_DIRS_ROOM];
	const char *config;
	const char *newline;
	const char *got;
	FILE *file;
	int written;
	int matched;
	int found;
	int ended;
	int byte;
	int error;

	/* The configuration directory the user set, which counts only as an absolute path; else .config in the home. */
	config = getenv("XDG_CONFIG_HOME");
	if (config != NULL && config[0] == '/') {
		written = snprintf(path, sizeof(path), "%s/user-dirs.dirs", config);
	} else {
		written = snprintf(path, sizeof(path), "%s/.config/user-dirs.dirs", home);
	}

	/* A path that does not fit, a system or a user without the file: no file. */
	file = NULL;
	if (written >= 0 && (size_t)written < sizeof(path))
		file = fopen(path, "r");

	/* Every line, so that the last one naming a folder is the one taken. */
	found = 0;
	while (file != NULL) {
		got = fgets(line, (int)sizeof(line), file);
		if (got == NULL)
			break;

		/* A line longer than the buffer is passed over whole. */
		newline = strchr(line, '\n');
		ended = feof(file);
		if (newline == NULL && !ended) {
			do {
				byte = getc(file);
			} while (byte != EOF && byte != '\n');
			continue;
		}

		/* The folder is written only by a line that names one. */
		matched = user_dirs_line(line, home, folder, size);
		if (matched)
			found = 1;
	}

	/* The file is read. */
	if (file != NULL)
		(void)fclose(file);

	/* No line named a folder: the usual one. */
	if (!found) {
		error = user_dirs_desktop_home(home, folder, size);
		if (error != 0)
			return error;
	}

	/* Succeeded: the folder is written, the file's or Desktop in the home. */
	return 0;
}

#endif
