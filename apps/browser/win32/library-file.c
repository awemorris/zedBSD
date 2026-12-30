/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the browser's library on Windows
 * (userland/desktop/browser/shell/library-file.h): there is no version yet,
 * so every call answers ENOTSUP and nothing is kept.
 */

#include "shell/library-file.h"

#include <errno.h>
#include <time.h>

/*
 * Reports the time now, to the second.
 */
int64_t
library_clock_ms(
	void)
{
	return (int64_t)time(NULL) * 1000;
}

/*
 * Makes the folder of the library.
 */
int
library_folder_make(
	const char *folder)
{
	(void)folder;
	return ENOTSUP;
}

/*
 * Takes the lock of a folder.
 */
int
library_lock(
	const char *folder,
	int *lock)
{
	(void)folder;
	(void)lock;
	return ENOTSUP;
}

/*
 * Gives up the lock.
 */
void
library_unlock(
	int lock)
{
	(void)lock;
}

/*
 * Reads a whole file of the folder.
 */
int
library_file_read(
	const char *folder,
	const char *name,
	size_t most,
	char **data,
	size_t *length)
{
	(void)folder;
	(void)name;
	(void)most;
	(void)data;
	(void)length;
	return ENOTSUP;
}

/*
 * Appends bytes to a file of the folder.
 */
int
library_file_append(
	const char *folder,
	const char *name,
	const char *data,
	size_t length)
{
	(void)folder;
	(void)name;
	(void)data;
	(void)length;
	return ENOTSUP;
}

/*
 * Replaces a file of the folder.
 */
int
library_file_replace(
	const char *folder,
	const char *name,
	const char *data,
	size_t length)
{
	(void)folder;
	(void)name;
	(void)data;
	(void)length;
	return ENOTSUP;
}
