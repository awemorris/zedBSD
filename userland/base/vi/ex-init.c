/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What ex does when it starts, and the source command: the commands of
 * the environment variable EXINIT, of the file .exrc in the home
 * directory and of the file .exrc in the current directory, and the
 * commands of any file.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static int read_whole_file(struct vi_editor *editor, const char *path, struct ex_string *text);
static int file_may_be_read(struct vi_editor *editor, const char *path, const struct stat *status);

/*
 * Runs the commands the editor starts with, in the order the standard
 * gives.
 *
 * The commands of EXINIT come first.  Without EXINIT, the file .exrc in
 * the home directory is read when it is there and is safe to trust.  When
 * either of them set the exrc option, the file .exrc in the current
 * directory is read too, unless it is the file of the home directory.  An
 * error stops the commands of its own source only.  Returns 0.
 */
int
ex_init_run(
	struct vi_editor *editor)
{
	struct stat home_status;
	struct stat local_status;
	char path[4096];
	const char *exinit;
	const char *home;
	int home_exists;
	int length;
	int result;

	/* Finds out whether the file of the home directory is there. */
	exinit = getenv("EXINIT");
	home = getenv("HOME");
	home_exists = 0;
	if (home != NULL && home[0] != '\0') {
		length = snprintf(path, sizeof(path), "%s/.exrc", home);
		if (length > 0 && (size_t)length < sizeof(path)) {
			result = stat(path, &home_status);
			if (result == 0) {
				home_exists = 1;
			}
		}
	}

	/* The environment variable is run as a line of commands; without it the file of the home directory is read. */
	if (exinit != NULL) {
		(void)vi_undo_begin(editor);
		(void)ex_execute(editor, exinit, 1);
		vi_undo_end(editor);
	} else if (home_exists) {
		(void)ex_source_file(editor, path, 1);
	}

	/* The exrc option allows the file of the current directory. */
	if (!editor->options.exrc) {
		return 0;
	}

	result = stat("./.exrc", &local_status);
	if (result != 0) {
		return 0;
	}

	/* The same file as the home directory's is not read twice. */
	if (home_exists && home_status.st_dev == local_status.st_dev && home_status.st_ino == local_status.st_ino) {
		return 0;
	}

	(void)ex_source_file(editor, "./.exrc", 1);

	/* Succeeded. */
	return 0;
}

/*
 * Reads the commands of a file and runs them: source.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_cmd_source(
	struct vi_editor *editor,
	struct ex_command *command)
{
	char *name;
	size_t length;
	int result;

	/* The name of the file is the argument, without the blanks around it. */
	name = command->argument;
	while (*name == ' ' || *name == '\t') {
		name++;
	}

	length = strlen(name);
	while (length > 0 && (name[length - 1] == ' ' || name[length - 1] == '\t')) {
		length--;
		name[length] = '\0';
	}

	if (length == 0) {
		ex_error(editor, "Usage: source file");
		return -1;
	}

	/* Runs the file; nothing is checked about its owner. */
	result = ex_source_file(editor, name, 0);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Runs the commands of a file, which stand one to a line.
 *
 * With check_owner the file is run only when its owner is the real user
 * (or the process is privileged) and others cannot write to it; a file
 * that is there but is refused is an error.  A file that is not there is
 * an error unless check_owner is set.  Files that source each other stop
 * at EX_SOURCE_DEPTH_LIMIT levels.  The error of a command stops the rest
 * of the file.  Returns 0, or -1 after an error was reported.
 */
int
ex_source_file(
	struct vi_editor *editor,
	const char *path,
	int check_owner)
{
	struct ex_string text;
	struct stat status;
	int result;
	int ok;

	/* The file must be there. */
	result = stat(path, &status);
	if (result != 0) {
		if (check_owner && errno == ENOENT) {
			return 0;
		}

		ex_error(editor, "%s: %s", path, strerror(errno));
		return -1;
	}

	/* A file of the start must be one that its reader can trust. */
	if (check_owner) {
		ok = file_may_be_read(editor, path, &status);
		if (!ok) {
			return -1;
		}
	}

	/* Files must not source each other without end. */
	if ((size_t)editor->source_depth >= EX_SOURCE_DEPTH_LIMIT) {
		ex_error(editor, "Source commands are nested too deeply");
		return -1;
	}

	/* Reads the file. */
	ex_string_init(&text);
	result = read_whole_file(editor, path, &text);
	if (result != 0) {
		ex_string_free(&text);
		return -1;
	}

	/* Runs its commands one level deeper. */
	editor->source_depth++;
	result = 0;
	if (text.data != NULL && text.length > 0) {
		result = ex_execute(editor, text.data, 1);
	}

	editor->source_depth--;
	ex_string_free(&text);

	/* Reports whether a command failed. */
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether a start file may be read: it belongs to the real user, or
 * the process has privilege, and neither the group nor others can write
 * to it.  Says why when it may not.
 */
static int
file_may_be_read(
	struct vi_editor *editor,
	const char *path,
	const struct stat *status)
{
#ifndef _WIN32
	/* The owner must be the real user, or the process must be privileged. */
	if (status->st_uid != getuid() && geteuid() != 0) {
		ex_error(editor, "%s: not owned by you", path);
		return 0;
	}
#endif

	/* A file others can write is not trusted. */
	if ((status->st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		ex_error(editor, "%s: writable by group or others", path);
		return 0;
	}

	/* Safe to read. */
	return 1;
}

/*
 * Reads a whole file of commands into a string.
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
read_whole_file(
	struct vi_editor *editor,
	const char *path,
	struct ex_string *text)
{
	struct stat status;
	char block[4096];
	ssize_t count;
	int descriptor;
	int error;
	int result;

	/* Only a regular file holds commands. */
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0) {
		ex_error(editor, "%s: %s", path, strerror(errno));
		return -1;
	}

	result = fstat(descriptor, &status);
	if (result != 0 || !S_ISREG(status.st_mode)) {
		(void)close(descriptor);
		ex_error(editor, "%s: not a regular file", path);
		return -1;
	}

	/* The commands of a file may not outgrow the file limit. */
	if ((unsigned long)status.st_size > VI_FILE_SIZE_LIMIT) {
		(void)close(descriptor);
		ex_error(editor, "%s: file too large", path);
		return -1;
	}

	/* Reads it block by block. */
	for (;;) {
		count = read(descriptor, block, sizeof(block));
		if (count < 0) {
			if (errno == EINTR) {
				continue;
			}

			ex_error(editor, "%s: %s", path, strerror(errno));
			(void)close(descriptor);
			return -1;
		}

		if (count == 0) {
			break;
		}

		error = ex_string_append(text, block, (size_t)count);
		if (error != 0) {
			(void)close(descriptor);
			ex_error(editor, "Out of memory");
			return -1;
		}
	}

	(void)close(descriptor);

	/* Succeeded. */
	return 0;
}
