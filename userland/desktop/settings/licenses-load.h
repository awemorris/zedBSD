/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of the licenses installed on the computer, for About's
 * Licenses view (page-licenses.c): the directories of the roots, their
 * indexes (licenses.h) and the texts.
 *
 * Everything that comes from the disk is made safe to draw here: the
 * names, the values of the indexes and the texts are UTF-8 with no
 * control character, no control of the direction of text and no line
 * break other than '\n' in a text.  A file is opened without following
 * a link and is looked at through the opened descriptor, so that only a
 * plain file is read, and only so many bytes of it.
 *
 * The reading runs on a thread of its own (a job); the interface asks
 * whether the job is done and takes its result, or drops it without
 * waiting.
 */

#ifndef SETTINGS_LICENSES_LOAD_H
#define SETTINGS_LICENSES_LOAD_H

#include <stddef.h>

#include "licenses.h"

/* The roots: the system's licenses and the added packages'. */
#define SE_LICENSE_ROOTS		2
#define SE_LICENSE_ROOT_SYSTEM		0
#define SE_LICENSE_ROOT_ADDED		1

/* The most directories (and files in the root) and the most items of one root; what is beyond them is only counted. */
#define SE_LICENSE_DIRECTORY_MAX	1024
#define SE_LICENSE_ROW_MAX		2048

/* The most names of one directory. */
#define SE_LICENSE_ENTRY_MAX		4096

/* The most bytes of one text that are read. */
#define SE_LICENSE_FILE_BYTES		(1024 * 1024)

/*
 * One file of a row: its name as the directory has it (to open it) and as
 * it is shown, what it is, and whether it is a text the index names (0)
 * or one of the files beside them (1: an extra file, or one no item
 * names).
 */
struct se_license_file {
	char *name;
	char *shown;
	enum se_license_kind kind;
	int other;
};

/*
 * One line of the list: an item of an index, a directory without one, or
 * a file standing in the root itself.  The strings are safe to draw and
 * "" when not given.  directory is the raw name of the directory under
 * the root, NULL for a file standing in the root.  first is 1 for the
 * system's own entry, which the list shows first; errors is 1 when the
 * index of the directory had a wrong item; unreadable is 1 when the
 * directory could not be read.
 */
struct se_license_row {
	char *name;
	char *version;
	char *license;
	char *www;
	char *note;
	char *directory;
	struct se_license_file *files;
	size_t file_count;
	int first;
	int errors;
	int unreadable;
};

/*
 * The rows of one root, in the order the list shows them.  present is 0
 * when there is no root to show (the added packages' is absent);
 * unreadable is 1 when the root could not be read; errors is 1 when an
 * index in it had a wrong item; more counts what was beyond the limits.
 * path is the root's own, as it is given.
 */
struct se_license_group {
	char *path;
	struct se_license_row *rows;
	size_t row_count;
	size_t row_room;
	size_t more;
	int present;
	int unreadable;
	int errors;
};

/* Everything that was read, by root. */
struct se_license_list {
	struct se_license_group groups[SE_LICENSE_ROOTS];
};

/*
 * One text, read: text is NUL-terminated and length bytes long, truncated
 * is 1 when the file was longer than SE_LICENSE_FILE_BYTES, and error is
 * the errno value that kept the file from being read (text is NULL then).
 */
struct se_license_text_read {
	char *text;
	size_t length;
	int truncated;
	int error;
};

/* A reading under way on a thread of its own. */
struct se_license_job;

/* Starts reading the two roots (added may be NULL: there are no added packages); returns 0 or an errno value. */
int se_license_list_start(const char *system_root, const char *added_root, struct se_license_job **job);

/* Starts reading one text: the file name in the directory of the root (directory NULL: a file in the root); returns 0 or an errno value. */
int se_license_text_start(const char *root, const char *directory, const char *name, struct se_license_job **job);

/* Tells whether a job has finished its reading. */
int se_license_job_done(struct se_license_job *job);

/* Takes the list a finished job read, and ends the job; returns 0 or the errno value that stopped it. */
int se_license_list_take(struct se_license_job *job, struct se_license_list *list);

/* Takes the text a finished job read, and ends the job. */
void se_license_text_take(struct se_license_job *job, struct se_license_text_read *text);

/* Lets a job go without waiting for it: its result is thrown away. */
void se_license_job_drop(struct se_license_job *job);

/* Stops a job and waits for it (the end of the program). */
void se_license_job_end(struct se_license_job *job);

/* Frees what a list holds and leaves it empty. */
void se_license_list_free(struct se_license_list *list);

/* Frees what a text holds and leaves it empty. */
void se_license_text_free(struct se_license_text_read *text);

/*
 * A copy of a string that came from the disk, safe to draw on one line:
 * bytes that are not UTF-8 are read as ISO-8859-1, controls and controls
 * of direction become spaces, and it is cut after max characters with an
 * ellipsis.  NULL without memory.
 */
char *se_license_clean_line(const char *string, size_t max);

/*
 * A copy of a text that came from the disk, safe to draw: as
 * se_license_clean_line, but its lines are kept (CR LF becomes LF), a tab
 * goes to the next eighth column, and nothing is cut.  Returns 0 or
 * ENOMEM.
 */
int se_license_clean_text(const char *bytes, size_t length, char **cleaned, size_t *cleaned_length);

#endif
