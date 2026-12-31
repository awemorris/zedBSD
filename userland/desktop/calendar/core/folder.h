/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's files: reading the .ics files of a folder into groups,
 * reading one file, and writing one so that a failure leaves the file that
 * was there.
 */

#ifndef CALENDAR_CORE_FOLDER_H
#define CALENDAR_CORE_FOLDER_H

#include "event.h"

#include <stddef.h>
#include <stdint.h>

/* The longest path, with its NUL. */
#define CE_PATH_MAX 2048U

/*
 * One .ics file of a folder: its name, the groups it holds (none when it
 * cannot be read), and its size and time of change.
 */
struct ce_file {
	const char *path;
	struct ce_group **groups;
	size_t count;
	int64_t size;
	int64_t changed_ns;
};

int ce_folder_read(const char *folder, int (*each)(void *context, struct ce_file *file), void *context, unsigned *skipped);
int ce_file_bytes(const char *path, char **bytes, size_t *length);	/* the bytes of a file, NUL after them, the caller's */
int ce_file_read(const char *path, struct ce_ics **ics);
int ce_file_write(const char *path, const struct ce_ics *ics);
int ce_file_save(const char *path, const void *bytes, size_t length);
int ce_file_keep(const char *from, const char *to);

#endif
