/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the browser's library (library-file.c): a folder of its own,
 * one lock of the folder held while its files are read and written, and
 * reading, appending to and replacing a file of it.  Each call returns 0 or
 * an errno.  The system's version is library-file.c; a system without one
 * answers ENOTSUP.
 */

#ifndef KEILAND_BROWSER_SHELL_LIBRARY_FILE_H
#define KEILAND_BROWSER_SHELL_LIBRARY_FILE_H

#include <stddef.h>
#include <stdint.h>

/* The time now, in ms since 1970. */
int64_t library_clock_ms(void);

/* Makes the folder of the library (mode 0700) and the folders it is in. */
int library_folder_make(const char *folder);

/*
 * Takes the lock of a folder, waiting up to two seconds for another holder
 * (EBUSY after that).  Gives the lock in *lock, to hand to library_unlock.
 */
int library_lock(const char *folder, int *lock);

/* Gives up the lock. */
void library_unlock(int lock);

/*
 * Reads a whole file of the folder into *data, which the caller frees and
 * which ends in one more NUL byte not counted in *length.  ENOENT for no
 * file, EFBIG for more than most bytes.
 */
int library_file_read(const char *folder, const char *name, size_t most, char **data, size_t *length);

/*
 * Appends bytes to a file of the folder (mode 0600), first ending a last
 * line that has no newline.  The caller holds the lock.
 */
int library_file_append(const char *folder, const char *name, const char *data, size_t length);

/*
 * Replaces a file of the folder by writing a new one and renaming it over,
 * so that the file is the old one or the new one whole.  The caller holds the
 * lock.
 */
int library_file_replace(const char *folder, const char *name, const char *data, size_t length);

#endif
