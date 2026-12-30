/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record userfs-sample keeps in its cache directory of the files it is
 * changing, and how what a daemon left behind is put back.
 *
 * The record is a file of lines, only ever appended to.  A line says that a
 * file of the source is being changed in a file of the cache (MODIFYING), or
 * that this is over (DONE); the last line of a cache file counts.  A line
 * without its end is not there.
 *
 * Every line carries the value of the boot that wrote it.  A change left
 * behind by the same boot is whole, and is copied over its source; one left
 * behind by a machine that stopped may be half written, and is put beside its
 * source under a name of its own.
 */

#ifndef USERFS_SAMPLE_JOURNAL_H
#define USERFS_SAMPLE_JOURNAL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* The characters of the value of a boot, without its NUL. */
#define JOURNAL_BOOT_LENGTH		32U

/* The names of the cache files of contents begin with this. */
#define JOURNAL_CACHE_PREFIX		"c-"

/* The names of the files copied to before they replace one of the source begin with this. */
#define JOURNAL_UPLOAD_PREFIX		".userfs-upload."

/* One change: the latest line of a cache file. */
struct journal_record {
	uint64_t node;			/* the node the daemon gave the file */
	char *path;			/* of the source file, relative to the source's top */
	char *cache;			/* the name of the cache file in the cache directory */
	uint64_t size;
	int64_t mtime;
	uint32_t mtime_nsec;
	int modifying;			/* 0 once the change is over */
	char boot[JOURNAL_BOOT_LENGTH + 1U];
};

struct journal;				/* an open record; made by journal_open */

/* Every int function returns 0 or an errno. */
int journal_boot(const char *path, char boot[JOURNAL_BOOT_LENGTH + 1U]);
int journal_open(const char *cache_directory, struct journal **result);
void journal_close(struct journal *journal);
int journal_append(struct journal *journal, const struct journal_record *record);
int journal_read(const char *cache_directory, struct journal_record **records, size_t *count);
void journal_records_free(struct journal_record *records, size_t count);
int journal_open_parent(int source, const char *path, int *directory, const char **leaf);
/* Copies a cache file into a new file at the source's top, ready to take the place of a file. */
int journal_copy(int source, const char *cache_path, const char *like, const struct timespec *mtime,
    char *temporary, size_t room);
int journal_replace(int source, const char *temporary, const char *path);
int journal_recover(struct journal *journal, int source, const char *cache_directory, const char *boot);

#endif
