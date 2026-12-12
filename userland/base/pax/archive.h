/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The archive engine pax and tar share.
 *
 * The engine writes ustar members from the file system and reads ustar
 * and pax archives (with GNU long names) back, listing or extracting
 * them.  pax's main and tar's front end both set the variables below and
 * call the functions after them; the archive itself is archive_file.
 */

#ifndef USERLAND_BASE_PAX_ARCHIVE_H
#define USERLAND_BASE_PAX_ARCHIVE_H

#include <stdio.h>

/* The archive being written or read; the command opens and closes it. */
extern FILE *archive_file;

/* The exit status so far: 1 once a member could not be handled. */
extern int exit_status;

/* Whether members are named as they are handled (-v), and the stream the names go to. */
extern int verbose;
extern FILE *verbose_stream;

/*
 * What extracted members are given of what the archive holds: the mode
 * bits, the modification time, the access time and the owner, and whether
 * the set-ID bits are kept when the owner is not.
 */
extern int preserve_mode;
extern int preserve_time;
extern int preserve_access_time;
extern int preserve_owner;
extern int keep_set_id;

/* The name the engine's messages start with. */
extern const char *program_name;

/* Whether a listing shows each member at length (tar -tv). */
extern int list_long;

/* Whether regular members go to standard output instead of the file system (tar -O). */
extern int extract_to_stdout;

/* Whether a pattern naming a directory also selects the members under it (tar). */
extern int pattern_selects_subtree;

/* How many leading components of each member's name are dropped on reading. */
extern unsigned strip_components;

/* Runs tar's command line on the engine. */
int tar_main(int argc, char **argv);

/* Archives a file, and everything under it when it is a directory, under a stored name. */
int write_tree(const char *filesystem_name, const char *stored_name);

/* Reports the name a path is stored under: without its leading slashes and ./ parts. */
const char *portable_name(const char *name);

/* Ends an archive with its two zero blocks. */
int finish_archive(void);

/* Lists or extracts the members of archive_file that match the patterns. */
int read_archive(int extract, char **patterns, int pattern_count);

/* Places a file opened for update just before the end of the archive it holds. */
int position_for_append(FILE *file);

/* Reports an operation on a path that failed, from errno, and records the failure. */
void warn_path(const char *operation, const char *path);

#endif
