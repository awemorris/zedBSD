/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What cache.c, cache-map.c, edit.c and edit-hash.c share: the names of a
 * copy's files, the record beside its bytes, and the lines both kinds of record
 * are made of.  Only those four files include this.
 */

#ifndef REMOTEFILES_CACHE_INTERNAL_H
#define REMOTEFILES_CACHE_INTERNAL_H

#include <stdint.h>

#include "userland/desktop/remotefiles/cache.h"
#include "userland/desktop/remotefiles/names.h"

/* The largest file a copy is made of, which is the kernel's limit too. */
#define RF_CACHE_SIZE_MOST	(UINT64_C(1) << 40)

/* The longest path of a file in the directory, and what a file's name adds to the directory's. */
#define RF_CACHE_FILE_MOST	4096U
#define RF_CACHE_FILE_TAIL	32U

/* What the header of a record says. */
struct rf_cache_record {
	struct rf_version version;
	int64_t opened_s;
	int64_t used_s;
	int synced;
	char boot[33];
	char path[RF_PATH_MOST + 1U];
	uint64_t units;
};

void rf_cache_file(const char *directory, uint64_t number, const char *tail, char *out);	/* out has RF_CACHE_FILE_MOST bytes */
int rf_cache_sync(const char *path);								/* 0 or an errno */
int rf_cache_map_write(const char *directory, const char *boot, const struct rf_copy *copy, int64_t used_s, int synced);	/* 0 or an errno */
int rf_cache_map_read(const char *directory, uint64_t number, struct rf_cache_record *record, struct rf_units *units);		/* 0 or an errno; units may be NULL */
int rf_cache_hex(char digit);									/* -1: not a digit */
int rf_cache_flush(struct rf_cache *cache);							/* the directory's names are on the disk; 0 or an errno */
int rf_cache_name_free(const char *name);							/* 0, EEXIST or an errno */

/* The lines of the records, which edit.c writes and reads the same way. */
size_t rf_cache_version_print(const struct rf_version *version, char *out, size_t size);		/* the bytes written; size is large enough */
int rf_cache_version_parse(const char **cursor, const char *end, struct rf_version *version);	/* 1: read */
int rf_cache_line(const char **cursor, const char *end, const char *key, const char **value, size_t *length);	/* 1: the next line is of key */
int rf_cache_decimal(const char *value, size_t length, uint64_t most, uint64_t *number);	/* 1: a number */
int rf_cache_time(const char *value, size_t length, struct timespec *time_value);		/* 1: a time */
void rf_cache_escape(const char *path, char *out);						/* out has 3 * RF_PATH_MOST + 1 bytes */
int rf_cache_unescape(const char *value, size_t length, char *path);				/* path has RF_PATH_MOST + 1 bytes; 1: a path */

#endif
