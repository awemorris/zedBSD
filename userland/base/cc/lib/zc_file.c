/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whole-file reading, atomic writing, and path text operations.
 *
 * A file is written to "<path>.tmp<pid>" and renamed over the target, so a
 * failed write never leaves a half-written output.  Path operations work on
 * the text only and never touch the file system, so they behave the same on
 * the host and on zedBSD.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lib/zc.h"

ZC_STUB_STATIC static int read_stream(FILE *stream, struct zc_buf *contents);
ZC_STUB_STATIC static char *temporary_name(const char *path);

/*
 * Appends the whole contents of the file at path to contents.
 */
int
zc_file_read(
	const char *path,
	struct zc_buf *contents)
{
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(contents);

	ZC_STUB();
	return 0;
}

/*
 * Writes size bytes to path atomically with the given mode.
 */
int
zc_file_write(
	const char *path,
	const void *data,
	size_t size,
	unsigned mode)
{
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(data);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(mode);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether the file at path can be opened for reading: 1 or 0.
 */
int
zc_file_exists(
	const char *path)
{
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return 0;
}

/*
 * Joins a directory and a name into a malloc'd path.
 */
char *
zc_path_join(
	const char *directory,
	const char *name)
{
	ZC_UNUSED_PARAMETER(directory);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the part of path after its last '/', or path itself.
 */
const char *
zc_path_basename(
	const char *path)
{
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a malloc'd copy of path up to its last '/'.
 */
char *
zc_path_dirname(
	const char *path)
{
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a malloc'd basename of path with its suffix replaced.
 */
char *
zc_path_with_suffix(
	const char *path,
	const char *suffix)
{
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(suffix);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the suffix of path's basename from its last '.', or "".
 */
const char *
zc_path_suffix(
	const char *path)
{
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return NULL;
}

/* Reads to EOF; 0 or an errno value. */
ZC_STUB_STATIC static int
read_stream(
	FILE *stream,
	struct zc_buf *contents)
{
	ZC_UNUSED_PARAMETER(stream);
	ZC_UNUSED_PARAMETER(contents);

	ZC_STUB();
	return 0;
}

/* Returns "<path>.tmp<pid>". */
ZC_STUB_STATIC static char *
temporary_name(
	const char *path)
{
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return NULL;
}
